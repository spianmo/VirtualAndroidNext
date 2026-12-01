// SPDX-License-Identifier: GPL-2.0-or-later
//
// One guest in this process through the runtime's C API (van/vm.h, module
// VanVM), shared by the iOS app and the macOS viewer: an instance the
// caller prepares (the images library), booted in this process; its state,
// its frames to a display (GuestFrameSink), input (GuestInputLanes), the
// clipboard both ways, the host's peripherals (GuestBridges: the
// permissions settled after the prepare and before the boot, the plan
// given to the guest as its van_vm_host, the bridges' pushes, the
// fingerprint sensor and the guest's requests for a finger, the guest's
// vibrations to the haptics while its runs last), its files
// (GuestStorage.swift), the guest's keyboard (the iOS keyboard or the
// image's own, at the start and live: van_vm_set_keyboard()), the restart
// (stop, then the caller's start once stopped), the renderer's readback,
// a session log and the log bundle; ADB over the network while Android
// runs in the foreground (GuestAdbNetwork); the guest paused while the app
// is in the background (GuestPause.swift); the guest's calls (where its
// outgoing calls go, at the start and live: van_vm_modem_set_outgoing_calls();
// a simulated incoming call; the hand-offs to the iPhone and their in-call
// state line: GuestCallBridge); Android's notifications in iOS's
// Notification Centre while Android's screen does not show, their taps
// back to Android (GuestNotifications).
// The guest's callbacks come on its threads and reach the main
// thread through CallbackBox. A build without VanVM (a core without the
// guest's frameworks for its SDK) has no guest: a start fails and says so.
import CoreGraphics
import Foundation
import ImageIO
import IOSurface
import UniformTypeIdentifiers
#if canImport(VanVM)
import VanVM
#elseif canImport(VanVMTypes)
import VanVMTypes
#endif
#if os(macOS)
import AppKit
#else
import UIKit
import os
#endif

/// What shows the guest's frames (main thread): the IOSurface of the frame
/// the guest last posted, given when a frame comes and when the display is
/// attached (the last frame again)
@MainActor
protocol GuestFrameSink: AnyObject {
    func show(_ surface: IOSurfaceRef)
    func clear()
}

/// A value the C callbacks hand to the main thread
struct SendableSurface: @unchecked Sendable {
    let surface: IOSurfaceRef
    let width: Int
    let height: Int
    let number: UInt64
}

struct VMHandle: @unchecked Sendable {
    let pointer: OpaquePointer
}

/// What the guest's threads see: the session (main thread only) and the
/// latest frame not yet shown, coalesced so the main queue never piles up.
/// A frame's surface is in use (IOSurfaceIncrementUseCount) from the frame
/// callback until the display was shown it, so the renderer writes no
/// newer frame into it meanwhile (it skips surfaces in use); one replaced
/// before the main thread took it is let go at once.
final class CallbackBox: @unchecked Sendable {
    weak var session: GuestSession?
    /// The session's bridges (thread-safe: each takes its lock and hops to
    /// its own queue)
    let bridges: GuestBridges?
    private let lock = NSLock()
    private var pending: SendableSurface?
    private var scheduled = false

    init(bridges: GuestBridges? = nil) {
        self.bridges = bridges
    }

    /// The boot thread's state report, then the session's on the main
    /// queue. At a guest reboot the bridges' state of the run that ended
    /// is cleared here, before the runtime goes on to the next run
    /// (van/vm.h: the offs come before VAN_VM_REBOOTING): cleared on the
    /// main queue, it could come after the next run's first enables and
    /// turn those off with the guest believing them on.
    func state(_ state: Int32, _ detail: Int64) {
#if canImport(VanVM) || canImport(VanVMTypes)
        if state == Int32(VAN_VM_REBOOTING.rawValue) { bridges?.stopAll() }
#endif
        DispatchQueue.main.async { MainActor.assumeIsolated { self.session?.stateChanged(state, detail) } }
    }

    /// The renderer's frame thread
    func frame(_ s: SendableSurface) {
        IOSurfaceIncrementUseCount(s.surface)
        lock.lock()
        let replaced = pending
        pending = s
        let schedule = !scheduled
        scheduled = true
        lock.unlock()
        if let replaced { IOSurfaceDecrementUseCount(replaced.surface) }
        guard schedule else { return }
        DispatchQueue.main.async {
            self.lock.lock()
            let s = self.pending
            self.pending = nil
            self.scheduled = false
            self.lock.unlock()
            guard let s else { return }
            MainActor.assumeIsolated { self.session?.show(s) }
            IOSurfaceDecrementUseCount(s.surface)
        }
    }
}

/// Where a guest's inputs are and how it runs
struct GuestConfiguration: Equatable, Sendable {
    /// The kernel package (libvan_kernel.dylib, VanKernel.framework's binary)
    var kernel: URL
    /// libvan_gfx.dylib
    var gfx: URL
    /// The prepared instance (boot.json)
    var instance: URL
    /// console.log, logcat.log, runtime.log, kernel.log (the runtime's),
    /// session.log (this session's)
    var logs: URL
    /// What the log bundle names as the image
    var image: String
    /// vCPUs; 0: the runtime's default (4 where the host has at least 4 cores, else 1)
    var vcpus: UInt64 = 0
    /// Guest RAM; 0: boot.json's, on iOS capped under the memory limit
    var ramMiB: UInt64 = 0
    /// The adb forward's port on 127.0.0.1; 0: a free port
    var adbPort: UInt32 = 0
    /// Seconds between readbacks of the screen into <logs>/screen.png while
    /// the guest runs; 0: none
    var readbackPeriod: Double = 0
    /// The host's peripherals this start may offer (the instance's switches)
    var peripherals = GuestPeripheralSwitches()
    /// The guest's keyboard at the start (the app gives the instance's,
    /// AppModel.keyboard(for:); nil: none, van/vm.h's
    /// VAN_VM_KEYBOARD_DEFAULT, the guest's setting left as it is)
    var keyboard: GuestKeyboardChoice?
    /// Where the guest's outgoing calls go at the start (the app gives the
    /// instance's, AppModel.outgoingCalls(for:))
    var outgoingCalls = GuestOutgoingCalls.appDefault
    /// WebGPU in the guest's web views (GuestWebViews): true off (the
    /// runtime writes WebView's command-line file where it has an effect),
    /// false as WebView has it (the runtime removes its file), nil not
    /// chosen (the file left as it is: the macOS viewer); the guest is made
    /// with it (its option line)
    var webGPUOffInWebViews: Bool?
    /// Native code (GuestNativeCode.swift): each start's, changed at once
    /// with setNativeCode(); off by default
    var nativeCode = GuestNativeCodeChoice()

    /// The kernel package and the renderer embedded in this application,
    /// nil when it has none
    static func bundledRuntime() -> (kernel: URL, gfx: URL)? {
        guard GuestSession.hasGuest, let dir = Bundle.main.privateFrameworksURL else { return nil }
#if os(macOS)
        let kernel = dir.appendingPathComponent("libvan_kernel.dylib")
#else
        let kernel = dir.appendingPathComponent("VanKernel.framework/VanKernel")
#endif
        let gfx = dir.appendingPathComponent("libvan_gfx.dylib")
        let fm = FileManager.default
        guard fm.fileExists(atPath: kernel.path), fm.fileExists(atPath: gfx.path) else { return nil }
        return (kernel, gfx)
    }
}

