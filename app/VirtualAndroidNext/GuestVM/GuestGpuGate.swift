// SPDX-License-Identifier: GPL-2.0-or-later
//
// The renderer's GPU gate follows the app's lifecycle (README.md, The guest
// on the iPhone, Background; runtime/README.md, The in-process guest:
// van_vm_gpu_pause()): iOS refuses a background app's GPU work, and a
// command buffer it refuses loses the fence signals in it, after which the
// renderer's GPU context is lost for the process. So the gate closes when
// the scene stops being active (willResignActive: the renderer takes no
// more of Android's GPU work and waits, bounded, for what it gave the
// GPU), the background (didEnterBackground) waits on the main thread for
// that close, bounded, before UIKit's handling of it returns, and the
// gate opens when the scene is active again (didBecomeActive). A stay that
// is only inactive (Control Center, a notification pulled down) longer
// than `inactiveReopen` opens it again, as Android's graphics may not wait
// that long; a background after it closes it again before it returns.
// The closes and opens run in their order on a queue of their own; this
// is independent of the guest's pause (GuestPause.swift), which comes 2 s
// into the background. Each change is in the session log.
import Foundation
#if os(iOS)
import UIKit
#endif
#if canImport(VanVM)
import VanVM
#endif

/// What a close of the gate answered (van_vm_gpu_pause()'s codes)
enum GuestGpuCloseResult: Equatable, Sendable {
    case closed
    /// closed, but the renderer's GPU work did not finish within the bound
    case busy(String)
    /// a renderer without the gate (another host)
    case none(String)
    case failed(String)
}

/// What closes and opens the gate (van_vm_gpu_pause(), van_vm_gpu_resume());
/// called on the gate's queue only
protocol GuestGpuPauser: Sendable {
    func close(timeoutMs: UInt32) -> GuestGpuCloseResult
    func open()
}

@MainActor
final class GuestGpuGate {
    /// A close's wait for the renderer's GPU work (van_vm_gpu_pause()'s bound)
    nonisolated static let closeTimeoutMs: UInt32 = 1000
    /// The background's wait on the main thread for the close (s)
    nonisolated static let backgroundWait: Double = 1.5

    /// Inactive (not in the background) this long, the gate opens again (s)
    let inactiveReopen: Double
    /// The session's log
    var onLog: ((String) -> Void)?
    /// The gate is closed or closing (what was asked last)
    private(set) var closed = false
    /// The closes and opens done on the queue (the model tests')
    private(set) var history: [Bool] = []

    private let queue = DispatchQueue(label: "dev.virtualandroid.guest-gpu")
    private var pauser: GuestGpuPauser?
    private var phase = GuestAppPhase.active
    private var reopen: Task<Void, Never>?
    private var observers: [NSObjectProtocol] = []

    init(inactiveReopen: Double = 5) {
        self.inactiveReopen = inactiveReopen
    }

    /// The guest made (its pauser) or gone (nil). A guest made gets the
    /// gate as the scene wants it now (the runtime's gate is the
    /// process's, and may still be closed from a guest that went while the
    /// app was not active).
    func attach(_ pauser: GuestGpuPauser?) {
        self.pauser = pauser
        guard pauser != nil else { return }
        enqueue(close: closed, why: closed ? "a guest made while the app is not active" : "a guest made")
    }

    /// The scene's phase (from UIKit's notifications on iOS: observe())
    func phaseChanged(_ new: GuestAppPhase) {
        let old = phase
        phase = new
        switch new {
        case .inactive:
            // leaving the foreground (or back from the background, on the
            // way to active: stays closed)
            if old == .active { setClosed(true, why: "the app is no longer active") }
            if old != .background { scheduleReopen() }
        case .background:
            cancelReopen()
            setClosed(true, why: "the app is in the background")
            waitForQueue(Self.backgroundWait)
        case .active:
            cancelReopen()
            setClosed(false, why: "the app is active")
        }
    }

