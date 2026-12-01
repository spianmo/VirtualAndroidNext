// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native code (README.md, Native code), with throwaway identities made at
// test time (RSA and EC keys of SecKeyCreateRandomKey, never in a
// keychain; certificates built and signed here; on macOS a .p12 of
// /usr/bin/openssl): a certificate's facts (SHA-256, validity in UTCTime
// and GeneralizedTime, common name, the team in its OU, the issuer, RSA and
// its bits; EC not RSA; damaged DER refused), a provisioning profile's
// (CMS-wrapped plist, constructed content, a bare plist, damaged ones
// refused), the certificate checked against the profile (usable; not in
// it, another team, expired, not yet valid, the profile expired, not RSA:
// blocking; the 7-day warning of free accounts and no profile: not; signing
// until the earlier end), every issue's and error's words in English and
// Chinese; the .p12 import (the signer's signature verifies with the
// certificate's key; a wrong password, a file that is no .p12, a .p12
// without a key; another identity replaces it; removal), the keychain
// store's caching; van_vm_host version 9's callbacks of a plan (with a
// signer only; a buffer too small refused); the runtime's status as values
// (every field, unknown values, coverage, the words of each activity and
// problem in both languages, the session log's line and what changes it);
// the setting (off by default, its budget's choices, damaged values
// falling back alone, kept in settings.json, the launch argument over it);
// a .p12 opened from another app waiting for its password, iOS's Inbox
// copy deleted; the native code on disk counted and forgotten.
import CryptoKit
import Foundation
import Security
import XCTest
import VanVMTypes

// ---- DER, as the tests build certificates and profiles ----

private enum DER {
    static func tlv(_ tag: UInt8, _ value: [UInt8]) -> [UInt8] {
        var out: [UInt8] = [tag]
        let n = value.count
        if n < 0x80 {
            out.append(UInt8(n))
        } else {
            var len: [UInt8] = []
            var v = n
            while v > 0 {
                len.insert(UInt8(v & 0xff), at: 0)
                v >>= 8
            }
            out.append(0x80 | UInt8(len.count))
            out += len
        }
        return out + value
    }

    static func seq(_ parts: [UInt8]...) -> [UInt8] { tlv(0x30, parts.flatMap { $0 }) }
    static func set(_ parts: [UInt8]...) -> [UInt8] { tlv(0x31, parts.flatMap { $0 }) }
    static func int(_ v: Int) -> [UInt8] {
        var bytes: [UInt8] = []
        var x = v
        repeat {
            bytes.insert(UInt8(x & 0xff), at: 0)
            x >>= 8
        } while x > 0
        if bytes[0] & 0x80 != 0 { bytes.insert(0, at: 0) }
        return tlv(0x02, bytes)
    }

    static func oid(_ text: String) -> [UInt8] {
        let parts = text.split(separator: ".").map { UInt64($0)! }
        var out: [UInt8] = [UInt8(parts[0] * 40 + parts[1])]
        for p in parts.dropFirst(2) {
            var chunk: [UInt8] = [UInt8(p & 0x7f)]
            var v = p >> 7
            while v > 0 {
                chunk.insert(UInt8(v & 0x7f) | 0x80, at: 0)
                v >>= 7
            }
            out += chunk
        }
        return tlv(0x06, out)
    }

    static func utf8(_ s: String) -> [UInt8] { tlv(0x0c, Array(s.utf8)) }
    static func null() -> [UInt8] { [0x05, 0x00] }
    static func octets(_ b: [UInt8]) -> [UInt8] { tlv(0x04, b) }
    static func bits(_ b: [UInt8]) -> [UInt8] { tlv(0x03, [0] + b) }
    static func explicit(_ n: UInt8, _ b: [UInt8]) -> [UInt8] { tlv(0xa0 | n, b) }

    static func time(_ d: Date, generalized: Bool) -> [UInt8] {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.timeZone = TimeZone(identifier: "UTC")
        f.dateFormat = generalized ? "yyyyMMddHHmmss'Z'" : "yyMMddHHmmss'Z'"
        return tlv(generalized ? 0x18 : 0x17, Array(f.string(from: d).utf8))
    }

    static func name(cn: String?, ou: String?, o: String? = "Throwaway Test") -> [UInt8] {
        var rdns: [[UInt8]] = []
        if let cn { rdns.append(set(seq(oid("2.5.4.3"), utf8(cn)))) }
        if let ou { rdns.append(set(seq(oid("2.5.4.11"), utf8(ou)))) }
        if let o { rdns.append(set(seq(oid("2.5.4.10"), utf8(o)))) }
        return tlv(0x30, rdns.flatMap { $0 })
    }
}

/// A throwaway identity: a key made now (never in a keychain) and a
/// certificate it signed itself
private struct Throwaway {
    let key: SecKey
    let der: Data

    static let rsaOID = "1.2.840.113549.1.1.1"
    static let sha256RSA = "1.2.840.113549.1.1.11"

    static func key(rsa: Bool, bits: Int = 2048) throws -> SecKey {
        let attrs: [String: Any] = [
            kSecAttrKeyType as String: rsa ? kSecAttrKeyTypeRSA : kSecAttrKeyTypeECSECPrimeRandom,
            kSecAttrKeySizeInBits as String: rsa ? bits : 256,
            kSecAttrIsPermanent as String: false,
        ]
        var error: Unmanaged<CFError>?
        guard let k = SecKeyCreateRandomKey(attrs as CFDictionary, &error) else {
            throw error!.takeRetainedValue() as Error
        }
        return k
    }

    static func make(cn: String? = "Apple Development: Throwaway Tester (TESTID0001)", team: String? = "TESTTEAM01",
                     notBefore: Date = Date().addingTimeInterval(-86400), notAfter: Date = Date().addingTimeInterval(300 * 86400),
                     rsa: Bool = true, bits: Int = 2048, generalized: Bool = false) throws -> Throwaway {
        let key = try key(rsa: rsa, bits: bits)
        let pub = SecKeyCopyPublicKey(key)!
        let pubDER = [UInt8](SecKeyCopyExternalRepresentation(pub, nil)! as Data)
        let spki = rsa
            ? DER.seq(DER.seq(DER.oid(rsaOID), DER.null()), DER.bits(pubDER))
            : DER.seq(DER.seq(DER.oid("1.2.840.10045.2.1"), DER.oid("1.2.840.10045.3.1.7")), DER.bits(pubDER))
        let sigAlg = rsa ? DER.seq(DER.oid(sha256RSA), DER.null()) : DER.seq(DER.oid("1.2.840.10045.4.3.2"))
        let tbs = DER.seq(
            DER.explicit(0, DER.int(2)), DER.int(Int.random(in: 1...Int(Int32.max))), sigAlg,
            DER.name(cn: "Throwaway Test CA", ou: nil), DER.seq(DER.time(notBefore, generalized: generalized),
                                                                 DER.time(notAfter, generalized: generalized)),
            DER.name(cn: cn, ou: team), spki)
        var error: Unmanaged<CFError>?
        let algorithm: SecKeyAlgorithm = rsa ? .rsaSignatureMessagePKCS1v15SHA256 : .ecdsaSignatureMessageX962SHA256
        guard let sig = SecKeyCreateSignature(key, algorithm, Data(tbs) as CFData, &error) as Data? else {
            throw error!.takeRetainedValue() as Error
        }
        return Throwaway(key: key, der: Data(DER.seq(tbs, sigAlg, DER.bits([UInt8](sig)))))
    }

