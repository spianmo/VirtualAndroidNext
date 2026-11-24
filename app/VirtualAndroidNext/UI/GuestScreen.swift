// SPDX-License-Identifier: GPL-2.0-or-later
//
// The running guest, full screen: its display (frames and touches,
// GuestDisplayUIView) between a status bar (the state, the boot time, the
// guest's vibrations the haptics played and the seconds of its sound the
// speaker played, Stop, a menu with the log bundle, the readback
// screenshot and the host's clipboard pasted) and the Android keys (Back,
// Home, Recents, Volume down, Volume up and Power, whose long press holds
// it for the power menu: the virtio keyboard's keys) with the fingerprint
// sensor (a touch, checked with Face ID or Touch ID where the device has
// it set up) and the keyboard's toggle (text to the guest, GuestTextInput; the input
// method's composition is shown at the bottom of the display until it is
// committed). While the guest starts, boots or has failed, its state is
// shown over the display; a failure offers the log bundle. The screen
// stays portrait whatever the device's orientation (the guest's display
// is the device's own: Android rotates its content when its auto-rotate
// is on). Closing leaves a running guest running; the Device tab opens it
// again.
import LocalAuthentication
import SwiftUI
import UIKit

struct GuestScreen: View {
    @EnvironmentObject private var session: GuestSession
    @Environment(\.dismiss) private var dismiss
    @State private var shared: ShareItem?
    @State private var message: String?
    @State private var keyboard = false
    @State private var composition = ""

    var body: some View {
        VStack(spacing: 0) {
            statusBar
            GuestDisplay()
                .overlay { stateOverlay }
                .overlay(alignment: .bottom) {
                    if !composition.isEmpty {
                        Text(composition)
                            .font(.title3)
                            .padding(.horizontal, 12)
                            .padding(.vertical, 6)
                            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
                            .padding(.bottom, 16)
                            .accessibilityIdentifier("guest.composition")
                    }
                }
                .background {
                    GuestTextInput(active: $keyboard, composition: $composition)
                        .frame(width: 1, height: 1)
                        .opacity(0.01)
                }
            navigationKeys
        }
        .background(Color.black.ignoresSafeArea())
        .preferredColorScheme(.dark)
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
        .defersSystemGestures(on: .all)
        .onAppear { GuestOrientation.lockPortrait(true) }
        .onDisappear { GuestOrientation.lockPortrait(false) }
        .sheet(item: $shared) { item in ActivityView(items: [item.url]) }
        .alert("VirtualAndroidNext", isPresented: Binding(get: { message != nil }, set: { if !$0 { message = nil } })) {
            Button("OK", role: .cancel) { message = nil }
        } message: {
            Text(message ?? "")
        }
    }

    private var statusBar: some View {
        HStack(spacing: 12) {
            Button {
                dismiss()
            } label: {
                Image(systemName: "chevron.down")
            }
            .accessibilityLabel("Close")
            .accessibilityIdentifier("guest.close")
            VStack(alignment: .leading, spacing: 1) {
                Text(session.detail)
                    .font(.footnote.weight(.semibold))
                    .lineLimit(1)
                    .accessibilityIdentifier("guest.state")
                Text(subtitle)
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .accessibilityIdentifier("guest.subtitle")
            }
            Spacer()
            Menu {
                Button("Export log bundle", systemImage: "square.and.arrow.up") { exportLogs() }
                Button("Save screenshot", systemImage: "camera") { saveScreenshot() }
                    .disabled(session.phase != .running)
                Button("Paste the clipboard", systemImage: "doc.on.clipboard") { session.pasteHostClipboard() }
                    .disabled(session.phase != .running)
            } label: {
                Image(systemName: "ellipsis.circle")
            }
            .accessibilityIdentifier("guest.menu")
            if session.isActive {
                Button(role: .destructive) {
                    session.stop()
                } label: {
                    Label("Stop", systemImage: "stop.fill")
                }
                .disabled(session.phase == .stopping)
                .accessibilityIdentifier("guest.stop")
            }
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 8)
        .foregroundStyle(.white)
    }

