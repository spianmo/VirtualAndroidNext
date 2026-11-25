// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network on iOS (README.md, Guest screen): the settings
// sheet's Developer section (GuestDeveloperSection: the device's switch,
// a status line with the address a computer connects to and a copy
// button, the computers allowed always with Revoke) and the approval
// prompt a new computer's key brings up (AdbApprovalHost: a window of its
// own above every screen and sheet, so it shows wherever the user is; its
// card names the computer, its address and its key's fingerprint, with
// "Always allow from this computer").
import Combine
import SwiftUI
import UIKit

struct GuestDeveloperSection: View {
    @EnvironmentObject private var session: GuestSession
    @EnvironmentObject private var model: AppModel

    /// The instance of the guest's last start
    private var instance: String? { session.configuration?.image }
    private var settings: AdbNetworkSettings {
        instance.map { model.adbNetwork(for: $0) } ?? AdbNetworkSettings()
    }
    private var host: String { UIDevice.current.localizedModel }

    var body: some View {
        DeveloperSectionContent(network: session.adbNetwork, settings: settings, host: host,
                                enabled: instance != nil,
                                setEnabled: { on in
                                    guard let instance else { return }
                                    model.setAdbNetworkEnabled(on, for: instance, session: session)
                                },
                                revoke: { key in
                                    guard let instance else { return }
                                    model.revokeAdbComputer(key: key, for: instance, session: session)
                                })
    }
}

/// The section, observing the listener's status
private struct DeveloperSectionContent: View {
    @ObservedObject var network: GuestAdbNetwork
    let settings: AdbNetworkSettings
    let host: String
    let enabled: Bool
    let setEnabled: @MainActor (Bool) -> Void
    let revoke: @MainActor (String) -> Void
    @State private var copied = false

    var body: some View {
        Section {
            ToggleRow(systemImage: "terminal.fill", title: "ADB over the network",
                      isOn: Binding(get: { settings.enabled }, set: { setEnabled($0) }),
                      footnoteText: Text("Computers on the same Wi-Fi run adb connect to reach Android.",
                                         comment: "Developer section; the switch's footnote"),
                      identifier: "guest.settings.adbNetwork") {
                status
            }
            .disabled(!enabled)
            .listRowInsets(EdgeInsets())
            ForEach(settings.computers) { computer in
                computerRow(computer)
                    .listRowInsets(EdgeInsets())
            }
        } header: {
            Text("Developer")
        } footer: {
            Text("""
                Anyone whose computer is allowed can control Android with adb. Each new computer asks on this \(host) \
                first; Android's own USB debugging setting is not needed. It listens only while this app is open.
                """, comment: "Developer section's footer; the host device's model")
        }
    }

    @ViewBuilder
    private var status: some View {
        switch network.status {
        case .off:
            EmptyView()
        case .notOnWiFi:
            StatusLine("Not on Wi-Fi: join a Wi-Fi network to use it", systemImage: "wifi.slash", tint: Theme.warning)
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
        case .waiting:
            StatusLine("Listens once Android runs", systemImage: "clock", tint: .secondary)
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
        case let .listening(address, port, connected):
            VStack(alignment: .leading, spacing: 2) {
                Group {
                    if copied {
                        StatusLine("On the network: adb connect \(address):\(String(port))",
                                   systemImage: "checkmark.circle.fill", tint: .green, linkTitle: "Copied",
                                   action: { copy(address, port) })
                    } else {
                        StatusLine("On the network: adb connect \(address):\(String(port))",
                                   systemImage: "checkmark.circle.fill", tint: .green, linkTitle: "Copy the command",
                                   action: { copy(address, port) })
                    }
                }
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
                if connected > 0 {
                    Footnote(Text("\(connected) computers connected", comment: "Developer section; a count"))
                        .accessibilityIdentifier("guest.settings.adbNetwork.connected")
                }
            }
            .onChange(of: address) { _, _ in copied = false }
        case let .failed(reason):
            StatusLine("Cannot listen: \(reason)", systemImage: "exclamationmark.triangle.fill", tint: Theme.danger)
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
        }
    }

    private func copy(_ address: String, _ port: Int) {
        UIPasteboard.general.string = AdbNetworkAddress.command(address: address, port: port)
        copied = true
    }

    private func computerRow(_ computer: AdbComputer) -> some View {
        HStack(spacing: Theme.tileSpacing) {
            IconTile(systemImage: "laptopcomputer", style: .neutral)
            VStack(alignment: .leading, spacing: 2) {
                Group {
                    if computer.name.isEmpty {
                        Text("A computer without a name")
                    } else {
                        Text(verbatim: computer.name)
                    }
                }
                .font(.body)
                Text(verbatim: computer.fingerprint)
                    .font(.caption2.monospaced())
                    .foregroundStyle(.secondary)
                    .lineLimit(2)
                    .minimumScaleFactor(0.8)
                Text("Always allowed", comment: "Developer section; a remembered computer")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("guest.settings.adbNetwork.computer")
            CapsuleButton("Revoke", role: .destructive) { revoke(computer.key) }
                .accessibilityIdentifier("guest.settings.adbNetwork.revoke")
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 8)
        .frame(minHeight: Theme.rowMinHeight)
    }
}

// ---- the approval prompt ----

/// Puts the prompt's window on the scene of the view it is the background of
struct AdbApprovalHost: UIViewRepresentable {
    let network: GuestAdbNetwork

