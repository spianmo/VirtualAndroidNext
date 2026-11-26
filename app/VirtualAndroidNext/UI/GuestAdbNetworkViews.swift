// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network on iOS (README.md, Guest screen): the settings
// sheet's Developer section (GuestDeveloperSection: the device's switch,
// a status line with the command a computer runs, selectable, and a copy
// button; an address refused after a Deny or no answer; the computers
// connected now with Disconnect; the computers allowed always with the day
// they were allowed and Revoke), the approval prompt a new computer's key
// brings up (adbApprovalPresenter: presented over whatever is on screen,
// sheets and alerts included; its card leads with the computer's address
// and its key's fingerprint, the name it gives itself shown as its claim,
// "Always allow from this computer", Allow active after a moment; it
// scrolls where it does not fit), the mark of a listening and a connected
// listener on the guest screen's panel (AdbPanelMark) and the banner when
// a computer comes in (adbArrivalBanner).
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
                if settings.enabled, let r = network.refusal {
                    refusal(r)
                }
            }
            .disabled(!enabled)
            .listRowInsets(EdgeInsets())
            if !network.connections.isEmpty {
                listLabel(Text("Connected now", comment: "Developer section; the label of the computers in"))
                ForEach(network.connections) { c in
                    connectionRow(c)
                        .listRowInsets(EdgeInsets())
                }
            }
            if !settings.computers.isEmpty {
                listLabel(Text("Allowed computers", comment: "Developer section; the label of the remembered ones"))
                ForEach(settings.computers) { computer in
                    computerRow(computer)
                        .listRowInsets(EdgeInsets())
                }
            }
        } header: {
            Text("Developer")
        } footer: {
            Text("""
                Anyone whose computer is allowed can control Android with adb. Each new computer asks on this \(host) \
                first; Android's own USB debugging setting is not needed. It listens only while this app is on \
                screen; switching to another app disconnects computers.
                """, comment: "Developer section's footer; the host device's model")
        }
        .task(id: copied) {
            guard copied else { return }
            try? await Task.sleep(for: .seconds(2))
            if !Task.isCancelled { copied = false }
        }
    }

    @ViewBuilder
    private var status: some View {
        switch network.status {
        case .off:
            EmptyView()
        case let .notOnWiFi(hotspot):
            Group {
                if hotspot {
                    StatusLine("Not on Wi-Fi: Personal Hotspot is not supported; join a Wi-Fi network to use it",
                               systemImage: "wifi.slash", tint: Theme.warning)
                } else {
                    StatusLine("Not on Wi-Fi: join a Wi-Fi network to use it", systemImage: "wifi.slash",
                               tint: Theme.warning)
                }
            }
            .accessibilityIdentifier("guest.settings.adbNetwork.state")
        case .waiting:
            StatusLine("Listens once Android runs", systemImage: "clock", tint: .secondary)
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
        case let .listening(address, port, _):
            listening(AdbNetworkAddress.command(address: address, port: port))
        case let .failed(failure):
            failed(failure)
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
        }
    }

    /// The command on a line of its own, selectable, and its copy button
    private func listening(_ command: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Label {
                Text("On the network:", comment: "Developer section; the command a computer runs follows")
                    .foregroundStyle(.secondary)
            } icon: {
                Image(systemName: "checkmark.circle.fill").foregroundStyle(.green)
            }
            .font(.footnote)
            Text(verbatim: command)
                .font(.footnote.monospaced())
                .textSelection(.enabled)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("guest.settings.adbNetwork.state")
            Button {
                UIPasteboard.general.string = command
                copied = true
            } label: {
                if copied {
                    Text("Copied")
                } else {
                    Text("Copy the command")
                }
            }
            .font(.footnote.weight(.semibold))
            .buttonStyle(.borderless)
            .frame(minHeight: Theme.minimumTarget)
            .accessibilityIdentifier("guest.settings.adbNetwork.copy")
        }
    }

    @ViewBuilder
    private func failed(_ failure: AdbListenFailure) -> some View {
        let icon = "exclamationmark.triangle.fill"
        switch failure {
        case .ports:
            StatusLine("Cannot listen: ports 5555–5585 are all in use", systemImage: icon, tint: Theme.danger)
        case .address:
            StatusLine("Cannot listen: this device's Wi-Fi address is not available", systemImage: icon,
                       tint: Theme.danger)
        case .tooManyComputers:
            StatusLine("Cannot listen: too many allowed computers; revoke one", systemImage: icon, tint: Theme.danger)
        case .other:
            // the runtime's words under the app's
            VStack(alignment: .leading, spacing: 2) {
                StatusLine("Cannot listen on the network", systemImage: icon, tint: Theme.danger)
                if let reason = network.failureReason {
                    Text(verbatim: reason)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .textSelection(.enabled)
                }
            }
            .accessibilityElement(children: .combine)
        }
    }

    @ViewBuilder
    private func refusal(_ r: AdbRefusal) -> some View {
        Group {
            if r.unanswered {
                StatusLine("No answer for \(r.address): it can ask again in a minute", systemImage: "hand.raised.fill",
                           tint: .secondary)
            } else {
                StatusLine("Denied \(r.address): it can ask again in a minute", systemImage: "hand.raised.fill",
                           tint: .secondary)
            }
        }
        .accessibilityIdentifier("guest.settings.adbNetwork.refusal")
    }

    private func listLabel(_ text: Text) -> some View {
        text
            .font(.footnote.weight(.semibold))
            .foregroundStyle(.secondary)
            .accessibilityAddTraits(.isHeader)
            .listRowInsets(EdgeInsets(top: 10, leading: Theme.rowPadding, bottom: 2, trailing: Theme.rowPadding))
    }

    @ViewBuilder
    private func name(_ name: String) -> some View {
        if name.isEmpty {
            Text("A computer without a name")
        } else {
            Text(verbatim: name)
        }
    }

    private func connectionRow(_ c: AdbConnection) -> some View {
        HStack(spacing: Theme.tileSpacing) {
            IconTile(systemImage: "laptopcomputer")
            VStack(alignment: .leading, spacing: 2) {
                name(network.name(of: c))
                    .font(.body)
                Group {
                    switch c.entry {
                    case .allowedOnce:
                        Text("\(c.address) · allowed this time", comment: "Developer section; a computer's address")
                    case .allowedAlways, .trustedKey:
                        Text("\(c.address) · always allowed", comment: "Developer section; a computer's address")
                    }
                }
                .font(.footnote)
                .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("guest.settings.adbNetwork.connection")
            CapsuleButton("Disconnect", role: .destructive) { network.disconnect(c) }
                .accessibilityIdentifier("guest.settings.adbNetwork.disconnect")
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 8)
        .frame(minHeight: Theme.rowMinHeight)
    }

    private func computerRow(_ computer: AdbComputer) -> some View {
        HStack(spacing: Theme.tileSpacing) {
            IconTile(systemImage: "laptopcomputer", style: .neutral)
            VStack(alignment: .leading, spacing: 2) {
                name(computer.name)
                    .font(.body)
                Text(verbatim: AdbFingerprint.lines(computer.fingerprint))
                    .font(.footnote.monospaced())
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Text("Allowed \(computer.added.formatted(.dateTime.day().month().year()))",
                     comment: "Developer section; the day a remembered computer was allowed")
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

extension View {
    /// The approval prompt of the network's questions, presented over
    /// whatever the app shows (the root of its scene)
    func adbApprovalPresenter(_ network: GuestAdbNetwork) -> some View {
        modifier(AdbApprovalPresenterModifier(network: network))
    }
}

private struct AdbApprovalPresenterModifier: ViewModifier {
    let network: GuestAdbNetwork
    @State private var presenter = AdbPromptPresenter()

    func body(content: Content) -> some View {
        content.onAppear { presenter.observe(network) }
    }
}

/// Presents the prompt with UIKit over the topmost presented view
/// controller of the active scene's key window (a sheet, a share sheet,
/// an alert): in the same window, so VoiceOver and the UI tests reach it.
/// While a question is open it checks twice a second that the prompt is
/// up (a presentation in progress, or one the app dismissed under it, puts
/// it back), and dismisses it once the question ended
@MainActor
final class AdbPromptPresenter {
    private weak var network: GuestAdbNetwork?
    private var host: UIHostingController<AdbApprovalPrompt>?
    private var watch: AnyCancellable?
    private var keeper: Task<Void, Never>?
    private let haptics = UINotificationFeedbackGenerator()

    func observe(_ network: GuestAdbNetwork) {
        guard self.network !== network else { return }
        self.network = network
        // @Published sends before it sets: the main queue's next turn reads the set value
        watch = network.$request.map { $0?.id }.removeDuplicates().receive(on: DispatchQueue.main)
            .sink { [weak self] id in
                MainActor.assumeIsolated { self?.questionChanged(open: id != nil) }
            }
    }

    private func questionChanged(open: Bool) {
        keeper?.cancel()
        if open { haptics.notificationOccurred(.warning) }
        keeper = Task { [weak self] in
            // bounded: a question lasts at most the runtime's 120 s, a dismissal a few tries
            for _ in 0..<600 {
                guard let self, !Task.isCancelled else { return }
                if self.network?.request != nil {
                    self.ensurePresented()
                } else if self.dismissed() {
                    return
                }
                try? await Task.sleep(for: .milliseconds(open ? 500 : 100))
            }
        }
    }

    private func ensurePresented() {
        if let host, host.presentingViewController != nil, !host.isBeingDismissed { return }
        guard let network, let top = Self.topmost(), top !== host, !top.isBeingPresented, !top.isBeingDismissed
        else { return }
        let h = host ?? {
            let h = UIHostingController(rootView: AdbApprovalPrompt(network: network))
            h.modalPresentationStyle = .overFullScreen
            h.modalTransitionStyle = .crossDissolve
            h.view.backgroundColor = .clear
            h.view.accessibilityViewIsModal = true
            return h
        }()
        host = h
        top.present(h, animated: true) {
            UIAccessibility.post(notification: .screenChanged, argument: h.view)
        }
    }

    /// Dismisses the prompt; true once it is not up
    private func dismissed() -> Bool {
        guard let host, host.presentingViewController != nil else { return true }
        if host.isBeingPresented || host.isBeingDismissed { return false }
        host.dismiss(animated: true)
        return false
    }

    private static func topmost() -> UIViewController? {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        let scene = scenes.first { $0.activationState == .foregroundActive } ?? scenes.first
        guard let window = scene?.windows.first(where: \.isKeyWindow) ?? scene?.windows.first else { return nil }
        var top = window.rootViewController
        while let next = top?.presentedViewController, !next.isBeingDismissed { top = next }
        return top
    }
}

/// The question: a dimmed screen and a card in the app's look
struct AdbApprovalPrompt: View {
    @ObservedObject var network: GuestAdbNetwork
    /// off for each question: the user chooses to remember a computer
    @State private var always = false
    /// Allow takes a tap only a moment after a question showed (a tap
    /// meant for what was there before reaches nothing)
    @State private var armed = false
    @AccessibilityFocusState private var titleFocused: Bool
    @Environment(\.dynamicTypeSize) private var typeSize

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
                    .accessibilityAddTraits(.isModal)
            }
        }
        .animation(.easeOut(duration: 0.2), value: network.request?.id)
        .tint(Theme.accentText)
        .task(id: network.request?.id) {
            always = false
            armed = false
            guard network.request != nil else { return }
            titleFocused = true
            try? await Task.sleep(for: .seconds(1))
            if !Task.isCancelled { armed = true }
        }
    }

    private func card(_ r: AdbKeyRequest) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            // all of it, or scrolled where the screen is too short (landscape, large text)
            ViewThatFits(in: .vertical) {
                details(r)
                ScrollView {
                    details(r)
                }
                .scrollBounceBehavior(.basedOnSize)
            }
            buttons(r)
        }
        .padding(20)
        .frame(maxWidth: 420)
        .background(Theme.cardBackground, in: RoundedRectangle(cornerRadius: Theme.cardRadius, style: .continuous))
        .shadow(color: .black.opacity(0.25), radius: 20, y: 8)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("guest.adb.prompt")
    }

    private func details(_ r: AdbKeyRequest) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: Theme.tileSpacing) {
                IconTile(systemImage: "terminal.fill")
                Text("Allow ADB from this computer?")
                    .font(.headline)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityAddTraits(.isHeader)
                    .accessibilityFocused($titleFocused)
            }
            VStack(alignment: .leading, spacing: 6) {
                Text("A computer at \(r.address) wants to control Android with adb.",
                     comment: "ADB prompt; the computer's IP address")
                    .fixedSize(horizontal: false, vertical: true)
                Text("The computer's RSA key fingerprint:")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                Text(verbatim: r.fingerprint)
                    .font(.footnote.monospaced())
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("guest.adb.prompt.fingerprint")
                if !r.name.isEmpty {
                    Text("It calls itself \(r.name).", comment: "ADB prompt; the name (user@host) the computer gives")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("guest.adb.prompt.name")
                }
            }
            Toggle(isOn: $always) {
                Text("Always allow from this computer")
                    .font(.subheadline)
            }
            .tint(Theme.accentText)
            .accessibilityIdentifier("guest.adb.prompt.always")
            Text("""
                Allow only computers you know: an allowed computer can run commands in Android, install and remove \
                apps, read and change its files and settings, and use its screen.
                """)
                .font(.footnote)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private func buttons(_ r: AdbKeyRequest) -> some View {
        HStack(spacing: 12) {
            Button(role: .cancel) {
                network.answer(id: r.id, allow: false, always: false)
            } label: {
                Text("Deny").frame(maxWidth: .infinity, minHeight: 34)
            }
            .buttonStyle(.bordered)
            .accessibilityIdentifier("guest.adb.prompt.deny")
            Button {
                network.answer(id: r.id, allow: true, always: always)
            } label: {
                Text("Allow").frame(maxWidth: .infinity, minHeight: 34)
            }
            .buttonStyle(.borderedProminent)
            .tint(Theme.accent)
            .disabled(!armed)
            .accessibilityIdentifier("guest.adb.prompt.allow")
        }
    }
}