    var sha256: Data { Data(SHA256.hash(data: der)) }
}

/// A profile as embedded.mobileprovision holds it: CMS SignedData around its plist
private func profileData(team: String, expiration: Date, certificates: [Data], constructed: Bool = false) throws -> Data {
    let plist: [String: Any] = [
        "Name": "Throwaway profile",
        "TeamIdentifier": [team],
        "ExpirationDate": expiration,
        "DeveloperCertificates": certificates,
    ]
    let xml = [UInt8](try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0))
    let content = constructed
        ? DER.tlv(0x24, DER.octets(Array(xml.prefix(100))) + DER.octets(Array(xml.dropFirst(100))))
        : DER.octets(xml)
    let signed = DER.seq(DER.int(1), DER.set(), DER.seq(DER.oid("1.2.840.113549.1.7.1"), DER.explicit(0, content)),
                         DER.set())
    return Data(DER.seq(DER.oid("1.2.840.113549.1.7.2"), DER.explicit(0, signed)))
}

/// The tests' keychain: in memory
private final class MemoryKeychain: NativeKeychain, @unchecked Sendable {
    private let lock = NSLock()
    private var item: SecIdentity?
    private(set) var loads = 0

    func store(_ identity: SecIdentity) throws {
        lock.lock()
        item = identity
        lock.unlock()
    }

    func load() throws -> SecIdentity? {
        lock.lock()
        defer { lock.unlock() }
        loads += 1
        return item
    }

    func delete() -> Bool {
        lock.lock()
        item = nil
        lock.unlock()
        return true
    }
}

/// A keychain that cannot be read while locked (as before the device's first
/// unlock: errSecInteractionNotAllowed) and whose deletion may fail
private final class LockedKeychain: NativeKeychain, @unchecked Sendable {
    private let lock = NSLock()
    private var item: SecIdentity?
    private var locked = true
    private var deletes = true
    private(set) var loads = 0

    init(_ identity: SecIdentity?) { item = identity }

    func set(locked: Bool, deletes: Bool = true) {
        lock.lock()
        self.locked = locked
        self.deletes = deletes
        lock.unlock()
    }

    func store(_ identity: SecIdentity) throws {
        lock.lock()
        defer { lock.unlock() }
        if locked { throw NativeIdentityError.keychain(errSecInteractionNotAllowed) }
        item = identity
    }

    func load() throws -> SecIdentity? {
        lock.lock()
        defer { lock.unlock() }
        loads += 1
        if locked { throw NativeIdentityError.keychain(errSecInteractionNotAllowed) }
        return item
    }

    func delete() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        if locked || !deletes { return false }
        item = nil
        return true
    }
}

/// A signer of fixed bytes
private final class FixedSigner: GuestNativeSigner, @unchecked Sendable {
    let cert: Data
    let signature: Data
    init(cert: Data, signature: Data) {
        self.cert = cert
        self.signature = signature
    }
    func nativeCertificate() -> Data? { cert }
    func nativeSign(_ message: Data) -> Data? { signature }
}

@MainActor
final class NativeCodeTests: XCTestCase {
    private let en = Locale(identifier: "en_US")
    private let zh = Locale(identifier: "zh_Hans_CN")

    private func lproj(_ language: String) throws -> Bundle {
        let url = try XCTUnwrap(Bundle(for: Self.self).url(forResource: language, withExtension: "lproj"))
        return try XCTUnwrap(Bundle(url: url))
    }

    private func isChinese(_ s: String) -> Bool { s.range(of: "\\p{Han}", options: .regularExpression) != nil }

    // ---- the certificate ----

    func testCertificateFacts() throws {
        let before = Date(timeIntervalSince1970: 1_767_225_600)   // 2026-01-01
        let after = Date(timeIntervalSince1970: 1_798_761_600)    // 2027-01-01
        for generalized in [false, true] {
            let t = try Throwaway.make(notBefore: before, notAfter: after, generalized: generalized)
            let c = try NativeCertificateInfo(der: t.der)
            XCTAssertEqual(c.sha256, t.sha256)
            XCTAssertEqual(c.notBefore, before)
            XCTAssertEqual(c.notAfter, after)
            XCTAssertEqual(c.commonName, "Apple Development: Throwaway Tester (TESTID0001)")
            XCTAssertEqual(c.team, "TESTTEAM01")
            XCTAssertEqual(c.issuer, "Throwaway Test CA")
            XCTAssertTrue(c.rsa)
            XCTAssertEqual(c.keyBits, 2048)
            // Security reads the same certificate
            let sec = try XCTUnwrap(SecCertificateCreateWithData(nil, t.der as CFData))
            XCTAssertEqual(SecCertificateCopySubjectSummary(sec) as String?, c.commonName)
        }
        let small = try NativeCertificateInfo(der: Throwaway.make(bits: 1024).der)
        XCTAssertEqual(small.keyBits, 1024)
        let ec = try NativeCertificateInfo(der: Throwaway.make(rsa: false).der)
        XCTAssertFalse(ec.rsa)
        XCTAssertEqual(ec.keyBits, 0)
        let bare = try NativeCertificateInfo(der: Throwaway.make(cn: nil, team: nil).der)
        XCTAssertNil(bare.commonName)
        XCTAssertNil(bare.team)
        // damaged: truncated, a byte more, another structure, empty
        let der = try Throwaway.make().der
        XCTAssertThrowsError(try NativeCertificateInfo(der: der.prefix(der.count - 1)))
        XCTAssertThrowsError(try NativeCertificateInfo(der: der + Data([0])))
        XCTAssertThrowsError(try NativeCertificateInfo(der: Data(DER.seq(DER.int(1), DER.int(2)))))
        XCTAssertThrowsError(try NativeCertificateInfo(der: Data()))
        XCTAssertThrowsError(try NativeCertificateInfo(der: Data([0x30, 0x80, 0, 0])))
    }

