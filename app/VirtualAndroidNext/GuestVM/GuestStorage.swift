// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's files on the runtime (van/vm.h, van_vm_files_* and
// van_vm_install_apk; runtime/README.md, The guest's files): each call on
// a thread of its own (they wait for the guest), its progress through the
// caller's callback, which cancels it with its task. The guest of the
// session: GuestSession makes one when it makes its guest and invalidates
// it when it frees it (the runtime's calls never read the guest's
// struct; the lock only keeps a freed handle from being passed on). A
// build without VanVM has none (GuestFilesUnavailable).
import Foundation
#if canImport(VanVM)
import VanVM

final class VMFileService: GuestFileService, @unchecked Sendable {
    private let lock = NSLock()
    private var vm: OpaquePointer?

    init(_ vm: OpaquePointer) {
        self.vm = vm
    }

    func invalidate() {
        lock.lock()
        vm = nil
        lock.unlock()
    }

    private var handle: OpaquePointer? {
        lock.lock()
        defer { lock.unlock() }
        return vm
    }

    /// body on a thread of its own (the call waits for the guest)
    private func run<T: Sendable>(_ body: @escaping @Sendable (OpaquePointer) throws -> T) async throws -> T {
        guard let vm = handle else { throw GuestFileError(.notRunning, "the guest is not running") }
        let box = HandleBox(vm)
        return try await withCheckedThrowingContinuation { (c: CheckedContinuation<T, Error>) in
            Thread.detachNewThread {
                do {
                    c.resume(returning: try body(box.vm))
                } catch {
                    c.resume(throwing: error)
                }
            }
        }
    }

    /// A call that reports progress: the task's cancel reaches it
    private func runWithProgress<T: Sendable>(_ progress: @escaping GuestFileProgress,
                                              _ body: @escaping @Sendable (OpaquePointer, GuestFilesProgressBox) throws -> T)
        async throws -> T {
        let box = GuestFilesProgressBox(progress)
        return try await withTaskCancellationHandler {
            try await run { vm in try body(vm, box) }
        } onCancel: {
            box.cancel()
        }
    }

    func list(_ folder: String) async throws -> [GuestFileEntry] {
        try await run { vm in
            final class Collect {
                var entries: [GuestFileEntry] = []
                let folder: String
                init(_ folder: String) { self.folder = folder }
            }
            let collect = Collect(folder)
            var error = [CChar](repeating: 0, count: 512)
            let rc = withExtendedLifetime(collect) {
                van_vm_files_list(vm, folder, { opaque, file in
                    guard let opaque, let f = file?.pointee else { return }
                    let c = Unmanaged<Collect>.fromOpaque(opaque).takeUnretainedValue()
                    let bytes = f.name.map { Array(UnsafeBufferPointer(start: UnsafeRawPointer($0).assumingMemoryBound(to: UInt8.self),
                                                                       count: Int(f.name_len))) } ?? []
                    c.entries.append(GuestFileEntry(folder: c.folder, nameBytes: bytes, type: f.type, size: f.size,
                                                    mtime: f.mtime, symlink: f.symlink != 0))
                }, Unmanaged.passUnretained(collect).toOpaque(), &error, error.count)
            }
            if rc != 0 { throw GuestFileError(runtime: Self.text(error)) }
            return collect.entries
        }
    }

    func stat(_ path: String) async throws -> GuestFileEntry? {
        try await run { vm in
            var f = van_vm_file()
            var error = [CChar](repeating: 0, count: 512)
            let rc = van_vm_files_stat(vm, path, &f, &error, error.count)
            if rc < 0 { throw GuestFileError(runtime: Self.text(error)) }
            if rc == 0 { return nil }
            return GuestFileEntry(folder: GuestPath.parent(path), nameBytes: Array(GuestPath.name(path).utf8),
                                  type: f.type, size: f.size, mtime: f.mtime, symlink: f.symlink != 0)
        }
    }

    func space(_ path: String) async throws -> (available: UInt64, total: UInt64) {
        let pair: [UInt64] = try await run { vm in
            var a: UInt64 = 0, t: UInt64 = 0
            var error = [CChar](repeating: 0, count: 512)
            if van_vm_files_space(vm, path, &a, &t, &error, error.count) != 0 {
                throw GuestFileError(runtime: Self.text(error))
            }
            return [a, t]
        }
        return (pair[0], pair[1])
    }

    func makeFolder(_ path: String) async throws {
        try await simple { vm, e, n in van_vm_files_mkdir(vm, path, e, n) }
    }

