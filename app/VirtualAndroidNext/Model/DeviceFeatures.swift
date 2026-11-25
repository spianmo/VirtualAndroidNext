// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device features card's model (UI/Device/DeviceFeaturesCard.swift):
// its rows, the switch of each row that has one (in the device's
// GuestPeripheralSwitches, named as the row), the decision of a row's
// live state line, and the Keyboard row's choice (the device's
// DeviceSettings.keyboard). A switch the settings gain becomes its row's
// by one entry of `switches`.
import Foundation

enum DeviceFeatures {
    /// The card's rows, in order; the accessibility identifiers are
    /// device.peripheral.<rawValue>
    enum ID: String, CaseIterable, Sendable {
        case camera, microphone, speaker, location, motion, network, vibration
    }

    /// The rows' switches; a row without one is always on. A row's switch
    /// is the one of its name (GuestPeripheralSwitches' key in settings.json)
    static let switches: [ID: WritableKeyPath<GuestPeripheralSwitches, Bool> & Sendable] = [
        .camera: \.camera,
        .microphone: \.microphone,
        .location: \.location,
        .network: \.network,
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
    }

    /// The Keyboard row's choice (device.keyboard; README.md, Keyboard):
    /// the device's keyboard, shown as the iOS keyboard while none was
    /// chosen (the guest's setting then left as it is). Unlike a switch it
    /// applies at once, to the device's running Android too
    /// (AppModel.setKeyboard)
    static func keyboard(_ device: DeviceSettings) -> GuestKeyboardChoice {
        device.keyboard ?? .ios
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
}