/// A guest session's own error: its words in the user's language, and in
/// English for the session log
struct GuestError: LocalizedError {
    let message: String
    let english: String
    init(_ message: String, english: String) {
        self.message = message
        self.english = english
    }
    var errorDescription: String? { message }

    // the readback's (made in every build, so every build's extracted
    // keys have their words, the guest's own code or not)
    static var noDisplay: GuestError {
        GuestError(String(localized: "Android shows no screen yet."), english: "no guest display")
    }
    static var noFrame: GuestError {
        GuestError(String(localized: "Android has drawn no screen yet."), english: "the renderer has no frame to read back")
    }
    static var notEncoded: GuestError {
        GuestError(String(localized: "The screenshot cannot be made."), english: "cannot encode the screen")
    }
    static func notWritten(_ name: String) -> GuestError {
        GuestError(String(localized: "The screenshot cannot be saved."), english: "cannot write \(name)")
    }
    static var noGuest: GuestError {
        GuestError(String(localized: "This build cannot run Android."), english: "this build has no guest")
    }
}

@MainActor
final class GuestSession: ObservableObject {
    enum Phase: Equatable {
        case stopped, starting, booting(run: Int64), running, rebooting, stopping, failed
    }

    /// The build has the in-process guest (module VanVM)
    nonisolated static var hasGuest: Bool {
#if canImport(VanVM)
        true
#else
        false
#endif
    }

    @Published private(set) var phase: Phase = .stopped {
        didSet {
            holdActivity(isActive)
            updateAdbNetwork()
            pause.setGuestRuns(canPause)
            restartIfStopped()
        }
    }
    /// What the session does, as values (GuestStatus: the UI words it in
    /// the user's language, the session log in English)
    @Published private(set) var status: GuestStatus = .notStarted
    /// The guest is paused (the app in the background: GuestPause.swift)
    @Published private(set) var paused = false
    @Published private(set) var frames: UInt64 = 0
    /// A frame of the last start's runs was shown (the guest screen shows
    /// the state over the display until then; `frames` counts on over the
    /// starts of a guest)
    @Published private(set) var presentedSinceStart = false
    @Published private(set) var renderer = ""
    /// vCPUs of the guest's runs (van_vm_info), 0 before the first
    @Published private(set) var vcpus = 0
    /// Seconds from the start to the guest's boot completion (this process's clock)
    @Published private(set) var bootSeconds: Double?
    /// The configuration of the last start
    @Published private(set) var configuration: GuestConfiguration?
    /// What the guest's runs get of the host's peripherals (the last start's)
    @Published private(set) var peripheralPlan: GuestPeripheralPlan?
    /// The guest's vibrations the haptics played since the last start
    @Published private(set) var vibrations = 0
    /// The guest's keyboard: the start's, then each change (setKeyboard());
    /// nil for a start without one (the macOS viewer's: the runtime leaves
    /// the guest's setting alone); the app's starts always give one
    @Published private(set) var keyboard: GuestKeyboardChoice?
    /// Where the guest's outgoing calls go: the start's, then each change
    /// (setOutgoingCalls())
    @Published private(set) var outgoingCalls = GuestOutgoingCalls.appDefault
    /// The call handed to the iPhone, as the in-call state line shows it
    /// (GuestCallBridge); nil without one
    @Published private(set) var callStatus: GuestCallStatus?
    /// Seconds of the guest's sound the speaker played since the last
    /// start (its frames that were not silent; updated each second while
    /// the guest runs)
    @Published private(set) var soundSeconds: Double = 0
    private var soundBase: Double = 0
    private var soundWatch: Task<Void, Never>?
    /// The notification helper's state in the running Android (its
    /// van_vm_notification STATE), .none without one
    @Published private(set) var notificationsLink = GuestNotificationsLink.none
    @Published private(set) var notificationsDetail = ""
    /// Native code's status (van_vm_native_get_status()) while a guest is
    /// made, read every 2 s; nil without one
    @Published private(set) var nativeStatus: GuestNativeStatus?
    /// Native code from now on: the last start's, then each change
    private(set) var nativeCode = GuestNativeCodeChoice()
    private var nativeWatch: Task<Void, Never>?
    private var nativeLogged: GuestNativeStatus?
    /// The host's peripherals (README.md, Host bridges)
    let bridges: GuestBridges
    /// The guest's files (GuestStorage.swift): the guest's while it is made
    let files = GuestFilesProxy()
    /// ADB over the network (GuestAdbNetwork)
    let adbNetwork = GuestAdbNetwork()
    /// The guest's pause in the background (GuestPause.swift)
    let pause: GuestPauseController
    /// The renderer's GPU gate, closed while the app is not active
    /// (GuestGpuGate.swift)
    let gpu: GuestGpuGate

    /// The display; one attached is shown the last frame at once (the guest
    /// screen opened again while the guest posts nothing)
    weak var display: (any GuestFrameSink)? {
        didSet {
            if display !== oldValue { redisplay() }
        }
    }
    let box: CallbackBox
    private var vm: VMHandle?
    private var vmConfiguration: GuestConfiguration?
#if canImport(VanVM)
    private var sink: VMPeripheralSink?
    private var pauser: VMPauser?
    private var gpuPauser: VMGpuPauser?
#endif
    // a start's instance is being prepared (no boot yet), and a stop was
    // asked for meanwhile
    private var preparing = false
    private var stopWhilePreparing = false
    // a restart's start, once the guest stopped (restart())
    private var restartStart: (@MainActor () -> Void)?
    // input off the main thread: touches, and keys and text in order (a
    // paste waits for the guest)
    private let input = GuestInputLanes()
    private var displaySize = CGSize(width: 720, height: 1280)
    // what the guest screen reported last (guestScreen(shown:phase:))
    private var screenShown = false
    private var screenPhase = GuestAppPhase.background
    // the guest screen is up (whatever is over it): Android's screen shows
    // while it is and the app is active (no notification copies then)
    private var screenUp = false
    // a tap of one of Android's notifications not passed yet (its channel
    // not up yet): retried until it is, for a while
    private var pendingOpen: (key: String, until: Date)?
    private var openRetry: Task<Void, Never>?
    private var startedAt: Date?
    private var framesShown = 0
    // frames reach the display only in the foreground. The last frame that
    // came stays in use until a newer one comes or the guest stops, for a
    // display attached later and for the return from the background (whether
    // the display was shown it); and a clear asked for in the background
    private var foreground = true
    private var last: SendableSurface?
    private var lastShown = true
    private var clearHeld = false
    private var framesHeld = 0
    private var readback: Task<Void, Never>?
#if os(macOS)
    private var lastPasteboardChange = NSPasteboard.general.changeCount
    // while a guest runs: no App Nap (its vCPU and device threads would be
    // throttled while the window is hidden)
    private var activity: NSObjectProtocol?
#endif