    func rename(_ from: String, to: String) async throws {
        try await simple { vm, e, n in van_vm_files_rename(vm, from, to, e, n) }
    }

    func remove(_ path: String) async throws {
        try await simple { vm, e, n in van_vm_files_remove(vm, path, e, n) }
    }

    private func simple(_ call: @escaping @Sendable (OpaquePointer, UnsafeMutablePointer<CChar>, Int) -> Int32)
        async throws {
        try await run { vm in
            var error = [CChar](repeating: 0, count: 512)
            let rc = error.withUnsafeMutableBufferPointer { call(vm, $0.baseAddress!, $0.count) }
            if rc != 0 { throw GuestFileError(runtime: Self.text(error)) }
        }
    }

    func push(_ host: URL, to guest: String, progress: @escaping GuestFileProgress) async throws {
        try await runWithProgress(progress) { vm, box in
            var error = [CChar](repeating: 0, count: 1024)
            let rc = van_vm_files_push(vm, host.path, guest, guestFilesProgress, box.opaque, &error, error.count)
            if rc != 0 { throw GuestFileError(runtime: box.cancelled ? "cancelled" : Self.text(error)) }
        }
    }

    func pull(_ guest: String, to host: URL, progress: @escaping GuestFileProgress) async throws {
        try await runWithProgress(progress) { vm, box in
            var error = [CChar](repeating: 0, count: 1024)
            let rc = van_vm_files_pull(vm, guest, host.path, guestFilesProgress, box.opaque, &error, error.count)
            if rc != 0 { throw GuestFileError(runtime: box.cancelled ? "cancelled" : Self.text(error)) }
        }
    }

    func install(host: URL?, guest: String?, verify: Bool, progress: @escaping GuestFileProgress) async throws
        -> GuestInstallResult {
        try await runWithProgress(progress) { vm, box in
            var r = van_vm_install_result()
            r.size = UInt64(MemoryLayout<van_vm_install_result>.size)
            let flags: UInt32 = verify ? VAN_VM_INSTALL_VERIFY : 0
            let rc = van_vm_install_apk(vm, host?.path, guest, flags, guestFilesProgress, box.opaque, &r)
            let result = GuestInstallResult(installed: rc == 0, package: Self.text(r.package), version: Self.text(r.version),
                                            code: Self.text(r.code), message: Self.text(r.message),
                                            dexopt: Self.text(r.dexopt))
            if rc != 0, result.code.isEmpty {
                let e = GuestFileError(runtime: box.cancelled ? "cancelled" : result.message)
                // the runtime's own reasons (no guest, a cancel) are errors;
                // the installer's refusals are results
                if e.kind != .other || result.message.isEmpty { throw e }
            }
            return result
        }
    }

    // ---- C strings ----

    private static func text(_ buffer: [CChar]) -> String {
        String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    private static func text<T>(_ tuple: T) -> String {
        withUnsafeBytes(of: tuple) { raw in
            String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self)
        }
    }
}

private struct HandleBox: @unchecked Sendable {
    let vm: OpaquePointer
    init(_ vm: OpaquePointer) { self.vm = vm }
}

/// The C progress callback's context: the caller's progress and the cancel
private final class GuestFilesProgressBox: @unchecked Sendable {
    private let lock = NSLock()
    private var isCancelled = false
    private let progress: GuestFileProgress

    init(_ progress: @escaping GuestFileProgress) {
        self.progress = progress
    }

    var opaque: UnsafeMutableRawPointer { Unmanaged.passUnretained(self).toOpaque() }

    func cancel() {
        lock.lock()
        isCancelled = true
        lock.unlock()
    }

    var cancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return isCancelled
    }

    /// The operation's progress: 0 goes on, 1 cancels
    fileprivate func report(_ phase: UInt32, _ done: UInt64, _ total: UInt64) -> Int32 {
        if cancelled { return 1 }
        let p: GuestFilePhase = switch phase {
        case UInt32(VAN_VM_FILES_INSTALL.rawValue): .install
        case UInt32(VAN_VM_FILES_QUEUED.rawValue): .queued
        default: .copy
        }
        return progress(p, done, total) ? 0 : 1
    }
}

/// van_vm_files_progress of a GuestFilesProgressBox
private func guestFilesProgress(_ opaque: UnsafeMutableRawPointer?, _ phase: UInt32, _ done: UInt64,
                                _ total: UInt64) -> Int32 {
    guard let opaque else { return 0 }
    return Unmanaged<GuestFilesProgressBox>.fromOpaque(opaque).takeUnretainedValue().report(phase, done, total)
}
#endif
