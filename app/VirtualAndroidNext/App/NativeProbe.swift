// SPDX-License-Identifier: GPL-2.0-or-later
//
// -VANNativeProbe YES (Debug builds, iPhone; README.md, Native-code probe):
// whether this app may load native code that it, or a Mac, signed: the
// dylibs of Documents/native-probe/in (each with its expectation), a dylib
// the app generates and signs with an imported development identity
// (pack's writer and signer, the key in the app's keychain), the dylibs
// earlier launches generated, and dylibs that must be refused. The guest and
// its data are never touched. Every step and its time go to standard error
// and to Documents/logs/native-probe.log; the process then exits, 0 when
// every expectation held. -VANNativeProbeForget YES deletes the probe's
// identity from the keychain (and checks that its key and certificate are
// gone), its generated dylibs and Documents/native-probe, and exits.
//
// The log never holds the identity's password, its certificate, its names or
// the Team ID: certificates appear as SHA-256 fingerprints, the team as
// whether it matches.
#if os(iOS) && DEBUG
import CryptoKit
import Darwin
import Foundation
import Security
#if canImport(VanVM)
import VanVM
#endif

enum NativeProbe {
    /// Runs the probe when the launch argument asks for it (it then never returns)
    static func runIfAsked() {
        let defaults = UserDefaults.standard
        if defaults.bool(forKey: "VANNativeProbeForget") {
            let log = ProbeLog()
            let ok = forget(log)
            log.line("done: forgotten, exit \(ok ? 0 : 1)")
            exit(ok ? 0 : 1)
        }
        guard defaults.bool(forKey: "VANNativeProbe") else { return }
        let log = ProbeLog()
#if canImport(VanVM)
        var probe = ProbeRun(log: log)
        let ok = probe.run()
#else
        log.line("FAIL: this build has no VanVM (pack's C API): app/scripts/build-core.sh --runtime")
        let ok = false
#endif
        log.line("done: exit \(ok ? 0 : 1)")
        exit(ok ? 0 : 1)
    }

    static let keychainLabel = "VirtualAndroidNext native-probe"

