// SPDX-License-Identifier: GPL-2.0-or-later
//
// Android pauses while the app is in the background (README.md, The guest
// on the iPhone; runtime/README.md, The in-process guest: van_vm_pause()):
// once the app has been in the background for `delay` (2 s: not for a pull
// of Control Center or the app switcher, which leave it inactive, nor for a
// moment in the background) the guest pauses, under a background task of
// iOS's begun when the app went there, so the pause ends before iOS
// suspends the process; it resumes as soon as the app is active again. A
// pause asked while the guest's kernel is being loaded (its start, a
// reboot) is asked again each second, up to `retries` times, while the app
// stays in the background. The pause and the resume run in their order on
// a queue of their own (a pause waits for every vCPU, up to 5 s), never on
// the main thread: a return while a pause waits resumes after it, and a
// stay in the background that begins meanwhile gets its own pause (and
// background task) once that one answered. The session log gets each with
// its time and the process's CPU time.
import Foundation
#if os(iOS)
import UIKit
#endif
#if canImport(VanVM)
import VanVM
#endif

/// What a pause of the guest answered (van_vm_pause()'s codes)
enum GuestPauseResult: Equatable, Sendable {
    case paused
    /// stopped, failed or stopping: nothing to pause
    case notRunning(String)
    /// the kernel is being loaded (a start, a reboot): ask again
    case loading(String)
    /// not every vCPU parked in time: the guest runs on
    case timeout(String)
    case failed(String)
}

/// What pauses and resumes the guest (the session's: van_vm_pause(),
/// van_vm_resume()); called on the pause queue only
protocol GuestPauser: Sendable {
    func pause(timeoutMs: UInt32) -> GuestPauseResult
    func resume()
}

/// iOS's background tasks (UIApplication's), for the pause to finish
@MainActor
protocol GuestBackgroundTasks: AnyObject {
    /// A task begun, `expired` called if iOS ends it first; nil: none
    func begin(_ name: String, expired: @escaping @MainActor @Sendable () -> Void) -> Int?
    func end(_ id: Int)
}

/// The process's CPU time so far (user and system, all threads), in s
func processCPUSeconds() -> Double {
    var ru = rusage()
    getrusage(RUSAGE_SELF, &ru)
    func seconds(_ t: timeval) -> Double { Double(t.tv_sec) + Double(t.tv_usec) / 1e6 }
    return seconds(ru.ru_utime) + seconds(ru.ru_stime)
}

/// The CPU time so far (user and system, in s) of each thread of the
/// process that runs now, by its id, with its name ("" without one); a
/// thread that ended is not in it
func threadCPUSeconds() -> [UInt64: (name: String, seconds: Double)] {
    var list: thread_act_array_t?
    var count: mach_msg_type_number_t = 0
    guard task_threads(mach_task_self_, &list, &count) == KERN_SUCCESS, let list else { return [:] }
    defer {
        for i in 0..<Int(count) { mach_port_deallocate(mach_task_self_, list[i]) }
        vm_deallocate(mach_task_self_, vm_address_t(UInt(bitPattern: list)),
                      vm_size_t(Int(count) * MemoryLayout<thread_act_t>.stride))
    }
    func seconds(_ t: time_value_t) -> Double { Double(t.seconds) + Double(t.microseconds) / 1e6 }
    var out: [UInt64: (name: String, seconds: Double)] = [:]
    for i in 0..<Int(count) {
        let thread = list[i]
        var basic = thread_basic_info()
        var n = mach_msg_type_number_t(MemoryLayout<thread_basic_info>.size / MemoryLayout<natural_t>.size)
        let kr = withUnsafeMutablePointer(to: &basic) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(n)) {
                thread_info(thread, thread_flavor_t(THREAD_BASIC_INFO), $0, &n)
            }
        }
        var ident = thread_identifier_info()
        var m = mach_msg_type_number_t(MemoryLayout<thread_identifier_info>.size / MemoryLayout<natural_t>.size)
        let kr2 = withUnsafeMutablePointer(to: &ident) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(m)) {
                thread_info(thread, thread_flavor_t(THREAD_IDENTIFIER_INFO), $0, &m)
            }
        }
        guard kr == KERN_SUCCESS, kr2 == KERN_SUCCESS else { continue }
        var name = ""
        if let p = pthread_from_mach_thread_np(thread) {
            var buf = [CChar](repeating: 0, count: 64)
            if pthread_getname_np(p, &buf, buf.count) == 0 {
                name = String(decoding: buf.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
            }
        }
        out[ident.thread_id] = (name, seconds(basic.user_time) + seconds(basic.system_time))
    }
    return out
}