    func makeUIView(context: Context) -> SceneProbe {
        let v = SceneProbe()
        v.onScene = { [weak coordinator = context.coordinator] scene in coordinator?.attach(scene) }
        return v
    }

    func updateUIView(_ uiView: SceneProbe, context: Context) {}

    func makeCoordinator() -> AdbApprovalWindow { AdbApprovalWindow(network: network) }

    /// A view that tells its window's scene once it has one
    final class SceneProbe: UIView {
        var onScene: ((UIWindowScene) -> Void)?
        override func didMoveToWindow() {
            super.didMoveToWindow()
            if let scene = window?.windowScene { onScene?(scene) }
        }
    }
}

/// The prompt's window: above alerts, shown only while a question is open
/// (it takes every touch then: the question is modal), hidden otherwise
@MainActor
final class AdbApprovalWindow {
    private let network: GuestAdbNetwork
    private var window: UIWindow?
    private var watch: AnyCancellable?

    init(network: GuestAdbNetwork) {
        self.network = network
    }

    func attach(_ scene: UIWindowScene) {
        guard window == nil else { return }
        let w = UIWindow(windowScene: scene)
        w.windowLevel = .alert + 1
        let host = UIHostingController(rootView: AdbApprovalPrompt(network: network))
        host.view.backgroundColor = .clear
        host.view.accessibilityViewIsModal = true
        w.rootViewController = host
        w.isHidden = true
        window = w
        watch = network.$request.map { $0 != nil }.removeDuplicates().sink { [weak w] shown in
            w?.isHidden = !shown
        }
    }
}

/// The question: a dimmed screen and a card in the app's look
struct AdbApprovalPrompt: View {
    @ObservedObject var network: GuestAdbNetwork
    /// off for each question: the user chooses to remember a computer
    @State private var always = false

    var body: some View {
        ZStack {
            if let r = network.request {
                Color.black.opacity(0.4)
                    .ignoresSafeArea()
                    .contentShape(Rectangle())
                    .accessibilityHidden(true)
                card(r)
                    .padding(24)
                    .transition(.scale(scale: 0.95).combined(with: .opacity))
            }
        }
        .animation(.easeOut(duration: 0.2), value: network.request?.id)
        .tint(Theme.accentText)
        .onChange(of: network.request?.id) { _, _ in always = false }
    }

    private func card(_ r: AdbKeyRequest) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: Theme.tileSpacing) {
                IconTile(systemImage: "terminal.fill")
                Text("Allow ADB from this computer?")
                    .font(.headline)
                    .accessibilityAddTraits(.isHeader)
            }
            VStack(alignment: .leading, spacing: 6) {
                if r.name.isEmpty {
                    Text("A computer at \(r.address) wants to control Android with adb.",
                         comment: "ADB prompt; the computer's IP address")
                } else {
                    Text("\(r.name) at \(r.address) wants to control Android with adb.",
                         comment: "ADB prompt; the computer's name (user@host) and its IP address")
                }
                Text("The computer's RSA key fingerprint:")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                Text(verbatim: r.fingerprint)
                    .font(.footnote.monospaced())
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("guest.adb.prompt.fingerprint")
            }
            Toggle(isOn: $always) {
                Text("Always allow from this computer")
                    .font(.subheadline)
            }
            .tint(Theme.accentText)
            .accessibilityIdentifier("guest.adb.prompt.always")
            Text("Allow only computers you know: an allowed computer can install apps, read Android's files and type in it.")
                .font(.footnote)
                .foregroundStyle(.secondary)
            HStack(spacing: 12) {
                Button(role: .cancel) {
                    network.answer(allow: false, always: false)
                } label: {
                    Text("Deny").frame(maxWidth: .infinity, minHeight: 34)
                }
                .buttonStyle(.bordered)
                .accessibilityIdentifier("guest.adb.prompt.deny")
                Button {
                    network.answer(allow: true, always: always)
                } label: {
                    Text("Allow").frame(maxWidth: .infinity, minHeight: 34)
                }
                .buttonStyle(.borderedProminent)
                .tint(Theme.accent)
                .accessibilityIdentifier("guest.adb.prompt.allow")
            }
        }
        .padding(20)
        .frame(maxWidth: 420)
        .background(Theme.cardBackground, in: RoundedRectangle(cornerRadius: Theme.cardRadius, style: .continuous))
        .shadow(color: .black.opacity(0.25), radius: 20, y: 8)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("guest.adb.prompt")
    }
}
