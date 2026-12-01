// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native code's signing identity (README.md, Native code): a development
// certificate and its private key, imported from a .p12 file with its
// password (SecPKCS12Import, in memory) and kept in the app's keychain
// (after the first unlock, this device only: never in a backup, never on
// another device); the runtime's signer (GuestNativeSigner: the
// certificate and SecKeyCreateSignature's RSASSA-PKCS1-v1_5 SHA-256). The
// password is never stored; nothing of the identity goes to a log.
import CryptoKit
import Foundation
import Security

/// Where the identity is kept: the app's keychain (SystemNativeKeychain);
/// the model tests keep it in memory
protocol NativeKeychain: AnyObject, Sendable {
    /// The identity in place of the one kept before
    func store(_ identity: SecIdentity) throws
    /// The kept identity, nil when there is none; throws when the keychain
    /// cannot be read now (before the device's first unlock:
    /// errSecInteractionNotAllowed), so no "none" is concluded from it
    func load() throws -> SecIdentity?
    /// Deletes it (its certificate and key); true when every deletion
    /// succeeded and nothing of it is found afterwards
    @discardableResult
    func delete() -> Bool
}

/// The application's keychain
final class SystemNativeKeychain: NativeKeychain, @unchecked Sendable {
    /// The label of the identity's items (the native-code probe's are its own)
    static let label = "VirtualAndroidNext native code"  // i18n-verbatim: a keychain label

    /// macOS: the data protection keychain (the login keychain is the user's)
    private var base: [String: Any] {
#if os(macOS)
        [kSecUseDataProtectionKeychain as String: true]
#else
        [:]
#endif
    }

    func store(_ identity: SecIdentity) throws {
        _ = delete()
        var add = base
        add[kSecValueRef as String] = identity
        add[kSecAttrLabel as String] = Self.label
        add[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        var status = SecItemAdd(add as CFDictionary, nil)
        if status == errSecDuplicateItem {
            // the same certificate or key kept under another label (the
            // native-code probe's): found by the public key's hash, which
            // iOS stores with both, deleted, then this one added
            Self.deleteItems(of: identity, base: base)
            Self.deleteByPublicKeyHash(of: identity, base: base)
            status = SecItemAdd(add as CFDictionary, nil)
        }
        guard status == errSecSuccess else { throw NativeIdentityError.keychain(status) }
    }

    func load() throws -> SecIdentity? {
        var q = base
        q[kSecClass as String] = kSecClassIdentity
        q[kSecAttrLabel as String] = Self.label
        q[kSecReturnRef as String] = true
        q[kSecMatchLimit as String] = kSecMatchLimitOne
        var result: CFTypeRef?
        let status = SecItemCopyMatching(q as CFDictionary, &result)
        switch status {
        case errSecSuccess:
            guard let result, CFGetTypeID(result) == SecIdentityGetTypeID() else { return nil }
            return (result as! SecIdentity)
        case errSecItemNotFound:
            return nil
        default:
            throw NativeIdentityError.keychain(status)
        }
    }

    @discardableResult
    func delete() -> Bool {
        var ok = true
        do {
            if let identity = try load() { ok = Self.deleteItems(of: identity, base: base) }
        } catch {
            ok = false
        }
        for cls in [kSecClassIdentity, kSecClassCertificate, kSecClassKey] {
            var q = base
            q[kSecClass as String] = cls
            q[kSecAttrLabel as String] = Self.label
            ok = Self.deleted(SecItemDelete(q as CFDictionary)) && ok
        }
        guard ok else { return false }
        // nothing of it found any more (a keychain that cannot be read: not known, so not done)
        do {
            return try load() == nil
        } catch {
            return false
        }
    }

    /// A deletion's status: done, or nothing to delete
    private static func deleted(_ status: OSStatus) -> Bool {
        status == errSecSuccess || status == errSecItemNotFound
    }

    /// SHA-1 of the certificate's public key (its PKCS#1 form): what iOS
    /// stores as an RSA key's kSecAttrApplicationLabel and a certificate's
    /// kSecAttrPublicKeyHash
    static func publicKeyHash(_ identity: SecIdentity) -> Data? {
        var cert: SecCertificate?
        guard SecIdentityCopyCertificate(identity, &cert) == errSecSuccess, let cert,
              let pub = SecCertificateCopyKey(cert),
              let der = SecKeyCopyExternalRepresentation(pub, nil) as Data? else { return nil }
        return Data(Insecure.SHA1.hash(data: der))
    }

    /// The keychain's certificate and key of an identity's public key
    private static func deleteByPublicKeyHash(of identity: SecIdentity, base: [String: Any]) {
        guard let hash = publicKeyHash(identity) else { return }
        var cert = base
        cert[kSecClass as String] = kSecClassCertificate
        cert[kSecAttrPublicKeyHash as String] = hash
        SecItemDelete(cert as CFDictionary)
        var key = base
        key[kSecClass as String] = kSecClassKey
        key[kSecAttrApplicationLabel as String] = hash
        SecItemDelete(key as CFDictionary)
    }

    /// An identity's certificate and private key, by reference; true when
    /// both deletions succeeded (or found nothing)
    @discardableResult
    private static func deleteItems(of identity: SecIdentity, base: [String: Any]) -> Bool {
        var ok = true
        var cert: SecCertificate?
        if SecIdentityCopyCertificate(identity, &cert) == errSecSuccess, let cert {
            var q = base
            q[kSecClass as String] = kSecClassCertificate
            q[kSecValueRef as String] = cert
            ok = deleted(SecItemDelete(q as CFDictionary)) && ok
        }
        var key: SecKey?
        if SecIdentityCopyPrivateKey(identity, &key) == errSecSuccess, let key {
            var q = base
            q[kSecClass as String] = kSecClassKey
            q[kSecValueRef as String] = key
            ok = deleted(SecItemDelete(q as CFDictionary)) && ok
        }
        return ok
    }
}

/// An identity ready to sign: its key, its certificate and the certificate's facts
struct NativeIdentity: @unchecked Sendable {
    let identity: SecIdentity
    let key: SecKey
    let certificate: Data
    let info: NativeCertificateInfo