    var guestSize: CGSize { displaySize }
    var isActive: Bool { phase != .stopped && phase != .failed }
    var isBooting: Bool {
        if case .booting = phase { return true }
        return false
    }

    init(pause: GuestPauseController = GuestPauseController(), gpu: GuestGpuGate = GuestGpuGate()) {
        let bridges = GuestBridges()
        self.bridges = bridges
        self.pause = pause
        self.gpu = gpu
        box = CallbackBox(bridges: bridges)
        box.session = self
        pause.onLog = { [weak self] line in self?.log(line) }
        gpu.onLog = { [weak self] line in self?.log(line) }
        // iOS: the gate follows UIKit's notifications, the background's
        // handler waiting for its close
        gpu.observe()
        pause.onChange = { [weak self] on in
            guard let self else { return }
            self.paused = on
            self.updateAdbNetwork()
        }
        bridges.haptics.onPlay = { [weak self] n in self?.vibrations = n }
        bridges.haptics.onLog = { [weak self] line in self?.log(line) }
        bridges.fingerprint.onLog = { [weak self] line in self?.log(line) }
        bridges.calls.onLog = { [weak self] line in self?.log(line) }
        bridges.calls.onStatus = { [weak self] status in self?.callStatus = status }
        adbNetwork.onLog = { [weak self] line in self?.log(line) }
        adbNetwork.onQuestion = { [weak self] _ in self?.reportPresence() }
        bridges.notifications.onLog = { [weak self] line in self?.log(line) }
        bridges.notifications.onLink = { [weak self] link, detail in
            self?.notificationsLink = link
            self?.notificationsDetail = detail
            if link == .connected { self?.retryOpen() }
        }
#if os(iOS)
        let center = GuestSystemNotificationCenter()
        center.onLog = { [weak self] line in self?.log(line) }
        bridges.notifications.center = center
#endif
    }

    // ---- lifecycle ----

    /// The guest's run can be paused: made, and its kernel booting or
    /// running (between the runs of a reboot the pause asks again)
    private var canPause: Bool {
        guard vmMade else { return false }
        switch phase {
        case .booting, .running, .rebooting: return true
        default: return false
        }
    }

    /// A guest is made (van_vm_create())
    private var vmMade: Bool {
#if canImport(VanVM)
        vm != nil
#else
        false
#endif
    }

    /// ADB over the network listens while Android runs and is not paused
    /// (and the app is in the foreground: GuestAdbNetwork)
    private func updateAdbNetwork() {
        adbNetwork.setRunning(phase == .running && !paused)
    }

    /// The app's scene phase: the frames and the host bridges follow the
    /// foreground (setForeground(); an inactive scene is still in the
    /// foreground: its frames are presented with the app's own command
    /// queue, not the renderer's), and the guest pauses 2 s into the
    /// background and resumes when the app is active again (GuestPause).
    /// The renderer's GPU gate follows UIKit's own notifications
    /// (GuestGpuGate.observe()).
    func scenePhase(_ phase: GuestAppPhase) {
        setForeground(phase != .background)
        pause.phaseChanged(phase)
    }

    private func holdActivity(_ on: Bool) {
#if os(macOS)
        if on, activity == nil {
            activity = ProcessInfo.processInfo.beginActivity(
                options: [.userInitiatedAllowingIdleSystemSleep, .latencyCritical], reason: "An Android guest runs")  // i18n-verbatim: macOS's activity reason
        } else if !on, let a = activity {
            ProcessInfo.processInfo.endActivity(a)
            activity = nil
        }
#else
        // the device stays awake while a guest runs (a locked device
        // suspends the application and the guest with it)
        UIApplication.shared.isIdleTimerDisabled = on
#endif
    }

    /// Prepares the instance (`prepare`, off the main actor) and boots it;
    /// a stop asked for while it is prepared ends the start there
    func start(_ config: GuestConfiguration, prepare: @escaping @Sendable () async throws -> Void) {
        guard !isActive else { return }
        configuration = config
        keyboard = config.keyboard
        outgoingCalls = config.outgoingCalls
        nativeCode = config.nativeCode
        bootSeconds = nil
        presentedSinceStart = false
        vibrations = 0
        soundBase = bridges.audio.soundSeconds
        soundSeconds = 0
        phase = .starting
        status = .preparing
        preparing = true
        stopWhilePreparing = false
        Task {
            do {
                try FileManager.default.createDirectory(at: config.instance, withIntermediateDirectories: true)
                try FileManager.default.createDirectory(at: config.logs, withIntermediateDirectories: true)
                // a fresh session log for every start
                try Data().write(to: config.logs.appendingPathComponent("session.log"))
                log("start: image \(config.image), vCPUs \(config.vcpus == 0 ? "default" : String(config.vcpus)), "
                    + Self.thermal())
                try await prepare()
                log("prepared \(config.instance.lastPathComponent)")
                // the permissions before the boot (the guest lists its
                // cameras and sensors once per boot); a build without the
                // guest asks for nothing
                var plan = GuestPeripheralPlan()
                if Self.hasGuest, !stopWhilePreparing {
                    status = .settlingPeripherals
                    plan = await bridges.settle(config.peripherals)
                }
                if endIfStopped() { return }
                boot(config, plan)
            } catch {
                if endIfStopped() { return }
                fail(Self.prepareFailure(error))
            }
        }
    }

    /// The prepare is over: true when a stop asked for meanwhile ended the
    /// start (stopped, no boot)
    private func endIfStopped() -> Bool {
        preparing = false
        guard stopWhilePreparing else { return false }
        stopWhilePreparing = false
        phase = .stopped
        status = .stopped
        log("stopped before the boot")
        return true
    }