// ---- on the guest screen ----

/// The panel's mark of ADB over the network: a terminal glyph while it
/// listens, filled in the accent while a computer is connected (`dot`: a
/// dot beside the collapsed handles, only while one is connected)
struct AdbPanelMark: View {
    @ObservedObject var network: GuestAdbNetwork
    var dot = false
    var angle: Double = 0

    var body: some View {
        switch network.status {
        case let .listening(_, _, connected) where connected > 0:
            if dot {
                Circle()
                    .fill(Theme.accent)
                    .frame(width: 7, height: 7)
                    .shadow(color: .black.opacity(0.3), radius: 1)
            } else {
                Image(systemName: "terminal.fill")
                    .font(.system(size: 8, weight: .bold))
                    .foregroundStyle(.white)
                    .frame(width: 17, height: 17)
                    .background(Theme.accent, in: Circle())
                    .rotationEffect(.degrees(angle))
            }
        case .listening where !dot:
            Image(systemName: "terminal")
                .font(.system(size: 9, weight: .semibold))
                .foregroundStyle(Theme.accentText)
                .frame(width: 17, height: 17)
                .background(.regularMaterial, in: Circle())
                .rotationEffect(.degrees(angle))
        default:
            EmptyView()
        }
    }
}

extension View {
    /// A banner at the top while a computer that just came in is shown
    /// (AdbArrival, a few seconds); `height` gets the points it takes from
    /// the top while it is shown, 0 once it is gone
    func adbArrivalBanner(_ network: GuestAdbNetwork, height: @escaping (CGFloat) -> Void = { _ in }) -> some View {
        overlay(alignment: .top) { AdbArrivalBanner(network: network, height: height) }
    }
}