/// The threads that took the most CPU time from `from` to `to` (snapshots
/// of threadCPUSeconds()): "name 0.123 s, ...", at most `top` of them, a
/// thread without a name by its id
func busiestThreads(from: [UInt64: (name: String, seconds: Double)],
                    to: [UInt64: (name: String, seconds: Double)], top: Int = 6) -> String {
    let used = to.map { id, t in (name: t.name.isEmpty ? "thread \(id)" : t.name, s: t.seconds - (from[id]?.seconds ?? 0)) }
        .filter { $0.s >= 0.0005 }
        .sorted { $0.s > $1.s }
    let shown = used.prefix(top).map { String(format: "%@ %.3f s", $0.name, $0.s) }
    return shown.isEmpty ? "none" : shown.joined(separator: ", ")
}

@MainActor
final class GuestPauseController {
    /// The app in the background this long before the guest pauses (s)
    let delay: Double
    /// The pause's wait for the vCPUs (van_vm_pause()'s timeout)
    nonisolated static let timeoutMs: UInt32 = 5000
    /// A pause asked while the kernel loads: asked again each second, this often
    nonisolated static let retries = 10

    /// The guest is paused (from the pause's answer to the resume)
    private(set) var paused = false
    /// The session's log
    var onLog: ((String) -> Void)?
    /// `paused` changed
    var onChange: ((Bool) -> Void)?

    private let tasks: GuestBackgroundTasks?
    private let queue = DispatchQueue(label: "dev.virtualandroid.guest-pause")
    private var pauser: GuestPauser?
    // the guest can be paused (made, its run booting or running)
    private var guestRuns = false
    private var background = false
    // a pause asked for and not answered yet
    private var pausing = false
    // changes at each return from the background: a pause's answer from
    // an earlier stay is late
    private var stay = 0
    private var pending: Task<Void, Never>?
    private var backgroundTask: Int?
    private var backgroundSince: Date?
    private var pausedAt: Date?
    private var cpuAtPause = 0.0
    // the threads' CPU time at the pause, and when the app left the
    // background while paused (the resume's log names the busiest)
    private var threadsAtPause: [UInt64: (name: String, seconds: Double)] = [:]
    private var threadsLeft: [UInt64: (name: String, seconds: Double)]?
    // the app left the background while paused (inactive on its way back):
    // the pause's time and CPU time in the background end there
    private var leftBackground: (at: Date, cpu: Double)?

    init(delay: Double = 2, tasks: GuestBackgroundTasks? = GuestPauseController.systemTasks()) {
        self.delay = delay
        self.tasks = tasks
    }

    /// The guest made (its pauser) or gone (nil): a pause of the one gone
    /// is over
    func attach(_ pauser: GuestPauser?) {
        self.pauser = pauser
        if pauser == nil { runEnded() }
    }

    /// Whether the guest's run can be paused now (booting, running): a run
    /// that begins while the app is in the background is paused after the
    /// delay too
    func setGuestRuns(_ on: Bool) {
        guard on != guestRuns else { return }
        guestRuns = on
        if !on {
            runEnded()
        } else if background {
            schedule()
        }
    }