    init(_ identity: SecIdentity) throws {
        var cert: SecCertificate?
        var key: SecKey?
        guard SecIdentityCopyCertificate(identity, &cert) == errSecSuccess, let cert,
              SecIdentityCopyPrivateKey(identity, &key) == errSecSuccess, let key else {
            throw NativeIdentityError.noIdentity
        }
        let der = SecCertificateCopyData(cert) as Data
        guard let info = try? NativeCertificateInfo(der: der) else { throw NativeIdentityError.unreadableCertificate }
        guard info.rsa, SecKeyIsAlgorithmSupported(key, .sign, .rsaSignatureMessagePKCS1v15SHA256) else {
            throw NativeIdentityError.notRSA
        }
        self.identity = identity
        self.key = key
        certificate = der
        self.info = info
    }

    /// RSASSA-PKCS1-v1_5 SHA-256 of `message`
    func sign(_ message: Data) -> Data? {
        var error: Unmanaged<CFError>?
        guard let sig = SecKeyCreateSignature(key, .rsaSignatureMessagePKCS1v15SHA256, message as CFData, &error)
        else {
            error?.release()
            return nil
        }
        return sig as Data
    }
}

/// Why an identity was not imported
enum NativeIdentityError: Error, Equatable {
    case wrongPassword
    /// not a PKCS #12 file SecPKCS12Import reads (its status)
    case unreadableFile(OSStatus)
    /// the file holds no certificate with its private key
    case noIdentity
    case unreadableCertificate
    case notRSA
    /// the keychain refused it (its status)
    case keychain(OSStatus)

