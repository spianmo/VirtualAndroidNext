// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal adb client for the guest UI tests (the protocol of
// runtime/scripts/adb.py): the app's adb forward on 127.0.0.1
// (-VANAdbPort), which the test runner reaches on the same loopback: the
// iPhone's own, or in the Simulator the Mac's. No authentication (the
// stock images set ro.adb.secure=0); every connect, read and write is
// bounded by the call's deadline.
import Darwin
import Foundation

enum GuestAdb {
    struct Failure: Error, CustomStringConvertible {
        let description: String
    }

    private static let cnxn: UInt32 = 0x4E58_4E43
    private static let open: UInt32 = 0x4E45_504F
    private static let okay: UInt32 = 0x5941_4B4F
    private static let clse: UInt32 = 0x4553_4C43
    private static let wrte: UInt32 = 0x4554_5257
    private static let auth: UInt32 = 0x4854_5541
    private static let version: UInt32 = 0x0100_0001
    private static let maxPayload: UInt32 = 256 * 1024

    /// The output of a shell command in the guest
    static func shell(port: UInt16, _ command: String, timeout: TimeInterval = 30) throws -> String {
        String(decoding: try shellData(port: port, command, timeout: timeout), as: UTF8.self)
    }

    /// The bytes a shell command in the guest writes (the shell: service
    /// with a command has no terminal, so binary output, as screencap -p's,
    /// comes as it is)
    static func shellData(port: UInt16, _ command: String, timeout: TimeInterval = 30) throws -> [UInt8] {
        let deadline = Date().addingTimeInterval(timeout)
        let fd = try connect(port: port)
        defer { close(fd) }
        try send(fd, cnxn, version, maxPayload, Array("host::\0".utf8), deadline)
        while true {
            let m = try receive(fd, deadline)
            if m.command == cnxn { break }
            if m.command == auth { throw Failure(description: "the guest's adbd asks for authentication") }
        }
        let local: UInt32 = 1
        try send(fd, open, local, 0, Array("shell:\(command)\0".utf8), deadline)
        var out: [UInt8] = []
        var remote: UInt32 = 0
        while true {
            let m = try receive(fd, deadline)
            if m.command == okay, m.arg1 == local {
                remote = m.arg0
            } else if m.command == wrte, m.arg1 == local {
                out += m.data
                try send(fd, okay, local, m.arg0, [], deadline)
            } else if m.command == clse, m.arg1 == local || m.arg1 == 0 {
                if remote != 0 { try? send(fd, clse, local, remote, [], deadline) }
                return out
            }
        }
    }

    /// Runs `command` every `interval` seconds until `accept` takes its
    /// output or `timeout` passed; whether it did, and the last output (or
    /// error)
    static func poll(port: UInt16, _ command: String, timeout: TimeInterval, interval: TimeInterval = 2,
                     until accept: (String) -> Bool) -> (ok: Bool, last: String) {
        let deadline = Date().addingTimeInterval(timeout)
        var last = ""
        while true {
            do {
                last = try shell(port: port, command, timeout: max(1, min(30, deadline.timeIntervalSinceNow)))
                if accept(last) { return (true, last) }
            } catch {
                last = "(\(error))"
            }
            if Date().addingTimeInterval(interval) >= deadline { return (false, last) }
            Thread.sleep(forTimeInterval: interval)
        }
    }

    // ---- the transport ----

    private struct Message {
        var command: UInt32
        var arg0: UInt32
        var arg1: UInt32
        var data: [UInt8]
    }

    private static func connect(port: UInt16) throws -> Int32 {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw Failure(description: "socket: errno \(errno)") }
        var one: Int32 = 1
        _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        let rc = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard rc == 0 else {
            let e = errno
            close(fd)
            throw Failure(description: "connecting to 127.0.0.1:\(port): errno \(e)")
        }
        return fd
    }

    /// The socket's timeouts: what is left of the deadline, at most 20 s
    private static func bound(_ fd: Int32, _ deadline: Date) throws {
        let left = deadline.timeIntervalSinceNow
        guard left > 0 else { throw Failure(description: "timed out") }
        let t = min(left, 20)
        var tv = timeval(tv_sec: Int(t), tv_usec: Int32((t - t.rounded(.down)) * 1e6))
        _ = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
        _ = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
    }

    private static func send(_ fd: Int32, _ command: UInt32, _ arg0: UInt32, _ arg1: UInt32, _ data: [UInt8],
                             _ deadline: Date) throws {
        var bytes: [UInt8] = []
        let checksum = data.reduce(UInt32(0)) { $0 &+ UInt32($1) }
        for word in [command, arg0, arg1, UInt32(data.count), checksum, ~command] {
            withUnsafeBytes(of: word.littleEndian) { bytes += $0 }
        }
        bytes += data
        var sent = 0
        while sent < bytes.count {
            try bound(fd, deadline)
            let n = bytes.withUnsafeBytes { Darwin.send(fd, $0.baseAddress! + sent, bytes.count - sent, 0) }
            guard n > 0 else { throw Failure(description: "send: errno \(errno)") }
            sent += n
        }
    }

    private static func read(_ fd: Int32, _ count: Int, _ deadline: Date) throws -> [UInt8] {
        var out = [UInt8](repeating: 0, count: count)
        var got = 0
        while got < count {
            try bound(fd, deadline)
            let n = out.withUnsafeMutableBytes { recv(fd, $0.baseAddress! + got, count - got, 0) }
            guard n > 0 else {
                throw Failure(description: n == 0 ? "the connection closed" : "recv: errno \(errno)")
            }
            got += n
        }
        return out
    }

    private static func receive(_ fd: Int32, _ deadline: Date) throws -> Message {
        let h = try read(fd, 24, deadline)
        func word(_ i: Int) -> UInt32 {
            UInt32(h[i]) | UInt32(h[i + 1]) << 8 | UInt32(h[i + 2]) << 16 | UInt32(h[i + 3]) << 24
        }
        let command = word(0), length = word(12)
        guard word(20) == ~command else { throw Failure(description: "a bad message magic") }
        guard length <= maxPayload else { throw Failure(description: "a message of \(length) bytes") }
        let data = length > 0 ? try read(fd, Int(length), deadline) : []
        return Message(command: command, arg0: word(4), arg1: word(8), data: data)
    }
}
