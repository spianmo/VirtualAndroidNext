// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the app's host bridges (README.md, Host bridges) offer one start of
// a guest through van/vm.h's van_vm_host: the per-instance switches
// (Camera, Microphone, Speaker, Location, Motion, Network, Virtual SIM,
// Vibration, Face ID automatically, Bluetooth, Notifications to iPhone)
// and keyboard (the iOS keyboard or the image's own Android
// keyboard, the default), the permissions settled before the boot (the
// guest lists its cameras and sensors once per boot, so a later answer
// could not reach it), and the plan they make. Also the
// Swift types of the pushes and the sink they go to (GuestSession's, over
// van/vm.h). Foundation only: the decisions are pure and unit-tested.
import Foundation

/// The guest's sensors: van/vm.h's enum van_vm_sensor ids (the stock
/// emulator's qemud:sensors ids). A calibrated sensor's events also set its
/// uncalibrated twin (9, 10, 17) in the runtime.
enum GuestSensor: Int32, CaseIterable, Sendable {
    case acceleration = 0
    case gyroscope = 1
    case magneticField = 2
    case orientation = 3
    case temperature = 4
    case proximity = 5
    case light = 6
    case pressure = 7
    case humidity = 8
    case magneticFieldUncalibrated = 9
    case gyroscopeUncalibrated = 10
    case hingeAngle0 = 11
    case hingeAngle1 = 12
    case hingeAngle2 = 13
    case heartRate = 14
    case rgbcLight = 15
    case wristTilt = 16
    case accelerationUncalibrated = 17
    case heading = 18
    case lowLatencyOffbodyDetect = 19

    var bit: UInt64 { 1 << UInt64(rawValue) }

    /// The sensors of a mask, in id order
    static func of(_ mask: UInt64) -> [GuestSensor] { allCases.filter { mask & $0.bit != 0 } }
}

/// A location fix as van_vm_location takes it: NaN for unknown values
struct GuestLocationFix: Equatable, Sendable {
    var latitude: Double
    var longitude: Double
    var altitude = Double.nan
    var speed = Double.nan
    var bearing = Double.nan
    var horizontalAccuracy = Double.nan

    static func == (a: Self, b: Self) -> Bool {
        func same(_ x: Double, _ y: Double) -> Bool { x == y || (x.isNaN && y.isNaN) }
        return same(a.latitude, b.latitude) && same(a.longitude, b.longitude) && same(a.altitude, b.altitude)
            && same(a.speed, b.speed) && same(a.bearing, b.bearing)
            && same(a.horizontalAccuracy, b.horizontalAccuracy)
    }
}

/// The host's battery as van_vm_battery takes it
struct GuestBattery: Equatable, Sendable {
    /// 0..100; below 0 unknown (the guest shows 100 % on external power)
    var percent: Int32
    var charging: Bool
    /// on external power
    var external: Bool

    static let unknown = GuestBattery(percent: -1, charging: false, external: true)
}

struct GuestCameraSize: Equatable, Hashable, Sendable {
    var width: UInt32
    var height: UInt32
}

/// One camera the guest lists (van_vm_camera)
struct GuestCameraInfo: Equatable, Sendable {
    enum Facing: Int32, Sendable {
        case back = 0
        case front = 1
    }

    var facing: Facing
    /// 0, 90, 180 or 270: the sensor's to the display's
    var orientation: Int32
    var sizes: [GuestCameraSize]
    /// A test picture of the app's own (no camera hardware: the Simulator, macOS)
    var synthetic: Bool
    var name: String
}

