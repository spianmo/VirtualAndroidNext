// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/HostBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: the
// callbacks are van/vm.h's van_vm_host (one versioned struct, taken at the
// next start) instead of va_host.h's; the pushes go to a GuestPeripheralSink
// (the run in progress); the clipboard is GuestSession's own; the guest's
// vibrations (vibrate, host version 2) go to GuestHaptics, its
// fingerprint requests (fingerprint_request, host version 3) to
// GuestFingerprintAuto; the start's keyboard is host version 4's
// (keyboard); the host's Bluetooth LE central (bluetooth, host version 5)
// is BluetoothBridge's; the calls handed to the host (call_handoff, host
// version 7) go to GuestCallBridge; Android's notifications
// (notifications and notification, host version 8) go to
// GuestNotifications; native code's signing identity (native_certificate
// and native_sign, host version 9) is GuestNativeSignerBox's.
//
// The app's host bridges behind van_vm_host: motion, location, battery,
// camera, audio and haptics, as one plan of a start offers them. The
// runtime calls the callbacks on the guest's threads (the pipe services'
// thread with its lock held, the sound device's, or the device models'
// event loop for vibrate): every one only records what it got and hops to
// its bridge's own queue (no Core Motion, AVFoundation, Core Location or
// Core Haptics call inline; vibrate to the main queue). Pushes go the
// other way through `sink`, a keyboard change too. GuestSession opens and
// closes the haptics with its runs.
import Foundation
#if canImport(VanVM)
import VanVM
#elseif canImport(VanVMTypes)
import VanVMTypes
#endif

final class GuestBridges: @unchecked Sendable {
    let output = GuestSinkBox()
    let motion: MotionBridge
    let location: LocationBridge
    let battery: BatteryBridge
    let camera: CameraBridge
    let audio: AudioBridge
    let haptics = GuestHaptics()
    let fingerprint: GuestFingerprintAuto
    let bluetooth: BluetoothBridge
    /// The calls handed to the iPhone (van_vm_host version 7)
    let calls: GuestCallBridge
    let notifications = GuestNotifications()
    /// Native code's signing identity (van_vm_host version 9); none: the
    /// runtime signs ad hoc (macOS) or makes no native code (iOS)
    let native = GuestNativeSignerBox()
    private let lock = NSLock()
    private var current: GuestPeripheralPlan?

    init() {
        motion = MotionBridge(output: output)
        location = LocationBridge(output: output)
        battery = BatteryBridge(output: output)
        camera = CameraBridge(output: output)
        audio = AudioBridge(output: output)
        fingerprint = GuestFingerprintAuto(output: output)
        bluetooth = BluetoothBridge(output: output)
        calls = GuestCallBridge(output: output)
    }

    /// Where the pushes go (nil: dropped)
    var sink: (any GuestPeripheralSink)? {
        get { output.sink }
        set { output.sink = newValue }
    }

    /// What this host has, whatever the user allows
    var capabilities: GuestHostCapabilities {
        GuestHostCapabilities(cameras: camera.available, sensors: motion.offered,
                              pressureNeedsPermission: motion.pressureNeedsPermission, hasMicrophone: true,
                              microphoneSynthetic: audio.microphoneSynthetic, hasLocation: true,
                              biometrics: GuestFingerprintAuto.biometrics().state,
                              hasBluetooth: BluetoothBridge.available,
                              notifications: Self.notificationsOffered)
    }

    /// The plan of the runs of the next start (before van_vm_start())
    func begin(_ plan: GuestPeripheralPlan) {
        lock.lock()
        current = plan
        lock.unlock()
        audio.setTakes(speaker: plan.speaker, microphone: plan.microphone)
        motion.setAllowed(plan.sensors)
        bluetooth.setAllowed(plan.bluetooth)
    }

    var plan: GuestPeripheralPlan? {
        lock.lock()
        defer { lock.unlock() }
        return current
    }

