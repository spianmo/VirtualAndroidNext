// SPDX-License-Identifier: GPL-2.0-or-later
//
// The operations on the guest's files (van/vm.h, The guest's files) as the
// app's models call them: async, off the main actor, cancelled with their
// task. GuestVM/GuestStorage.swift implements them on the runtime; the
// model tests on a fake. Foundation only.
import Foundation

/// Why an operation failed
struct GuestFileError: LocalizedError, Equatable, Sendable {
    enum Kind: Equatable, Sendable {
        /// no guest runs (or its adbd is not up yet)
        case notRunning
        /// the shell user may not read it (another app's data, /data)
        case noAccess
        case cancelled
        /// too many operations on the guest's files run at once
        case busy
        /// the storage does not take the name (GuestPath.refusedCharacters)
        case refusedName
        /// a name or path over the guest's limits
        case tooLong
        /// something of that name is there
        case exists
        /// nothing is there
        case notFound
        /// the guest does not allow it (Permission denied, a read-only file system)
        case notPermitted
        /// a file where a folder was meant
        case notAFolder
        /// a folder where a file was meant
        case notAFile
        /// part of a folder stayed (a delete)
        case partlyRemoved
        /// the guest did not answer, or closed its end
        case noAnswer
        /// this device's file could not be read, or written
        case hostRead, hostWrite
        /// anything else of the runtime's or the guest's (reason: its words)
        case guest
        /// the app's own words (reason, already in the user's language)
        case other
    }

    var kind: Kind
    /// The runtime's reason (English), or the app's
    var reason: String

    init(_ kind: Kind, _ reason: String = "") {
        self.kind = kind
        self.reason = reason
    }

    /// The runtime's reason (English, or the guest tools' words), sorted
    /// into its kind
    init(runtime reason: String) {
        self.init(Self.kind(of: reason), reason)
    }

    static func kind(of reason: String) -> Kind {
        let lower = reason.lowercased()
        func has(_ words: String...) -> Bool { words.contains { lower.contains($0) } }
        switch reason {
        case "the guest is not running", "the guest's adbd is not listening yet": return .notRunning
        case "no access": return .noAccess
        case "cancelled", "the guest stopped": return .cancelled
        case "too many file operations of the guest at once": return .busy
        case "the storage refused the name": return .refusedName
        case "already exists", "a folder has that name": return .exists
        case "no such file or folder": return .notFound
        case "not permitted": return .notPermitted
        case "not a folder": return .notAFolder
        case "not a file", "a folder": return .notAFile
        default: break
        }
        if has("some of it could not be removed") { return .partlyRemoved }
        if has("too long", "a path over 1024 bytes") { return .tooLong }
        if has("the guest did not answer", "closed the connection", "closed the stream", "the guest's vsock",
               "malformed", "gave no exit status") { return .noAnswer }
        if has("cannot open the host file", "reading the host file", "the host file is not a regular file",
               "cannot open the apk", "the apk is not a regular file") { return .hostRead }
        if has("cannot write the host file", "writing the host file", "renaming the host file") { return .hostWrite }
        if has("file exists") { return .exists }
        if has("no such file or directory") { return .notFound }
        if has("permission denied", "operation not permitted", "read-only file system") { return .notPermitted }
        if has("not a directory") { return .notAFolder }
        if has("is a directory") { return .notAFile }
        return .guest
    }