/// Where the bridges' pushes go: the run in progress (GuestSession, over
/// van/vm.h). Every call is thread-safe and never waits for the guest; a
/// push without a run is dropped. audioRead and audioWrite are real-time
/// safe (the audio threads call them).
protocol GuestPeripheralSink: AnyObject, Sendable {
    func sensor(_ sensor: GuestSensor, _ values: [Float])
    func location(_ fix: GuestLocationFix)
    func cameraFrame(index: UInt32, nv21: UnsafeRawBufferPointer, width: UInt32, height: UInt32, timestampNs: Int64)
    func battery(_ state: GuestBattery)
    func fingerprint(_ finger: Int32)
    /// The guest's keyboard from now on (van_vm_set_keyboard())
    func keyboard(_ choice: GuestKeyboardChoice)
    /// Android's notifications to the host from now on
    /// (van_vm_set_notifications(): on, or off and the helper removed)
    func notifications(_ on: Bool)
    /// A tap of the host's copy of Android's notification key
    /// (van_vm_notification_open()); false when it did not reach Android
    func notificationOpen(_ key: String) -> Bool
    /// The frames moved (the stream's channels each)
    func audioRead(_ pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int) -> Int
    func audioWrite(_ pcm: UnsafePointer<Int16>, frames: Int, channels: Int) -> Int
    /// The guest's outgoing calls from now on (van_vm_modem_set_outgoing_calls())
    func outgoingCalls(_ choice: GuestOutgoingCalls)
    /// A simulated incoming call (van_vm_modem_incoming_call()): false when
    /// the run's modem cannot take it (no run, the virtual SIM not
    /// registered, another call ringing or being set up, 7 calls, a bad
    /// number)
    func incomingCall(_ number: String) -> Bool
    /// The iPhone's call of a hand-off (van_vm_modem_handoff_state())
    func handoffState(id: UInt32, _ state: GuestHandoffState)
}

/// The calls' pushes of a sink that takes none (a test's)
extension GuestPeripheralSink {
    func outgoingCalls(_ choice: GuestOutgoingCalls) {}
    func incomingCall(_ number: String) -> Bool { false }
    func handoffState(id: UInt32, _ state: GuestHandoffState) {}
}

extension GuestPeripheralSink {
    func notifications(_ on: Bool) {}
    func notificationOpen(_ key: String) -> Bool { false }
}

/// The sink of the bridges, replaced when the guest is made anew
final class GuestSinkBox: @unchecked Sendable {
    private let lock = NSLock()
    private var current: (any GuestPeripheralSink)?

    var sink: (any GuestPeripheralSink)? {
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
}

/// The user's per-instance switches (the Device tab's Device features card,
/// kept in DeviceSettings.peripherals); each takes effect at the next start,
/// each is on by default (also when settings.json has no value for it, as
/// those of the app before it had the switch), but notifications, which is
/// off until the user turns it on and applies at once. The battery always reaches
/// the guest. A switch this build does not know is kept as it was read
/// (SettingsPassthrough.swift).
struct GuestPeripheralSwitches: Codable, Equatable, Sendable {
    /// The host's cameras (off: the guest shows its own test scene)
    var camera = true
    /// The microphone to the guest's recordings (off: it records silence)
    var microphone = true
    /// The guest's sound to the host's speaker (off: van_vm_host.audio
    /// without the speaker, the guest's sound card plays to paced silence)
    var speaker = true
    /// The host's location to the guest's GPS
    var location = true
    /// The host's motion sensors to the guest's (off: van_vm_host.sensors 0,
    /// the guest's sensors rest at the stock values; Motion & Fitness is not
    /// asked)
    var motion = true
    /// The guest's Wi-Fi to the host's network (van_vm_host.network; with
    /// it the runtime turns the guest's captive portal detection off and
    /// joins its Wi-Fi again where that had disabled it: runtime/README.md,
    /// Guest settings)
    var network = true
    /// The guest's vibrations to the host's haptics (off: none plays; the
    /// runtime still has van_vm_host.vibrate and so still makes the guest's
    /// haptics changes: vibrate_input_devices and the keyboard haptics
    /// overlay)
    var vibration = true
    /// Face ID (or Touch ID) comes up by itself when the guest asks for a
    /// finger (van_vm_host.fingerprint_request; GuestFingerprintRequests);
    /// off: only the guest screen's fingerprint button touches the sensor
    var autoFingerprint = true
    /// The host's Bluetooth LE central behind the guest's controller
    /// (van_vm_host.bluetooth; BluetoothBridge): the guest scans, connects
    /// and is a GATT client of LE devices near the host; off: the guest's
    /// Bluetooth is on and finds nothing, and iOS does not ask for Bluetooth
    var bluetooth = true
    /// The guest's modem has the virtual SIM (van_vm_host.cellular: a SIM
    /// of a virtual network, mobile data through the host's network, no
    /// real calls or SMS; with it, also without the Wi-Fi's network, the
    /// runtime turns the guest's captive portal detection off:
    /// runtime/README.md, Guest settings); off: no SIM card ("No service")
    var cellular = true
    /// Android's notifications in the iPhone's Notification Centre
    /// (van_vm_host.notifications; GuestNotifications): on, the runtime
    /// installs and allows Android's notification helper; off, it removes
    /// it. Off by default (also for a device saved before the switch);
    /// turning it on asks iOS for the notification permission, and a change
    /// applies at once (AppModel.setNotifications)
    var notifications = false
    /// The keys of the switches' object this build does not know, written
    /// back as they were read
    var unknown = UnknownKeys()

