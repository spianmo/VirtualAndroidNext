// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Device features card: what of this iPhone the device's
// Android uses (README.md, Host bridges). Its switches (the device's
// DeviceSettings.peripherals, each taken at the next start;
// DeviceFeatures.switches names them) have a footnote and a live state
// line (DeviceFeatures.state): in use while Android runs, or off in iOS's
// Settings (with a link to them) when iOS does not allow it, or asked at
// the next start; the motion sensors' row also says when iOS keeps the
// barometer from Android. Face ID automatically is named after the
// device's biometrics (Touch ID's devices: Touch ID automatically); its
// state line says when iOS's Settings refuse them to the app, when they
// are not set up and when the device has none. Bluetooth (LE devices
// only, through the host's central) comes after it, and Notifications to
// iPhone (last; off by default) applies at once: turning it on asks iOS
// for the notification permission then, and its state line also says
// when the user turned Android's helper off in Android's Settings. Under
// the switches the
// Keyboard row (DeviceFeatures.keyboard): the iOS keyboard or Android's
// own (the default), taken at once (AppModel.setKeyboard); then the Calls
// row (DeviceCallsRow: simulated or with the iPhone, taken at once,
// AppModel.setOutgoingCalls; the in-call state line). The features
// without a switch are the rows of the card under it (statusRows).
import CoreMotion
import LocalAuthentication
import SwiftUI
import UIKit

/// A row of the Device features card
struct DeviceFeature: Identifiable {
    /// What iOS has to allow
    enum Permission: Sendable {
        case camera, microphone, location
        /// Face ID or Touch ID set up and allowed for the app
        case biometrics
        case bluetooth
        /// The app's notifications
        case notifications
    }

    /// The row's accessibility identifiers: device.peripheral.<id>
    var id: DeviceFeatures.ID
    var systemImage: String
    var title: Text
    var footnote: Text
    var permission: Permission?
    /// The running guest has it (its start's plan)
    var inUse: @MainActor (GuestPeripheralPlan) -> Bool

    /// The switch in the device's settings (every row has one:
    /// DeviceFeatures.switches)
    var key: (WritableKeyPath<GuestPeripheralSwitches, Bool> & Sendable)? { DeviceFeatures.switches[id] }

