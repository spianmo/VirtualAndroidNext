// SPDX-License-Identifier: GPL-2.0-or-later
//
// A computer for ADB over the network in the UI tests (runtime/README.md,
// adb on the network): adb's client side of the AUTH handshake with a key
// of its own (Security.framework, RSA 2048), as adb's client does it: CNXN,
// a signature of the first token (unknown: another token), then its public
// key in Android's record (base64 and its name) for the user to allow, and
// once allowed a signature of the next token; then a shell command through
// the guest's adbd. Every read is bounded by its deadline.
import Darwin
import Foundation
import Security

final class NetworkAdbComputer: @unchecked Sendable {
    struct Failure: Error, CustomStringConvertible {
        let description: String
    }

    private static let cnxn: UInt32 = 0x4E58_4E43
    private static let auth: UInt32 = 0x4854_5541
    private static let open: UInt32 = 0x4E45_504F
    private static let okay: UInt32 = 0x5941_4B4F
    private static let clse: UInt32 = 0x4553_4C43
    private static let wrte: UInt32 = 0x4554_5257
    private static let token: UInt32 = 1
    private static let signature: UInt32 = 2
    private static let publicKey: UInt32 = 3

    private let key: SecKey
    let name: String
    /// base64 of the key's record, as adbkey.pub's first word
    let keyText: String
    private var fd: Int32 = -1

    init(name: String = "uitest@simulator") throws {
        let attrs: [CFString: Any] = [kSecAttrKeyType: kSecAttrKeyTypeRSA, kSecAttrKeySizeInBits: 2048]
        var error: Unmanaged<CFError>?
        guard let k = SecKeyCreateRandomKey(attrs as CFDictionary, &error), let pub = SecKeyCopyPublicKey(k),
              let der = SecKeyCopyExternalRepresentation(pub, &error) as Data? else {
            throw Failure(description: "no RSA key: \(String(describing: error?.takeRetainedValue()))")
        }
        key = k
        self.name = name
        keyText = try Self.record(der).base64EncodedString()
    }

    deinit {
        if fd >= 0 { close(fd) }
    }

    // ---- the handshake ----

    /// Connects and authenticates; `allowed` is how long the user may take
    /// to answer. Returns once the guest's CNXN came (true), or false when
    /// the device stopped answering (a denial holds the connection)
    func connect(address: String, port: UInt16, allowed: TimeInterval) throws -> Bool {
        fd = try Self.connect(address, port)
        let deadline = Date().addingTimeInterval(20)
        try send(Self.cnxn, 0x0100_0001, 256 * 1024, Array("host::features=shell_v2\0".utf8), deadline)
        var signed = false
        var announced = false
        while true {
            let wait = announced ? Date().addingTimeInterval(allowed) : deadline
            guard let m = try receive(wait, quietIsEnd: announced) else { return false }
            if m.command == Self.cnxn { return true }
            guard m.command == Self.auth, m.arg0 == Self.token else {
                throw Failure(description: "an unexpected message \(String(m.command, radix: 16))")
            }
            if signed, !announced {
                // the device took no signature of ours: our public key
                try send(Self.auth, Self.publicKey, 0, Array((keyText + " " + name + "\0").utf8), deadline)
                announced = true
            } else {
                try send(Self.auth, Self.signature, 0, try sign(m.data), Date().addingTimeInterval(20))
                signed = true
            }
        }
    }

    /// A shell command's output through the guest's adbd
    func shell(_ command: String, timeout: TimeInterval = 30) throws -> String {
        let deadline = Date().addingTimeInterval(timeout)
        let local: UInt32 = 1
        try send(Self.open, local, 0, Array("shell:\(command)\0".utf8), deadline)
        var out: [UInt8] = []
        while let m = try receive(deadline, quietIsEnd: false) {
            if m.command == Self.wrte, m.arg1 == local {
                out += m.data
                try send(Self.okay, local, m.arg0, [], deadline)
            } else if m.command == Self.clse, m.arg1 == local {
                break
            }
        }
        return String(decoding: out, as: UTF8.self)
    }

    /// The device closed the connection within timeout
    func closed(within timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        var buf = [UInt8](repeating: 0, count: 4096)
        while Date() < end {
            var p = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            if poll(&p, 1, 200) > 0 {
                let n = buf.withUnsafeMutableBytes { recv(fd, $0.baseAddress, $0.count, 0) }
                if n <= 0 { return true }
            }
        }
        return false
    }

    func disconnect() {
        if fd >= 0 { close(fd) }
        fd = -1
    }

    private func sign(_ token: [UInt8]) throws -> [UInt8] {
        var error: Unmanaged<CFError>?
        guard let sig = SecKeyCreateSignature(key, .rsaSignatureDigestPKCS1v15SHA1, Data(token) as CFData,
                                              &error) as Data? else {
            throw Failure(description: "cannot sign: \(String(describing: error?.takeRetainedValue()))")
        }
        return Array(sig)
    }

