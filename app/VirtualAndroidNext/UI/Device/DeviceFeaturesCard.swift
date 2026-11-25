// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Device features card: what of this iPhone the device's
// Android uses (README.md, Host bridges). Its switches (the device's
// DeviceSettings.peripherals, each taken at the next start) have a
// footnote and a live state line (DeviceFeatures.state): in use while
// Android runs, or off in iOS's Settings (with a link to them) when iOS
// does not allow it, or asked at the next start. The features without a
// switch say what they do; the motion sensors' row says when iOS keeps the
// barometer from Android. Face ID automatically is named after the
// device's biometrics (Touch ID's devices: Touch ID automatically); its
// state line says when iOS's Settings refuse them to the app, when they
// are not set up and when the device has none. DeviceFeatures.switches
// names the rows' switches: a feature whose switch the settings gain
// becomes one there.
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
    }

    /// The row's accessibility identifiers: device.peripheral.<id>
    var id: DeviceFeatures.ID
    var systemImage: String
    var title: Text
    var footnote: Text
    var permission: Permission?
    /// The running guest has it (its start's plan)
    var inUse: @MainActor (GuestPeripheralPlan) -> Bool

    /// The switch in the device's settings; nil: no switch yet, the
    /// feature is always on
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
                          footnote: Text("Android's sound plays on this \(host), as its other apps' does.",
                                         comment: "Device features; the host device's model"),
                          inUse: { $0.speaker }),
            DeviceFeature(id: .location, systemImage: "location.fill", title: Text("Location"),
                          footnote: Text("Android's GPS follows this \(host)'s location. Off: Android gets no fix.",
                                         comment: "Device features; the host device's model"),
                          permission: .location, inUse: { $0.location }),
            DeviceFeature(id: .motion, systemImage: "gyroscope", title: Text("Motion sensors"),
                          footnote: Text("""
                              Android's accelerometer, gyroscope and magnetometer follow this \(host)'s, and its \
                              barometer where iOS allows Motion & Fitness.
                              """, comment: "Device features; the host device's model"),
                          inUse: { $0.sensors != 0 }),
            DeviceFeature(id: .network, systemImage: "wifi", title: Text("Wi-Fi network"),
                          footnote: Text("""
                              Android's Wi-Fi reaches the internet through this \(host)'s connection. Where Google \
                              cannot be reached, Android marks the Wi-Fi as limited; it works all the same. Off: \
                              Android has no network.
                              """, comment: "Device features; the host device's model"),
                          inUse: { $0.network }),
            DeviceFeature(id: .vibration, systemImage: "iphone.radiowaves.left.and.right", title: Text("Vibration"),
                          footnote: Text("Android's vibrations play as this \(host)'s haptics.",
                                         comment: "Device features; the host device's model"),
                          inUse: { _ in true }),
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
        biometryType = GuestFingerprintAuto.biometrics().type == .touchID ? .touchID : .faceID
    }

    @ViewBuilder
    private func row(_ feature: DeviceFeature) -> some View {
        if let key = feature.key {
            let switches = model.peripherals(for: image)
            ToggleRow(systemImage: feature.systemImage, title: feature.title,
                      isOn: Binding(get: { model.peripherals(for: image)[keyPath: key] },
                                    set: { on in
                                        var s = model.peripherals(for: image)
                                        s[keyPath: key] = on
                                        model.setPeripherals(s, for: image)
                                    }),
                      footnoteText: feature.footnote, identifier: "device.peripheral.\(feature.id.rawValue)") {
                state(feature, on: switches[keyPath: key])
            }
        } else {
            AlwaysOnRow(feature: feature) {
                if feature.id == .motion, barometerRefused {
                    StatusLine("Barometer off in iOS Settings", systemImage: "exclamationmark.triangle.fill",
                               tint: Theme.warning, linkTitle: "Open Settings", action: openSettings)
                        .accessibilityIdentifier("device.peripheral.motion.state")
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
        // the device's biometrics' own states (DeviceFeatures.state(on:biometrics:inUse:))
        case .biometrics: return nil
        }
    }

    /// What the device has of this iPhone without a switch
    private var statusRows: [(id: String, systemImage: String, title: Text, value: Text)] {
        [
            ("battery", "battery.75percent", Text("Battery"),
             Text("Follows this \(host)'s charge and charging", comment: "Device features; the host device's model")),
            ("fingerprint", biometry?.systemImage ?? "touchid", Text("Fingerprint"),
             biometry.map {
                 Text("A button of the guest screen's panel touches Android's sensor after \($0.name)",
                      comment: "Device features; Face ID or Touch ID")
             } ?? Text("A button of the guest screen's panel touches Android's sensor")),
            ("clipboard", "doc.on.clipboard", Text("Clipboard"),
             Text("Android's copies reach iOS; the guest screen's settings paste iOS's text into Android")),
            ("timezone", "clock.fill", Text("Time zone"),
             Text("Follows this \(host)'s, set at each start", comment: "Device features; the host device's model")),
            ("cellular", "antenna.radiowaves.left.and.right", Text("Cellular"),
             Text("No SIM: the modem answers, without a carrier")),
            ("bluetooth", "dot.radiowaves.right", Text("Bluetooth"),
             Text("On, without a radio: Android's Bluetooth reaches no device")),
        ]
    }

    /// The host's biometrics, which check a touch of the fingerprint
    /// button (GuestFingerprint); nil: none, a touch is the owner's at once
    private var biometry: (name: String, systemImage: String)? {
        let context = LAContext()
        guard context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: nil) else { return nil }
        switch context.biometryType {
        case .faceID: return ("Face ID", "faceid")  // i18n-verbatim: Apple's names
        case .touchID: return ("Touch ID", "touchid")  // i18n-verbatim: Apple's names
        default: return nil
        }
    }
}

/// A feature of the card without a switch: tile, title, "Always on", the
/// footnote under the title and an optional status line; at accessibility
/// text sizes "Always on" under the title
private struct AlwaysOnRow<Status: View>: View {
    @Environment(\.dynamicTypeSize) private var typeSize
    let feature: DeviceFeature
    private let status: Status

    init(feature: DeviceFeature, @ViewBuilder status: () -> Status) {
        self.feature = feature
        self.status = status()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Group {
                if typeSize.isAccessibilitySize {
                    VStack(alignment: .leading, spacing: 4) {
                        HStack(spacing: Theme.tileSpacing) {
                            IconTile(systemImage: feature.systemImage)
                            VStack(alignment: .leading, spacing: 2) {
                                feature.title.font(.body)
                                always
                            }
                        }
                        Footnote(feature.footnote)
                    }
                } else {
                    HStack(alignment: .firstTextBaseline, spacing: Theme.tileSpacing) {
                        IconTile(systemImage: feature.systemImage)
                            .alignmentGuide(.firstTextBaseline) { $0[VerticalAlignment.center] + 6 }
                        VStack(alignment: .leading, spacing: 4) {
                            HStack(alignment: .firstTextBaseline) {
                                feature.title.font(.body)
                                Spacer(minLength: 8)
                                always
                            }
                            Footnote(feature.footnote)
                        }
                    }
                }
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("device.peripheral.\(feature.id.rawValue)")
            status
                .padding(.leading, typeSize.isAccessibilitySize ? 0 : Theme.tileSize + Theme.tileSpacing)
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
        .frame(minHeight: Theme.rowMinHeight)
    }

    private var always: some View {
        Text("Always on", comment: "Device features: a feature without a switch")
            .font(.body)
            .foregroundStyle(.secondary)
    }
}