    private var subtitle: String {
        var parts: [String] = []
        if let s = session.bootSeconds { parts.append(String(format: "booted in %.0f s", s)) }
        if session.vcpus > 0 { parts.append("\(session.vcpus) vCPUs") }
        if session.frames > 0 { parts.append("\(session.frames) frames") }
        if session.vibrations > 0 {
            parts.append(session.vibrations == 1 ? "1 vibration" : "\(session.vibrations) vibrations")
        }
        if session.soundSeconds >= 0.1 { parts.append(String(format: "%.1f s of sound", session.soundSeconds)) }
        return parts.isEmpty ? "Android in this app" : parts.joined(separator: " · ")
    }

    @ViewBuilder
    private var stateOverlay: some View {
        switch session.phase {
        case .running:
            EmptyView()
        case .failed:
            VStack(spacing: 12) {
                Image(systemName: "exclamationmark.triangle.fill").font(.largeTitle).foregroundStyle(.orange)
                Text(session.detail).multilineTextAlignment(.center).font(.callout)
                    .accessibilityIdentifier("guest.error")
                Button("Export log bundle") { exportLogs() }
                    .buttonStyle(.borderedProminent)
            }
            .padding(24)
            .foregroundStyle(.white)
        case .stopped:
            Text(session.detail).foregroundStyle(.secondary)
        default:
            if session.frames == 0 {
                VStack(spacing: 12) {
                    ProgressView().tint(.white)
                    Text(session.detail).font(.callout)
                    Text("Android boots in this app; the first boot of a device takes longest.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                }
                .padding(24)
                .foregroundStyle(.white)
            }
        }
    }

    private var navigationKeys: some View {
        HStack {
            navigationKey("arrowtriangle.backward", label: "Back", code: GuestKeys.back)
            navigationKey("circle", label: "Home", code: GuestKeys.home)
            navigationKey("square", label: "Recents", code: GuestKeys.appSwitch)
            navigationKey("speaker.minus", label: "Volume down", code: GuestKeys.volumeDown)
            navigationKey("speaker.plus", label: "Volume up", code: GuestKeys.volumeUp)
            powerKey
            Button {
                GuestFingerprint.touch(session)
            } label: {
                Image(systemName: GuestFingerprint.symbol)
                    .font(.title3)
                    .frame(maxWidth: .infinity, minHeight: 36)
            }
            .foregroundStyle(.white)
            .accessibilityLabel("Touch the fingerprint sensor")
            .accessibilityIdentifier("guest.fingerprint")
            Button {
                keyboard.toggle()
            } label: {
                Image(systemName: keyboard ? "keyboard.chevron.compact.down" : "keyboard")
                    .font(.title3)
                    .frame(maxWidth: .infinity, minHeight: 36)
            }
            .foregroundStyle(.white)
            .accessibilityLabel(keyboard ? "Hide the keyboard" : "Show the keyboard")
            .accessibilityIdentifier("guest.keyboard")
        }
        .padding(.vertical, 6)
        .disabled(session.phase != .running)
        .onChange(of: session.phase) { _, phase in
            if phase != .running { keyboard = false }
        }
    }

    /// Power: a tap presses it (the display off or on), a long press holds
    /// it 1.2 s (Android's power menu)
    private var powerKey: some View {
        Image(systemName: "power")
            .font(.title3)
            .frame(maxWidth: .infinity, minHeight: 36)
            .contentShape(Rectangle())
            .foregroundStyle(.white)
            .onTapGesture { session.press(GuestKeys.power) }
            .onLongPressGesture(minimumDuration: 0.5) { session.hold(GuestKeys.power, seconds: 1.2) }
            .accessibilityElement()
            .accessibilityAddTraits(.isButton)
            .accessibilityLabel("Power")
            .accessibilityIdentifier("guest.key.power")
            .accessibilityAction { session.press(GuestKeys.power) }
            .accessibilityAction(named: "Hold for the power menu") { session.hold(GuestKeys.power, seconds: 1.2) }
    }

    private func navigationKey(_ symbol: String, label: String, code: UInt16) -> some View {
        Button {
            session.press(code)
        } label: {
            Image(systemName: symbol)
                .font(.title3)
                .frame(maxWidth: .infinity, minHeight: 36)
        }
        .foregroundStyle(.white)
        .accessibilityLabel(label)
        .accessibilityIdentifier("guest.key.\(label.lowercased())")
    }

    private func exportLogs() {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("VirtualAndroidNext-logs.zip")
        do {
            try session.exportLogs(to: url)
            shared = ShareItem(url: url)
        } catch {
            message = "Cannot export the logs: \(error.localizedDescription)"
        }
    }

    private func saveScreenshot() {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("Android-screen.png")
        do {
            try session.saveScreen(to: url)
            shared = ShareItem(url: url)
        } catch {
            message = "Cannot read the screen back: \(error.localizedDescription)"
        }
    }
}

/// The guest's fingerprint sensor on the device: Face ID or Touch ID,
/// where it is set up, decides whose finger touches it
@MainActor
enum GuestFingerprint {
    static var symbol: String {
        let context = LAContext()
        _ = context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: nil)
        return context.biometryType == .faceID ? "faceid" : "touchid"
    }

    /// A touch: the owner's finger once the device's biometrics passed (or
    /// at once without them), another finger when they failed, none when
    /// the check was cancelled
    static func touch(_ session: GuestSession) {
        let context = LAContext()
        var error: NSError?
        guard context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: &error) else {
            press(session, GuestPeripheralDecision.fingerprint(biometrics: false, passed: false, cancelled: false))
            return
        }
        context.evaluatePolicy(.deviceOwnerAuthenticationWithBiometrics,
                               localizedReason: "Touch Android's fingerprint sensor") { passed, error in
            let cancelled = (error as? LAError).map { [.userCancel, .systemCancel, .appCancel].contains($0.code) }
                ?? false
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    press(session, GuestPeripheralDecision.fingerprint(biometrics: true, passed: passed,
                                                                       cancelled: cancelled))
                }
            }
        }
    }

    /// The finger down for half a second
    private static func press(_ session: GuestSession, _ finger: Int32?) {
        guard let finger else { return }
        session.fingerprint(finger)
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 500_000_000)
            session.fingerprint(0)
        }
    }
}