    var errorDescription: String? {
        switch kind {
        case .notRunning: String(localized: "Android is not running.")
        case .noAccess: String(localized: "No access to this folder.")
        case .cancelled: String(localized: "Cancelled.")
        case .busy: String(localized: "Android is busy. Try again in a moment.")
        case .refusedName: GuestPath.refusedNameText
        case .tooLong: String(localized: "The name or its folder's path is too long for Android.")
        case .exists: String(localized: "An item of that name is already there.")
        case .notFound: String(localized: "The item is no longer there.")
        case .notPermitted: String(localized: "Android does not allow this here.")
        case .notAFolder: String(localized: "This is a file, not a folder.")
        case .notAFile: String(localized: "This is a folder, not a file.")
        case .partlyRemoved: String(localized: "Some of it could not be deleted.")
        case .noAnswer: String(localized: "Android did not answer. Try again.")
        case .hostRead: String(localized: "The file on this device cannot be read.")
        case .hostWrite: String(localized: "The file could not be saved on this device.")
        case .guest: String(localized: "Android could not do it.")
        case .other: reason
        }
    }

    /// The runtime's or the guest's own words, as a detail line under the
    /// description (nil where the description says it all)
    var detail: String? {
        switch kind {
        case .other, .notRunning, .noAccess, .cancelled, .busy, .refusedName: nil
        default: reason.isEmpty ? nil : reason
        }
    }

    /// The description and the detail, for an alert's message
    var fullText: String {
        guard let detail else { return localizedDescription }
        return localizedDescription + "\n" + detail
    }
}

/// A long operation's phase; queued: it waits in the runtime's queue of
/// the guest's transfers (another one of Android's runs first)
enum GuestFilePhase: Sendable, Equatable {
    case copy, install, queued
}

/// Bytes done of total (0: unknown); false cancels. Called on the
/// operation's thread, often: it must return at once.
typealias GuestFileProgress = @Sendable (GuestFilePhase, UInt64, UInt64) -> Bool

/// What an install gave
struct GuestInstallResult: Equatable, Sendable {
    var installed: Bool
    var package: String = ""
    var version: String = ""
    /// pm's failure code (INSTALL_FAILED_...)
    var code: String = ""
    /// pm's text or the runtime's reason
    var message: String = ""
    /// The package's dexopt status (verify, speed-profile, run-from-apk...)
    var dexopt: String = ""

    /// The outcome in the user's words
    var text: String {
        if installed {
            if package.isEmpty { return String(localized: "The app is installed.") }
            return version.isEmpty ? String(localized: "\(package) is installed.")
                : String(localized: "\(package) (version \(version)) is installed.")
        }
        if let words = GuestInstallText.failure(code: code) { return words }
        return GuestInstallText.failure(message: message)
    }

    /// The installer's own words under a failure (its code, else its text),
    /// nil for an install
    var detail: String? {
        guard !installed else { return nil }
        if !code.isEmpty { return code }
        return message.isEmpty ? nil : message
    }

    /// Android compiles it later: it starts slowly until then
    var slowStart: Bool { installed && dexopt == "run-from-apk" }
}

protocol GuestFileService: Sendable {
    func list(_ folder: String) async throws -> [GuestFileEntry]
    /// nil when nothing is at path
    func stat(_ path: String) async throws -> GuestFileEntry?
    func space(_ path: String) async throws -> (available: UInt64, total: UInt64)
    func makeFolder(_ path: String) async throws
    func rename(_ from: String, to: String) async throws
    func remove(_ path: String) async throws
    func push(_ host: URL, to guest: String, progress: @escaping GuestFileProgress) async throws
    func pull(_ guest: String, to host: URL, progress: @escaping GuestFileProgress) async throws
    /// The host's APK (host) or the guest's (guest); verify: the verify
    /// compiler filter for this install
    func install(host: URL?, guest: String?, verify: Bool, progress: @escaping GuestFileProgress) async throws
        -> GuestInstallResult
}