private struct AdbArrivalBanner: View {
    @ObservedObject var network: GuestAdbNetwork
    let height: (CGFloat) -> Void

    var body: some View {
        ZStack {
            if let a = network.arrival {
                Label {
                    Text(verbatim: Self.text(a))
                        .lineLimit(2)
                } icon: {
                    Image(systemName: "terminal.fill").foregroundStyle(Theme.accentText)
                }
                .font(.footnote.weight(.semibold))
                .padding(.horizontal, 14)
                .padding(.vertical, 9)
                .background(.regularMaterial, in: Capsule())
                .padding(.top, 8)
                .padding(.horizontal, 24)
                .onGeometryChange(for: CGFloat.self) { $0.size.height } action: { height($0) }
                .transition(.move(edge: .top).combined(with: .opacity))
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("guest.adb.arrival")
            }
        }
        .animation(.easeOut(duration: 0.25), value: network.arrival?.id)
        .allowsHitTesting(false)
        .onChange(of: network.arrival?.id) { _, id in
            guard id != nil, let a = network.arrival else {
                height(0)
                return
            }
            UIAccessibility.post(notification: .announcement, argument: Self.text(a))
        }
    }

    private static func text(_ a: AdbArrival) -> String {
        if a.name.isEmpty {
            return String(localized: "A computer at \(a.address) connected with ADB",
                          comment: "Guest screen's banner; the computer's IP address")
        }
        return String(localized: "\(a.name) connected with ADB", comment: "Guest screen's banner; a computer's name")
    }
}
