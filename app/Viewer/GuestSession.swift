// SPDX-License-Identifier: GPL-2.0-or-later
//
// One guest of the viewer through the in-process C API (runtime's
// van/vm.h, module VanVM): the instance prepared from an installed image
// (the images library, as the iOS app prepares it), booted in this
// process, its frames to the display view, input and the clipboard both
// ways, a log bundle. The guest's callbacks come on its threads and reach
// the main thread through CallbackBox.
import AppKit
import Foundation
import IOSurface
import VanVM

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
/// latest frame not yet shown, coalesced so the main queue never piles up
final class CallbackBox: @unchecked Sendable {
    weak var session: GuestSession?
    private let lock = NSLock()
    private var pending: SendableSurface?
    private var scheduled = false

    /// The renderer's frame thread
    func frame(_ s: SendableSurface) {
        lock.lock()
        pending = s
        let schedule = !scheduled
        scheduled = true
        lock.unlock()
        guard schedule else { return }
        DispatchQueue.main.async {
            self.lock.lock()
            let s = self.pending
            self.pending = nil
            self.scheduled = false
            self.lock.unlock()
            guard let s else { return }
            MainActor.assumeIsolated { self.session?.show(s) }
        }
    }
}

@MainActor
final class GuestSession: ObservableObject {
    enum Phase: Equatable {
        case stopped, starting, booting(run: Int64), running, rebooting, stopping, failed
    }

    @Published private(set) var phase: Phase = .stopped {
        didSet { holdActivity(isActive) }
    }
    @Published private(set) var detail = "Not started"
    @Published private(set) var frames: UInt64 = 0
    @Published private(set) var renderer = ""
    /// vCPUs of the guest's runs (van_vm_info), 0 before the first
    @Published private(set) var vcpus = 0
    @Published var image: URL? {
        didSet { UserDefaults.standard.set(image?.path, forKey: "VANImage") }
    }

    weak var display: GuestDisplayView?
    let box = CallbackBox()
    private var vm: VMHandle?
    private var vmImage: URL?
    // input in order, off the main thread (a paste waits for the guest)
    private let input = DispatchQueue(label: "guest-input")
    private var displaySize = CGSize(width: 720, height: 1280)
    private var lastPasteboardChange = NSPasteboard.general.changeCount
    // while a guest runs: no App Nap (its vCPU and device threads would be
    // throttled while the window is hidden)
    private var activity: NSObjectProtocol?

    var guestSize: CGSize { displaySize }
    var isActive: Bool { phase != .stopped && phase != .failed }

    init() {
        box.session = self
        if let path = UserDefaults.standard.string(forKey: "VANImage"), !path.isEmpty {
            image = URL(fileURLWithPath: path, isDirectory: true)
        }
    }

    // ---- where things are ----

    static var support: URL {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        return base.appendingPathComponent("VirtualAndroidNextViewer", isDirectory: true)
    }

    private var instanceName: String { image?.lastPathComponent ?? "instance" }
    var instanceDir: URL { Self.support.appendingPathComponent("instances/\(instanceName)", isDirectory: true) }
    var logsDir: URL { Self.support.appendingPathComponent("logs/\(instanceName)", isDirectory: true) }

    private static func bundled(_ name: String) -> URL? {
        guard let dir = Bundle.main.privateFrameworksURL else { return nil }
        let url = dir.appendingPathComponent(name)
        return FileManager.default.fileExists(atPath: url.path) ? url : nil
    }

    // ---- lifecycle ----

    private func holdActivity(_ on: Bool) {
        if on, activity == nil {
            activity = ProcessInfo.processInfo.beginActivity(
                options: [.userInitiatedAllowingIdleSystemSleep, .latencyCritical], reason: "An Android guest runs")
        } else if !on, let a = activity {
            ProcessInfo.processInfo.endActivity(a)
            activity = nil
        }
    }

