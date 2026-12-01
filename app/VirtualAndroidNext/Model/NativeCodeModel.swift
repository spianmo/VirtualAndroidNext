// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Native code screen's model (README.md, Native code): the signing
// identity (imported from a .p12 file with its password, kept in the
// app's keychain, removed), its certificate checked against this app's
// provisioning profile, a .p12 file another app opened in this one
// waiting for its password, and the native code on disk (every device's
// <instance>/native, the runtime's: runtime/README.md, Native code),
// forgotten through the running guest or deleted directly.
import Foundation

/// The identity as the runtime may use it: none while it has a blocking
/// issue against the profile (outside it, expired, not RSA), so the runtime
/// neither signs new packs nor signs its packs again with a certificate iOS
/// would refuse; an identity imported during a run counts from its next pack
final class NativeUsableSigner: GuestNativeSigner, @unchecked Sendable {
    let store: NativeIdentityStore
    let profile: NativeProvisioningProfile?

    init(store: NativeIdentityStore, profile: NativeProvisioningProfile?) {
        self.store = store
        self.profile = profile
    }

    private var usable: NativeIdentity? {
        guard let id = store.current, NativeIdentityCheck.evaluate(id.info, profile: profile).usable else { return nil }
        return id
    }

    func nativeCertificate() -> Data? { usable?.certificate }

    func nativeSign(_ message: Data) -> Data? { usable?.sign(message) }
}

/// A .p12 file another app handed over (Files, Mail, the share sheet),
/// waiting for its password
struct NativeCertificateFile: Identifiable, Equatable, Sendable {
    let id = UUID()
    var name: String
    var data: Data
    /// iOS's copy of it in the app's container could not be deleted (a
    /// directory the app does not own): the sheet says so
    var copyLeft = false
}

@MainActor
final class NativeCodeModel: ObservableObject {
    /// The identity in the app's keychain (the runtime's signer)
    let identity: NativeIdentityStore
    /// This app's provisioning profile; nil without one (the Simulator, a
    /// Mac) or when it cannot be read
    let profile: NativeProvisioningProfile?
    private let paths: AppPaths

    /// The kept identity's certificate, nil without one (refresh())
    @Published private(set) var certificate: NativeCertificateInfo?
    /// The keychain could not be read (the device not yet unlocked since it
    /// started): no certificate known, which is not "none" (refresh())
    @Published private(set) var keychainUnreadable = false
    /// An import is in progress
    @Published private(set) var importing = false
    /// A .p12 file another app opened in this one, waiting for its password
    @Published var pendingFile: NativeCertificateFile?

    init(paths: AppPaths, keychain: any NativeKeychain = SystemNativeKeychain(),
         profile: NativeProvisioningProfile? = NativeProvisioningProfile.embedded()) {
        self.paths = paths
        identity = NativeIdentityStore(keychain: keychain)
        self.profile = profile
    }

    /// The certificate checked against the profile now
    var check: NativeIdentityCheck? {
        certificate.map { NativeIdentityCheck.evaluate($0, profile: profile) }
    }

    /// The runtime's signer (every start's): the kept identity whenever iOS
    /// would load what it signs, asked again for each pack
    var signer: any GuestNativeSigner { NativeUsableSigner(store: identity, profile: profile) }

    /// Reads the kept identity (the keychain, once per process once it
    /// could be read)
    func refresh() {
        let info = identity.current?.info
        if info != certificate { certificate = info }
        let unreadable = info == nil && identity.unreadable != nil
        if unreadable != keychainUnreadable { keychainUnreadable = unreadable }
    }

    /// Imports a .p12 file's identity in place of the kept one (off the
    /// main actor: SecPKCS12Import's key derivation takes a moment); nil,
    /// or why it was not imported
    func importIdentity(_ data: Data, password: String) async -> NativeIdentityError? {
        importing = true
        defer { importing = false }
        let store = identity
        let result: Result<NativeCertificateInfo, NativeIdentityError> = await Task.detached(priority: .userInitiated) {
            do {
                return .success(try store.importPKCS12(data, password: password).info)
            } catch let e as NativeIdentityError {
                return .failure(e)
            } catch {
                return .failure(.unreadableFile(errSecDecode))
            }
        }.value
        switch result {
        case .success(let info):
            certificate = info
            return nil
        case .failure(let e):
            return e
        }
    }

    /// Deletes the kept identity; true when nothing of it is left
    @discardableResult
    func removeIdentity() -> Bool {
        let gone = identity.remove()
        refresh()
        return gone
    }

    /// A file another app opened in this one: read, iOS's copy (in
    /// Documents/Inbox or tmp/<bundle id>-Inbox: the key must not stay in
    /// the container, nor in a backup) deleted whatever follows, then
    /// waiting for its password; false when it cannot be read
    @discardableResult
    func receive(_ url: URL, inbox: URL? = NativeCodeModel.systemInbox,
                 temporary: URL? = FileManager.default.temporaryDirectory) -> Bool {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        let data = try? Data(contentsOf: url)
        var copyLeft = false
        if let folder = ApkInbox.systemFolder(of: url, inbox: inbox, temporary: temporary) {
            try? FileManager.default.removeItem(at: url)
            copyLeft = FileManager.default.fileExists(atPath: url.path)
            ApkInbox.removeIfEmpty(folder)
        }
        guard let data, !data.isEmpty, data.count <= 1 << 20 else { return false }
        pendingFile = NativeCertificateFile(name: url.lastPathComponent, data: data, copyLeft: copyLeft)
        return true
    }

    /// Documents/Inbox, where iOS copies a file opened in the app
    nonisolated static var systemInbox: URL? {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first?
            .appendingPathComponent("Inbox", isDirectory: true)
    }

    /// iOS's copies of certificate files left in Documents/Inbox (a launch
    /// that ended before it took them) deleted: the app goes to the
    /// background with none there
    nonisolated static func sweepSystemInbox(_ inbox: URL? = NativeCodeModel.systemInbox) {
        guard let inbox, let names = try? FileManager.default.contentsOfDirectory(atPath: inbox.path) else { return }
        for name in names where isCertificateFile(URL(fileURLWithPath: name)) {
            try? FileManager.default.removeItem(at: inbox.appendingPathComponent(name))
        }
        ApkInbox.removeIfEmpty(inbox)
    }

    /// A file URL is a certificate with its key (.p12, .pfx)
    nonisolated static func isCertificateFile(_ url: URL) -> Bool {
        ["p12", "pfx"].contains(url.pathExtension.lowercased())
    }

    /// The native code directories of every device (<instance>/native)
    private func directories() -> [URL] {
        let fm = FileManager.default
        let instances = (try? fm.contentsOfDirectory(at: paths.instances, includingPropertiesForKeys: nil)) ?? []
        return instances.map { $0.appendingPathComponent("native", isDirectory: true) }
            .filter { fm.fileExists(atPath: $0.path) }
    }

    /// Bytes of native code on disk, every device's
    func bytesOnDisk() -> UInt64 {
        directories().reduce(0) { $0 + StorageUsage.allocatedSize($1) }
    }

    /// Deletes every device's native code: the guest made forgets its own
    /// (the runtime: its run's units unregistered), the others' directories
    /// are deleted here
    func forget(session: GuestSession?) {
        var skip: URL?
        if let session, session.forgetNativeCode(), let instance = session.configuration?.instance {
            skip = instance.appendingPathComponent("native", isDirectory: true).standardizedFileURL
        }
        for dir in directories() where dir.standardizedFileURL != skip {
            try? FileManager.default.removeItem(at: dir)
        }
    }
}