    /// Observe UIKit's lifecycle notifications on the main thread: the
    /// background's handler returns once the gate closed (iOS only)
    func observe() {
#if os(iOS)
        guard observers.isEmpty else { return }
        let center = NotificationCenter.default
        for (name, phase) in [(UIApplication.willResignActiveNotification, GuestAppPhase.inactive),
                              (UIApplication.didEnterBackgroundNotification, .background),
                              (UIApplication.willEnterForegroundNotification, .inactive),
                              (UIApplication.didBecomeActiveNotification, .active)] {
            // queue nil: on the posting thread (the main one), within the post
            observers.append(center.addObserver(forName: name, object: nil, queue: nil) { _ in
                MainActor.assumeIsolated { self.phaseChanged(phase) }
            })
        }
#endif
    }

    /// Blocks until the queue did what was asked before, at most `seconds`:
    /// false (logged) when it did not
    @discardableResult
    func waitForQueue(_ seconds: Double) -> Bool {
        let done = DispatchSemaphore(value: 0)
        let t0 = Date()
        queue.async { done.signal() }
        let ok = done.wait(timeout: .now() + seconds) == .success
        let ms = Int((Date().timeIntervalSince(t0) * 1000).rounded())
        if !ok {
            onLog?("gpu: the renderer's gate did not close within \(ms) ms of the background")
        } else if ms >= 50 {
            onLog?("gpu: the background waited \(ms) ms for the renderer's gate")
        }
        return ok
    }

    private func setClosed(_ on: Bool, why: String) {
        guard on != closed else { return }
        closed = on
        enqueue(close: on, why: why)
    }

    private func enqueue(close: Bool, why: String) {
        guard let pauser else { return }
        let t0 = Date()
        queue.async {
            let result: GuestGpuCloseResult? = close ? pauser.close(timeoutMs: Self.closeTimeoutMs) : nil
            if !close { pauser.open() }
            let ms = Int((Date().timeIntervalSince(t0) * 1000).rounded())
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.history.append(close)
                    switch result {
                    case nil: self.onLog?("gpu: the renderer's gate open (\(why)) in \(ms) ms")
                    case .closed?: self.onLog?("gpu: the renderer's gate closed (\(why)) in \(ms) ms")
                    case .busy(let r)?, .failed(let r)?:
                        self.onLog?("gpu: the renderer's gate closed (\(why)) in \(ms) ms, but: \(r)")
                    case .none(let r)?: self.onLog?("gpu: no gate (\(r))")
                    }
                }
            }
        }
    }

    private func scheduleReopen() {
        cancelReopen()
        reopen = Task { [weak self, inactiveReopen] in
            try? await Task.sleep(nanoseconds: UInt64(inactiveReopen * 1e9))
            guard !Task.isCancelled, let self, self.phase == .inactive else { return }
            self.reopen = nil
            self.setClosed(false, why: String(format: "inactive for %.0f s", inactiveReopen))
        }
    }

    private func cancelReopen() {
        reopen?.cancel()
        reopen = nil
    }
}

#if canImport(VanVM)
/// The gate through van/vm.h; invalidated before van_vm_destroy() (a close
/// or open in progress ends first)
final class VMGpuPauser: GuestGpuPauser, @unchecked Sendable {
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

    func close(timeoutMs: UInt32) -> GuestGpuCloseResult {
        lock.lock()
        defer { lock.unlock() }
        guard let vm else { return .failed("the guest is gone") }
        var error = [CChar](repeating: 0, count: 256)
        let rc = van_vm_gpu_pause(vm, timeoutMs, &error, error.count)
        let why = String(decoding: error.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
        switch rc {
        case 0: return .closed
        case VAN_VM_GPU_E_BUSY: return .busy(why)
        case VAN_VM_GPU_E_NONE: return .none(why)
        default: return .failed(why.isEmpty ? "error \(rc)" : why)
        }
    }

    func open() {
        lock.lock()
        defer { lock.unlock() }
        if let vm { _ = van_vm_gpu_resume(vm) }
    }
}
#endif