    func start() {
        guard let image, !isActive else { return }
        guard let kernel = Self.bundled("libvan_kernel.dylib"), let gfx = Self.bundled("libvan_gfx.dylib"),
              let profiles = Bundle.main.url(forResource: "profiles", withExtension: nil) else {
            fail("The kernel package, the renderer or the profiles are not in the application")
            return
        }
        phase = .starting
        detail = "Preparing the instance"
        let instance = instanceDir, logs = logsDir
        Task.detached {
            do {
                try FileManager.default.createDirectory(at: instance, withIntermediateDirectories: true)
                try FileManager.default.createDirectory(at: logs, withIntermediateDirectories: true)
                var settings = Images.PrepareSettings()
                settings.skin = "720x1280"
                settings.lcdDensity = 320
                settings.noBootAnimation = true
                // an interpreted guest: the debug ramdisk's longer timeouts
                settings.hwTimeoutMultiplier = 20
                _ = try Images.prepare(installed: image, instance: instance,
                                       profiles: try ProfileSet(directory: profiles), settings: settings)
                await MainActor.run { self.boot(kernel: kernel, gfx: gfx, instance: instance, logs: logs) }
            } catch {
                await MainActor.run { self.fail("Prepare: \(error.localizedDescription)") }
            }
        }
    }