    private func boot(_ config: GuestConfiguration, _ plan: GuestPeripheralPlan) {
#if canImport(VanVM)
        // a guest made with other inputs is made anew (the host's
        // peripherals are each start's own)
        if vm != nil, vmConfiguration.map(Self.madeWith) != Self.madeWith(config) {
            destroyGuest()
        }
        var error = [CChar](repeating: 0, count: 512)
        if vm == nil {
            var cb = van_vm_callbacks()
            cb.size = UInt64(MemoryLayout<van_vm_callbacks>.size)
            cb.opaque = Unmanaged.passUnretained(box).toOpaque()
            cb.state = { opaque, state, detail in
                Unmanaged<CallbackBox>.fromOpaque(opaque!).takeUnretainedValue().state(state, detail)
            }
            cb.frame = { opaque, frame in
                guard let frame, let ptr = frame.pointee.surface else { return }
                let box = Unmanaged<CallbackBox>.fromOpaque(opaque!).takeUnretainedValue()
                let surface = Unmanaged<IOSurfaceRef>.fromOpaque(ptr).takeUnretainedValue()
                box.frame(SendableSurface(surface: surface, width: Int(frame.pointee.width),
                                          height: Int(frame.pointee.height), number: frame.pointee.frame_number))
            }
            cb.clipboard = { opaque, utf8, len in
                let box = Unmanaged<CallbackBox>.fromOpaque(opaque!).takeUnretainedValue()
                let text = utf8.map { String(decoding: UnsafeRawBufferPointer(start: $0, count: len), as: UTF8.self) } ?? ""
                DispatchQueue.main.async { MainActor.assumeIsolated { box.session?.guestCopied(text) } }
            }
            let rc = config.kernel.path.withCString { k in
                config.instance.path.withCString { i in
                    config.logs.path.withCString { l in
                        config.gfx.path.withCString { g in
                            var o = van_vm_options()
                            o.size = UInt64(MemoryLayout<van_vm_options>.size)
                            o.kernel = k
                            o.instance = i
                            o.logs = l
                            o.gfx = g
                            o.vcpus = config.vcpus
                            o.ram_mib = config.ramMiB
                            o.adb_port = config.adbPort
                            // the runtime's option lines, copied by van_vm_create()
                            let lines = GuestWebViews.optionLines(webGPUOff: config.webGPUOffInWebViews)
                                .map { strdup($0) }
                            defer { lines.forEach { free($0) } }
                            let options: [UnsafePointer<CChar>?] = lines.map { UnsafePointer($0) } + [nil]
                            return options.withUnsafeBufferPointer { list in
                                o.options = list.baseAddress
                                var out: OpaquePointer?
                                let rc = van_vm_create(&o, &cb, &out, &error, error.count)
                                if rc == 0, let out { self.vm = VMHandle(pointer: out) }
                                return rc
                            }
                        }
                    }
                }
            }
            if rc != 0 {
                fail(GuestFailure(runtime: Self.text(error)))
                return
            }
            vmConfiguration = config
            if let vm {
                files.target = VMFileService(vm.pointer)
                let p = VMPauser(vm.pointer)
                pauser = p
                pause.attach(p)
                let g = VMGpuPauser(vm.pointer)
                gpuPauser = g
                gpu.attach(g)
            }
            adbNetwork.attach(vm)
        }
        guard let vm else { return }
        // the host's peripherals of this start's runs, and their pushes;
        // the guest's vibrations play until the runs end (runEnded)
        bridges.begin(plan)
        bridges.haptics.begin(playing: plan.vibration)
        bridges.fingerprint.begin(enabled: plan.fingerprintRequests)
        // the plan has them only with iOS's permission (settle())
        bridges.notifications.setAuthorized(plan.notifications)
        // the keyboard as it is now (a change while the instance was
        // prepared included)
        var host = bridges.makeHost(plan, keyboard: keyboard, outgoingCalls: outgoingCalls)
        if van_vm_set_host(vm.pointer, &host, &error, error.count) != 0 {
            fail(GuestFailure(peripherals: Self.text(error)))
            return
        }
        if sink == nil {
            let s = VMPeripheralSink(vm.pointer)
            sink = s
            bridges.sink = s
        }
        bridges.battery.start()
        peripheralPlan = plan
        log("host peripherals: \(plan.summary)" + (plan.notes.isEmpty ? "" : "; " + plan.notes.joined(separator: "; ")))
        log("keyboard: " + (keyboard?.logName ?? "the iOS keyboard, not chosen (the guest's setting left as it is)"))  // i18n-verbatim: the session log
        log("calls: outgoing \(outgoingCalls.logName); emergency numbers with the iPhone")
        log(GuestWebViews.logLine(webGPUOff: config.webGPUOffInWebViews))
        // native code as it is now (its packs load before the first run)
        var native = GuestNativeStatus.config(nativeCode)
        if van_vm_native_configure(vm.pointer, &native) != 0 {
            log("native code: the runtime refused \(nativeCode.logText)")
        }
        log("native code: \(nativeCode.logText), signer: \(bridges.native.signer == nil ? "none" : "the app's identity")")  // i18n-verbatim: the session log
        watchNativeCode()
        startedAt = Date()
        if van_vm_start(vm.pointer, &error, error.count) != 0 {
            fail(GuestFailure(runtime: Self.text(error)))
        }
#else
        _ = plan
        fail(GuestFailure(.noGuest))
#endif
    }

    /// What a guest is made with: the configuration without the host's
    /// peripherals and the keyboard (each start's own)
    private static func madeWith(_ config: GuestConfiguration) -> GuestConfiguration {
        var c = config
        c.peripherals = GuestPeripheralSwitches()
        c.keyboard = nil
        c.outgoingCalls = .appDefault
        c.nativeCode = GuestNativeCodeChoice()
        return c
    }

    /// The guest's keyboard from now on: the guest made (its run in
    /// progress, at once, and the later runs of its start) gets it through
    /// the bridges' sink (van_vm_set_keyboard(): the runtime reads and
    /// writes the guest's setting on a thread of its own); before the
    /// boot, the boot takes it. A choice equal to the current one does
    /// nothing.
    func setKeyboard(_ choice: GuestKeyboardChoice) {
        guard choice != keyboard else { return }
        keyboard = choice
        log("keyboard: \(choice.logName)")
        bridges.sink?.keyboard(choice)
    }

    /// Where the guest's outgoing calls go from now on: the guest made gets
    /// it through the bridges' sink (van_vm_modem_set_outgoing_calls(): its
    /// run in progress at once, and the later runs of its start); before
    /// the boot, the boot takes it
    func setOutgoingCalls(_ choice: GuestOutgoingCalls) {
        guard choice != outgoingCalls else { return }
        outgoingCalls = choice
        log("calls: outgoing \(choice.logName)")
        bridges.sink?.outgoingCalls(choice)
    }

    /// A simulated incoming call from `number` ("": an unknown caller; else
    /// '+' and up to 20 digits, spaces and dashes left out): false when the
    /// run's modem cannot take it (Android does not run, the virtual SIM is
    /// off or not registered, another call rings or is being set up, 7
    /// calls, a bad number)
    @discardableResult
    func simulateIncomingCall(_ number: String) -> Bool {
        let n = GuestSession.dialable(number)
        guard phase == .running, let n, let sink = bridges.sink else {
            log("calls: a simulated incoming call not made (Android not running, or a bad number)")
            return false
        }
        let ok = sink.incomingCall(n)
        log("calls: a simulated incoming call " + (ok ? "offered"
            : "refused (no virtual SIM registered, a call rings or is being set up, or 7 calls)"))  // i18n-verbatim: the session log
        return ok
    }

    /// A number as the modem takes it: spaces, dashes, dots and brackets
    /// left out; '+' first and up to 20 digits, or empty; nil otherwise
    nonisolated static func dialable(_ number: String) -> String? {
        let kept = number.filter { !" -.()\u{00A0}".contains($0) }
        let digits = kept.hasPrefix("+") ? kept.dropFirst() : Substring(kept)
        if kept.hasPrefix("+"), digits.isEmpty { return nil }
        guard digits.count <= 20, digits.allSatisfy({ $0.isASCII && $0.isNumber }) else { return nil }
        return kept
    }

#if canImport(VanVM)
    /// Frees the guest: the bridges' pushes end and their audio stops first
    private func destroyGuest() {
        guard let handle = vm else { return }
        bridges.sink = nil
        bridges.stopAll()
        bridges.haptics.end()
        bridges.fingerprint.end()
        bridges.calls.end()
        bridges.audio.stopAllNow()
        sink?.invalidate()
        sink = nil
        (files.target as? VMFileService)?.invalidate()
        files.target = GuestFilesUnavailable()
        adbNetwork.attach(nil)
        // a pause or resume in progress ends first; none starts after
        pauser?.invalidate()
        pauser = nil
        pause.attach(nil)
        gpuPauser?.invalidate()
        gpuPauser = nil
        gpu.attach(nil)
        nativeWatch?.cancel()
        nativeWatch = nil
        nativeStatus = nil
        nativeLogged = nil
        van_vm_destroy(handle.pointer)
        vm = nil
    }
#endif

    // ---- native code (GuestNativeCode.swift; runtime/README.md, Native code) ----

    /// Native code's signing identity from the next pack on (van_vm_host
    /// version 9: a start takes the callbacks when there is a signer)
    var nativeSigner: (any GuestNativeSigner)? {
        get { bridges.native.signer }
        set { bridges.native.signer = newValue }
    }

    /// Native code from now on: the guest made gets it at once (on during
    /// a run loads its packs and starts its profile; off stops profiling
    /// and generation, the code loaded stays until the run ends); before
    /// the boot, the boot takes it
    func setNativeCode(_ choice: GuestNativeCodeChoice) {
        guard choice != nativeCode else { return }
        nativeCode = choice
#if canImport(VanVM)
        if let vm {
            var c = GuestNativeStatus.config(choice)
            let ok = van_vm_native_configure(vm.pointer, &c) == 0
            log("native code: \(choice.logText)" + (ok ? "" : " refused by the runtime"))  // i18n-verbatim: the session log
            refreshNativeStatus()
        }
#endif
    }

    /// Generates native code now from the run's profile (in the
    /// background; the status follows it); the runtime's reason when it
    /// cannot (no run, off), nil when it started
    func generateNativeCode() -> String? {
#if canImport(VanVM)
        guard let vm else { return "no guest" }  // i18n-verbatim: the runtime's own words
        var error = [CChar](repeating: 0, count: 512)
        let rc = van_vm_native_generate(vm.pointer, &error, error.count)
        let why = rc == 0 ? nil : Self.text(error)
        log("native code: generate now" + (why.map { ": refused: \($0)" } ?? ""))  // i18n-verbatim: the session log
        refreshNativeStatus()
        return why
#else
        return "no guest"  // i18n-verbatim: the runtime's own words
#endif
    }

    /// Deletes the guest's instance's native code (every image's; the
    /// run's units unregistered). False when there is no guest made: the
    /// caller deletes the directory itself
    @discardableResult
    func forgetNativeCode() -> Bool {
#if canImport(VanVM)
        guard let vm else { return false }
        var error = [CChar](repeating: 0, count: 512)
        let rc = van_vm_native_forget(vm.pointer, &error, error.count)
        log("native code: forgotten" + (rc == 0 ? "" : ": \(Self.text(error))"))  // i18n-verbatim: the session log
        refreshNativeStatus()
        return true
#else
        return false
#endif
    }

    /// Reads the status now (the screen's refresh)
    func refreshNativeStatus() {
#if canImport(VanVM)
        guard let vm else {
            nativeStatus = nil
            return
        }
        var s = GuestNativeStatus.request()
        guard van_vm_native_get_status(vm.pointer, &s) == 0 else { return }
        let status = GuestNativeStatus(s)
        if status != nativeStatus { nativeStatus = status }
        // the session log: each change of what it has or what went wrong
        if nativeLogged?.logKey != status.logKey {
            nativeLogged = status
            log(status.logText)
        }
#endif
    }

    /// The status read every 2 s while the guest is made
    private func watchNativeCode() {
        guard nativeWatch == nil else { return }
        nativeWatch = Task { [weak self] in
            while !Task.isCancelled, let session = self {
                session.refreshNativeStatus()
                try? await Task.sleep(nanoseconds: 2_000_000_000)
            }
        }
    }

    /// Stops the guest; a restart asked for before (restart()) is cancelled:
    /// the guest stays stopped
    func stop() {
        if restartStart != nil {
            restartStart = nil
            log("restart cancelled")
        }
        requestStop()
    }

    private func requestStop() {
        guard isActive else { return }
        if preparing {
            // no boot yet: the start ends once the prepare is over
            stopWhilePreparing = true
            phase = .stopping
            status = .stopping
            log("stop asked while the instance is prepared")
            return
        }
        guard let handle = vm else { return }
        phase = .stopping
        status = .stopping
        log("stop asked")
#if canImport(VanVM)
        Task.detached {
            _ = van_vm_stop(handle.pointer, 30000)
        }
#else
        _ = handle
#endif
    }

    /// Restarts the guest: an active one is stopped and, once it is stopped,
    /// `start` runs (the caller's start with the current settings: a new
    /// display applies); a stopped or failed one starts at once. The session
    /// holds the start, so the restart goes on when the guest screen closes
    /// meanwhile; a stop that ends in a failure drops it (the failure shows),
    /// a Stop meanwhile (stop()) cancels it, and a newer restart's start
    /// replaces it.
    func restart(_ start: @escaping @MainActor () -> Void) {
        guard isActive else {
            restartStart = nil
            start()
            return
        }
        restartStart = start
        log("restart asked")
        requestStop()
    }

    /// The restart's start, once the guest stopped (after the phase's change
    /// is published: it starts the next one); a failure drops it
    private func restartIfStopped() {
        if phase == .failed { restartStart = nil }
        guard phase == .stopped, let start = restartStart else { return }
        restartStart = nil
        Task { @MainActor in start() }
    }

    /// The process ends: the guest stops (up to 30 s) and is freed
    func shutdown() {
#if canImport(VanVM)
        destroyGuest()
#else
        vm = nil
#endif
    }

    /// A NUL-terminated C string in a buffer
    private static func text(_ buffer: [CChar]) -> String {
        String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    /// The guest cannot start (the caller's reason)
    func fail(_ failure: GuestFailure) {
        phase = .failed
        status = .failed(failure)
        log("failed: \(failure.logText)")
    }

    /// A prepare's error as the failure: the app's own as it is, else the
    /// prepare's message (in the user's language) under the app's title,
    /// with its English words (GuestPrepareError) in the session log
    nonisolated static func prepareFailure(_ error: Error) -> GuestFailure {
        if let failure = error as? GuestFailure { return failure }
        let shown = error.localizedDescription
        return GuestFailure(.prepare, (error as? GuestPrepareError)?.english ?? shown, shown: shown)
    }

    fileprivate func stateChanged(_ state: Int32, _ value: Int64) {
#if canImport(VanVM)
        switch Int(state) {
        case Int(VAN_VM_STARTING.rawValue): phase = .starting; status = .loadingKernel
        case Int(VAN_VM_BOOTING.rawValue): phase = .booting(run: value); status = .booting(run: value)
        case Int(VAN_VM_RUNNING.rawValue): phase = .running; status = .running
        case Int(VAN_VM_REBOOTING.rawValue):
            // what the guest turned on is off already (CallbackBox.state();
            // vm.h: a run's end may come without the runtime's offs); the
            // haptics stay open for the next run
            phase = .rebooting
            status = .rebooting
        case Int(VAN_VM_STOPPING.rawValue): phase = .stopping; status = .stopping
        case Int(VAN_VM_FAILED.rawValue):
            phase = .failed
            status = .failed(GuestFailure(runtime: info()?.error ?? ""))
            keep(nil)
            runEnded()
        default:
            phase = .stopped
            status = value == 257 ? .stopped : .halted(status: value)
            clearDisplay()
            runEnded()
        }
#endif
        let i = info()
        if let i {
            renderer = i.renderer
            vcpus = i.vcpus
            displaySize = CGSize(width: max(1, i.width), height: max(1, i.height))
        }
        framesShown = 0
        var line = "state \(status.logText)"  // i18n-verbatim: the session log
        if let startedAt { line += String(format: " at %.1f s", Date().timeIntervalSince(startedAt)) }
        if let i, phase != .stopped, phase != .failed {
            line += ", vCPUs \(i.vcpusStarted)/\(i.vcpus), adb 127.0.0.1:\(i.adbPort)"  // i18n-verbatim: the session log
        }
        log(line)
        if phase == .running, bootSeconds == nil, let startedAt {
            bootSeconds = Date().timeIntervalSince(startedAt)
            log(String(format: "boot completed in %.1f s (from the start); %@, %@", bootSeconds ?? 0, Self.memory(),  // i18n-verbatim: the session log
                       Self.thermal()))
            Task { [weak self] in
                try? await Task.sleep(nanoseconds: 60_000_000_000)
                guard let self, self.phase == .running else { return }
                self.log("60 s after the boot completed: \(Self.memory()), \(Self.thermal())")
            }
            startReadback()
        }
        if phase == .running, soundWatch == nil {
            soundWatch = Task { [weak self] in
                while !Task.isCancelled {
                    try? await Task.sleep(nanoseconds: 1_000_000_000)
                    guard let self else { return }
                    let s = self.bridges.audio.soundSeconds - self.soundBase
                    if abs(s - self.soundSeconds) >= 0.05 { self.soundSeconds = s }
                }
            }
        }
        if phase != .running {
            readback?.cancel()
            readback = nil
            soundWatch?.cancel()
            soundWatch = nil
        }
    }

    /// The guest's runs ended: the host's peripherals are all off (the
    /// runtime turned off what it could; the rest counts as off as well)
    private func runEnded() {
        for line in bridges.statusLines { log("at the end: \(line)") }
        log("at the end: \(bridges.haptics.status)")
        bridges.stopAll()
        bridges.haptics.end()
        bridges.fingerprint.end()
        bridges.calls.end()
        bridges.notifications.endRun()
        openRetry?.cancel()
        openRetry = nil
        pendingOpen = nil
    }

    /// The guest screen is up with no sheet or alert of its own over it
    /// (screen), and the application's phase: where Face ID automatically
    /// may ask (GuestFingerprintAuto)
    func guestScreen(shown screen: Bool, phase: GuestAppPhase) {
        screenShown = screen
        screenPhase = phase
        reportPresence()
        reportVisible()
    }

    /// The guest screen appeared (true) or went away: Android's screen
    /// shows while it is up and the app is active, whatever sheet is over it
    func guestScreen(up: Bool) {
        screenUp = up
        reportVisible()
    }

    private func reportVisible() {
        bridges.notifications.setVisible(screenUp && screenPhase == .active)
    }

    /// Android's notifications to iOS from now on (the Device features
    /// switch, applied at once; iOS's permission asked by the caller): the
    /// running Android installs and allows its helper, or removes it
    func setNotifications(_ on: Bool, authorized: Bool) {
        bridges.notifications.setAuthorized(authorized)
        guard isActive, var plan = peripheralPlan else { return }
        let want = on && authorized && GuestBridges.notificationsOffered
        guard plan.notifications != want else { return }
        plan.notifications = want
        peripheralPlan = plan
        log("notifications: \(want ? "on" : "off") (the switch, at once)")
        bridges.sink?.notifications(want)
    }

    /// A tap of the copy of Android's notification key in iOS's
    /// Notification Centre (the app's delegate, GuestNotificationTaps): to
    /// the running Android, which fires its content intent; retried for
    /// 30 s while the helper's channel comes up (Android resuming)
    func openNotification(_ key: String) {
        guard isActive else {
            log("notifications: a tap without Android running: nothing to open")
            return
        }
        pendingOpen = (key, Date().addingTimeInterval(30))
        retryOpen()
    }

    private func retryOpen() {
        guard let p = pendingOpen else { return }
        if bridges.sink?.notificationOpen(p.key) == true {
            log("notifications: tap passed to Android")
            pendingOpen = nil
            openRetry?.cancel()
            openRetry = nil
            return
        }
        if Date() >= p.until {
            log("notifications: the tap did not reach Android within 30 s")
            pendingOpen = nil
            return
        }
        guard openRetry == nil else { return }
        openRetry = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                guard let self, self.pendingOpen != nil else { return }
                self.openRetry = nil
                self.retryOpen()
                return
            }
        }
    }