    /// The switches' keys, each a field above (`unknown` holds the others);
    /// encode(to:) writes every one
    enum CodingKeys: String, CodingKey, CaseIterable {
        case camera, microphone, speaker, location, motion, network, vibration, autoFingerprint, bluetooth, cellular
        case notifications
    }

    static let knownKeys = Set(CodingKeys.allCases.map(\.rawValue))

    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        camera = (try? c.decodeIfPresent(Bool.self, forKey: .camera)) ?? true
        microphone = (try? c.decodeIfPresent(Bool.self, forKey: .microphone)) ?? true
        speaker = (try? c.decodeIfPresent(Bool.self, forKey: .speaker)) ?? true
        location = (try? c.decodeIfPresent(Bool.self, forKey: .location)) ?? true
        motion = (try? c.decodeIfPresent(Bool.self, forKey: .motion)) ?? true
        network = (try? c.decodeIfPresent(Bool.self, forKey: .network)) ?? true
        vibration = (try? c.decodeIfPresent(Bool.self, forKey: .vibration)) ?? true
        autoFingerprint = (try? c.decodeIfPresent(Bool.self, forKey: .autoFingerprint)) ?? true
        bluetooth = (try? c.decodeIfPresent(Bool.self, forKey: .bluetooth)) ?? true
        cellular = (try? c.decodeIfPresent(Bool.self, forKey: .cellular)) ?? true
        notifications = (try? c.decodeIfPresent(Bool.self, forKey: .notifications)) ?? false
        unknown = UnknownKeys(from: decoder, known: Self.knownKeys)
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(camera, forKey: .camera)
        try c.encode(microphone, forKey: .microphone)
        try c.encode(speaker, forKey: .speaker)
        try c.encode(location, forKey: .location)
        try c.encode(motion, forKey: .motion)
        try c.encode(network, forKey: .network)
        try c.encode(vibration, forKey: .vibration)
        try c.encode(autoFingerprint, forKey: .autoFingerprint)
        try c.encode(bluetooth, forKey: .bluetooth)
        try c.encode(cellular, forKey: .cellular)
        try c.encode(notifications, forKey: .notifications)
        try unknown.encode(to: encoder)
    }
}

/// The keyboard an instance's guest text fields get (van/vm.h, enum
/// van_vm_keyboard; README.md, Keyboard): the iOS keyboard (GuestTextInput:
/// Android's own input method stays hidden, as it does with a hardware
/// keyboard) or the image's own Android keyboard (LatinIME on the stock
/// images), which shows itself inside the guest's display on a focused
/// field; the runtime sets the guest's show_ime_with_hard_keyboard for it.
/// An instance whose keyboard was never chosen gets the app's default, the
/// Android keyboard (`appDefault`); nil, which only a session started
/// without a choice has (the macOS viewer's), is van/vm.h's
/// VAN_VM_KEYBOARD_DEFAULT: the runtime leaves that setting as the guest
/// has it. A choice takes effect at once, during a run too.
enum GuestKeyboardChoice: String, Codable, CaseIterable, Identifiable, Sendable {
    case ios
    case android

    /// The keyboard of a device whose keyboard the user did not choose
    /// (README.md, Keyboard)
    static let appDefault = GuestKeyboardChoice.android

    var id: String { rawValue }

    /// The choice as the pickers show it
    var title: LocalizedStringResource {
        switch self {
        case .ios: "iOS keyboard"
        case .android: "Android keyboard"
        }
    }

    /// The choice in the session log (English, as the log is)
    var logName: String {
        switch self {
        case .ios: "the iOS keyboard"
        case .android: "the Android keyboard"
        }
    }

    /// van/vm.h's value of a choice made: VAN_VM_KEYBOARD_HOST (1) or
    /// VAN_VM_KEYBOARD_GUEST (2)
    var vmValue: UInt32 { self == .android ? 2 : 1 }

    /// Whether the image itself shows Android's keyboard beside a hardware
    /// keyboard: the images of Android 13 to 15 (API 33 to 35) have
    /// show_ime_with_hard_keyboard 1 by default, a value the runtime leaves
    /// as it is (runtime/README.md, Guest settings), so with the iOS
    /// keyboard Android's own shows too
    static func imageShowsAndroidKeyboard(apiMajor: Int) -> Bool { (33...35).contains(apiMajor) }