    private func boot(kernel: URL, gfx: URL, instance: URL, logs: URL) {
        if let vm, vmImage != image {
            van_vm_destroy(vm.pointer)
            self.vm = nil
        }
        var error = [CChar](repeating: 0, count: 512)
        if vm == nil {
            var cb = van_vm_callbacks()
            cb.size = UInt64(MemoryLayout<van_vm_callbacks>.size)
            cb.opaque = Unmanaged.passUnretained(box).toOpaque()
            cb.state = { opaque, state, detail in
                let box = Unmanaged<CallbackBox>.fromOpaque(opaque!).takeUnretainedValue()
                DispatchQueue.main.async { MainActor.assumeIsolated { box.session?.stateChanged(state, detail) } }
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
            let rc = kernel.path.withCString { k in
                instance.path.withCString { i in
                    logs.path.withCString { l in
                        gfx.path.withCString { g in
                            var o = van_vm_options()
                            o.size = UInt64(MemoryLayout<van_vm_options>.size)
                            o.kernel = k
                            o.instance = i
                            o.logs = l
                            o.gfx = g
                            // -VANVcpus N; 0 or none: the runtime's default
                            // (4 with at least 4 performance cores, else 1)
                            o.vcpus = UInt64(max(0, UserDefaults.standard.integer(forKey: "VANVcpus")))
                            var out: OpaquePointer?
                            let rc = van_vm_create(&o, &cb, &out, &error, error.count)
                            if rc == 0, let out { self.vm = VMHandle(pointer: out) }
                            return rc
                        }
                    }
                }
            }
            if rc != 0 {
                fail(Self.text(error))
                return
            }
            vmImage = image
        }
        guard let vm else { return }
        if van_vm_start(vm.pointer, &error, error.count) != 0 {
            fail(Self.text(error))
        }
    }

    func stop() {
        guard let vm, isActive else { return }
        phase = .stopping
        detail = "Stopping"
        Task.detached {
            _ = van_vm_stop(vm.pointer, 30000)
        }
    }

    func shutdown() {
        guard let vm else { return }
        van_vm_destroy(vm.pointer)
        self.vm = nil
    }

    /// A NUL-terminated C string in a buffer
    private static func text(_ buffer: [CChar]) -> String {
        String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    private func fail(_ message: String) {
        phase = .failed
        detail = message
    }

    fileprivate func stateChanged(_ state: Int32, _ value: Int64) {
        switch Int(state) {
        case Int(VAN_VM_STARTING.rawValue): phase = .starting; detail = "Loading the kernel"
        case Int(VAN_VM_BOOTING.rawValue): phase = .booting(run: value); detail = value > 1 ? "Booting (run \(value))" : "Booting"
        case Int(VAN_VM_RUNNING.rawValue): phase = .running; detail = "Running"
        case Int(VAN_VM_REBOOTING.rawValue): phase = .rebooting; detail = "Rebooting in this process"
        case Int(VAN_VM_STOPPING.rawValue): phase = .stopping; detail = "Stopping"
        case Int(VAN_VM_FAILED.rawValue):
            phase = .failed
            detail = "Failed: \(info()?.error ?? "")"
        default:
            phase = .stopped
            detail = value == 257 ? "Stopped" : "Halted (\(value))"
            display?.clear()
        }
        if let i = info() {
            renderer = i.renderer
            vcpus = i.vcpus
            displaySize = CGSize(width: max(1, i.width), height: max(1, i.height))
        }
        framesShown = 0
        Self.diagnose("state \(detail)")
    }

    /// A line on standard error (a viewer started from a terminal shows them)
    private static func diagnose(_ line: String) {
        FileHandle.standardError.write(Data("viewer: \(line)\n".utf8))
    }

    struct Info {
        var renderer: String
        var error: String
        var width: Int
        var height: Int
        var vcpus: Int
    }

    func info() -> Info? {
        guard let vm else { return nil }
        var i = van_vm_info()
        i.size = UInt64(MemoryLayout<van_vm_info>.size)
        guard van_vm_get_info(vm.pointer, &i) == 0 else { return nil }
        let renderer = withUnsafeBytes(of: i.renderer) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
        let error = withUnsafeBytes(of: i.error) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
        return Info(renderer: renderer, error: error, width: Int(i.display_width), height: Int(i.display_height),
                    vcpus: Int(i.vcpus))
    }

    // ---- frames: only when the guest posted one ----

    fileprivate func show(_ s: SendableSurface) {
        frames = s.number
        displaySize = CGSize(width: s.width, height: s.height)
        display?.show(s.surface)
        framesShown += 1
        if framesShown == 1 || framesShown % 1000 == 0 {
            Self.diagnose("frame \(s.number) shown (\(s.width)x\(s.height), \(framesShown) since the last state)")
        }
    }

    private var framesShown = 0

    // ---- input ----

    func touch(_ fingers: [GuestFinger]) {
        guard let vm, phase == .running || isBooting else { return }
        let points = fingers.map {
            van_vm_touch_point(id: $0.id, down: $0.down ? 1 : 0, x: Float($0.x), y: Float($0.y), pressure: 0)
        }
        input.async {
            _ = points.withUnsafeBufferPointer { van_vm_touch(vm.pointer, $0.baseAddress, UInt32($0.count)) }
        }
    }

    func releaseTouches() {
        guard let vm else { return }
        input.async { _ = van_vm_release_touches(vm.pointer) }
    }

    func key(_ code: UInt16, down: Bool) {
        guard let vm, phase == .running || isBooting else { return }
        input.async { _ = van_vm_key(vm.pointer, UInt32(code), down ? 1 : 0) }
    }

    /// Committed text (an input method's): US-layout keys, the rest pasted
    func text(_ s: String) {
        guard let vm, phase == .running else { return }
        input.async {
            let bytes = Array(s.utf8)
            _ = bytes.withUnsafeBufferPointer {
                $0.withMemoryRebound(to: CChar.self) { van_vm_text(vm.pointer, $0.baseAddress, $0.count, 5000) }
            }
        }
    }

    /// The host's clipboard pasted into the focused field of the guest
    func pasteHostClipboard() {
        guard let vm, phase == .running, let s = NSPasteboard.general.string(forType: .string) else { return }
        lastPasteboardChange = NSPasteboard.general.changeCount
        input.async {
            let bytes = Array(s.utf8)
            _ = bytes.withUnsafeBufferPointer {
                $0.withMemoryRebound(to: CChar.self) { van_vm_paste(vm.pointer, $0.baseAddress, $0.count, 5000) }
            }
        }
    }

    private var isBooting: Bool {
        if case .booting = phase { return true }
        return false
    }

    // ---- the clipboard both ways ----

    /// The host's pasteboard, when it changed since we last looked (the
    /// application became active: another application may have copied)
    func syncHostClipboard() {
        let pb = NSPasteboard.general
        guard let vm, pb.changeCount != lastPasteboardChange else { return }
        lastPasteboardChange = pb.changeCount
        guard let s = pb.string(forType: .string) else { return }
        input.async {
            let bytes = Array(s.utf8)
            _ = bytes.withUnsafeBufferPointer {
                $0.withMemoryRebound(to: CChar.self) { van_vm_clipboard_set(vm.pointer, $0.baseAddress, $0.count) }
            }
        }
    }

    fileprivate func guestCopied(_ text: String) {
        let pb = NSPasteboard.general
        pb.clearContents()
        pb.setString(text, forType: .string)
        lastPasteboardChange = pb.changeCount  // not sent back
    }

    // ---- the log bundle ----

    func exportLogs(to url: URL) throws {
        let versions = LogBundle.Versions.current(renderer: renderer.isEmpty ? "(not started)" : renderer,
                                                  image: image?.path ?? "(none)")
        try LogBundle.write(logs: logsDir, bootJSON: instanceDir.appendingPathComponent("boot.json"),
                            versions: versions, name: "VirtualAndroidNext-logs", to: url)
    }
}