    /// The screen counts as covered while ADB over the network asks too:
    /// UIKit presents its approval prompt over the guest screen, which does
    /// not see it (no Face ID over a question waiting for its answer)
    private func reportPresence() {
        bridges.fingerprint.presence(screen: screenShown && adbNetwork.request == nil, phase: screenPhase)
    }

    struct Info {
        var renderer: String
        var error: String
        var width: Int
        var height: Int
        var vcpus: Int
        var vcpusStarted: Int
        var adbPort: Int
    }

    func info() -> Info? {
#if canImport(VanVM)
        guard let vm else { return nil }
        var i = van_vm_info()
        i.size = UInt64(MemoryLayout<van_vm_info>.size)
        guard van_vm_get_info(vm.pointer, &i) == 0 else { return nil }
        let renderer = withUnsafeBytes(of: i.renderer) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
        let error = withUnsafeBytes(of: i.error) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
        return Info(renderer: renderer, error: error, width: Int(i.display_width), height: Int(i.display_height),
                    vcpus: Int(i.vcpus), vcpusStarted: Int(i.vcpus_started), adbPort: Int(i.adb_port))
#else
        return nil
#endif
    }

    // ---- the session log ----

    /// A line in <logs>/session.log and on standard error (an application
    /// started from a terminal, or by devicectl with --console, shows them)
    func log(_ line: String) {
        let stamp = ISO8601DateFormatter.string(from: Date(), timeZone: .current,
                                                formatOptions: [.withInternetDateTime, .withFractionalSeconds])
        let text = "\(stamp) \(line)\n"
        FileHandle.standardError.write(Data("guest: \(line)\n".utf8))
        guard let logs = configuration?.logs else { return }
        let url = logs.appendingPathComponent("session.log")
        if let h = try? FileHandle(forWritingTo: url) {
            h.seekToEndOfFile()
            h.write(Data(text.utf8))
            try? h.close()
        } else {
            try? Data(text.utf8).write(to: url)
        }
    }