    /// The words in the user's language
    func message(bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch self {
        case .wrongPassword:
            return String(localized: "The password does not open this file.", bundle: bundle, locale: locale,
                          comment: "Native code: certificate import")
        case .unreadableFile(let status):
            return String(localized: "This file is not a certificate with its private key (.p12): status \(String(status)).",
                          bundle: bundle, locale: locale, comment: "Native code: certificate import; an OSStatus")
        case .noIdentity:
            return String(localized: "This file has no certificate with its private key. Export the identity (the certificate with its key), not the certificate alone.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate import")
        case .unreadableCertificate:
            return String(localized: "The certificate in this file cannot be read.", bundle: bundle, locale: locale,
                          comment: "Native code: certificate import")
        case .notRSA:
            return String(localized: "The certificate's key is not RSA. Import an Apple Development identity: its key is RSA.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check")
        case .keychain(let status):
            return String(localized: "The keychain did not keep the identity: status \(String(status)).",
                          bundle: bundle, locale: locale, comment: "Native code: certificate import; an OSStatus")
        }
    }
}

/// The app's identity: imported, kept, removed, and signing for the runtime
final class NativeIdentityStore: GuestNativeSigner, @unchecked Sendable {
    private let keychain: any NativeKeychain
    private let lock = NSLock()
    private var cached: NativeIdentity?
    private var loaded = false
    private var failure: NativeIdentityError?

    init(keychain: any NativeKeychain = SystemNativeKeychain()) {
        self.keychain = keychain
    }

    /// The kept identity (read from the keychain once it could be read),
    /// nil without one or while the keychain cannot be read (unreadable)
    var current: NativeIdentity? {
        lock.lock()
        defer { lock.unlock() }
        if !loaded {
            do {
                cached = try keychain.load().flatMap { try? NativeIdentity($0) }
                loaded = true
                failure = nil
            } catch {
                // not "none": read again at the next use
                cached = nil
                failure = (error as? NativeIdentityError) ?? .keychain(errSecInternalError)
            }
        }
        return cached
    }

    /// Why the keychain could not be read the last time it was tried (the
    /// device not yet unlocked since it started); nil once it was read
    var unreadable: NativeIdentityError? {
        lock.lock()
        defer { lock.unlock() }
        return failure
    }

    /// A .p12 file's identity, in memory (never added to a keychain here)
    static func decode(pkcs12: Data, password: String) throws -> NativeIdentity {
        var options: [String: Any] = [kSecImportExportPassphrase as String: password]
        if #available(iOS 18.0, macOS 15.0, *) {
            // iOS imports into memory anyway; macOS would add to the login keychain
            options[kSecImportToMemoryOnly as String] = true
        }
        var items: CFArray?
        let status = SecPKCS12Import(pkcs12 as CFData, options as CFDictionary, &items)
        switch status {
        case errSecSuccess: break
        case errSecAuthFailed, errSecPkcs12VerifyFailure: throw NativeIdentityError.wrongPassword
        default: throw NativeIdentityError.unreadableFile(status)
        }
        guard let list = items as? [[String: Any]] else { throw NativeIdentityError.noIdentity }
        // the first identity whose key is RSA (a file may hold more than one)
        var firstError = NativeIdentityError.noIdentity
        for entry in list {
            guard let ref = entry[kSecImportItemIdentity as String],
                  CFGetTypeID(ref as CFTypeRef) == SecIdentityGetTypeID() else { continue }
            do {
                return try NativeIdentity(ref as! SecIdentity)
            } catch let e as NativeIdentityError {
                if firstError == .noIdentity { firstError = e }
            }
        }
        throw firstError
    }

    /// Imports a .p12 file's identity in place of the kept one
    @discardableResult
    func importPKCS12(_ data: Data, password: String) throws -> NativeIdentity {
        let identity = try Self.decode(pkcs12: data, password: password)
        lock.lock()
        defer { lock.unlock() }
        try keychain.store(identity.identity)
        // what the keychain gives back from now on (its own references)
        let kept = (try? keychain.load()).flatMap { try? NativeIdentity($0) } ?? identity
        cached = kept
        loaded = true
        failure = nil
        return kept
    }

    /// Deletes the kept identity; true when nothing of it is left
    @discardableResult
    func remove() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        let gone = keychain.delete()
        cached = nil
        loaded = gone
        return gone
    }

    // GuestNativeSigner (the runtime's native-code thread)

    func nativeCertificate() -> Data? { current?.certificate }

    func nativeSign(_ message: Data) -> Data? { current?.sign(message) }
}