    /// The keyboard choice's note for a device of `apiMajor`, nil where the
    /// iOS keyboard hides Android's
    static func levelNote(apiMajor: Int, android: String) -> LocalizedStringResource? {
        guard imageShowsAndroidKeyboard(apiMajor: apiMajor) else { return nil }
        return LocalizedStringResource("""
            On Android \(android), Android's own keyboard also shows with the iOS keyboard: this Android \
            turns it on beside a hardware keyboard, and the app leaves Android's setting as it is.
            """, comment: "The keyboard choice on Android 13 to 15; the Android version")
    }

    /// van/vm.h's value of an instance's keyboard: VAN_VM_KEYBOARD_DEFAULT
    /// (0) when none was chosen
    static func vmValue(_ choice: GuestKeyboardChoice?) -> UInt32 { choice?.vmValue ?? 0 }
}

/// A permission as the decision needs it (iOS's restricted is denied)
enum GuestPermission: Equatable, Sendable {
    case undecided
    case granted
    case denied
}

/// The device's Face ID or Touch ID for a prompt (LAContext's
/// canEvaluatePolicy, read before a start)
enum GuestBiometrics: Equatable, Sendable {
    /// Set up and allowed
    case available
    /// Locked out for now (too many failures until the passcode): a prompt
    /// runs and says so, so the start answers requests all the same
    case lockedOut
    /// No face or finger enrolled, or no passcode: not set up
    case notEnrolled
    /// The app's use refused in iOS Settings
    case denied
    /// None on this device
    case none

    /// A start answers the guest's requests with a prompt
    var prompts: Bool { self == .available || self == .lockedOut }
}

/// How a touch of the guest screen's fingerprint button is checked
/// (GuestPeripheralDecision.fingerprintCheck)
enum GuestFingerprintCheck: Equatable, Sendable {
    /// Face ID or Touch ID asked
    case biometrics
    /// Face ID or Touch ID locked out: the device's passcode asked, which
    /// also ends the lockout
    case passcode
    /// The app's Face ID or Touch ID refused in iOS Settings: no touch
    case refused
    /// Neither set up, or none on the device: the owner's finger at once
    case atOnce
}

struct GuestPermissionSnapshot: Equatable, Sendable {
    var camera: GuestPermission
    var microphone: GuestPermission
    var location: GuestPermission
    /// Motion & Fitness: the barometer's (CMAltimeter)
    var motion: GuestPermission = .undecided
    /// Bluetooth (CBManager.authorization)
    var bluetooth: GuestPermission = .undecided
    /// The app's notifications (UNUserNotificationCenter): Android's
    /// notifications in Notification Centre
    var notifications: GuestPermission = .undecided
}

/// What this host has, whatever the user allows
struct GuestHostCapabilities: Equatable, Sendable {
    /// Real cameras (they need the camera permission) or one synthetic camera
    var cameras: [GuestCameraInfo]
    /// The sensors the motion bridge feeds (GuestSensor bits)
    var sensors: UInt64
    /// The barometer among them needs the Motion & Fitness permission (a
    /// real altimeter)
    var pressureNeedsPermission = false
    var hasMicrophone = true
    /// The microphone is a synthetic tone (the Simulator): no permission
    var microphoneSynthetic = false
    var hasLocation = true
    /// Face ID's or Touch ID's state for a prompt
    var biometrics = GuestBiometrics.none
    /// Bluetooth LE (Core Bluetooth's central; none in the Simulator); it
    /// needs the Bluetooth permission
    var hasBluetooth = false
    /// Android's notifications can reach this host's notification centre
    /// (the iOS app; not the macOS viewer)
    var notifications = false

    var camerasNeedPermission: Bool { cameras.contains { !$0.synthetic } }
}

/// The permissions to ask for before a boot
struct GuestPermissionRequests: OptionSet, Sendable {
    let rawValue: Int
    static let camera = GuestPermissionRequests(rawValue: 1)
    static let microphone = GuestPermissionRequests(rawValue: 2)
    static let location = GuestPermissionRequests(rawValue: 4)
    static let motion = GuestPermissionRequests(rawValue: 8)
    static let bluetooth = GuestPermissionRequests(rawValue: 16)
    static let notifications = GuestPermissionRequests(rawValue: 32)
}