    /// The process's footprint, the highest it has been (the kernel's
    /// ledger, since the process started) and, on an iPhone, what it may
    /// still use (the Simulator's processes have no such limit)
    nonisolated static func memory() -> String {
        var info = task_vm_info_data_t()
        var count = mach_msg_type_number_t(MemoryLayout<task_vm_info_data_t>.size / MemoryLayout<natural_t>.size)
        let kr = withUnsafeMutablePointer(to: &info) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                task_info(mach_task_self_, task_flavor_t(TASK_VM_INFO), $0, &count)
            }
        }
        var text = kr == KERN_SUCCESS
            ? "footprint \(info.phys_footprint >> 20) MiB, peak \(info.ledger_phys_footprint_peak >> 20) MiB"  // i18n-verbatim: the session log
            : "footprint unknown"  // i18n-verbatim: the session log
#if os(iOS) && !targetEnvironment(simulator)
        text += ", available \(os_proc_available_memory() >> 20) MiB"  // i18n-verbatim: the session log
#endif
        return text
    }

    /// The device's thermal state (ProcessInfo), as the session log says it
    nonisolated static func thermal() -> String {
        "thermal \(thermalName(ProcessInfo.processInfo.thermalState))"
    }

    nonisolated static func thermalName(_ state: ProcessInfo.ThermalState) -> String {
        switch state {
        case .nominal: "nominal"
        case .fair: "fair"
        case .serious: "serious"
        case .critical: "critical"
        @unknown default: "unknown"
        }
    }

    // ---- frames: only when the guest posted one ----

    /// The app went to the background (false) or came back: no frame
    /// reaches the display (its GPU work) in the background; the last frame
    /// posted meanwhile is shown on return (or the display cleared, when
    /// the guest stopped meanwhile)
    func setForeground(_ on: Bool) {
        guard on != foreground else { return }
        foreground = on
        // the host's sources pause in the background (the camera, motion,
        // location, audio) and come back with what the guest has on; a
        // vibration stops, and none plays there
        bridges.setForeground(on)
        bridges.haptics.setForeground(on)
        // iOS suspends a background app: its listener stops, and listens
        // again on the return
        adbNetwork.setForeground(on)
        guard on else {
            framesHeld = 0
            return
        }
        if isActive || framesHeld > 0 {
            log("back in the foreground: \(framesHeld) frames came in the background, none presented")
        }
        if clearHeld {
            clearHeld = false
            display?.clear()
        }
        showLast()
    }

    /// The last frame to the display again (it is on screen now)
    func redisplay() {
        lastShown = false
        showLast()
    }

    /// The last frame to the display, unless it was shown it (foreground only)
    private func showLast() {
        guard foreground, !lastShown, let l = last, let display else { return }
        lastShown = true
        display.show(l.surface)
    }

    /// The frame kept as the last one (in use while kept), nil for none
    private func keep(_ s: SendableSurface?) {
        if let s { IOSurfaceIncrementUseCount(s.surface) }
        if let l = last { IOSurfaceDecrementUseCount(l.surface) }
        last = s
        lastShown = false
    }

    private func clearDisplay() {
        keep(nil)
        if foreground { display?.clear() } else { clearHeld = true }
    }

    fileprivate func show(_ s: SendableSurface) {
        frames = s.number
        if !presentedSinceStart { presentedSinceStart = true }
        displaySize = CGSize(width: s.width, height: s.height)
        keep(s)
        guard foreground, let display else {
            if !foreground {
                framesHeld += 1
                clearHeld = false
            }
            return
        }
        lastShown = true
        display.show(s.surface)
        framesShown += 1
        if framesShown == 1 || framesShown % 1000 == 0 {
            log("frame \(s.number) shown (\(s.width)x\(s.height), \(framesShown) since the last state)")
        }
    }

    // ---- the renderer's readback ----

    /// The last posted frame read back now, as a PNG file
    func saveScreen(to url: URL) throws {
#if canImport(VanVM)
        guard let vm, let i = info(), i.width > 0, i.height > 0 else {
            throw GuestError.noDisplay
        }
        var w: UInt32 = 0, h: UInt32 = 0
        var pixels = [UInt8](repeating: 0, count: i.width * i.height * 4)
        let rc = pixels.withUnsafeMutableBufferPointer {
            van_vm_read_screen(vm.pointer, $0.baseAddress, $0.count, &w, &h)
        }
        guard rc == 0, w > 0, h > 0, Int(w) * Int(h) * 4 <= pixels.count else {
            throw GuestError.noFrame
        }
        let data = Data(pixels.prefix(Int(w) * Int(h) * 4))
        guard let provider = CGDataProvider(data: data as CFData),
              let image = CGImage(width: Int(w), height: Int(h), bitsPerComponent: 8, bitsPerPixel: 32,
                                  bytesPerRow: Int(w) * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                                  provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent),
              let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)
        else { throw GuestError.notEncoded }
        CGImageDestinationAddImage(dest, image, nil)
        guard CGImageDestinationFinalize(dest) else {
            throw GuestError.notWritten(url.lastPathComponent)
        }
