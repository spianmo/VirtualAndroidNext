// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native code's signing identity behind van_vm_host version 9
// (runtime/README.md, Native code): the runtime signs the packs it makes
// with it, on its native-code thread (utility QoS), never a guest thread.
// The iOS app's is the identity imported into its keychain
// (Model/NativeIdentity.swift); the macOS viewer has none (the runtime
// signs ad hoc, which macOS loads).
import Foundation
#if canImport(VanVM)
import VanVM
#elseif canImport(VanVMTypes)
import VanVMTypes
#endif

/// A signing identity as the runtime asks for it; asked again for every
/// pack, so an identity imported or removed during a run counts from the
/// next pack on
protocol GuestNativeSigner: AnyObject, Sendable {
    /// The identity's leaf certificate (DER); nil when there is none now
    func nativeCertificate() -> Data?
    /// The RSASSA-PKCS1-v1_5 SHA-256 signature of `message` with the
    /// identity's private key (exactly the key's size); nil on failure
    func nativeSign(_ message: Data) -> Data?
}

/// The bridges' signer, read on the runtime's thread
final class GuestNativeSignerBox: @unchecked Sendable {
    private let lock = NSLock()
    private var current: (any GuestNativeSigner)?

    var signer: (any GuestNativeSigner)? {
        get {
            lock.lock()
            defer { lock.unlock() }
            return current
        }
        set {
            lock.lock()
            current = newValue
            lock.unlock()
        }
    }

    /// The session log's words for a signer (no name: whether it has an
    /// identity now)
    static func logName(_ signer: (any GuestNativeSigner)?) -> String {
        guard let signer else { return "none (the runtime signs ad hoc on macOS)" }  // i18n-verbatim: the session log
        return signer.nativeCertificate() == nil ? "no usable identity" : "the app's identity"  // i18n-verbatim: the session log
    }

    /// native_certificate: the DER into `der` (capacity *len), 0; -1 when
    /// there is none or it does not fit
    func certificate(_ der: UnsafeMutablePointer<UInt8>?, _ len: UnsafeMutablePointer<Int>?) -> Int32 {
        guard let der, let len, let cert = signer?.nativeCertificate(), !cert.isEmpty, cert.count <= len.pointee
        else { return -1 }
        cert.copyBytes(to: der, count: cert.count)
        len.pointee = cert.count
        return 0
    }

    /// native_sign: the signature of the message into `signature` (capacity
    /// *signatureLen), 0; -1 on a failure or when it does not fit
    func sign(_ message: UnsafePointer<UInt8>?, _ messageLen: Int, _ signature: UnsafeMutablePointer<UInt8>?,
              _ signatureLen: UnsafeMutablePointer<Int>?) -> Int32 {
        guard let message, let signature, let signatureLen, let signer else { return -1 }
        guard let sig = signer.nativeSign(Data(bytes: message, count: messageLen)), !sig.isEmpty,
              sig.count <= signatureLen.pointee else { return -1 }
        sig.copyBytes(to: signature, count: sig.count)
        signatureLen.pointee = sig.count
        return 0
    }
}