/// What one start offers the guest (van_vm_host), and why something the
/// switches allow is off
struct GuestPeripheralPlan: Equatable, Sendable {
    var sensors: UInt64 = 0
    var cameras: [GuestCameraInfo] = []
    var location = false
    var speaker = true
    var microphone = false
    var network = false
    /// The guest's vibrations play on the haptics (GuestHaptics.begin);
    /// van_vm_host.vibrate is there either way
    var vibration = true
    /// The guest's fingerprint requests answered with Face ID or Touch ID
    /// (van_vm_host.fingerprint_request set)
    var fingerprintRequests = false
    /// The host's Bluetooth LE central behind the guest's controller
    /// (van_vm_host.bluetooth 1)
    var bluetooth = false
    /// The guest's modem has the virtual SIM (van_vm_host.cellular)
    var cellular = false
    /// Android's notifications to the host (van_vm_host.notifications ON,
    /// else OFF: the helper removed)
    var notifications = false
    var notes: [String] = []

    /// van_vm_host.audio: bit 0 the speaker, bit 1 the microphone
    var audioBits: UInt32 { (speaker ? 1 : 0) | (microphone ? 2 : 0) }

    /// One line for the screens and the session log
    var summary: String {
        var parts: [String] = []
        parts.append(cameras.isEmpty ? "no host camera" : "camera " + cameras.map(\.name).joined(separator: "+"))
        parts.append(microphone ? "microphone" : "no microphone")
        parts.append(speaker ? "speaker" : "no speaker")
        parts.append(location ? "location" : "no location")
        let n = GuestSensor.of(sensors).count
        parts.append(n == 0 ? "sensors at rest" : "\(n) sensors")
        parts.append(network ? "network" : "no network")
        parts.append(vibration ? "vibration" : "no vibration")
        parts.append(cellular ? "virtual SIM" : "no SIM")
        if fingerprintRequests { parts.append("fingerprint requests") }
        if bluetooth { parts.append("bluetooth LE") }
        if notifications { parts.append("notifications") }
        return parts.joined(separator: ", ")
    }
}

/// The decision before a boot, as a pure state machine: the switches and
/// the permissions give the questions to ask (only what is on and
/// undecided; a synthetic camera or microphone needs none; the barometer's
/// Motion & Fitness with Motion on), and once asked, the plan (on only with
/// the permission; a denied camera lists none, so the guest keeps its own
/// test camera; without Motion & Fitness no barometer; Motion off no
/// sensors; the speaker and the vibration as switched, they need none;
/// Bluetooth LE with the Bluetooth permission, where the host has it;
/// Android's notifications with iOS's notification permission).
enum GuestPeripheralDecision {
    static func requests(_ switches: GuestPeripheralSwitches, _ permissions: GuestPermissionSnapshot,
                         _ host: GuestHostCapabilities) -> GuestPermissionRequests {
        var r: GuestPermissionRequests = []
        if switches.camera, host.camerasNeedPermission, permissions.camera == .undecided { r.insert(.camera) }
        if switches.microphone, host.hasMicrophone, !host.microphoneSynthetic, permissions.microphone == .undecided {
            r.insert(.microphone)
        }
        if switches.location, host.hasLocation, permissions.location == .undecided { r.insert(.location) }
        if switches.motion, host.pressureNeedsPermission, host.sensors & GuestSensor.pressure.bit != 0,
           permissions.motion == .undecided {
            r.insert(.motion)
        }
        if switches.bluetooth, host.hasBluetooth, permissions.bluetooth == .undecided { r.insert(.bluetooth) }
        if switches.notifications, host.notifications, permissions.notifications == .undecided {
            r.insert(.notifications)
        }
        return r
    }