    static var documents: URL { FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0] }
    static var generatedDir: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("native-probe", isDirectory: true)
    }

    /// the public key hash an imported identity's key and certificate carry
    /// (kSecAttrApplicationLabel, kSecAttrPublicKeyHash), recorded at import
    static var keyHashFile: URL { generatedDir.appendingPathComponent("identity.keyhash") }

    /// SHA-1 of the certificate's public key (its PKCS#1 form): what iOS
    /// stores as an RSA key's kSecAttrApplicationLabel and a certificate's
    /// kSecAttrPublicKeyHash
    static func publicKeyHash(_ certificate: SecCertificate) -> Data? {
        guard let pub = SecCertificateCopyKey(certificate),
              let der = SecKeyCopyExternalRepresentation(pub, nil) as Data? else { return nil }
        return Data(Insecure.SHA1.hash(data: der))
    }

    static func keychainCount(_ query: [String: Any]) -> Int {
        var q = query
        q[kSecMatchLimit as String] = kSecMatchLimitAll
        q[kSecReturnAttributes as String] = true
        var result: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &result) == errSecSuccess else { return 0 }
        return (result as? [[String: Any]])?.count ?? 0
    }

    static func findIdentity() -> SecIdentity? {
        var result: CFTypeRef?
        let query: [String: Any] = [
            kSecClass as String: kSecClassIdentity,
            kSecAttrLabel as String: keychainLabel,
            kSecReturnRef as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
        guard SecItemCopyMatching(query as CFDictionary, &result) == errSecSuccess, let result else { return nil }
        return (result as! SecIdentity)
    }

    /// Deletes the probe's identity: its key and certificate by reference,
    /// every item of the probe's label, the key and certificate of the
    /// recorded public key hash; then checks by that hash that neither is
    /// left. True when nothing of it is left.
    @discardableResult
    static func removeIdentity(_ log: ProbeLog, context: String) -> Bool {
        var hash = try? Data(contentsOf: keyHashFile)
        if let identity = findIdentity() {
            var cert: SecCertificate?
            var key: SecKey?
            if SecIdentityCopyCertificate(identity, &cert) == errSecSuccess, let cert {
                hash = publicKeyHash(cert) ?? hash
                let st = SecItemDelete([kSecClass as String: kSecClassCertificate, kSecValueRef as String: cert] as CFDictionary)
                log.line("\(context): its certificate deleted by reference: status \(st)")
            }
            if SecIdentityCopyPrivateKey(identity, &key) == errSecSuccess, let key {
                let st = SecItemDelete([kSecClass as String: kSecClassKey, kSecValueRef as String: key] as CFDictionary)
                log.line("\(context): its private key deleted by reference: status \(st)")
            }
        }
        for cls in [kSecClassIdentity, kSecClassCertificate, kSecClassKey] {
            let status = SecItemDelete([kSecClass as String: cls, kSecAttrLabel as String: keychainLabel] as CFDictionary)
            log.line("\(context): keychain \(cls) items of the probe's label: status \(status)"
                     + (status == errSecItemNotFound ? " (none)" : ""))
        }
        guard let hash else {
            log.line("\(context): no identity and no recorded public key hash: nothing of the probe's to look for")
            return true
        }
        SecItemDelete([kSecClass as String: kSecClassKey, kSecAttrApplicationLabel as String: hash] as CFDictionary)
        SecItemDelete([kSecClass as String: kSecClassCertificate, kSecAttrPublicKeyHash as String: hash] as CFDictionary)
        let keyLeft = keychainCount([kSecClass as String: kSecClassKey, kSecAttrApplicationLabel as String: hash])
        let certLeft = keychainCount([kSecClass as String: kSecClassCertificate, kSecAttrPublicKeyHash as String: hash])
        log.line("\(context): private key gone: \(keyLeft == 0 ? "yes" : "no"), certificate gone: "
                 + "\(certLeft == 0 ? "yes" : "no") (looked up by the public key hash)")
        if keyLeft == 0 && certLeft == 0 { try? FileManager.default.removeItem(at: keyHashFile) }
        return keyLeft == 0 && certLeft == 0
    }

    static func forget(_ log: ProbeLog) -> Bool {
        let gone = removeIdentity(log, context: "forget")
        // the app keeps nothing else in its keychain: every item left is the probe's
        let left = [kSecClassIdentity, kSecClassCertificate, kSecClassKey].map { keychainCount([kSecClass as String: $0]) }
        log.line("forget: left in the app's keychain: \(left[0]) identities, \(left[1]) certificates, \(left[2]) keys")
        let removed = (try? FileManager.default.removeItem(at: generatedDir)) != nil
        log.line("forget: generated dylibs \(removed ? "deleted" : "none")")
        let inputs = documents.appendingPathComponent("native-probe", isDirectory: true)
        let removedInputs = (try? FileManager.default.removeItem(at: inputs)) != nil
        log.line("forget: Documents/native-probe \(removedInputs ? "deleted" : "none")")
        return gone && left.allSatisfy { $0 == 0 }
    }
}

/// Documents/logs/native-probe.log (appended) and standard error, a line at a time
final class ProbeLog {
    private let handle: FileHandle?
    private let start = DispatchTime.now().uptimeNanoseconds

    init() {
        let dir = NativeProbe.documents.appendingPathComponent("logs", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let url = dir.appendingPathComponent("native-probe.log")
        if !FileManager.default.fileExists(atPath: url.path) {
            FileManager.default.createFile(atPath: url.path, contents: nil)
        }
        handle = try? FileHandle(forWritingTo: url)
        _ = try? handle?.seekToEnd()
        let stamp = ISO8601DateFormatter().string(from: Date())
        line("=== run \(stamp), \(ProcessInfo.processInfo.operatingSystemVersionString)")
    }

    func line(_ text: String) {
        let ms = Double(DispatchTime.now().uptimeNanoseconds - start) / 1e6
        let s = String(format: "[%9.1f ms] native-probe: ", ms) + text + "\n"
        FileHandle.standardError.write(Data(s.utf8))
        if let handle {
            handle.write(Data(s.utf8))
            try? handle.synchronize()
        }
    }
}

#if canImport(VanVM)
/// The signing key behind pack's callback
private final class SigningKey {
    let key: SecKey
    init(_ key: SecKey) { self.key = key }
}

/// pack's signing callback: RSASSA-PKCS1-v1_5 SHA-256 of the message
/// (the CMS signed attributes) with the context's key
private let signWithKey: van_pack_sign_fn = { context, message, length, _, signature, signatureLength in
    guard let context, let message, let signature, let signatureLength else { return 1 }
    let key = Unmanaged<SigningKey>.fromOpaque(context).takeUnretainedValue().key
    var error: Unmanaged<CFError>?
    guard let sig = SecKeyCreateSignature(key, .rsaSignatureMessagePKCS1v15SHA256,
                                          Data(bytes: message, count: length) as CFData, &error) as Data?,
          sig.count <= signatureLength.pointee else {
        error?.release()
        return 1
    }
    sig.copyBytes(to: signature, count: sig.count)
    signatureLength.pointee = sig.count
    return 0
}

private struct Expectation: Decodable {
    let expect: String     // "load" or "refuse"
    let seed: UInt64
    let text_size: Int
}

private struct ProbeRun {
    let log: ProbeLog
    var passed = 0
    var failed = 0
    var skipped = 0
    static let x: UInt64 = 0x0123_4567_89ab_cdef