    /// A run ended (stopped or failed): everything the guest turned on is
    /// off, whether or not the runtime called it off
    func stopAll() {
        motion.stopAll()
        location.stopAll()
        camera.stopAll()
        audio.stopAll()
        bluetooth.stopAll()
    }

    /// The application left the foreground (false) or came back: the
    /// host's sources pause; what the guest has on comes back
    func setForeground(_ on: Bool) {
        motion.setForeground(on)
        location.setForeground(on)
        camera.setForeground(on)
        audio.setForeground(on)
    }

    /// One line per bridge, for the session log
    var statusLines: [String] {
        let c = camera.state
        let cam = c.active.map { "camera \($0.index) \($0.width)x\($0.height) frames=\(c.pushed)" } ?? "camera idle"
        return [motion.status, location.status, battery.status, cam, audio.status, bluetooth.status]
    }

    /// Android's notifications can reach this host's notification centre:
    /// the iOS app (the macOS viewer has none)
    static var notificationsOffered: Bool {
#if os(iOS)
        true
#else
        false
#endif
    }

#if canImport(VanVM) || canImport(VanVMTypes)
    /// van_vm_host.notifications of a plan: on a host that offers them ON
    /// where the plan has them, else OFF, which removes the helper a start
    /// with them made; a host without a notification centre (the macOS
    /// viewer) chooses nothing (DEFAULT: the guest's helper left as it is)
    static func notificationsMode(_ plan: GuestPeripheralPlan, offered: Bool) -> UInt32 {
        guard offered else { return UInt32(VAN_VM_NOTIFICATIONS_DEFAULT.rawValue) }
        return plan.notifications ? UInt32(VAN_VM_NOTIFICATIONS_ON.rawValue) : UInt32(VAN_VM_NOTIFICATIONS_OFF.rawValue)
    }
#endif