    /// The rows, in order; `host` is the host device's model ("iPhone"),
    /// `biometry` its biometrics' kind
    @MainActor
    static func rows(host: String, biometry: LABiometryType = .faceID) -> [DeviceFeature] {
        let touchID = biometry == .touchID
        return [
            DeviceFeature(id: .camera, systemImage: "camera.fill", title: Text("Camera"),
                          footnote: Text("Android's camera apps see this \(host)'s back and front cameras. Off: Android shows its own test picture.",
                                         comment: "Device features; the host device's model"),
                          permission: .camera, inUse: { !$0.cameras.isEmpty }),
            DeviceFeature(id: .microphone, systemImage: "mic.fill", title: Text("Microphone"),
                          footnote: Text("Android's apps record from this \(host)'s microphone. Off: they record silence.",
                                         comment: "Device features; the host device's model"),
                          permission: .microphone, inUse: { $0.microphone }),
            DeviceFeature(id: .speaker, systemImage: "speaker.wave.2.fill", title: Text("Speaker"),
                          footnote: Text("Android's sound plays on this \(host), as its other apps' does. Off: Android's sound does not play.",
                                         comment: "Device features; the host device's model"),
                          inUse: { $0.speaker }),
            DeviceFeature(id: .location, systemImage: "location.fill", title: Text("Location"),
                          footnote: Text("Android's GPS follows this \(host)'s location. Off: Android gets no fix.",
                                         comment: "Device features; the host device's model"),
                          permission: .location, inUse: { $0.location }),
            DeviceFeature(id: .motion, systemImage: "gyroscope", title: Text("Motion sensors"),
                          footnote: Text("""
                              Android's accelerometer, gyroscope and magnetometer follow this \(host)'s, and its \
                              barometer where iOS allows Motion & Fitness. Off: Android's sensors stay at rest, and \
                              iOS does not ask for Motion & Fitness.
                              """, comment: "Device features; the host device's model"),
                          inUse: { $0.sensors != 0 }),
            DeviceFeature(id: .network, systemImage: "wifi", title: Text("Wi-Fi network"),
                          footnote: Text("""
                              Android's Wi-Fi reaches the internet through this \(host)'s connection. Its captive \
                              portal detection is off, so the Wi-Fi validates and stays connected also where Google \
                              cannot be reached. Off: Android's Wi-Fi finds no network (the Virtual SIM's mobile \
                              data stays while it is on).
                              """, comment: "Device features; the host device's model"),
                          inUse: { $0.network }),
            DeviceFeature(id: .cellular, systemImage: "antenna.radiowaves.left.and.right", title: Text("Virtual SIM"),
                          footnote: Text("""
                              Android has a virtual SIM, its mobile data through this \(host)'s connection, \
                              validated also where Google cannot be reached (captive portal detection off, as with \
                              the Wi-Fi network). Its calls are simulated or made with this \(host) (Calls, below); \
                              it sends no SMS: a message goes nowhere. Off: no SIM.
                              """, comment: "Device features; the host device's model"),
                          inUse: { $0.cellular }),
            DeviceFeature(id: .vibration, systemImage: "iphone.radiowaves.left.and.right", title: Text("Vibration"),
                          footnote: Text("""
                              Android's vibrations play as this \(host)'s haptics, its keyboard's key presses as \
                              taps. Off: they do not play.
                              """, comment: "Device features; the host device's model"),
                          inUse: { $0.vibration }),
            DeviceFeature(id: .autoFingerprint, systemImage: touchID ? "touchid" : "faceid",
                          title: touchID ? Text("Touch ID automatically") : Text("Face ID automatically"),
                          footnote: touchID
                              ? Text("""
                                  When Android asks for a fingerprint (its lock screen, an app, Settings' enrolment) \
                                  while its screen is open, Touch ID comes up by itself: a fingerprint that passes \
                                  touches the sensor with your finger, one that does not with another. Off: only the \
                                  screen's fingerprint button touches it.
                                  """)
                              : Text("""
                                  When Android asks for a fingerprint (its lock screen, an app, Settings' enrolment) \
                                  while its screen is open, Face ID comes up by itself: a face that passes touches \
                                  the sensor with your finger, one that does not with another. Off: only the \
                                  screen's fingerprint button touches it.
                                  """),
                          permission: .biometrics, inUse: { $0.fingerprintRequests }),
            DeviceFeature(id: .bluetooth, systemImage: "dot.radiowaves.right", title: Text("Bluetooth"),
                          footnote: Text("""
                              Android's Bluetooth finds and connects to Bluetooth Low Energy devices near this \
                              \(host) through its Bluetooth: heart rate sensors, tags, thermometers. LE devices only: \
                              no classic Bluetooth (headphones, speakers, cars, file transfer), and this \(host) stays \
                              the one that connects, so other devices cannot find or connect to Android. Off: Android's \
                              Bluetooth is on and finds nothing.
                              """, comment: "Device features; the host device's model"),
                          permission: .bluetooth, inUse: { $0.bluetooth }),
            DeviceFeature(id: .notifications, systemImage: "bell.badge.fill",
                          title: Text("Notifications to \(host)", comment: "Device features; the host device's model"),
                          footnote: Text("""
                              Android's notifications appear in this \(host)'s Notification Centre while Android's \
                              screen is not open, grouped by app; tapping one opens it in Android. For this, a \
                              helper app, VirtualAndroid notifications, is installed in Android and allowed to read \
                              its notifications: it has no icon on Android's home screen, but Android's Settings \
                              list it under Apps and Notification access. They arrive only while Android runs: \
                              iOS suspends this app in the background, and Android pauses soon after you leave \
                              it. Off: the helper is removed. Applies at once.
                              """, comment: "Device features; the host device's model"),
                          permission: .notifications, inUse: { $0.notifications }),
        ]
    }
}