    static func plan(_ switches: GuestPeripheralSwitches, _ permissions: GuestPermissionSnapshot,
                     _ host: GuestHostCapabilities) -> GuestPeripheralPlan {
        var p = GuestPeripheralPlan()
        p.sensors = switches.motion ? host.sensors : 0
        p.speaker = switches.speaker
        p.vibration = switches.vibration
        if host.pressureNeedsPermission, p.sensors & GuestSensor.pressure.bit != 0, permissions.motion != .granted {
            p.sensors &= ~GuestSensor.pressure.bit
            p.notes.append(permissions.motion == .denied
                           ? "barometer: not allowed (Settings > Privacy > Motion & Fitness)"
                           : "barometer: not answered")
        }
        p.network = switches.network
        p.cellular = switches.cellular
        p.fingerprintRequests = switches.autoFingerprint && host.biometrics.prompts
        // without iOS's permission nothing could show: off (the helper removed)
        p.notifications = switches.notifications && host.notifications && permissions.notifications == .granted
        if switches.notifications, host.notifications, permissions.notifications != .granted {
            p.notes.append(permissions.notifications == .denied
                           ? "notifications: not allowed (Settings > Notifications); Android's helper removed"
                           : "notifications: not answered; Android's helper removed")
        }
        if switches.camera, !host.cameras.isEmpty {
            if !host.camerasNeedPermission || permissions.camera == .granted {
                p.cameras = Array(host.cameras.prefix(2))
            } else {
                p.notes.append(permissions.camera == .denied
                               ? "camera: not allowed (Settings > Privacy > Camera); the guest shows its test camera"
                               : "camera: not answered; the guest shows its test camera")
            }
        }
        if switches.microphone, host.hasMicrophone {
            if host.microphoneSynthetic || permissions.microphone == .granted {
                p.microphone = true
            } else {
                p.notes.append(permissions.microphone == .denied
                               ? "microphone: not allowed (Settings > Privacy > Microphone); the guest records silence"
                               : "microphone: not answered; the guest records silence")
            }
        }
        if switches.location, host.hasLocation {
            if permissions.location == .granted {
                p.location = true
            } else {
                p.notes.append(permissions.location == .denied
                               ? "location: not allowed (Settings > Privacy > Location Services); no GPS fix"
                               : "location: not answered; no GPS fix")
            }
        }
        if switches.bluetooth, host.hasBluetooth {
            if permissions.bluetooth == .granted {
                p.bluetooth = true
            } else {
                p.notes.append(permissions.bluetooth == .denied
                               ? "bluetooth: not allowed (Settings > Privacy > Bluetooth); Android's Bluetooth finds nothing"
                               : "bluetooth: not answered; Android's Bluetooth finds nothing")
            }
        }
        return p
    }

    /// The check of a touch of the fingerprint button, by the device's
    /// biometrics: only where neither Face ID nor Touch ID is set up (or the
    /// device has none) does the owner's finger touch at once
    static func fingerprintCheck(_ biometrics: GuestBiometrics) -> GuestFingerprintCheck {
        switch biometrics {
        case .available: .biometrics
        case .lockedOut: .passcode
        case .denied: .refused
        case .notEnrolled, .none: .atOnce
        }
    }

    /// The finger a touch of the guest's fingerprint sensor puts down: the
    /// owner's (1) without the device's biometrics or once they (or, after
    /// a lockout, the passcode) passed, another (2) when they failed, none
    /// when their check was cancelled
    static func fingerprint(biometrics: Bool, passed: Bool, cancelled: Bool) -> Int32? {
        guard biometrics, !passed else { return 1 }
        return cancelled ? nil : 2
    }
}

/// An await bounded in time: the result, or nil when `seconds` passed
/// first (the operation then runs on, its result dropped: a system prompt
/// cannot be cancelled)
func awaitBounded<T: Sendable>(seconds: Double, _ operation: @escaping @Sendable () async -> T) async -> T? {
    let once = ResumeOnce<T?>()
    return await withCheckedContinuation { (k: CheckedContinuation<T?, Never>) in
        once.arm(k)
        let work = Task { once.resume(await operation()) }
        Task {
            try? await Task.sleep(nanoseconds: UInt64(max(0, seconds) * 1e9))
            if once.resume(nil) { work.cancel() }
        }
    }
}

/// A continuation resumed once, by the first of several
final class ResumeOnce<T: Sendable>: @unchecked Sendable {
    private let lock = NSLock()
    private var continuation: CheckedContinuation<T, Never>?
    private var early: T?
    private var done = false

    func arm(_ k: CheckedContinuation<T, Never>) {
        lock.lock()
        if done, let v = early {
            lock.unlock()
            k.resume(returning: v)
            return
        }
        continuation = k
        lock.unlock()
    }

    /// true when this call resumed it
    @discardableResult
    func resume(_ value: T) -> Bool {
        lock.lock()
        guard !done else {
            lock.unlock()
            return false
        }
        done = true
        let k = continuation
        continuation = nil
        if k == nil { early = value }
        lock.unlock()
        k?.resume(returning: value)
        return true
    }
}