    /// The app's phase: the background starts the delay (and the background
    /// task), active ends it or resumes the guest at once; inactive (Control
    /// Center, the app switcher) changes neither
    func phaseChanged(_ phase: GuestAppPhase) {
        switch phase {
        case .background:
            guard !background else { return }
            background = true
            backgroundSince = Date()
            schedule()
        case .active:
            guard background else { return }
            background = false
            stay += 1
            pending?.cancel()
            pending = nil
            if pausing || paused { resume() }
            endBackgroundTask()
        case .inactive:
            // on the way back from the background (Android still paused):
            // the end of the pause's time in the background
            if background, paused, leftBackground == nil {
                leftBackground = (Date(), processCPUSeconds())
                threadsLeft = threadCPUSeconds()
            }
        }
    }

    /// The guest's run ended or the guest went (a stop, a failure): nothing
    /// is paused any more, nothing waits to pause
    func runEnded() {
        pending?.cancel()
        pending = nil
        leftBackground = nil
        threadsLeft = nil
        if paused {
            onLog?("pause: the run ended while paused")
            setPaused(false)
        }
        endBackgroundTask()
    }

    // ---- the pause ----

    private func schedule() {
        guard background, guestRuns, pauser != nil, !paused, pending == nil else { return }
        beginBackgroundTask()
        // an earlier stay's pause still waits for the vCPUs: this stay's
        // follows its answer (answered())
        guard !pausing else { return }
        let current = stay
        pending = Task { [weak self, delay] in
            try? await Task.sleep(nanoseconds: UInt64(delay * 1e9))
            guard !Task.isCancelled, let self, self.stay == current else { return }
            self.pending = nil
            self.pause(attempt: 1)
        }
    }

    private func pause(attempt: Int) {
        guard background, guestRuns, let pauser, !paused, !pausing else {
            endBackgroundTask()
            return
        }
        pausing = true
        let current = stay
        let inBackground = backgroundSince.map { Date().timeIntervalSince($0) } ?? 0
        let t0 = Date()
        queue.async {
            let result = pauser.pause(timeoutMs: Self.timeoutMs)
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.answered(result, attempt: attempt, stay: current, inBackground: inBackground,
                                  took: Date().timeIntervalSince(t0))
                }
            }
        }
    }

    private func answered(_ result: GuestPauseResult, attempt: Int, stay current: Int, inBackground: Double,
                          took: Double) {
        pausing = false
        let ms = Int((took * 1000).rounded())
        guard current == stay else {
            // an earlier stay's: the app came back meanwhile, and its
            // resume is queued after this pause; a stay in the background
            // since then gets its own pause
            switch result {
            case .paused: onLog?("pause: Android paused in \(ms) ms, after the app came back; the resume follows")
            case .loading(let why), .notRunning(let why), .timeout(let why), .failed(let why):
                onLog?("pause: no pause (\(why), after \(ms) ms); the app came back meanwhile")
            }
            schedule()
            if pending == nil { endBackgroundTask() }
            return
        }
        switch result {
        case .paused:
            pausedAt = Date()
            cpuAtPause = processCPUSeconds()
            threadsAtPause = threadCPUSeconds()
            onLog?(String(format: "pause: Android paused after %.1f s in the background, in %d ms; the process's CPU "
                          + "time %.2f s", inBackground, ms, cpuAtPause))
            setPaused(true)
            endBackgroundTask()
        case .loading(let why) where attempt < Self.retries && background:
            onLog?("pause: not yet (\(why)); again in 1 s")
            pending = Task { [weak self] in
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                guard !Task.isCancelled, let self, self.stay == current else { return }
                self.pending = nil
                self.pause(attempt: attempt + 1)
            }
        case .loading(let why), .notRunning(let why), .timeout(let why), .failed(let why):
            onLog?("pause: Android runs on: \(why) (after \(ms) ms)")
            endBackgroundTask()
        }
    }

    private func resume() {
        guard let pauser else {
            setPaused(false)
            return
        }
        let now = Date(), cpuNow = processCPUSeconds()
        let pausedFor = pausedAt.map { now.timeIntervalSince($0) }
        // in the background: up to the app's leaving it (inactive), else now
        let inBackground = pausedAt.map { (leftBackground?.at ?? now).timeIntervalSince($0) } ?? 0
        let cpuInBackground = (leftBackground?.cpu ?? cpuNow) - cpuAtPause
        let cpuPaused = cpuNow - cpuAtPause
        let threads = wasPausedThreads()
        leftBackground = nil
        threadsLeft = nil
        let wasPaused = paused
        let t0 = Date()
        queue.async {
            pauser.resume()
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let ms = Int((Date().timeIntervalSince(t0) * 1000).rounded())
                    if wasPaused, let pausedFor {
                        self.onLog?(String(format: "resume: Android resumed in %d ms after %.1f s paused; the "
                                           + "process's CPU time over the pause %.3f s (%.2f%% of a core) in "
                                           + "%.1f s in the background, %.3f s to the resume", ms, pausedFor,
                                           cpuInBackground, inBackground > 0 ? 100 * cpuInBackground / inBackground : 0,
                                           inBackground, cpuPaused))
                        if let threads { self.onLog?("resume: the busiest threads in the background: \(threads)") }
                    } else {
                        self.onLog?("resume: Android resumed in \(ms) ms (back while it paused)")
                    }
                    self.pausedAt = nil
                }
            }
        }
        setPaused(false)
    }

    /// The busiest threads from the pause to the app's leaving the
    /// background (else now), while paused; nil when not paused
    private func wasPausedThreads() -> String? {
        guard paused, pausedAt != nil else { return nil }
        return busiestThreads(from: threadsAtPause, to: threadsLeft ?? threadCPUSeconds())
    }

    private func setPaused(_ on: Bool) {
        guard on != paused else { return }
        paused = on
        onChange?(on)
    }

    // ---- iOS's background task ----

    private func beginBackgroundTask() {
        guard backgroundTask == nil, let tasks else { return }
        backgroundTask = tasks.begin("Pause Android") { [weak self] in
            guard let self else { return }
            self.onLog?("pause: iOS ended the background task")
            self.endBackgroundTask()
        }
    }

    private func endBackgroundTask() {
        guard let id = backgroundTask else { return }
        backgroundTask = nil
        tasks?.end(id)
    }

    /// The application's background tasks (none on macOS)
    static func systemTasks() -> GuestBackgroundTasks? {
#if os(iOS)
        UIApplicationBackgroundTasks()
#else
        nil
#endif
    }
}