struct DeviceFeaturesCard: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.openURL) private var openURL
    let image: InstalledImage
    /// iOS's answers and what this host has, read again when the app comes
    /// back (from iOS's Settings) and when Android starts or stops
    @State private var permissions: GuestPermissionSnapshot?
    @State private var capabilities: GuestHostCapabilities?
    /// Motion & Fitness, which the barometer needs; nil: no barometer
    @State private var barometer: CMAuthorizationStatus?
    /// The device's biometrics' kind (Face ID automatically's name)
    @State private var biometryType = LABiometryType.faceID
    /// The device's biometrics as the fingerprint button checks a touch
    /// (GuestFingerprint), read in refresh(): an LAContext's query is a
    /// call to the system, too slow for every redraw
    @State private var fingerprint: (state: GuestBiometrics, type: LABiometryType) = (.none, .none)
    /// iOS's answer for the app's notifications (read in refresh(), and
    /// asked when the Notifications switch is turned on)
    @State private var notificationPermission = GuestPermission.undecided

    private var host: String { UIDevice.current.localizedModel }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader("Device features")
            Card {
                let rows = DeviceFeature.rows(host: host, biometry: biometryType)
                ForEach(Array(rows.enumerated()), id: \.element.id) { i, feature in
                    if i > 0 { CardDivider() }
                    row(feature)
                }
            }
            Footnote("Each switch applies at the next start.")
                .padding(.horizontal, Theme.rowPadding + 4)
            Card {
                KeyboardRow(host: host, note: GuestKeyboardChoice.levelNote(apiMajor: image.apiMajor,
                                                                           android: image.android),
                            selection: Binding(
                    get: { DeviceFeatures.keyboard(model.device(for: image)) },
                    set: { model.setKeyboard($0, for: image.dir.lastPathComponent, session: guest) }))
            }
            .padding(.top, 6)
            Card {
                // the calls (UI/GuestCallsViews.swift)
                DeviceCallsRow(host: host,
                               unavailable: DeviceFeatures.unavailableReason(.cellular, apiMajor: image.apiMajor,
                                                                             android: image.android),
                               selection: Binding(
                    get: { model.outgoingCalls(for: image.dir.lastPathComponent) },
                    set: { model.setOutgoingCalls($0, for: image.dir.lastPathComponent, session: guest) }))
            }
            .padding(.top, 6)
            Card {
                ForEach(Array(statusRows.enumerated()), id: \.offset) { i, r in
                    if i > 0 { CardDivider() }
                    ValueRow(systemImage: r.systemImage, title: r.title, value: r.value,
                             valueIdentifier: "device.feature.\(r.id)")
                }
            }
            .padding(.top, 6)
        }
        .onAppear(perform: refresh)
        .onChange(of: scenePhase) { _, phase in
            if phase == .active { refresh() }
        }
        .onChange(of: guest.isActive) { _, _ in refresh() }
    }

    private func refresh() {
        permissions = guest.bridges.permissions()
        capabilities = guest.bridges.capabilities
        barometer = CMAltimeter.isRelativeAltitudeAvailable() ? CMAltimeter.authorizationStatus() : nil
        let device = GuestFingerprintAuto.biometrics()
        biometryType = device.type == .touchID ? .touchID : .faceID
        fingerprint = device
        Task { notificationPermission = await GuestNotificationPermission.current() }
    }

    /// The Notifications switch: iOS's permission asked when it is turned
    /// on, then applied at once (AppModel.setNotifications)
    private func setNotifications(_ on: Bool) {
        let image = image
        Task {
            var p = await GuestNotificationPermission.current()
            if on, p == .undecided { p = await GuestNotificationPermission.request() }
            notificationPermission = p
            model.setNotifications(on, authorized: p == .granted, for: image, session: guest)
        }
    }

    @ViewBuilder
    private func row(_ feature: DeviceFeature) -> some View {
        if let key = feature.key {
            let on = model.peripherals(for: image)[keyPath: key]
            ToggleRow(systemImage: feature.systemImage, title: feature.title,
                      isOn: Binding(get: { model.peripherals(for: image)[keyPath: key] },
                                    set: { on in
                                        if feature.id == .notifications {
                                            setNotifications(on)
                                            return
                                        }
                                        var s = model.peripherals(for: image)
                                        s[keyPath: key] = on
                                        model.setPeripherals(s, for: image)
                                    }),
                      footnoteText: feature.footnote, identifier: "device.peripheral.\(feature.id.rawValue)") {
                state(feature, on: on)
                if feature.id == .motion, on, barometerRefused {
                    StatusLine("Barometer off in iOS Settings", systemImage: "exclamationmark.triangle.fill",
                               tint: Theme.warning, linkTitle: "Open Settings", action: openSettings)
                        .accessibilityIdentifier("device.peripheral.motion.barometer")
                }
            }
        }
    }

    /// The live state of a switch (DeviceFeatures.state)
    @ViewBuilder
    private func state(_ feature: DeviceFeature, on: Bool) -> some View {
        let plan = guest.isActive ? guest.peripheralPlan : nil
        let id = "device.peripheral.\(feature.id.rawValue).state"
        let inUse = plan.map { feature.inUse($0) }
        let state = feature.permission == .biometrics
            ? DeviceFeatures.state(on: on, biometrics: capabilities?.biometrics ?? .available, inUse: inUse)
            : DeviceFeatures.state(on: on, permission: feature.permission.flatMap(permission), inUse: inUse)
        let android = feature.id == .notifications
            ? DeviceFeatures.notificationsLine(on: on, inUse: inUse, link: guest.notificationsLink) : nil
        if let reason = DeviceFeatures.unavailableReason(feature.id, apiMajor: image.apiMajor, android: image.android) {
            StatusLine(Text(reason), systemImage: "info.circle", tint: .secondary)
                .accessibilityIdentifier(id)
        } else {
            availableLine(state, android: android, id: id)
        }
    }

    @ViewBuilder
    private func availableLine(_ state: DeviceFeatures.State, android: DeviceFeatures.AndroidNotifications?,
                               id: String) -> some View {
        switch android {
        case .offInAndroidSettings?:
            StatusLine("Turned off in Android Settings", systemImage: "exclamationmark.triangle.fill",
                       tint: Theme.warning)
                .accessibilityIdentifier(id)
        case .unavailable?:
            StatusLine("Not available in this Android", systemImage: "info.circle", tint: .secondary)
                .accessibilityIdentifier(id)
        case nil:
            line(state, id: id)
        }
    }

    @ViewBuilder
    private func line(_ state: DeviceFeatures.State, id: String) -> some View {
        switch state {
        case .none:
            EmptyView()
        case .offInSettings:
            StatusLine("Off in iOS Settings", systemImage: "exclamationmark.triangle.fill", tint: Theme.warning,
                       linkTitle: "Open Settings", action: openSettings)
                .accessibilityIdentifier(id)
        case .inUse:
            StatusLine("In use by Android", systemImage: "checkmark.circle.fill", tint: .green)
                .accessibilityIdentifier(id)
        case .inUseUntilStop:
            StatusLine("In use until Android stops", systemImage: "checkmark.circle.fill", tint: .green)
                .accessibilityIdentifier(id)
        case .notInThisRun:
            StatusLine("Not in this run: from the next start", systemImage: "clock", tint: .secondary)
                .accessibilityIdentifier(id)
        case .askedAtNextStart:
            StatusLine("iOS asks at the next start", systemImage: "questionmark.circle", tint: .secondary)
                .accessibilityIdentifier(id)
        case .notSetUp:
            if biometryType == .touchID {
                StatusLine("Touch ID is not set up on this \(host)", systemImage: "info.circle", tint: .secondary)
                    .accessibilityIdentifier(id)
            } else {
                StatusLine("Face ID is not set up on this \(host)", systemImage: "info.circle", tint: .secondary)
                    .accessibilityIdentifier(id)
            }
        case .unavailable:
            StatusLine("No Face ID or Touch ID on this \(host)", systemImage: "info.circle", tint: .secondary)
                .accessibilityIdentifier(id)
        }
    }

    private func openSettings() {
        if let url = URL(string: UIApplication.openSettingsURLString) { openURL(url) }
    }

    /// iOS keeps the barometer from the app (Motion & Fitness refused or
    /// restricted), on a host that has one (MotionBridge offers it only
    /// when allowed)
    private var barometerRefused: Bool {
        guard let barometer else { return false }
        return barometer == .denied || barometer == .restricted
    }

    /// iOS's answer for a feature that needs one here (the Simulator's
    /// synthetic camera and microphone need none); nil when none is needed
    private func permission(_ p: DeviceFeature.Permission) -> GuestPermission? {
        guard let permissions, let capabilities else { return nil }
        switch p {
        case .camera: return capabilities.camerasNeedPermission ? permissions.camera : nil
        case .microphone:
            return capabilities.hasMicrophone && !capabilities.microphoneSynthetic ? permissions.microphone : nil
        case .location: return capabilities.hasLocation ? permissions.location : nil
        case .bluetooth: return capabilities.hasBluetooth ? permissions.bluetooth : nil
        // the device's biometrics' own states (DeviceFeatures.state(on:biometrics:inUse:))
        case .biometrics: return nil
        case .notifications: return capabilities.notifications ? notificationPermission : nil
        }
    }

    /// What the device has of this iPhone without a switch
    private var statusRows: [(id: String, systemImage: String, title: Text, value: Text)] {
        [
            ("battery", "battery.75percent", Text("Battery"),
             Text("Follows this \(host)'s charge and charging", comment: "Device features; the host device's model")),
            ("fingerprint", biometry?.systemImage ?? "touchid", Text("Fingerprint"), fingerprintText),
            ("clipboard", "doc.on.clipboard", Text("Clipboard"),
             Text("Android's copies reach iOS; the guest screen's settings paste iOS's text into Android")),
            ("timezone", "clock.fill", Text("Time zone"),
             Text("Follows this \(host)'s, set at each start", comment: "Device features; the host device's model")),
        ]
    }

    /// The host's biometrics, which check a touch of the fingerprint
    /// button (GuestFingerprint; refresh() reads them); nil: none set up, a
    /// touch is the owner's at once
    private var biometry: (name: String, systemImage: String)? {
        guard GuestPeripheralDecision.fingerprintCheck(fingerprint.state) != .atOnce else { return nil }
        switch fingerprint.type {
        case .faceID: return ("Face ID", "faceid")  // i18n-verbatim: Apple's names
        case .touchID: return ("Touch ID", "touchid")  // i18n-verbatim: Apple's names
        default: return nil
        }
    }

    /// The fingerprint row: after Face ID or Touch ID (locked out, the
    /// passcode ends the lockout), nothing where iOS Settings refuse them
    /// the app, at once without them
    private var fingerprintText: Text {
        guard let biometry else { return Text("A button of the guest screen's panel touches Android's sensor") }
        if GuestPeripheralDecision.fingerprintCheck(fingerprint.state) == .refused {
            return Text(verbatim: GuestFingerprint.refusedText(fingerprint.type))
        }
        return Text("A button of the guest screen's panel touches Android's sensor after \(biometry.name)",
                    comment: "Device features; Face ID or Touch ID")
    }
}