    init(log: ProbeLog) { self.log = log }

    mutating func run() -> Bool {
        // the identity's files first, before any dylib is tried: a launch
        // killed later leaves no .p12 and no password behind
        takeIdentityFiles()
        let profile = readProfile()
        loadInbox(expecting: "load")
        let identity = keychainIdentity(profile: profile)
        loadEarlier()
        if let identity {
            generate(identity: identity, textSize: 16 << 10)
            generate(identity: identity, textSize: 4 << 20)
            refuseWrongKey(identity: identity)
        } else {
            log.line("identity: none (no Documents/native-probe/identity.p12 and none in the keychain): "
                     + "the in-app signing cases are not run")
        }
        refuseAdHoc()
        loadInbox(expecting: "refuse")
        log.line("summary: \(passed) passed, \(failed) failed, \(skipped) skipped (dylibs that killed an earlier launch)")
        return failed == 0 && skipped == 0
    }

    mutating func pass(_ text: String) {
        passed += 1
        log.line(text + ": PASS")
    }

    mutating func fail(_ text: String) {
        failed += 1
        log.line(text + ": FAIL")
    }

    mutating func skip(_ text: String) {
        skipped += 1
        log.line(text + ": SKIP")
    }

    // ---- the profile ---------------------------------------------------------------

    struct Profile {
        let team: String
        let expiration: Int64
        let certificates: [Data]   // SHA-256 of each developer certificate
    }

    mutating func readProfile() -> Profile? {
        guard let url = Bundle.main.url(forResource: "embedded", withExtension: "mobileprovision"),
              let data = try? Data(contentsOf: url) else {
            fail("profile: no embedded.mobileprovision")
            return nil
        }
        var err = [CChar](repeating: 0, count: 512)
        guard let p = data.withUnsafeBytes({ van_pack_profile_parse($0.bindMemory(to: UInt8.self).baseAddress,
                                                                     data.count, &err, err.count) }) else {
            fail("profile: \(ProbeRun.text(err))")
            return nil
        }
        defer { van_pack_profile_free(p) }
        let team = String(cString: van_pack_profile_team_id(p))
        let expiration = van_pack_profile_expiration(p)
        var certs: [Data] = []
        for i in 0..<van_pack_profile_certificate_count(p) {
            var sha = [UInt8](repeating: 0, count: 32)
            var der: UnsafePointer<UInt8>?
            var len = 0
            if van_pack_profile_certificate(p, i, &der, &len, &sha) == 0, let der {
                certs.append(Data(sha))
                var cerr = [CChar](repeating: 0, count: 256)
                let expires: String
                if let c = van_pack_certificate_parse(der, len, &cerr, cerr.count) {
                    expires = Self.date(van_pack_certificate_not_after(c))
                    van_pack_certificate_free(c)
                } else {
                    expires = "unreadable: " + ProbeRun.text(cerr)
                }
                log.line("profile: developer certificate \(i): sha256 \(Self.hex(Data(sha))), expires \(expires)")
            }
        }
        pass("profile: team of \(team.count) characters, expires \(Self.date(expiration)) "
             + "(in \(Self.days(until: expiration)) days), \(certs.count) developer certificates, "
             + "get-task-allow \(van_pack_profile_get_task_allow(p) != 0 ? "yes" : "no")")
        return Profile(team: team, expiration: expiration, certificates: certs)
    }

    // ---- Documents/native-probe/in ---------------------------------------------------