#else
        throw GuestError.noGuest
#endif
    }

    private func startReadback() {
        guard let config = configuration, config.readbackPeriod > 0 else { return }
        readback?.cancel()
        let period = UInt64(config.readbackPeriod * 1e9)
        readback = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: period)
                guard let self, !Task.isCancelled, self.phase == .running else { return }
                do {
                    try self.saveScreen(to: config.logs.appendingPathComponent("screen.png"))
                } catch {
                    self.log("readback: \((error as? GuestError)?.english ?? error.localizedDescription)")
                }
            }
        }
    }

    // ---- input ----

    func touch(_ fingers: [GuestFinger]) {
#if canImport(VanVM)
        guard let vm, phase == .running || isBooting, !fingers.isEmpty else { return }
        let points = fingers.map {
            van_vm_touch_point(id: $0.id, down: $0.down ? 1 : 0, x: Float($0.x), y: Float($0.y), pressure: 0)
        }
        input.touch(fingers) {
            _ = points.withUnsafeBufferPointer { van_vm_touch(vm.pointer, $0.baseAddress, UInt32($0.count)) }
        }
#endif
    }

    func releaseTouches() {
#if canImport(VanVM)
        guard let vm else { return }
        input.release { _ = van_vm_release_touches(vm.pointer) }
#endif
    }

    func key(_ code: UInt16, down: Bool) {
#if canImport(VanVM)
        guard let vm, phase == .running || isBooting else { return }
        input.ordered { _ = van_vm_key(vm.pointer, UInt32(code), down ? 1 : 0) }
#endif
    }

    /// The guest's fingerprint sensor: a finger (id > 0) touches it, 0 lifts it
    func fingerprint(_ finger: Int32) {
#if canImport(VanVM)
        guard let vm, phase == .running else { return }
        _ = van_vm_fingerprint_touch(vm.pointer, finger)
#else
        _ = finger
#endif
    }

    /// A key pressed and released
    func press(_ code: UInt16) {
        key(code, down: true)
        key(code, down: false)
    }

    /// A key held down for `seconds` (Power's long press: the power menu)
    func hold(_ code: UInt16, seconds: Double) {
        key(code, down: true)
        Task { [weak self] in
            try? await Task.sleep(nanoseconds: UInt64(seconds * 1e9))
            self?.key(code, down: false)
        }
    }

    /// Committed text (an input method's): US-layout keys, the rest pasted;
    /// text committed while a paste runs goes out with the text before it
    func text(_ s: String) {
#if canImport(VanVM)
        guard let vm, phase == .running, !s.isEmpty else { return }
        input.text(s) { s in
            let bytes = Array(s.utf8)
            _ = bytes.withUnsafeBufferPointer {
                $0.withMemoryRebound(to: CChar.self) { van_vm_text(vm.pointer, $0.baseAddress, $0.count, 5000) }
            }
        }
#endif
    }

    /// Text into the guest's focused field at once (its clipboard and the paste key)
    func paste(_ s: String) {
#if canImport(VanVM)
        guard let vm, phase == .running, !s.isEmpty else { return }
        input.paste {
            let bytes = Array(s.utf8)
            _ = bytes.withUnsafeBufferPointer {
                $0.withMemoryRebound(to: CChar.self) { van_vm_paste(vm.pointer, $0.baseAddress, $0.count, 5000) }
            }
        }
#endif
    }

    /// The host's clipboard to the guest's
    func setGuestClipboard(_ s: String) {
#if canImport(VanVM)
        guard let vm else { return }
        input.ordered {
            let bytes = Array(s.utf8)
            _ = bytes.withUnsafeBufferPointer {
                $0.withMemoryRebound(to: CChar.self) { van_vm_clipboard_set(vm.pointer, $0.baseAddress, $0.count) }
            }
        }
#endif
    }

    // ---- the clipboard both ways ----

