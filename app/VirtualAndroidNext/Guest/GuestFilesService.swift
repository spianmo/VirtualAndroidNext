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
        case other
    }

    var kind: Kind
    /// The runtime's reason (English), or the app's
    var reason: String

    init(_ kind: Kind, _ reason: String = "") {
        self.kind = kind
        self.reason = reason
    }

    /// The runtime's reason, sorted into its kind
    init(runtime reason: String) {
        switch reason {
        case "the guest is not running", "the guest's adbd is not listening yet": self.init(.notRunning, reason)
        case "no access": self.init(.noAccess, reason)
        case "cancelled", "the guest stopped": self.init(.cancelled, reason)
        default: self.init(.other, reason)
        }
    }

    var errorDescription: String? {
        switch kind {
        case .notRunning: String(localized: "Android is not running.")
        case .noAccess: String(localized: "No access to this folder.")
        case .cancelled: String(localized: "Cancelled.")
        case .other: reason
        }
    }
}

/// A long operation's phase
enum GuestFilePhase: Sendable, Equatable {
    case copy, install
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
            let name = package.isEmpty ? String(localized: "The app") : package
            return version.isEmpty ? String(localized: "\(name) is installed.")
                : String(localized: "\(name) \(version) is installed.")
        }
        if let words = GuestInstallText.failure(code: code) { return words }
        return GuestInstallText.failure(message: message)
    }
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

/// A transfer's state, as the UI shows it
struct GuestTransfer: Equatable, Sendable {
    enum Kind: Equatable, Sendable {
        case importing, exporting, installing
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