    // ---- Android's RSA public key record ----

    /// {64, n0inv, n little-endian, R^2 mod n little-endian, e} of a PKCS#1
    /// RSAPublicKey (R^2 left zero: the device side reads n and e)
    private static func record(_ der: Data) throws -> Data {
        let b = [UInt8](der)
        var at = 0
        func length() -> Int {
            var l = Int(b[at]); at += 1
            if l & 0x80 != 0 {
                let k = l & 0x7f
                l = 0
                for _ in 0..<k { l = l << 8 | Int(b[at]); at += 1 }
            }
            return l
        }
        guard b.first == 0x30 else { throw Failure(description: "not a DER key") }
        at = 1
        _ = length()
        at += 1  // INTEGER
        var nl = length()
        var n = Array(b[at..<(at + nl)])
        at += nl
        while nl > 256, n.first == 0 { n.removeFirst(); nl -= 1 }
        at += 1  // INTEGER
        let el = length()
        var e: UInt32 = 0
        for i in 0..<el { e = e << 8 | UInt32(b[at + i]) }
        guard n.count == 256 else { throw Failure(description: "not a 2048-bit key") }
        let le = Array(n.reversed())
        let n0 = UInt32(le[0]) | UInt32(le[1]) << 8 | UInt32(le[2]) << 16 | UInt32(le[3]) << 24
        var inv = n0
        for _ in 0..<5 { inv = inv &* (2 &- n0 &* inv) }
        var out = Data()
        func put(_ v: UInt32) { withUnsafeBytes(of: v.littleEndian) { out.append(contentsOf: $0) } }
        put(64)
        put(0 &- inv)
        out.append(contentsOf: le)
        out.append(contentsOf: [UInt8](repeating: 0, count: 256))
        put(e)
        return out
    }

    // ---- the transport ----

    private struct Message {
        var command: UInt32
        var arg0: UInt32
        var arg1: UInt32
        var data: [UInt8]
    }

    private static func connect(_ address: String, _ port: UInt16) throws -> Int32 {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw Failure(description: "socket: errno \(errno)") }
        var one: Int32 = 1
        _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        addr.sin_addr.s_addr = inet_addr(address)
        let rc = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard rc == 0 else {
            let e = errno
            close(fd)
            throw Failure(description: "connecting to \(address):\(port): errno \(e)")
        }
        return fd
    }

    private func send(_ command: UInt32, _ arg0: UInt32, _ arg1: UInt32, _ data: [UInt8], _ deadline: Date) throws {
        var bytes: [UInt8] = []
        let checksum = data.reduce(UInt32(0)) { $0 &+ UInt32($1) }
        for word in [command, arg0, arg1, UInt32(data.count), checksum, ~command] {
            withUnsafeBytes(of: word.littleEndian) { bytes += $0 }
        }
        bytes += data
        var sent = 0
        while sent < bytes.count {
            guard Date() < deadline else { throw Failure(description: "send timed out") }
            let n = bytes.withUnsafeBytes { Darwin.send(fd, $0.baseAddress! + sent, bytes.count - sent, 0) }
            guard n > 0 else { throw Failure(description: "send: errno \(errno)") }
            sent += n
        }
    }

    /// count bytes, nil when the deadline passed (quiet) or the peer closed
    private func read(_ count: Int, _ deadline: Date) throws -> [UInt8]? {
        var out = [UInt8](repeating: 0, count: count)
        var got = 0
        while got < count {
            let left = deadline.timeIntervalSinceNow
            guard left > 0 else { return nil }
            var p = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            guard poll(&p, 1, Int32(min(left, 1) * 1000)) > 0 else { continue }
            let n = out.withUnsafeMutableBytes { recv(fd, $0.baseAddress! + got, count - got, 0) }
            guard n > 0 else { return nil }
            got += n
        }
        return out
    }

    private func receive(_ deadline: Date, quietIsEnd: Bool) throws -> Message? {
        guard let h = try read(24, deadline) else {
            if quietIsEnd { return nil }
            throw Failure(description: "no answer in time, or the connection closed")
        }
        func word(_ i: Int) -> UInt32 {
            UInt32(h[i]) | UInt32(h[i + 1]) << 8 | UInt32(h[i + 2]) << 16 | UInt32(h[i + 3]) << 24
        }
        let command = word(0), length = Int(word(12))
        guard word(20) == ~command, length <= 1 << 20 else { throw Failure(description: "a bad message") }
        let data = length > 0 ? try read(length, deadline) : []
        guard let data else { throw Failure(description: "a cut message") }
        return Message(command: command, arg0: word(4), arg1: word(8), data: data)
    }
}