#if os(iOS)
@MainActor
final class UIApplicationBackgroundTasks: GuestBackgroundTasks {
    func begin(_ name: String, expired: @escaping @MainActor @Sendable () -> Void) -> Int? {
        let id = UIApplication.shared.beginBackgroundTask(withName: name) {
            MainActor.assumeIsolated { expired() }
        }
        return id == .invalid ? nil : id.rawValue
    }

    func end(_ id: Int) {
        UIApplication.shared.endBackgroundTask(UIBackgroundTaskIdentifier(rawValue: id))
    }
}
#endif

#if canImport(VanVM)
/// The guest's pause through van/vm.h; invalidated before van_vm_destroy()
/// (a pause or resume in progress ends first)
final class VMPauser: GuestPauser, @unchecked Sendable {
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

    func pause(timeoutMs: UInt32) -> GuestPauseResult {
        lock.lock()
        defer { lock.unlock() }
        guard let vm else { return .notRunning("the guest is gone") }
        var error = [CChar](repeating: 0, count: 256)
        let rc = van_vm_pause(vm, timeoutMs, &error, error.count)
        let why = String(decoding: error.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
        switch rc {
        case 0: return .paused
        case VAN_VM_PAUSE_E_NOT_RUNNING: return .notRunning(why)
        case VAN_VM_PAUSE_E_LOADING: return .loading(why)
        case VAN_VM_PAUSE_E_TIMEOUT: return .timeout(why)
        default: return .failed(why.isEmpty ? "error \(rc)" : why)
        }
    }

    func resume() {
        lock.lock()
        defer { lock.unlock() }
        if let vm { _ = van_vm_resume(vm) }
    }
}
#endif