/// The Keyboard row: tile, title, the choice under them (GuestKeyboardPicker,
/// device.keyboard) and its footnote
private struct KeyboardRow: View {
    let host: String
    /// the device's Android level's own note (GuestKeyboardChoice.levelNote)
    let note: LocalizedStringResource?
    @Binding var selection: GuestKeyboardChoice

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: Theme.tileSpacing) {
            IconTile(systemImage: "keyboard")
                .alignmentGuide(.firstTextBaseline) { $0[VerticalAlignment.center] + 6 }
            VStack(alignment: .leading, spacing: 8) {
                Text("Keyboard").font(.body)
                GuestKeyboardPicker(selection: $selection)
                    .accessibilityIdentifier("device.keyboard")
                Footnote(Text("""
                    The iOS keyboard of this \(host) types into Android; the Android keyboard is Android's own, \
                    inside its screen. Android's own keyboard types English (Latin letters) only: for Chinese, \
                    use the iOS keyboard from the panel, or install an input method with Install APK… and choose \
                    it in Android's settings. A change applies at once, while Android runs too.
                    """, comment: "Device features: the Keyboard row; the host device's model"))
                if let note {
                    Footnote(Text(note))
                        .accessibilityIdentifier("device.keyboard.note")
                }
            }
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
        .frame(minHeight: Theme.rowMinHeight)
    }
}
