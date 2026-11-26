// SPDX-License-Identifier: GPL-2.0-or-later
//
// The permissions a start needs, settled before the boot (README.md, Host
// bridges): the guest lists its cameras and sensors once per boot, so the
// camera, the microphone, the location, the barometer's Motion & Fitness
// and Bluetooth are decided first (and iOS's notification permission,
// which Android's notifications need, where the user switched them on but
// did not answer when turning the switch on). What the switches have on (the barometer:
// with Motion) and the user has not answered is asked (each system prompt
// bounded in time); then GuestPeripheralDecision makes the plan. While the
// guest runs nothing asks but iOS's local network prompt, which iOS shows
// at the guest's first connection to a local device (no API asks for it
// ahead).
import AVFoundation
import Foundation

extension GuestBridges {
    static func cameraPermission() -> GuestPermission {
        switch AVCaptureDevice.authorizationStatus(for: .video) {
        case .authorized: return .granted
        case .notDetermined: return .undecided
        default: return .denied
        }
    }

    static func microphonePermission() -> GuestPermission {
        switch AVAudioApplication.shared.recordPermission {
        case .granted: return .granted
        case .undetermined: return .undecided
        default: return .denied
        }
    }

    /// The permissions now
    @MainActor
    func permissions() -> GuestPermissionSnapshot {
        GuestPermissionSnapshot(camera: Self.cameraPermission(), microphone: Self.microphonePermission(),
                                location: location.permission, motion: MotionBridge.motionPermission,
                                bluetooth: BluetoothBridge.permission)
    }

    /// Asks what `switches` need and nobody answered yet (each prompt up to
    /// `seconds`; an unanswered one counts as not allowed for this start)
    /// and returns the plan of the next start
    @MainActor
    func settle(_ switches: GuestPeripheralSwitches, seconds: Double = 300) async -> GuestPeripheralPlan {
        let host = capabilities
        var p = permissions()
        let ask = GuestPeripheralDecision.requests(switches, p, host)
        if ask.contains(.camera) {
            let granted = await awaitBounded(seconds: seconds) { await AVCaptureDevice.requestAccess(for: .video) }
            p.camera = granted.map { $0 ? .granted : .denied } ?? Self.cameraPermission()
        }
        if ask.contains(.microphone) {
            let granted = await awaitBounded(seconds: seconds) { await AVAudioApplication.requestRecordPermission() }
            p.microphone = granted.map { $0 ? .granted : .denied } ?? Self.microphonePermission()
        }
        if ask.contains(.location) {
            p.location = await location.requestPermission(seconds: seconds)
        }
        if ask.contains(.motion) {
            p.motion = await MotionBridge.requestMotionPermission(seconds: seconds)
        }
        if ask.contains(.bluetooth) {
            p.bluetooth = await bluetooth.requestPermission(seconds: seconds)
        }
#if os(iOS)
        if switches.notifications {
            p.notifications = ask.contains(.notifications)
                ? await GuestNotificationPermission.request(seconds: seconds)
                : await GuestNotificationPermission.current()
        }
#endif
        return GuestPeripheralDecision.plan(switches, p, host)
    }
}