/// No guest in this build (or none made yet): every operation fails so
struct GuestFilesUnavailable: GuestFileService {
    private func fail<T>() throws -> T { throw GuestFileError(.notRunning, "the guest is not running") }
    func list(_ folder: String) async throws -> [GuestFileEntry] { try fail() }
    func stat(_ path: String) async throws -> GuestFileEntry? { try fail() }
    func space(_ path: String) async throws -> (available: UInt64, total: UInt64) { try fail() }
    func makeFolder(_ path: String) async throws { try fail() as Void }
    func rename(_ from: String, to: String) async throws { try fail() as Void }
    func remove(_ path: String) async throws { try fail() as Void }
    func push(_ host: URL, to guest: String, progress: @escaping GuestFileProgress) async throws { try fail() as Void }
    func pull(_ guest: String, to host: URL, progress: @escaping GuestFileProgress) async throws { try fail() as Void }
    func install(host: URL?, guest: String?, verify: Bool, progress: @escaping GuestFileProgress) async throws
        -> GuestInstallResult { try fail() }
}

/// The guest's service of the moment (GuestSession.files): the session
/// sets it when it makes its guest and when it frees it, so a view that
/// holds this one reaches the guest of each start
final class GuestFilesProxy: GuestFileService, @unchecked Sendable {
    private let lock = NSLock()
    private var current: any GuestFileService = GuestFilesUnavailable()

    var target: any GuestFileService {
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

    func list(_ folder: String) async throws -> [GuestFileEntry] { try await target.list(folder) }
    func stat(_ path: String) async throws -> GuestFileEntry? { try await target.stat(path) }
    func space(_ path: String) async throws -> (available: UInt64, total: UInt64) { try await target.space(path) }
    func makeFolder(_ path: String) async throws { try await target.makeFolder(path) }
    func rename(_ from: String, to: String) async throws { try await target.rename(from, to: to) }
    func remove(_ path: String) async throws { try await target.remove(path) }
    func push(_ host: URL, to guest: String, progress: @escaping GuestFileProgress) async throws {
        try await target.push(host, to: guest, progress: progress)
    }
    func pull(_ guest: String, to host: URL, progress: @escaping GuestFileProgress) async throws {
        try await target.pull(guest, to: host, progress: progress)
    }
    func install(host: URL?, guest: String?, verify: Bool, progress: @escaping GuestFileProgress) async throws
        -> GuestInstallResult {
        try await target.install(host: host, guest: guest, verify: verify, progress: progress)
    }
}

/// A transfer's progress, as the UI shows it
struct GuestTransfer: Equatable, Sendable {
    enum Kind: Equatable, Sendable {
        case importing, exporting, installing, deleting
    }

    var kind: Kind
    /// The file now
    var name: String
    /// Its number of how many (from 1)
    var index = 1
    var count = 1
    var phase: GuestFilePhase = .copy
    var done: UInt64 = 0
    var total: UInt64 = 0

    /// 0...1 of the copy, nil when not known (the installer runs)
    var fraction: Double? {
        guard phase == .copy, total > 0 else { return nil }
        return min(1, Double(done) / Double(total))
    }
}

/// The progress of an operation to the main actor, coalesced: the last
/// value goes, at most one hop pending; it also carries the cancel
final class GuestProgressRelay: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    private var pending: (GuestFilePhase, UInt64, UInt64)?
    private var scheduled = false
    private let deliver: @MainActor (GuestFilePhase, UInt64, UInt64) -> Void

    init(_ deliver: @escaping @MainActor (GuestFilePhase, UInt64, UInt64) -> Void) {
        self.deliver = deliver
    }

    func cancel() {
        lock.lock()
        cancelled = true
        lock.unlock()
    }

    var isCancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return cancelled
    }

    /// The operation's callback
    var callback: GuestFileProgress {
        { [self] phase, done, total in
            lock.lock()
            pending = (phase, done, total)
            let schedule = !scheduled
            scheduled = true
            let go = !cancelled
            lock.unlock()
            if schedule {
                DispatchQueue.main.async {
                    self.lock.lock()
                    let p = self.pending
                    self.scheduled = false
                    self.lock.unlock()
                    if let p { MainActor.assumeIsolated { self.deliver(p.0, p.1, p.2) } }
                }
            }
            return go
        }
    }
}