    static func from(_ opaque: UnsafeMutableRawPointer?) -> GuestBridges {
        Unmanaged<GuestBridges>.fromOpaque(opaque!).takeUnretainedValue()
    }

#if canImport(VanVM) || canImport(VanVMTypes)
    /// The van_vm_host of a plan, with the start's keyboard and outgoing
    /// calls. `opaque` is unretained: the owner (GuestSession) keeps the
    /// bridges alive longer than the guest.
    func makeHost(_ plan: GuestPeripheralPlan, keyboard: GuestKeyboardChoice? = nil,
                  outgoingCalls: GuestOutgoingCalls = .appDefault) -> van_vm_host {
        var h = van_vm_host()
        h.size = UInt64(MemoryLayout<van_vm_host>.size)
        h.version = VAN_VM_HOST_VERSION
        h.opaque = Unmanaged.passUnretained(self).toOpaque()
        // the start's keyboard (van_vm_host.keyboard): VAN_VM_KEYBOARD_DEFAULT
        // for a start without one (the app gives the instance's, its
        // default the Android keyboard: AppModel.keyboard(for:))
        h.keyboard = GuestKeyboardChoice.vmValue(keyboard)

        h.sensors = plan.sensors
        h.sensor_enable = { opaque, sensor, on, period in
            guard let s = GuestSensor(rawValue: sensor) else { return }
            GuestBridges.from(opaque).motion.setEnabled(s, on: on != 0, periodMs: period)
        }

        h.location = plan.location ? 1 : 0
        h.location_enable = { opaque, on in
            GuestBridges.from(opaque).location.setEnabled(on != 0)
        }

        let cameras = Array(plan.cameras.prefix(Int(VAN_VM_MAX_CAMERAS)))
        h.camera_count = UInt32(cameras.count)
        withUnsafeMutablePointer(to: &h.cameras) {
            $0.withMemoryRebound(to: van_vm_camera.self, capacity: Int(VAN_VM_MAX_CAMERAS)) { out in
                for (i, c) in cameras.enumerated() {
                    var vc = van_vm_camera()
                    vc.facing = c.facing.rawValue
                    vc.orientation_deg = c.orientation
                    withUnsafeMutablePointer(to: &vc.sizes) {
                        $0.withMemoryRebound(to: van_vm_camera_size.self, capacity: 16) { sizes in
                            for (j, s) in c.sizes.prefix(16).enumerated() {
                                sizes[j] = van_vm_camera_size(width: s.width, height: s.height)
                            }
                        }
                    }
                    out[i] = vc
                }
            }
        }
        h.camera_start = { opaque, index, width, height in
            GuestBridges.from(opaque).camera.start(index: Int(index), width: Int(width), height: Int(height)) ? 0 : -1
        }
        h.camera_stop = { opaque, index in
            GuestBridges.from(opaque).camera.stop(index: Int(index))
        }

        h.audio = plan.audioBits
        h.network = plan.network ? 1 : 0
        // van_vm_host version 6: the modem's virtual SIM
        h.cellular = plan.cellular ? 1 : 0
        // version 7: the calls. Every plan takes the calls handed to the
        // host (an emergency number's always comes; never simulated), the
        // outgoing ones too with the instance's choice (GuestCallBridge)
        h.outgoing_calls = outgoingCalls.vmValue
        h.call_handoff = { opaque, event, id, number, emergency in
            GuestBridges.from(opaque).calls.guestCall(event, id: id, number: number, emergency: emergency)
        }
        h.audio_stream = { opaque, dir, on, rate, channels in
            guard let d = AudioBridge.Direction(rawValue: dir) else { return }
            GuestBridges.from(opaque).audio.stream(d, on: on != 0, rate: Int(rate), channels: Int(channels))
        }
        // every plan, so the runtime makes the guest's haptics changes
        // (vibrate_input_devices, the keyboard haptics overlay:
        // runtime/README.md, Guest settings): the haptics play where the
        // device has them and the plan has the vibration (GuestHaptics.begin)
        h.vibrate = { opaque, durationMs, amplitude in
            GuestBridges.from(opaque).haptics.guestVibrated(durationMs: durationMs, amplitude: amplitude)
        }
        // Face ID automatically: the runtime reads the guest's requests
        // only when the plan answers them
        if plan.fingerprintRequests {
            h.fingerprint_request = { opaque, kind in
                GuestBridges.from(opaque).fingerprint.guestRequested(kind)
            }
        }
        // Bluetooth LE: the host's central where the plan has it (else the
        // guest's controller has no radio)
        if plan.bluetooth {
            h.bluetooth = 1
            h.bluetooth_scan = { opaque, on, active in
                GuestBridges.from(opaque).bluetooth.guestScan(on: on != 0, active: active != 0)
            }
            h.bluetooth_connect = { opaque, peripheral, on in
                GuestBridges.from(opaque).bluetooth.guestConnect(peripheral, on: on != 0)
            }
            h.bluetooth_gatt = { opaque, request in
                guard let r = request?.pointee else { return }
                let value = r.value.map { Data(bytes: $0, count: Int(r.len)) } ?? Data()
                GuestBridges.from(opaque).bluetooth.guestGatt(peripheral: r.peripheral, request: r.request, op: r.op,
                                                              attribute: r.attribute, value: value)
            }
        }
        // Android's notifications (notificationsMode); the callback is there
        // whenever this host offers them (van_vm_set_notifications() turns
        // them on later in the run)
        h.notifications = Self.notificationsMode(plan, offered: Self.notificationsOffered)
        if Self.notificationsOffered {
            h.notification = { opaque, n in
                guard let n, let e = GuestNotificationEvent.from(n.pointee) else { return }
                GuestBridges.from(opaque).notifications.guestNotified(e)
            }
        }
        // version 9: native code's identity, asked for each pack (an
        // identity imported during the run counts from then on), where
        // this host has a signer
        if native.signer != nil {
            h.native_certificate = { opaque, der, len in
                GuestBridges.from(opaque).native.certificate(der, len)
            }
            h.native_sign = { opaque, message, messageLen, _, signature, signatureLen in
                GuestBridges.from(opaque).native.sign(message, messageLen, signature, signatureLen)
            }
        }
        return h
    }
#endif
}