#if os(macOS)
    /// The host's clipboard pasted into the focused field of the guest
    func pasteHostClipboard() {
        guard phase == .running, let s = NSPasteboard.general.string(forType: .string) else { return }
        lastPasteboardChange = NSPasteboard.general.changeCount
        paste(s)
    }

    /// The host's pasteboard, when it changed since we last looked (the
    /// application became active: another application may have copied)
    func syncHostClipboard() {
        let pb = NSPasteboard.general
        guard vm != nil, pb.changeCount != lastPasteboardChange else { return }
        lastPasteboardChange = pb.changeCount
        guard let s = pb.string(forType: .string) else { return }
        setGuestClipboard(s)
    }

    fileprivate func guestCopied(_ text: String) {
        let pb = NSPasteboard.general
        pb.clearContents()
        pb.setString(text, forType: .string)
        lastPasteboardChange = pb.changeCount  // not sent back
    }
#else
    /// The host's clipboard pasted into the focused field of the guest (a
    /// user's tap: iOS asks before an application reads the pasteboard)
    func pasteHostClipboard() {
        guard phase == .running, let s = UIPasteboard.general.string else { return }
        paste(s)
    }

    fileprivate func guestCopied(_ text: String) {
        UIPasteboard.general.string = text
    }
#endif

    // ---- the log bundle ----

    func exportLogs(to url: URL) throws {
        guard let config = configuration else {
            throw GuestError(String(localized: "Android has not run yet: there are no logs."), english: "no guest has run")
        }
        // the bundle's versions.txt (English, as the logs are)
        let renderer = renderer.isEmpty ? "(not started)" : renderer  // i18n-verbatim: the log bundle
        var versions = LogBundle.Versions.current(renderer: renderer, image: config.image)
        if let bootSeconds { versions.extra.append(("boot", String(format: "%.1f s", bootSeconds))) }
        versions.extra.append(("memory", Self.memory()))
        try LogBundle.write(logs: config.logs, bootJSON: config.instance.appendingPathComponent("boot.json"),
                            versions: versions, name: "VirtualAndroidNext-logs", to: url)
    }
}

#if canImport(VanVM)
/// The bridges' pushes to the guest (van/vm.h). Every push but the audio
/// takes a short lock, so none reaches a guest that was freed
/// (invalidate()); the audio threads' pushes (real-time: no lock) end
/// before that, as GuestSession stops the audio first.
final class VMPeripheralSink: GuestPeripheralSink, @unchecked Sendable {
    private let lock = NSLock()
    private var vm: OpaquePointer?
    private let audioVM: OpaquePointer

    init(_ vm: OpaquePointer) {
        self.vm = vm
        audioVM = vm
    }

    func invalidate() {
        lock.lock()
        vm = nil
        lock.unlock()
    }

    func with(_ body: (OpaquePointer) -> Void) {
        lock.lock()
        defer { lock.unlock() }
        if let vm { body(vm) }
    }

    func sensor(_ sensor: GuestSensor, _ values: [Float]) {
        values.withUnsafeBufferPointer { b in
            with { _ = van_vm_sensor_event($0, sensor.rawValue, b.baseAddress, UInt32(b.count)) }
        }
    }

    func location(_ fix: GuestLocationFix) {
        var l = van_vm_location(latitude_deg: fix.latitude, longitude_deg: fix.longitude, altitude_m: fix.altitude,
                                speed_mps: fix.speed, bearing_deg: fix.bearing,
                                horizontal_accuracy_m: fix.horizontalAccuracy)
        with { _ = van_vm_location_update($0, &l) }
    }

    func cameraFrame(index: UInt32, nv21: UnsafeRawBufferPointer, width: UInt32, height: UInt32, timestampNs: Int64) {
        guard let base = nv21.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
        with { _ = van_vm_camera_frame($0, index, base, nv21.count, width, height, timestampNs) }
    }

    func battery(_ state: GuestBattery) {
        var b = van_vm_battery()
        b.size = UInt64(MemoryLayout<van_vm_battery>.size)
        b.percent = state.percent
        b.charging = state.charging ? 1 : 0
        b.ac = state.external ? 1 : 0
        with { _ = van_vm_battery_set($0, &b) }
    }

    func fingerprint(_ finger: Int32) {
        with { _ = van_vm_fingerprint_touch($0, finger) }
    }

    func keyboard(_ choice: GuestKeyboardChoice) {
        with { _ = van_vm_set_keyboard($0, choice.vmValue) }
    }

    func outgoingCalls(_ choice: GuestOutgoingCalls) {
        with { _ = van_vm_modem_set_outgoing_calls($0, choice.vmValue) }
    }

    func incomingCall(_ number: String) -> Bool {
        var ok = false
        with { vm in ok = number.withCString { van_vm_modem_incoming_call(vm, $0) } == 0 }
        return ok
    }

    func handoffState(id: UInt32, _ state: GuestHandoffState) {
        with { _ = van_vm_modem_handoff_state($0, id, state.rawValue) }
    }

    func notifications(_ on: Bool) {
        let mode = on ? VAN_VM_NOTIFICATIONS_ON : VAN_VM_NOTIFICATIONS_OFF
        with { _ = van_vm_set_notifications($0, UInt32(mode.rawValue)) }
    }

    func notificationOpen(_ key: String) -> Bool {
        var ok = false
        with { vm in ok = key.withCString { van_vm_notification_open(vm, $0) } == 0 }
        return ok
    }

    func audioRead(_ pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int) -> Int {
        van_vm_audio_read(audioVM, pcm, frames, UInt32(channels))
    }

    func audioWrite(_ pcm: UnsafePointer<Int16>, frames: Int, channels: Int) -> Int {
        van_vm_audio_write(audioVM, pcm, frames, UInt32(channels))
    }
}
#endif