    func testProvisioningProfile() throws {
        let a = try Throwaway.make(), b = try Throwaway.make()
        let expiry = Date(timeIntervalSince1970: 1_800_000_000)
        for constructed in [false, true] {
            let p = try NativeProvisioningProfile(data: profileData(team: "TESTTEAM01", expiration: expiry,
                                                                    certificates: [a.der, b.der], constructed: constructed))
            XCTAssertEqual(p.team, "TESTTEAM01")
            XCTAssertEqual(p.expiration, expiry)
            XCTAssertEqual(p.certificates, [a.sha256, b.sha256])
        }
        // a profile whose CMS cannot be walked: its plist found in it
        let plist = try PropertyListSerialization.data(fromPropertyList: [
            "TeamIdentifier": ["TESTTEAM02"], "ExpirationDate": expiry, "DeveloperCertificates": [a.der],
        ] as [String: Any], format: .xml, options: 0)
        let raw = try NativeProvisioningProfile(data: Data([0x30, 0x80, 1, 2]) + plist + Data([0, 0]))
        XCTAssertEqual(raw.team, "TESTTEAM02")
        XCTAssertEqual(raw.certificates, [a.sha256])
        // no team, no certificates, not a profile
        let partial = try PropertyListSerialization.data(fromPropertyList: ["ExpirationDate": expiry], format: .xml,
                                                         options: 0)
        XCTAssertThrowsError(try NativeProvisioningProfile(data: partial))
        XCTAssertThrowsError(try NativeProvisioningProfile(data: Data("not a profile".utf8)))
        XCTAssertThrowsError(try NativeProvisioningProfile(data: Data()))
        // the test bundle has none
        XCTAssertNil(NativeProvisioningProfile.embedded(in: Bundle(for: Self.self)))
    }

    func testCertificateAgainstTheProfile() throws {
        let now = Date(timeIntervalSince1970: 1_780_000_000)
        let day: TimeInterval = 86400
        let good = try NativeCertificateInfo(der: Throwaway.make(notBefore: now - 30 * day, notAfter: now + 300 * day).der)
        let profile = NativeProvisioningProfile(team: "TESTTEAM01", expiration: now + 200 * day,
                                                certificates: [good.sha256])
        var check = NativeIdentityCheck.evaluate(good, profile: profile, now: now)
        XCTAssertEqual(check.issues, [])
        XCTAssertTrue(check.usable)
        // signing ends with the earlier of the two
        XCTAssertEqual(check.usableUntil, now + 200 * day)

        // not in the profile, another team
        let other = try NativeCertificateInfo(der: Throwaway.make(team: "OTHERTEAM9", notBefore: now - day,
                                                                  notAfter: now + 300 * day).der)
        check = NativeIdentityCheck.evaluate(other, profile: profile, now: now)
        XCTAssertEqual(check.issues, [.notInProfile, .otherTeam])
        XCTAssertFalse(check.usable)

        // expired, not yet valid, the profile expired
        let expired = try NativeCertificateInfo(der: Throwaway.make(notBefore: now - 30 * day, notAfter: now - day).der)
        check = NativeIdentityCheck.evaluate(expired, profile: NativeProvisioningProfile(
            team: "TESTTEAM01", expiration: now + day * 100, certificates: [expired.sha256]), now: now)
        XCTAssertEqual(check.issues, [.expired(now - day)])
        XCTAssertFalse(check.usable)
        let early = try NativeCertificateInfo(der: Throwaway.make(notBefore: now + day, notAfter: now + 300 * day).der)
        check = NativeIdentityCheck.evaluate(early, profile: nil, now: now)
        XCTAssertEqual(check.issues, [.notYetValid(now + day), .noProfile])
        XCTAssertFalse(check.usable)
        check = NativeIdentityCheck.evaluate(good, profile: NativeProvisioningProfile(
            team: "TESTTEAM01", expiration: now - day, certificates: [good.sha256]), now: now)
        XCTAssertEqual(check.issues, [.profileExpired(now - day)])

        // a free account's 7 days: a warning only
        check = NativeIdentityCheck.evaluate(good, profile: NativeProvisioningProfile(
            team: "TESTTEAM01", expiration: now + 6 * day, certificates: [good.sha256]), now: now)
        XCTAssertEqual(check.issues, [.expiresSoon(now + 6 * day)])
        XCTAssertTrue(check.usable)
        XCTAssertEqual(NativeIdentityCheck.days(until: now + 6 * day + 60, now: now), 6)
        XCTAssertEqual(NativeIdentityCheck.days(until: now - day, now: now), 0)
        check = NativeIdentityCheck.evaluate(good, profile: NativeProvisioningProfile(
            team: "TESTTEAM01", expiration: now + 8 * day, certificates: [good.sha256]), now: now)
        XCTAssertEqual(check.issues, [])

        // no profile (the Simulator, a Mac): only that said
        check = NativeIdentityCheck.evaluate(good, profile: nil, now: now)
        XCTAssertEqual(check.issues, [.noProfile])
        XCTAssertTrue(check.usable)
        XCTAssertEqual(check.usableUntil, good.notAfter)

        // not RSA
        let ec = try NativeCertificateInfo(der: Throwaway.make(notBefore: now - day, notAfter: now + 300 * day,
                                                               rsa: false).der)
        check = NativeIdentityCheck.evaluate(ec, profile: NativeProvisioningProfile(
            team: "TESTTEAM01", expiration: now + 100 * day, certificates: [ec.sha256]), now: now)
        XCTAssertEqual(check.issues, [.notRSA])
        XCTAssertFalse(check.usable)
    }