    mutating func loadInbox(expecting want: String) {
        let dir = NativeProbe.documents.appendingPathComponent("native-probe/in", isDirectory: true)
        let names = ((try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? [])
            .filter { $0.hasSuffix(".dylib") }.sorted()
        if names.isEmpty && want == "load" {
            log.line("in: no dylibs in Documents/native-probe/in")
        }
        for name in names {
            let sidecar = dir.appendingPathComponent((name as NSString).deletingPathExtension + ".json")
            guard let data = try? Data(contentsOf: sidecar),
                  let e = try? JSONDecoder().decode(Expectation.self, from: data) else {
                if want == "load" { fail("in: \(name): no readable \((name as NSString).deletingPathExtension).json") }
                continue
            }
            guard e.expect == want else { continue }
            let path = dir.appendingPathComponent(name).path
            if want == "load" {
                load(label: "in: \(name)", path: path, seed: e.seed, textSize: e.text_size)
            } else {
                refuse(label: "in: \(name)", path: path)
            }
        }
    }

    /// dlopen, dlsym, call, compare: a dylib that must load
    mutating func load(label: String, path: String, seed: UInt64, textSize: Int) {
        guard begin(label: label, path: path, fingerprint: Self.fileFingerprint(path)) else { return }
        defer { end(path: path) }
        // a line before each step: a kill there (a page whose signature does
        // not hold) leaves it as the log's last
        log.line("\(label): dlopen ...")
        let t0 = DispatchTime.now().uptimeNanoseconds
        guard let handle = dlopen(path, RTLD_NOW | RTLD_LOCAL) else {
            fail("\(label): expect load: dlopen failed: \(Self.dlerrorText())")
            return
        }
        let t1 = DispatchTime.now().uptimeNanoseconds
        guard let fn = dlsym(handle, "van_pack_probe"), let tab = dlsym(handle, "van_pack_probe_table") else {
            fail("\(label): expect load: dlopen ok, the probe's symbols missing")
            return
        }
        let table = tab.assumingMemoryBound(to: UInt64.self)
        let probe = unsafeBitCast(fn, to: (@convention(c) (UInt64) -> UInt64).self)
        log.line("\(label): loaded in \(Self.ms(t0, t1)), calling ...")
        let got = probe(Self.x)
        let t2 = DispatchTime.now().uptimeNanoseconds
        let want = van_pack_probe_expected(seed, textSize, Self.x)
        let tableOK = table[0] == van_pack_probe_magic() && table[1] == seed
        let text = "\(label): expect load: dlopen \(Self.ms(t0, t1)), call \(Self.ms(t1, t2)), "
            + "van_pack_probe = 0x\(String(got, radix: 16)) (expected 0x\(String(want, radix: 16))), "
            + "table \(tableOK ? "ok" : "wrong")"
        if got == want && tableOK { pass(text) } else { fail(text) }
    }

    /// a dylib that must be refused: dlopen fails, the process lives on;
    /// `fingerprint` nil: the file's SHA-256
    mutating func refuse(label: String, path: String, fingerprint: String? = nil) {
        guard begin(label: label, path: path, fingerprint: fingerprint ?? Self.fileFingerprint(path)) else { return }
        defer { end(path: path) }
        log.line("\(label): dlopen (expect a refusal) ...")
        let t0 = DispatchTime.now().uptimeNanoseconds
        if let handle = dlopen(path, RTLD_NOW | RTLD_LOCAL) {
            dlclose(handle)
            fail("\(label): expect refuse: dlopen succeeded (\(Self.ms(t0, DispatchTime.now().uptimeNanoseconds)))")
            return
        }
        pass("\(label): expect refuse: dlopen refused (\(Self.ms(t0, DispatchTime.now().uptimeNanoseconds))): "
             + Self.dlerrorText())
    }

    /// `<path>.attempt` (the dylib's fingerprint) marks a dylib while it is
    /// tried. One left by an earlier launch means that launch was killed
    /// there: the kill is reported (FAIL) and the mark becomes
    /// `<path>.killed`, and every later launch skips the dylib (SKIP) while
    /// its fingerprint is the killed one's, until the file changes or
    /// -VANNativeProbeForget
    mutating func begin(label: String, path: String, fingerprint: String) -> Bool {
        let fm = FileManager.default
        let attempt = path + ".attempt", killed = path + ".killed"
        var reported = false
        if fm.fileExists(atPath: attempt) {
            let tried = (try? String(contentsOfFile: attempt, encoding: .utf8)) ?? ""
            try? Data(tried.utf8).write(to: URL(fileURLWithPath: killed), options: .atomic)
            try? fm.removeItem(atPath: attempt)
            fail("\(label): an earlier launch was killed while trying it")
            reported = true
        }
        if let mark = try? String(contentsOfFile: killed, encoding: .utf8) {
            if mark == fingerprint {
                if reported {
                    log.line("\(label): skipped from now on (until the file changes or -VANNativeProbeForget)")
                } else {
                    skip("\(label): killed an earlier launch (reported then); skipped")
                }
                return false
            }
            try? fm.removeItem(atPath: killed)
            log.line("\(label): changed since it killed an earlier launch: tried again")
        }
        fm.createFile(atPath: attempt, contents: Data(fingerprint.utf8))
        return true
    }

    func end(path: String) { try? FileManager.default.removeItem(atPath: path + ".attempt") }

    // ---- the identity ---------------------------------------------------------------

    struct Identity {
        let key: SecKey
        let certificate: Data
    }

    /// Documents/native-probe/identity.p12 and identity.pass: whenever either
    /// exists, both are read and deleted at once (whatever follows), then the
    /// identity imported; one alone is deleted and a FAIL
    mutating func takeIdentityFiles() {
        let fm = FileManager.default
        let dir = NativeProbe.documents.appendingPathComponent("native-probe", isDirectory: true)
        let p12URL = dir.appendingPathComponent("identity.p12")
        let passURL = dir.appendingPathComponent("identity.pass")
        let hasP12 = fm.fileExists(atPath: p12URL.path), hasPass = fm.fileExists(atPath: passURL.path)
        guard hasP12 || hasPass else { return }
        var p12: Data?
        var password: String?
        if hasP12 { p12 = try? Data(contentsOf: p12URL) }
        // one line: the newline printf wrote goes, any other character stays
        if hasPass { password = (try? String(contentsOf: passURL, encoding: .utf8))?.trimmingCharacters(in: .newlines) }
        let deleted = [p12URL, passURL].allSatisfy { url in
            (try? fm.removeItem(at: url)) != nil || !fm.fileExists(atPath: url.path)
        }
        guard hasP12 && hasPass else {
            fail("identity: only \(hasP12 ? "identity.p12" : "identity.pass") was there, "
                 + "\(deleted ? "deleted" : "NOT deleted"); push identity.p12 first, then identity.pass")
            return
        }
        if deleted { pass("identity: identity.p12 and identity.pass read and deleted (before any dylib is tried)") }
        else { fail("identity: identity.p12 or identity.pass could not be deleted") }
        if let p12, let password { importIdentity(p12: p12, password: password) }
        else { fail("identity: identity.p12 or identity.pass unreadable") }
    }

    /// the keychain's probe identity, its facts checked against the profile
    mutating func keychainIdentity(profile: Profile?) -> Identity? {
        guard let identity = NativeProbe.findIdentity() else { return nil }
        var certRef: SecCertificate?
        var keyRef: SecKey?
        guard SecIdentityCopyCertificate(identity, &certRef) == errSecSuccess, let certRef,
              SecIdentityCopyPrivateKey(identity, &keyRef) == errSecSuccess, let keyRef else {
            fail("identity: its certificate or key cannot be read from the keychain")
            return nil
        }
        let der = SecCertificateCopyData(certRef) as Data
        describe(certificate: der, profile: profile)
        return Identity(key: keyRef, certificate: der)
    }

    mutating func importIdentity(p12: Data, password: String) {
        let t0 = DispatchTime.now().uptimeNanoseconds
        var items: CFArray?
        let status = SecPKCS12Import(p12 as CFData, [kSecImportExportPassphrase as String: password] as CFDictionary,
                                     &items)
        guard status == errSecSuccess, let list = items as? [[String: Any]],
              let ref = list.first?[kSecImportItemIdentity as String] else {
            fail("identity: SecPKCS12Import status \(status)\(status == errSecAuthFailed ? " (wrong password)" : "")")
            return
        }
        let identity = ref as! SecIdentity
        let t1 = DispatchTime.now().uptimeNanoseconds
        // one probe identity: an earlier one is replaced
        if !NativeProbe.removeIdentity(log, context: "identity: the earlier one") {
            fail("identity: the earlier identity's key or certificate is still in the keychain")
        }
        let add: [String: Any] = [
            kSecValueRef as String: identity,
            kSecAttrLabel as String: NativeProbe.keychainLabel,
            kSecAttrAccessible as String: kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
        ]
        let added = SecItemAdd(add as CFDictionary, nil)
        let text = "identity: imported (SecPKCS12Import \(Self.ms(t0, t1))), stored in the app's keychain "
            + "(after first unlock, this device only): status \(added)"
        if added == errSecSuccess { pass(text) } else { fail(text) }
        // the public key hash, recorded for -VANNativeProbeForget's check;
        // the key and the certificate found by it now
        var cert: SecCertificate?
        guard added == errSecSuccess, SecIdentityCopyCertificate(identity, &cert) == errSecSuccess, let cert,
              let hash = NativeProbe.publicKeyHash(cert) else { return }
        try? FileManager.default.createDirectory(at: NativeProbe.generatedDir, withIntermediateDirectories: true)
        try? hash.write(to: NativeProbe.keyHashFile, options: .atomic)
        let keys = NativeProbe.keychainCount([kSecClass as String: kSecClassKey, kSecAttrApplicationLabel as String: hash])
        let certs = NativeProbe.keychainCount([kSecClass as String: kSecClassCertificate,
                                               kSecAttrPublicKeyHash as String: hash])
        let found = "identity: by its public key hash the keychain holds \(keys) private key(s), \(certs) certificate(s)"
        if keys == 1 && certs == 1 { pass(found) } else { fail(found) }
    }

    /// the renewal check's facts: the certificate's fingerprint and expiry,
    /// whether the profile lists it, whether its team is the profile's
    mutating func describe(certificate der: Data, profile: Profile?) {
        var err = [CChar](repeating: 0, count: 256)
        guard let c = der.withUnsafeBytes({ van_pack_certificate_parse($0.bindMemory(to: UInt8.self).baseAddress,
                                                                         der.count, &err, err.count) }) else {
            fail("identity: certificate unreadable: \(ProbeRun.text(err))")
            return
        }
        defer { van_pack_certificate_free(c) }
        var sha = [UInt8](repeating: 0, count: 32)
        van_pack_certificate_sha256(c, &sha)
        let notAfter = van_pack_certificate_not_after(c)
        let inProfile = profile?.certificates.contains(Data(sha)) ?? false
        let teamMatches = profile.map { String(cString: van_pack_certificate_team_id(c)) == $0.team } ?? false
        let appleChain = van_pack_certificate_apple_chain(c) != 0
        let until = min(notAfter, profile?.expiration ?? notAfter)
        let text = "identity: certificate sha256 \(Self.hex(Data(sha))), RSA \(van_pack_certificate_rsa_bits(c)), "
            + "expires \(Self.date(notAfter)) (in \(Self.days(until: notAfter)) days), in the profile: "
            + "\(inProfile ? "yes" : "no"), team matches the profile: \(teamMatches ? "yes" : "no"), "
            + "its issuer named as Apple's WWDR G3: \(appleChain ? "yes" : "no"); packs it signs load until "
            + "\(Self.date(until)) (the earlier of its expiry and the profile's)"
        if inProfile && teamMatches && appleChain { pass(text) } else { fail(text) }
    }

    // ---- generated in the app ---------------------------------------------------------

    /// the probe dylib built and signed here, written, loaded, called
    mutating func generate(identity: Identity, textSize: Int) {
        // 53 bits: exact in the JSON beside the dylib
        let seed = (UInt64(Date().timeIntervalSince1970 * 1000) &* 2654435761 &+ UInt64(textSize)) & 0x1f_ffff_ffff_ffff
        let name = "gen-\(String(seed, radix: 16))-\(textSize)"
        let t0 = DispatchTime.now().uptimeNanoseconds
        guard var image = Self.probeImage(seed: seed, textSize: textSize, name: name, log: log) else {
            fail("generate \(textSize): the probe dylib could not be built")
            return
        }
        let t1 = DispatchTime.now().uptimeNanoseconds
        let signer = SigningKey(identity.key)
        let context = Unmanaged.passUnretained(signer).toOpaque()
        var err = [CChar](repeating: 0, count: 512)
        let status = identity.certificate.withUnsafeBytes { cert -> Int32 in
            var id = van_pack_identity(certificate: cert.bindMemory(to: UInt8.self).baseAddress,
                                       certificate_len: cert.count, sign: signWithKey, context: context)
            return ("org.virtualandroidnext.pack.probe." + name).withCString { ident in
                var o = van_pack_sign_options(identifier: ident, team_id: nil,
                                              signing_time: Int64(Date().timeIntervalSince1970),
                                              page_shift: 0, reserve: 0)
                return van_pack_sign(&image, &o, &id, &err, err.count)
            }
        }
        withExtendedLifetime(signer) {}
        let t2 = DispatchTime.now().uptimeNanoseconds
        guard status == 0 else {
            van_pack_bytes_free(&image)
            fail("generate \(textSize): signing failed: \(ProbeRun.text(err))")
            return
        }
        let data = Data(bytes: image.data, count: image.size)
        van_pack_bytes_free(&image)
        let verifies = Self.signatureVerifies(image: data, certificate: identity.certificate)
        let dir = NativeProbe.generatedDir
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let file = dir.appendingPathComponent(name + ".dylib")
        do {
            try data.write(to: file, options: .atomic)
            let sidecar = try JSONSerialization.data(withJSONObject: ["expect": "load", "seed": seed,
                                                                      "text_size": textSize] as [String: Any])
            try sidecar.write(to: dir.appendingPathComponent(name + ".json"), options: .atomic)
        } catch {
            fail("generate \(textSize): write failed: \(error)")
            return
        }
        let t3 = DispatchTime.now().uptimeNanoseconds
        log.line("generate \(textSize): \(data.count) bytes, built \(Self.ms(t0, t1)), signed \(Self.ms(t1, t2)) "
                 + "(the key matches the certificate: \(Self.keyMatches(identity) ? "yes" : "no"); signature read "
                 + "back: \(verifies)), written \(Self.ms(t2, t3))")
        load(label: "generate \(textSize): \(name)", path: file.path, seed: seed, textSize: textSize)
        Self.prune(keep: 6)
    }

    /// what earlier launches generated (before this app's reinstall, too)
    mutating func loadEarlier() {
        let dir = NativeProbe.generatedDir
        let names = ((try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? [])
            .filter { $0.hasSuffix(".dylib") }.sorted()
        if names.isEmpty {
            log.line("earlier: no dylibs from earlier launches")
        }
        for name in names {
            let base = (name as NSString).deletingPathExtension
            guard let data = try? Data(contentsOf: dir.appendingPathComponent(base + ".json")),
                  let e = try? JSONDecoder().decode(Expectation.self, from: data) else {
                fail("earlier: \(name): no readable \(base).json")
                continue
            }
            let attrs = try? FileManager.default.attributesOfItem(atPath: dir.appendingPathComponent(name).path)
            let made = (attrs?[.modificationDate] as? Date).map { ISO8601DateFormatter().string(from: $0) } ?? "?"
            load(label: "earlier: \(name) (written \(made))", path: dir.appendingPathComponent(name).path,
                 seed: e.seed, textSize: e.text_size)
        }
    }

    /// signed with the identity's certificate but another key: refused
    mutating func refuseWrongKey(identity: Identity) {
        let attrs: [String: Any] = [kSecAttrKeyType as String: kSecAttrKeyTypeRSA, kSecAttrKeySizeInBits as String: 2048,
                                    kSecAttrIsPermanent as String: false]
        var error: Unmanaged<CFError>?
        guard let other = SecKeyCreateRandomKey(attrs as CFDictionary, &error) else {
            error?.release()
            fail("negative wrong-key: no throwaway key")
            return
        }
        let wrong = Identity(key: other, certificate: identity.certificate)
        log.line("negative wrong-key: the throwaway key matches the certificate: \(Self.keyMatches(wrong) ? "yes" : "no")")
        signAndRefuse(label: "negative wrong-key (the certificate's, another key)", textSize: 4096, identity: wrong)
    }

    /// signed ad hoc: refused (iOS runs third-party code only with a signature from a profile's certificate)
    mutating func refuseAdHoc() {
        signAndRefuse(label: "negative ad hoc", textSize: 4096, identity: nil)
    }

    mutating func signAndRefuse(label: String, textSize: Int, identity: Identity?) {
        let seed = UInt64(Date().timeIntervalSince1970) &+ 77
        // a fixed name: a kill in its dlopen is reported by the next launch
        let name = "neg-\(identity == nil ? "adhoc" : "wrongkey")"
        guard var image = Self.probeImage(seed: seed, textSize: textSize, name: name, log: log) else {
            fail("\(label): the probe dylib could not be built")
            return
        }
        var err = [CChar](repeating: 0, count: 512)
        var status: Int32
        if let identity {
            let signer = SigningKey(identity.key)
            let context = Unmanaged.passUnretained(signer).toOpaque()
            status = identity.certificate.withUnsafeBytes { cert -> Int32 in
                var id = van_pack_identity(certificate: cert.bindMemory(to: UInt8.self).baseAddress,
                                           certificate_len: cert.count, sign: signWithKey, context: context)
                return "org.virtualandroidnext.pack.probe.negative".withCString { ident in
                    var o = van_pack_sign_options(identifier: ident, team_id: nil,
                                                  signing_time: Int64(Date().timeIntervalSince1970),
                                                  page_shift: 0, reserve: 0)
                    return van_pack_sign(&image, &o, &id, &err, err.count)
                }
            }
            withExtendedLifetime(signer) {}
        } else {
            status = "org.virtualandroidnext.pack.probe.negative".withCString { ident in
                var o = van_pack_sign_options(identifier: ident, team_id: nil, signing_time: 0, page_shift: 0,
                                              reserve: 0)
                return van_pack_sign(&image, &o, nil, &err, err.count)
            }
        }
        guard status == 0 else {
            van_pack_bytes_free(&image)
            fail("\(label): signing failed: \(ProbeRun.text(err))")
            return
        }
        let data = Data(bytes: image.data, count: image.size)
        van_pack_bytes_free(&image)
        let file = NativeProbe.generatedDir.appendingPathComponent("negative", isDirectory: true)
            .appendingPathComponent(name + ".dylib")
        try? FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
        guard (try? data.write(to: file, options: .atomic)) != nil else {
            fail("\(label): write failed")
            return
        }
        // the file is new each launch: a kill skips this negative by its name
        refuse(label: label, path: file.path, fingerprint: "in-app negative " + name)
        try? FileManager.default.removeItem(at: file)
    }

    // ---- helpers ------------------------------------------------------------------

    static func probeImage(seed: UInt64, textSize: Int, name: String, log: ProbeLog) -> van_pack_bytes? {
        var image = van_pack_bytes()
        var err = [CChar](repeating: 0, count: 512)
        let status = ("@rpath/" + name + ".dylib").withCString { install in
            van_pack_probe_dylib(UInt32(VAN_PACK_PLATFORM_IOS), seed, textSize, install, &image, &err, err.count)
        }
        if status != 0 {
            log.line("probe dylib: \(ProbeRun.text(err))")
            return nil
        }
        return image
    }

    /// the signed image's signature read back by pack (its page hashes checked)
    static func signatureVerifies(image: Data, certificate: Data) -> String {
        var info = van_pack_signature_info()
        var err = [CChar](repeating: 0, count: 256)
        let read = image.withUnsafeBytes {
            van_pack_signature_read($0.bindMemory(to: UInt8.self).baseAddress, image.count, &info, &err, err.count)
        }
        guard read == 0 else { return "no (\(ProbeRun.text(err)))" }
        let cdhash = withUnsafeBytes(of: info.cdhash) { Data($0) }.prefix(20)
        return "yes, cdhash \(hex(Data(cdhash))), \(info.code_slots) pages of \(1 << info.page_shift) bytes"
    }

    /// whether the key signs what the certificate's public key verifies
    /// (SecKeyVerifySignature), the check before a key's packs are trusted
    static func keyMatches(_ identity: Identity) -> Bool {
        let message = Data("van-pack native-probe".utf8) as CFData
        var error: Unmanaged<CFError>?
        guard let cert = SecCertificateCreateWithData(nil, identity.certificate as CFData),
              let pub = SecCertificateCopyKey(cert),
              let sig = SecKeyCreateSignature(identity.key, .rsaSignatureMessagePKCS1v15SHA256, message, &error) else {
            error?.release()
            return false
        }
        return SecKeyVerifySignature(pub, .rsaSignatureMessagePKCS1v15SHA256, message, sig, nil)
    }

    static func prune(keep: Int) {
        let dir = NativeProbe.generatedDir
        let fm = FileManager.default
        let files = ((try? fm.contentsOfDirectory(at: dir, includingPropertiesForKeys: [.contentModificationDateKey]))
            ?? []).filter { $0.pathExtension == "dylib" }
        let sorted = files.sorted {
            let a = (try? $0.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast
            let b = (try? $1.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast
            return a > b
        }
        for old in sorted.dropFirst(keep) {
            try? fm.removeItem(at: old)
            try? fm.removeItem(at: old.deletingPathExtension().appendingPathExtension("json"))
            try? fm.removeItem(atPath: old.path + ".attempt")
            try? fm.removeItem(atPath: old.path + ".killed")
        }
    }

    /// a C string in a buffer
    static func text(_ buffer: [CChar]) -> String {
        String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    static func dlerrorText() -> String { dlerror().map { String(cString: $0) } ?? "unknown" }
    /// a file's SHA-256 (hex), what a kill mark holds
    static func fileFingerprint(_ path: String) -> String {
        guard let data = FileManager.default.contents(atPath: path) else { return "unreadable" }
        return hex(Data(SHA256.hash(data: data)))
    }
    static func ms(_ a: UInt64, _ b: UInt64) -> String { String(format: "%.2f ms", Double(b &- a) / 1e6) }
    static func hex(_ d: Data) -> String { d.map { String(format: "%02x", $0) }.joined() }
    static func date(_ t: Int64) -> String {
        ISO8601DateFormatter().string(from: Date(timeIntervalSince1970: TimeInterval(t)))
    }
    static func days(until t: Int64) -> Int { Int((TimeInterval(t) - Date().timeIntervalSince1970) / 86400) }
}
#endif
#endif