/// While the guest screen shows, the app stays portrait (AppDelegate)
@MainActor
enum GuestOrientation {
    static func lockPortrait(_ on: Bool) {
        AppDelegate.orientations = on ? .portrait : .all
        for case let scene as UIWindowScene in UIApplication.shared.connectedScenes {
            if on {
                scene.requestGeometryUpdate(.iOS(interfaceOrientations: .portrait)) { _ in }
            }
            for window in scene.windows {
                window.rootViewController?.setNeedsUpdateOfSupportedInterfaceOrientations()
            }
        }
    }
}

struct ShareItem: Identifiable {
    let url: URL
    var id: String { url.path }
}

/// The system's share sheet for files
struct ActivityView: UIViewControllerRepresentable {
    let items: [Any]

    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }

    func updateUIViewController(_ controller: UIActivityViewController, context: Context) {}
}

extension AppModel {
    /// Prepares the image's instance with the current settings (the Device
    /// screen's prepare: its data is kept) and boots it in this process
    func startGuest(_ image: InstalledImage, session: GuestSession, resetData: Bool = false) {
        guard let runtime = GuestConfiguration.bundledRuntime() else {
            alert = "This build has no guest: its core has no guest's frameworks for this SDK "
                + "(app/scripts/build-core.sh --runtime)."
            return
        }
        selectVMImage(image)
        var config = GuestConfiguration(kernel: runtime.kernel, gfx: runtime.gfx, instance: paths.instance(for: image),
                                        logs: paths.logs(for: image), image: image.dir.lastPathComponent)
        config.vcpus = launchOptions.vcpus
        config.adbPort = launchOptions.adbPort
        config.readbackPeriod = launchOptions.readbackPeriod
        config.peripherals = peripherals(for: image)
        session.start(config) { [weak self] in
            guard let self else { throw GuestError("The application is closing") }
            try await self.prepareForGuest(image, resetData: resetData)
        }
    }

    private func prepareForGuest(_ image: InstalledImage, resetData: Bool) async throws {
        await prepareBootPlan(for: image, resetData: resetData)
        guard bootPlanImage == image.id, case .ready = bootPlan else {
            throw GuestError(bootPlan.failureMessage ?? "The boot inputs were not prepared")
        }
    }
}