    func testIssueAndErrorWordsInBothLanguages() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        let d = Date(timeIntervalSince1970: 1_780_000_000)
        let issues: [NativeIdentityIssue] = [.notRSA, .notYetValid(d), .expired(d), .profileExpired(d), .notInProfile,
                                             .otherTeam, .expiresSoon(d), .noProfile]
        var seen = Set<String>()
        for issue in issues {
            let e = issue.message(bundle: enB, locale: en), z = issue.message(bundle: zhB, locale: zh)
            XCTAssertFalse(isChinese(e), e)
            XCTAssertTrue(isChinese(z), z)
            XCTAssertTrue(seen.insert(e).inserted, "one sentence per issue: \(e)")
        }
        XCTAssertEqual(NativeIdentityIssue.expired(d).message(bundle: enB, locale: en),
                       "The certificate expired on \(NativeIdentityCheck.day(d, locale: en)). Import the renewed one.")
        XCTAssertTrue(NativeIdentityIssue.expiresSoon(d).message(bundle: enB, locale: en).contains("7 days"))
        XCTAssertTrue(NativeIdentityIssue.expired(d).message(bundle: zhB, locale: zh)
            .contains(NativeIdentityCheck.day(d, locale: zh)))
        let errors: [NativeIdentityError] = [.wrongPassword, .unreadableFile(-26275), .noIdentity, .unreadableCertificate,
                                             .notRSA, .keychain(-34018)]
        for error in errors {
            let e = error.message(bundle: enB, locale: en), z = error.message(bundle: zhB, locale: zh)
            XCTAssertFalse(isChinese(e), e)
            XCTAssertTrue(isChinese(z), z)
        }
        // a status is a code: its digits as they are
        XCTAssertTrue(NativeIdentityError.keychain(-34018).message(bundle: enB, locale: en).contains("-34018"))
        XCTAssertTrue(NativeIdentityError.unreadableFile(-26275).message(bundle: zhB, locale: zh).contains("-26275"))
    }

    // ---- the .p12 import and the signer ----

    /// A .p12 of a throwaway identity, made by /usr/bin/openssl (macOS)
    private func pkcs12(_ t: Throwaway, password: String, withKey: Bool = true) throws -> Data {
#if os(macOS)
        let openssl = "/usr/bin/openssl"
        guard FileManager.default.isExecutableFile(atPath: openssl) else { throw XCTSkip("no \(openssl)") }
        let dir = try Fixtures.scratch(self, "p12")
        let keyDER = SecKeyCopyExternalRepresentation(t.key, nil)! as Data
        let pem = { (label: String, der: Data) -> String in
            "-----BEGIN \(label)-----\n" + der.base64EncodedString(options: [.lineLength64Characters, .endLineWithLineFeed])
                + "\n-----END \(label)-----\n"
        }
        try pem("RSA PRIVATE KEY", keyDER).write(to: dir.appendingPathComponent("key.pem"), atomically: true, encoding: .ascii)
        try pem("CERTIFICATE", t.der).write(to: dir.appendingPathComponent("cert.pem"), atomically: true, encoding: .ascii)
        let out = dir.appendingPathComponent("id.p12")
        let p = Process()
        p.executableURL = URL(fileURLWithPath: openssl)
        p.currentDirectoryURL = dir
        p.arguments = ["pkcs12", "-export", "-in", "cert.pem", "-out", "id.p12", "-passout", "pass:" + password,
                       "-certpbe", "PBE-SHA1-3DES", "-keypbe", "PBE-SHA1-3DES"] + (withKey ? ["-inkey", "key.pem"] : ["-nokeys"])
        p.standardInput = FileHandle.nullDevice
        p.standardOutput = FileHandle.nullDevice
        p.standardError = FileHandle.nullDevice
        try p.run()
        let deadline = Date().addingTimeInterval(60)
        while p.isRunning, Date() < deadline { usleep(20_000) }
        if p.isRunning { p.terminate() }
        XCTAssertEqual(p.terminationStatus, 0, "openssl pkcs12")
        return try Data(contentsOf: out)
#else
        throw XCTSkip("the .p12 files are made by /usr/bin/openssl on macOS")
#endif
    }

    private func verifies(_ signature: Data, _ message: Data, certificate: Data) throws -> Bool {
        let cert = try XCTUnwrap(SecCertificateCreateWithData(nil, certificate as CFData))
        let pub = try XCTUnwrap(SecCertificateCopyKey(cert))
        return SecKeyVerifySignature(pub, .rsaSignatureMessagePKCS1v15SHA256, message as CFData, signature as CFData, nil)
    }

    func testImportSignAndRemove() throws {
        guard #available(macOS 15.0, iOS 18.0, *) else {
            // without kSecImportToMemoryOnly macOS would import into the login keychain
            throw XCTSkip("SecPKCS12Import into memory needs macOS 15")
        }
        let t = try Throwaway.make()
        let p12 = try pkcs12(t, password: "throwaway-pass")
        let keychain = MemoryKeychain()
        let store = NativeIdentityStore(keychain: keychain)
        XCTAssertNil(store.current)
        XCTAssertNil(store.nativeCertificate())
        XCTAssertNil(store.nativeSign(Data("m".utf8)))

        // a wrong password, a file that is no .p12, a .p12 without its key
        XCTAssertThrowsError(try store.importPKCS12(p12, password: "wrong")) {
            XCTAssertEqual($0 as? NativeIdentityError, .wrongPassword)
        }
        XCTAssertThrowsError(try store.importPKCS12(Data("not a pkcs12 file".utf8), password: "x")) {
            guard case .unreadableFile = $0 as? NativeIdentityError else { return XCTFail("\($0)") }
        }
        let certOnly = try pkcs12(t, password: "throwaway-pass", withKey: false)
        XCTAssertThrowsError(try store.importPKCS12(certOnly, password: "throwaway-pass")) {
            XCTAssertEqual($0 as? NativeIdentityError, .noIdentity)
        }
        XCTAssertNil(store.current, "nothing kept after the failures")

        // imported: the runtime's signer
        let identity = try store.importPKCS12(p12, password: "throwaway-pass")
        XCTAssertEqual(identity.certificate, t.der)
        XCTAssertEqual(identity.info.sha256, t.sha256)
        XCTAssertEqual(store.nativeCertificate(), t.der)
        let message = Data("the CMS signed attributes".utf8)
        let sig = try XCTUnwrap(store.nativeSign(message))
        XCTAssertEqual(sig.count, 256)
        XCTAssertTrue(try verifies(sig, message, certificate: t.der))
        XCTAssertFalse(try verifies(sig, Data("another message".utf8), certificate: t.der))

        // kept: a new store reads it from the keychain once
        let again = NativeIdentityStore(keychain: keychain)
        let loads = keychain.loads
        XCTAssertEqual(again.nativeCertificate(), t.der)
        XCTAssertEqual(again.nativeCertificate(), t.der)
        XCTAssertEqual(keychain.loads, loads + 1)

        // another identity replaces it
        let u = try Throwaway.make(cn: "Apple Development: Second Tester (TESTID0002)")
        try store.importPKCS12(try pkcs12(u, password: "second"), password: "second")
        XCTAssertEqual(store.nativeCertificate(), u.der)
        XCTAssertTrue(try verifies(XCTUnwrap(store.nativeSign(message)), message, certificate: u.der))

        // the public key hash iOS keeps with the key and the certificate
        // (the duplicate import's lookup): SHA-1 of the PKCS#1 public key
        let ref = try XCTUnwrap(store.current?.identity)
        let pub = try XCTUnwrap(SecKeyCopyExternalRepresentation(SecKeyCopyPublicKey(u.key)!, nil) as Data?)
        XCTAssertEqual(SystemNativeKeychain.publicKeyHash(ref), Data(Insecure.SHA1.hash(data: pub)))

        // removed
        XCTAssertTrue(store.remove())
        XCTAssertNil(store.current)
        XCTAssertNil(store.nativeSign(message))
        XCTAssertNil(NativeIdentityStore(keychain: keychain).current)
    }

    func testAKeychainThatCannotBeReadIsNotNone() throws {
        guard #available(macOS 15.0, iOS 18.0, *) else {
            throw XCTSkip("SecPKCS12Import into memory needs macOS 15")
        }
        let t = try Throwaway.make()
        let id = try NativeIdentityStore.decode(pkcs12: try pkcs12(t, password: "pw"), password: "pw")
        let keychain = LockedKeychain(id.identity)
        let store = NativeIdentityStore(keychain: keychain)
        // locked: no identity known, the reason kept, and asked again next time
        XCTAssertNil(store.current)
        XCTAssertEqual(store.unreadable, .keychain(errSecInteractionNotAllowed))
        XCTAssertNil(store.nativeCertificate())
        let loads = keychain.loads
        XCTAssertNil(store.current)
        XCTAssertEqual(keychain.loads, loads + 1, "a failed read is not kept as 'none'")
        // the model says so instead of "No certificate"
        let profile = NativeProvisioningProfile(team: "TESTTEAM01", expiration: Date().addingTimeInterval(100 * 86400),
                                                certificates: [t.sha256])
        let root = try Fixtures.scratch(self, "native-locked")
        let model = NativeCodeModel(paths: .rooted(at: root), keychain: keychain, profile: profile)
        model.refresh()
        XCTAssertNil(model.certificate)
        XCTAssertTrue(model.keychainUnreadable)
        // unlocked: read then, and kept
        keychain.set(locked: false)
        XCTAssertEqual(store.current?.certificate, t.der)
        XCTAssertNil(store.unreadable)
        model.refresh()
        XCTAssertEqual(model.certificate?.sha256, t.sha256)
        XCTAssertFalse(model.keychainUnreadable)
        XCTAssertEqual(model.signer.nativeCertificate(), t.der)
        // a removal that fails is said to have failed; the identity is read again
        keychain.set(locked: false, deletes: false)
        XCTAssertFalse(store.remove())
        XCTAssertEqual(store.current?.certificate, t.der)
        keychain.set(locked: false, deletes: true)
        XCTAssertTrue(store.remove())
        XCTAssertNil(store.current)
        XCTAssertNil(store.unreadable)
    }

    func testTheModelsImportAndFiles() async throws {
        let root = try Fixtures.scratch(self, "native")
        let paths = AppPaths.rooted(at: root)
        try paths.create()
        let keychain = MemoryKeychain()
        let t = try Throwaway.make()
        let profile = NativeProvisioningProfile(team: "TESTTEAM01", expiration: Date().addingTimeInterval(100 * 86400),
                                                certificates: [t.sha256])
        let model = NativeCodeModel(paths: paths, keychain: keychain, profile: profile)
        model.refresh()
        XCTAssertNil(model.certificate)
        XCTAssertNil(model.check)
        XCTAssertNil(model.signer.nativeCertificate())

        // a .p12 another app opened: read, iOS's Inbox copy deleted, waiting for its password
        let inbox = root.appendingPathComponent("Inbox", isDirectory: true)
        try FileManager.default.createDirectory(at: inbox, withIntermediateDirectories: true)
        let file = inbox.appendingPathComponent("Throwaway.p12")
        if #available(macOS 15.0, iOS 18.0, *), FileManager.default.isExecutableFile(atPath: "/usr/bin/openssl") {
            try pkcs12(t, password: "pw").write(to: file)
        } else {
            try Data(repeating: 1, count: 64).write(to: file)
        }
        XCTAssertTrue(NativeCodeModel.isCertificateFile(file))
        XCTAssertTrue(NativeCodeModel.isCertificateFile(URL(fileURLWithPath: "/x/a.PFX")))
        XCTAssertFalse(NativeCodeModel.isCertificateFile(URL(fileURLWithPath: "/x/a.apk")))
        let temporary = root.appendingPathComponent("tmp", isDirectory: true)
        XCTAssertTrue(model.receive(file, inbox: inbox, temporary: temporary))
        XCTAssertFalse(FileManager.default.fileExists(atPath: file.path), "iOS's Inbox copy deleted")
        XCTAssertFalse(FileManager.default.fileExists(atPath: inbox.path), "the empty Inbox removed")
        let pending = try XCTUnwrap(model.pendingFile)
        XCTAssertEqual(pending.name, "Throwaway.p12")
        XCTAssertFalse(pending.copyLeft)
        XCTAssertFalse(model.receive(root.appendingPathComponent("missing.p12"), inbox: inbox, temporary: temporary))
        // tmp/<bundle id>-Inbox (Files since iOS 14): deleted too, even when unreadable as a certificate
        let tmpInbox = temporary.appendingPathComponent("org.example.app-Inbox", isDirectory: true)
        try FileManager.default.createDirectory(at: tmpInbox, withIntermediateDirectories: true)
        let empty = tmpInbox.appendingPathComponent("empty.p12")
        try Data().write(to: empty)
        XCTAssertFalse(model.receive(empty, inbox: inbox, temporary: temporary))
        XCTAssertFalse(FileManager.default.fileExists(atPath: empty.path))
        // a copy in a folder the app cannot delete from (as devicectl's
        // root-owned directories): read, and said to be left
        let locked = temporary.appendingPathComponent("locked-Inbox", isDirectory: true)
        try FileManager.default.createDirectory(at: locked, withIntermediateDirectories: true)
        let stuck = locked.appendingPathComponent("stuck.p12")
        try Data(repeating: 3, count: 32).write(to: stuck)
        XCTAssertEqual(chmod(locked.path, 0o555), 0)
        defer { chmod(locked.path, 0o755) }
        XCTAssertTrue(model.receive(stuck, inbox: inbox, temporary: temporary))
        XCTAssertTrue(model.pendingFile?.copyLeft ?? false)
        chmod(locked.path, 0o755)
        // the sender's own file (not iOS's copy) is left alone
        let own = root.appendingPathComponent("own.p12")
        try Data(repeating: 2, count: 32).write(to: own)
        XCTAssertTrue(model.receive(own, inbox: inbox, temporary: temporary))
        XCTAssertTrue(FileManager.default.fileExists(atPath: own.path))
        XCTAssertFalse(model.pendingFile?.copyLeft ?? true, "not iOS's copy: nothing to delete")
        model.pendingFile = pending
        // copies a launch left: swept, other files kept
        try FileManager.default.createDirectory(at: inbox, withIntermediateDirectories: true)
        try Data([1]).write(to: inbox.appendingPathComponent("left.pfx"))
        try Data([1]).write(to: inbox.appendingPathComponent("keep.apk"))
        NativeCodeModel.sweepSystemInbox(inbox)
        XCTAssertFalse(FileManager.default.fileExists(atPath: inbox.appendingPathComponent("left.pfx").path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: inbox.appendingPathComponent("keep.apk").path))

        if #available(macOS 15.0, iOS 18.0, *), FileManager.default.isExecutableFile(atPath: "/usr/bin/openssl") {
            let wrong = await model.importIdentity(pending.data, password: "nope")
            XCTAssertEqual(wrong, .wrongPassword)
            XCTAssertNil(model.certificate)
            let error = await model.importIdentity(pending.data, password: "pw")
            XCTAssertNil(error)
            XCTAssertEqual(model.certificate?.sha256, t.sha256)
            XCTAssertEqual(model.check?.issues, [])
            XCTAssertTrue(model.check?.usable ?? false)
            XCTAssertEqual(model.signer.nativeCertificate(), t.der, "a usable identity signs for the runtime")
            XCTAssertNotNil(model.signer.nativeSign(Data("m".utf8)))
            XCTAssertFalse(model.importing)
            // another app's profile: the same identity is not given to the runtime
            let other = NativeCodeModel(paths: paths, keychain: keychain, profile: NativeProvisioningProfile(
                team: "OTHERTEAM9", expiration: Date().addingTimeInterval(100 * 86400), certificates: []))
            other.refresh()
            XCTAssertEqual(other.check?.issues, [.notInProfile, .otherTeam])
            XCTAssertNil(other.signer.nativeCertificate())
            XCTAssertNil(other.signer.nativeSign(Data("m".utf8)))
            XCTAssertTrue(model.removeIdentity())
            XCTAssertNil(model.certificate)
        }

        // the native code on disk: counted, then forgotten without a guest
        for name in ["a", "b"] {
            let dir = paths.instances.appendingPathComponent(name).appendingPathComponent("native/0123456789abcdef")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            try Data(repeating: 7, count: 100_000).write(to: dir.appendingPathComponent("pack-1.dylib"))
        }
        try FileManager.default.createDirectory(at: paths.instances.appendingPathComponent("c"),
                                                withIntermediateDirectories: true)
        XCTAssertGreaterThanOrEqual(model.bytesOnDisk(), 200_000)
        model.forget(session: nil)
        XCTAssertEqual(model.bytesOnDisk(), 0)
        for name in ["a", "b"] {
            XCTAssertFalse(FileManager.default.fileExists(
                atPath: paths.instances.appendingPathComponent(name).appendingPathComponent("native").path))
            XCTAssertTrue(FileManager.default.fileExists(atPath: paths.instances.appendingPathComponent(name).path))
        }
    }

    /// Info.plist opens .p12 files (Settings > Native code's import), after the APK
    func testInfoPlistOpensCertificates() throws {
        let plist = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
            .appendingPathComponent("../../VirtualAndroidNext/Support/Info.plist").standardizedFileURL
        let info = try XCTUnwrap(PropertyListSerialization.propertyList(from: Data(contentsOf: plist), format: nil)
            as? [String: Any])
        let docs = try XCTUnwrap(info["CFBundleDocumentTypes"] as? [[String: Any]])
        XCTAssertEqual(docs.first?["LSItemContentTypes"] as? [String], ["com.android.package-archive"])
        let p12 = try XCTUnwrap(docs.first { ($0["LSItemContentTypes"] as? [String]) == ["com.rsa.pkcs-12"] })
        XCTAssertEqual(p12["CFBundleTypeName"] as? String, "Signing certificate")
        XCTAssertEqual(p12["CFBundleTypeRole"] as? String, "Viewer")
        XCTAssertEqual(p12["LSHandlerRank"] as? String, "Alternate")
    }

    // ---- van_vm_host version 9 ----

    func testHostCallbacksOfAPlan() throws {
        let bridges = GuestBridges()
        var h = bridges.makeHost(GuestPeripheralPlan())
        XCTAssertEqual(h.version, 9)
        XCTAssertEqual(VAN_VM_HOST_VERSION, 9)
        XCTAssertNil(h.native_certificate, "no signer: none (the runtime signs ad hoc on macOS)")
        XCTAssertNil(h.native_sign)

        let cert = Data((0..<300).map { UInt8($0 & 0xff) })
        let signature = Data(repeating: 0xab, count: 256)
        let signer = FixedSigner(cert: cert, signature: signature)
        bridges.native.signer = signer
        h = bridges.makeHost(GuestPeripheralPlan())
        let certificate = try XCTUnwrap(h.native_certificate)
        let sign = try XCTUnwrap(h.native_sign)

        var buffer = [UInt8](repeating: 0, count: 1024)
        var len = buffer.count
        XCTAssertEqual(certificate(h.opaque, &buffer, &len), 0)
        XCTAssertEqual(Data(buffer.prefix(len)), cert)
        len = 100
        XCTAssertEqual(certificate(h.opaque, &buffer, &len), -1, "too small")
        XCTAssertEqual(certificate(h.opaque, nil, &len), -1)

        let message: [UInt8] = Array("signed attributes".utf8)
        var digest = [UInt8](repeating: 0, count: 32)
        var out = [UInt8](repeating: 0, count: 512)
        var outLen = out.count
        XCTAssertEqual(sign(h.opaque, message, message.count, &digest, &out, &outLen), 0)
        XCTAssertEqual(Data(out.prefix(outLen)), signature)
        outLen = 255
        XCTAssertEqual(sign(h.opaque, message, message.count, &digest, &out, &outLen), -1, "too small")

        XCTAssertEqual(GuestNativeSignerBox.logName(signer), "the app's identity")
        XCTAssertEqual(GuestNativeSignerBox.logName(nil), "none (the runtime signs ad hoc on macOS)")
        XCTAssertEqual(GuestNativeSignerBox.logName(NativeIdentityStore(keychain: MemoryKeychain())), "no usable identity")
        // the signer removed during a run: asked again, none
        bridges.native.signer = nil
        len = buffer.count
        XCTAssertEqual(certificate(h.opaque, &buffer, &len), -1)
        outLen = out.count
        XCTAssertEqual(sign(h.opaque, message, message.count, &digest, &out, &outLen), -1)
    }

    // ---- the runtime's status ----

    private func status(_ fill: (inout van_vm_native_status) -> Void) -> GuestNativeStatus {
        var s = GuestNativeStatus.request()
        fill(&s)
        return GuestNativeStatus(s)
    }

    func testStatusMapping() throws {
        var raw = GuestNativeStatus.request()
        XCTAssertEqual(raw.size, UInt64(MemoryLayout<van_vm_native_status>.size))
        raw.enabled = 1
        raw.activity = Int32(VAN_VM_NATIVE_PROFILING.rawValue)
        raw.problem = Int32(VAN_VM_NATIVE_DISK.rawValue)
        raw.packs = 3
        raw.packs_loaded = 2
        raw.units = 1234
        raw.bytes = 5_000_000
        raw.budget = 256 << 20
        raw.last_generation = 1_780_000_000
        raw.identity_expiry = 1_790_000_000
        raw.samples = 1000
        raw.samples_covered = 250
        raw.hot_pages = 17
        raw.region_entries = 99_999
        raw.sampling_ns = 1_500_000
        raw.pipeline_ns = 42_000_000
        withUnsafeMutableBytes(of: &raw.error) { buf in
            let text = Array("not enough free disk: 1 GiB must stay free".utf8)
            buf.copyBytes(from: text)
        }
        let s = GuestNativeStatus(raw)
        XCTAssertTrue(s.enabled)
        XCTAssertEqual(s.activity, .profiling)
        XCTAssertEqual(s.problem, .disk)
        XCTAssertEqual(s.error, "not enough free disk: 1 GiB must stay free")
        XCTAssertEqual(s.packs, 3)
        XCTAssertEqual(s.packsLoaded, 2)
        XCTAssertEqual(s.units, 1234)
        XCTAssertEqual(s.bytes, 5_000_000)
        XCTAssertEqual(s.budget, 256 << 20)
        XCTAssertEqual(s.lastGeneration, Date(timeIntervalSince1970: 1_780_000_000))
        XCTAssertEqual(s.identityExpiry, Date(timeIntervalSince1970: 1_790_000_000))
        XCTAssertEqual(s.samples, 1000)
        XCTAssertEqual(s.samplesCovered, 250)
        XCTAssertEqual(s.coverage, 0.25)
        XCTAssertEqual(s.hotPages, 17)
        XCTAssertEqual(s.regionEntries, 99_999)
        XCTAssertEqual(s.samplingNs, 1_500_000)
        XCTAssertEqual(s.pipelineNs, 42_000_000)

        // nothing yet; values this build does not know
        let none = status { _ in }
        XCTAssertFalse(none.enabled)
        XCTAssertEqual(none.activity, .off)
        XCTAssertEqual(none.problem, .none)
        XCTAssertNil(none.lastGeneration)
        XCTAssertNil(none.identityExpiry)
        XCTAssertNil(none.coverage)
        XCTAssertEqual(none.error, "")
        let unknown = status {
            $0.activity = 42
            $0.problem = 99
        }
        XCTAssertEqual(unknown.activity, .off)
        XCTAssertEqual(unknown.problem, .generator)
        // a full error buffer without its terminator
        let full = status { s in
            withUnsafeMutableBytes(of: &s.error) { buf in
                for i in buf.indices { buf[i] = 0x41 }
            }
        }
        XCTAssertEqual(full.error.count, 256)

        // the enums are van/vm.h's
        XCTAssertEqual(GuestNativeActivity.generating.rawValue, Int32(VAN_VM_NATIVE_GENERATING.rawValue))
        XCTAssertEqual(GuestNativeActivity.loading.rawValue, Int32(VAN_VM_NATIVE_LOADING.rawValue))
        XCTAssertEqual(GuestNativeActivity.idle.rawValue, Int32(VAN_VM_NATIVE_IDLE.rawValue))
        let problems: [(GuestNativeProblem, van_vm_native_problem)] = [
            (.none, VAN_VM_NATIVE_OK), (.unsupported, VAN_VM_NATIVE_UNSUPPORTED), (.noIdentity, VAN_VM_NATIVE_NO_IDENTITY),
            (.identityExpired, VAN_VM_NATIVE_IDENTITY_EXPIRED), (.identityInvalid, VAN_VM_NATIVE_IDENTITY_INVALID),
            (.refused, VAN_VM_NATIVE_REFUSED), (.killed, VAN_VM_NATIVE_KILLED), (.disk, VAN_VM_NATIVE_DISK),
            (.generator, VAN_VM_NATIVE_GENERATOR), (.io, VAN_VM_NATIVE_IO), (.noImage, VAN_VM_NATIVE_NO_IMAGE),
        ]
        for (p, c) in problems { XCTAssertEqual(p.rawValue, Int32(c.rawValue), "\(p)") }

        // the configuration a choice makes
        let c = GuestNativeStatus.config(GuestNativeCodeChoice(enabled: true, budgetMiB: 512))
        XCTAssertEqual(c.size, UInt64(MemoryLayout<van_vm_native_config>.size))
        XCTAssertEqual(c.enabled, 1)
        XCTAssertEqual(c.budget, 512 << 20)
        XCTAssertEqual(GuestNativeStatus.config(GuestNativeCodeChoice()).enabled, 0)
    }

    func testStatusWordsAndLog() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        let activities: [GuestNativeActivity] = [.off, .idle, .profiling, .generating, .loading]
        var seen = Set<String>()
        for a in activities {
            let e = a.text(bundle: enB, locale: en), z = a.text(bundle: zhB, locale: zh)
            XCTAssertTrue(seen.insert(e).inserted, e)
            XCTAssertFalse(isChinese(e), e)
            XCTAssertTrue(isChinese(z), z)
        }
        let problems: [GuestNativeProblem] = [.unsupported, .noIdentity, .identityExpired, .identityInvalid, .refused,
                                              .killed, .disk, .generator, .io, .noImage]
        seen = []
        XCTAssertNil(GuestNativeProblem.none.text(bundle: enB, locale: en))
        for p in problems {
            let e = try XCTUnwrap(p.text(bundle: enB, locale: en)), z = try XCTUnwrap(p.text(bundle: zhB, locale: zh))
            XCTAssertTrue(seen.insert(e).inserted, e)
            XCTAssertFalse(isChinese(e), e)
            XCTAssertTrue(isChinese(z), z)
        }
        // the summary: off, an activity, an activity with the pages in the locale's numbers
        XCTAssertEqual(status { _ in }.summary(bundle: enB, locale: en), "Off")
        XCTAssertEqual(status { _ in }.summary(bundle: zhB, locale: zh), "关闭")
        let idle = status {
            $0.enabled = 1
            $0.activity = Int32(VAN_VM_NATIVE_IDLE.rawValue)
        }
        XCTAssertEqual(idle.summary(bundle: enB, locale: en), "On, Android is not running")
        let busy = status {
            $0.enabled = 1
            $0.activity = Int32(VAN_VM_NATIVE_PROFILING.rawValue)
            $0.units = 12345
        }
        XCTAssertEqual(busy.summary(bundle: enB, locale: en), "Finding the hot code · 12,345 pages native")
        XCTAssertEqual(busy.summary(bundle: zhB, locale: zh), "正在查找热点代码 · 12,345 个页面已原生化")

        // the session log: English, a line per change of what it has or of a problem
        var s = busy
        s.packs = 2
        s.problem = .refused
        s.error = "deleted pack-3.dylib: the system refused it"
        s.samplingNs = 2_340_000
        XCTAssertEqual(s.logText, "native code: on, profiling, 2 packs on disk (0 bytes), 0 loaded, 12345 pages, 0 samples "
                       + "(0 covered), 0 hot pages not covered, 0 entries, sampling 2.3 ms, the pipeline 0.0 ms; problem: "
                       + "refused: deleted pack-3.dylib: the system refused it")
        var t = s
        t.samples = 100
        t.samplesCovered = 10
        t.regionEntries = 1000
        t.hotPages = 4
        t.samplingNs = 9_000_000
        t.pipelineNs = 1
        XCTAssertEqual(t.logKey, s.logKey, "the profile's counters alone are no change")
        t.units += 1
        XCTAssertNotEqual(t.logKey, s.logKey)
        XCTAssertEqual(GuestNativeCodeChoice(enabled: true, budgetMiB: 128).logText, "on, budget 128 MiB per image")
        XCTAssertEqual(GuestNativeCodeChoice().logText, "off")
    }

    // ---- the setting ----

    func testTheSetting() throws {
        XCTAssertEqual(AppSettings().nativeCode, GuestNativeCodeChoice(enabled: false, budgetMiB: 256))
        XCTAssertTrue(GuestNativeCodeChoice.budgetChoices.contains(GuestNativeCodeChoice.defaultBudgetMiB))
        let decode = { (json: String) throws -> AppSettings in
            try JSONDecoder().decode(AppSettings.self, from: Data(json.utf8))
        }
        // absent: off; set; damaged fields alone back to their defaults
        XCTAssertEqual(try decode("{}").nativeCode, GuestNativeCodeChoice())
        XCTAssertEqual(try decode(#"{"nativeCode":{"enabled":true,"budgetMiB":1024}}"#).nativeCode,
                       GuestNativeCodeChoice(enabled: true, budgetMiB: 1024))
        XCTAssertEqual(try decode(#"{"nativeCode":{"enabled":true,"budgetMiB":300}}"#).nativeCode,
                       GuestNativeCodeChoice(enabled: true, budgetMiB: 256))
        XCTAssertEqual(try decode(#"{"nativeCode":{"enabled":"yes","budgetMiB":64}}"#).nativeCode,
                       GuestNativeCodeChoice(enabled: false, budgetMiB: 64))
        let damaged = try decode(#"{"nativeCode":7,"bootAnimation":false}"#)
        XCTAssertEqual(damaged.nativeCode, GuestNativeCodeChoice())
        XCTAssertFalse(damaged.bootAnimation, "the other settings kept")

        // kept in settings.json, through the model
        let root = try Fixtures.scratch(self, "native-setting")
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: nil, nativeKeychain: MemoryKeychain(),
                             nativeProfile: nil)
        let session = GuestSession()
        model.setNativeCode(GuestNativeCodeChoice(enabled: true, budgetMiB: 512), session: session)
        XCTAssertEqual(session.nativeCode, GuestNativeCodeChoice(enabled: true, budgetMiB: 512))
        let saved = try JSONSerialization.jsonObject(with: Data(contentsOf: AppPaths.rooted(at: root).settingsFile))
            as? [String: Any]
        let entry = try XCTUnwrap(saved?["nativeCode"] as? [String: Any])
        XCTAssertEqual(entry["enabled"] as? Bool, true)
        XCTAssertEqual(entry["budgetMiB"] as? Int, 512)
        let again = AppModel(paths: .rooted(at: root), profilesDirectory: nil, nativeKeychain: MemoryKeychain(),
                             nativeProfile: nil)
        XCTAssertEqual(again.settings.nativeCode, GuestNativeCodeChoice(enabled: true, budgetMiB: 512))
        XCTAssertEqual(again.nativeCodeChoice, again.settings.nativeCode)

        // the launch argument over the setting, for this launch only
        var options = LaunchOptions()
        options.nativeCode = false
        let overridden = AppModel(paths: .rooted(at: root), profilesDirectory: nil, launchOptions: options,
                                  nativeKeychain: MemoryKeychain(), nativeProfile: nil)
        XCTAssertEqual(overridden.nativeCodeChoice, GuestNativeCodeChoice(enabled: false, budgetMiB: 512))
        XCTAssertTrue(overridden.settings.nativeCode.enabled)
        // the made guest's configuration does not include it (each start's own)
        XCTAssertEqual(GuestConfiguration(kernel: root, gfx: root, instance: root, logs: root, image: "x").nativeCode,
                       GuestNativeCodeChoice())

        let defaults = try XCTUnwrap(UserDefaults(suiteName: "van-native-\(UUID().uuidString)"))
        defaults.set(true, forKey: "VANNativeCode")
        defaults.set(90.0, forKey: "VANNativeGenerateAfter")
        let parsed = LaunchOptions.fromArguments(defaults)
#if DEBUG
        XCTAssertEqual(parsed.nativeCode, true)
        XCTAssertEqual(parsed.nativeGenerateAfter, 90)
#endif
        XCTAssertNil(LaunchOptions().nativeCode)
        XCTAssertNil(LaunchOptions().nativeGenerateAfter)
        _ = parsed
    }
}
