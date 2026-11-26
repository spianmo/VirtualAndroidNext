// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device features card's model (UI/Device/DeviceFeaturesCard.swift):
// its rows, the switch of each (in the device's GuestPeripheralSwitches,
// named as the row), and the decision of a row's live state line. Every
// row has its switch, every switch its row (DeviceSettingsTests). Under
// the rows, the Keyboard row's choice (the device's DeviceSettings.keyboard,
// the Android keyboard while none was chosen).
import Foundation

enum DeviceFeatures {
    /// The card's rows, in order; the accessibility identifiers are
    /// device.peripheral.<rawValue>
    enum ID: String, CaseIterable, Sendable {
        case camera, microphone, speaker, location, motion, network, cellular, vibration, autoFingerprint, bluetooth
        case notifications
    }

    /// The rows' switches: a row's is the one of its name
    /// (GuestPeripheralSwitches' key in settings.json)
    static let switches: [ID: WritableKeyPath<GuestPeripheralSwitches, Bool> & Sendable] = [
        .camera: \.camera,
        .microphone: \.microphone,
        .speaker: \.speaker,
        .location: \.location,
        .motion: \.motion,
        .network: \.network,
        .cellular: \.cellular,
        .vibration: \.vibration,
        .autoFingerprint: \.autoFingerprint,
        .bluetooth: \.bluetooth,
        .notifications: \.notifications,
    ]

    /// What a row's state line says
    enum State: Equatable, Sendable {
        /// Nothing
        case none
        /// On, but iOS does not allow it: off in iOS's Settings, with a link
        /// to them
        case offInSettings
        /// The running Android has it
        case inUse
        /// The running Android has it; the switch was turned off since
        case inUseUntilStop
        /// On, the running Android does not have it (turned on since)
        case notInThisRun
        /// On, iOS has not answered yet: it asks at the next start
        case askedAtNextStart
        /// On, Face ID or Touch ID is not set up on the device (no face or
        /// finger, no passcode): no prompt
        case notSetUp
        /// On, the device has no Face ID or Touch ID
        case unavailable
    }

    /// The Keyboard row's choice (device.keyboard; README.md, Keyboard):
    /// the device's keyboard, the app's default (the Android keyboard)
    /// while none was chosen. Unlike a switch it applies at once, to the
    /// device's running Android too (AppModel.setKeyboard)
    static func keyboard(_ device: DeviceSettings) -> GuestKeyboardChoice {
        device.keyboard ?? .appDefault
    }

    /// A row's state: iOS's answer first (`permission` nil: none needed),
    /// then the running Android's use (`inUse` nil: Android does not run),
    /// then what the next start asks
    static func state(on: Bool, permission: GuestPermission?, inUse: Bool?) -> State {
        if on, permission == .denied { return .offInSettings }
        if let inUse {
            if inUse { return on ? .inUse : .inUseUntilStop }
            return on ? .notInThisRun : .none
        }
        if on, permission == .undecided { return .askedAtNextStart }
        return .none
    }

    /// The Notifications row's line for the running Android's helper while
    /// the switch is on and Android has them (inUse): its access turned off
    /// in Android's Settings (the runtime does not turn it on again), or not
    /// available in this Android; nil for the row's usual state line
    enum AndroidNotifications: Equatable, Sendable {
        case offInAndroidSettings
        case unavailable
    }

    static func notificationsLine(on: Bool, inUse: Bool?, link: GuestNotificationsLink)
        -> AndroidNotifications? {
        guard on, inUse == true else { return nil }
        switch link {
        case .revoked: return .offInAndroidSettings
        case .unavailable: return .unavailable
        case .none, .connected, .connecting: return nil
        }
    }

    /// Why a row's feature is not available on a device of `apiMajor`, in
    /// the user's words; nil where it is. The Virtual SIM (and with it the
    /// Calls row) needs the radio HAL that speaks to the runtime's modem on
    /// the second console's "modem" port, which the images have from API
    /// 36 on (runtime/README.md, Console ports): before that Android has no
    /// SIM, whatever the switch. Face ID (Touch ID) automatically needs the
    /// fingerprint HAL's log of its sessions, which Android 13's (API 33,
    /// a HIDL HAL) does not write (runtime/README.md, Host bridges): there
    /// it never comes up by itself
    static func unavailableReason(_ id: ID, apiMajor: Int, android: String) -> LocalizedStringResource? {
        if id == .autoFingerprint, apiMajor < firstFingerprintRequestsAPI {
            return LocalizedStringResource("""
                Not available on Android \(android): its fingerprint service does not tell the app when it asks \
                for a fingerprint.
                """, comment: "Device features: Face ID or Touch ID automatically on Android 13; the Android version")
        }
        guard id == .cellular, apiMajor < firstCellularAPI else { return nil }
        return LocalizedStringResource("""
            Not available on Android \(android): its phone service needs the modem the app gives Android 16 \
            and later, so Android has no SIM and makes no calls.
            """, comment: "Device features: the Virtual SIM and Calls rows on Android 13 to 15; the Android version")
    }

    /// The first API level whose fingerprint HAL (the AIDL one) logs its
    /// sessions, which the runtime reads as the guest's fingerprint requests
    static let firstFingerprintRequestsAPI = 34

    /// The first API level whose images have the modem's radio HAL
    static let firstCellularAPI = 36

    /// Face ID automatically's state: the device's biometrics first while
    /// on (refused for the app: off in iOS's Settings; not set up; none on
    /// the device; a lockout prompts, so it says nothing), then as state()
    static func state(on: Bool, biometrics: GuestBiometrics, inUse: Bool?) -> State {
        if on {
            switch biometrics {
            case .denied: return .offInSettings
            case .notEnrolled: return .notSetUp
            case .none: return .unavailable
            case .available, .lockedOut: break
            }
        }
        return state(on: on, permission: nil, inUse: inUse)
    }
}
