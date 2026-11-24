// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Device features card: what of this iPhone the device's
// Android uses (README.md, Host bridges). Its switches (the device's
// DeviceSettings.peripherals, each taken at the next start) have a
// footnote and a live state line: in use while Android runs, or off in
// iOS's Settings (with a link to them) when iOS does not allow it, or
// asked at the next start. The features without a switch say what they
// do. DeviceFeature.switched is the table of the switch rows: a feature
// whose switch the settings gain becomes one by naming its key path.
import LocalAuthentication
import SwiftUI
import UIKit

/// A row of the Device features card that can have a switch
struct DeviceFeature: Identifiable {
    /// What iOS has to allow
    enum Permission: Sendable {
        case camera, microphone, location
    }

    /// The row's accessibility identifiers: device.peripheral.<id>
    var id: String
    var systemImage: String
    var title: Text
    var footnote: Text
    /// The switch in the device's settings; nil: no switch yet, the
    /// feature is always on (`always` says what it does)
    var key: (WritableKeyPath<GuestPeripheralSwitches, Bool> & Sendable)?
    var always: Text?
    var permission: Permission?
    /// The running guest has it (its start's plan)
    var inUse: @MainActor (GuestPeripheralPlan) -> Bool

    /// The rows, in order; `host` is the host device's model ("iPhone")
    @MainActor
    static func switched(host: String) -> [DeviceFeature] {
        [
            DeviceFeature(id: "camera", systemImage: "camera.fill", title: Text("Camera"),
                          footnote: Text("Android's camera apps see this \(host)'s back and front cameras. Off: Android shows its own test picture.",
                                         comment: "Device features; the host device's model"),
                          key: \GuestPeripheralSwitches.camera, permission: .camera, inUse: { !$0.cameras.isEmpty }),
            DeviceFeature(id: "microphone", systemImage: "mic.fill", title: Text("Microphone"),
                          footnote: Text("Android's apps record from this \(host)'s microphone. Off: they record silence.",
                                         comment: "Device features; the host device's model"),
                          key: \GuestPeripheralSwitches.microphone, permission: .microphone, inUse: { $0.microphone }),
            DeviceFeature(id: "speaker", systemImage: "speaker.wave.2.fill", title: Text("Speaker"),
                          footnote: Text("Android's sound plays on this \(host), as its other apps' does.",
                                         comment: "Device features; the host device's model"),
                          key: nil, always: Text("Always on", comment: "Device features: a feature without a switch"),
                          inUse: { $0.speaker }),
            DeviceFeature(id: "location", systemImage: "location.fill", title: Text("Location"),
                          footnote: Text("Android's GPS follows this \(host)'s location. Off: Android gets no fix.",
                                         comment: "Device features; the host device's model"),
                          key: \GuestPeripheralSwitches.location, permission: .location, inUse: { $0.location }),
            DeviceFeature(id: "motion", systemImage: "gyroscope", title: Text("Motion sensors"),
                          footnote: Text("Android's accelerometer, gyroscope, magnetometer and barometer follow this \(host)'s.",
                                         comment: "Device features; the host device's model"),
                          key: nil, always: Text("Always on", comment: "Device features: a feature without a switch"),
                          inUse: { $0.sensors != 0 }),
            DeviceFeature(id: "network", systemImage: "wifi", title: Text("Wi-Fi network"),
                          footnote: Text("""
                              Android's Wi-Fi reaches the internet through this \(host)'s connection. Where Google \
                              cannot be reached, Android marks the Wi-Fi as limited; it works all the same. Off: \
                              Android has no network.
                              """, comment: "Device features; the host device's model"),
                          key: \GuestPeripheralSwitches.network, inUse: { $0.network }),
            DeviceFeature(id: "vibration", systemImage: "iphone.radiowaves.left.and.right", title: Text("Vibration"),
                          footnote: Text("Android's vibrations play as this \(host)'s haptics.",
                                         comment: "Device features; the host device's model"),
                          key: nil, always: Text("Always on", comment: "Device features: a feature without a switch"),
                          inUse: { _ in true }),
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

    private var host: String { UIDevice.current.localizedModel }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader("Device features")
            Card {
                let rows = DeviceFeature.switched(host: host)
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
                      footnoteText: feature.footnote, identifier: "device.peripheral.\(feature.id)") {
                state(feature, on: switches[keyPath: key])
            }
        } else {
            AlwaysOnRow(feature: feature)
        }
    }

    /// The live state of a switch: iOS's answer first, then the running
    /// guest's use, then what the next start asks
    @ViewBuilder
    private func state(_ feature: DeviceFeature, on: Bool) -> some View {
        let answer = feature.permission.flatMap(permission)
        if on, answer == .denied {
            StatusLine("Off in iOS Settings", systemImage: "exclamationmark.triangle.fill", tint: Theme.warning,
                       linkTitle: "Open Settings") {
                if let url = URL(string: UIApplication.openSettingsURLString) { openURL(url) }
            }
            .accessibilityIdentifier("device.peripheral.\(feature.id).state")
        } else if guest.isActive, let plan = guest.peripheralPlan {
            if feature.inUse(plan), on {
                StatusLine("In use by Android", systemImage: "checkmark.circle.fill", tint: .green)
                    .accessibilityIdentifier("device.peripheral.\(feature.id).state")
            } else if feature.inUse(plan) {
                StatusLine("In use until Android stops", systemImage: "checkmark.circle.fill", tint: .green)
                    .accessibilityIdentifier("device.peripheral.\(feature.id).state")
            } else if on {
                StatusLine("Not in this run: from the next start", systemImage: "clock", tint: .secondary)
                    .accessibilityIdentifier("device.peripheral.\(feature.id).state")
            }
        } else if on, answer == .undecided {
            StatusLine("iOS asks at the next start", systemImage: "questionmark.circle", tint: .secondary)
                .accessibilityIdentifier("device.peripheral.\(feature.id).state")
        }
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
/// footnote under the title
private struct AlwaysOnRow: View {
    let feature: DeviceFeature

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: Theme.tileSpacing) {
            IconTile(systemImage: feature.systemImage)
                .alignmentGuide(.firstTextBaseline) { $0[VerticalAlignment.center] + 6 }
            VStack(alignment: .leading, spacing: 4) {
                HStack(alignment: .firstTextBaseline) {
                    feature.title.font(.body)
                    Spacer(minLength: 8)
                    (feature.always ?? Text(verbatim: "")).font(.body).foregroundStyle(.secondary)
                }
                Footnote(feature.footnote)
            }
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
        .frame(minHeight: Theme.rowMinHeight)
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("device.peripheral.\(feature.id)")
    }
}
