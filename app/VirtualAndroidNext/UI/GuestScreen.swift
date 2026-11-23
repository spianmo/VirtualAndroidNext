// SPDX-License-Identifier: GPL-2.0-or-later
//
// The running guest, full screen: its display (frames and touches,
// GuestDisplayUIView) between a status bar (the state and the boot time,
// Stop, a menu with the log bundle, the readback screenshot and the
// host's clipboard pasted) and the Android navigation keys (Back, Home,
// Recents: the virtio keyboard's keys) with the keyboard's toggle (text to
// the guest, GuestTextInput; the input method's composition is shown at
// the bottom of the display until it is committed). While the guest starts, boots or
// has failed, its state is shown over the display; a failure offers the
// log bundle. Closing leaves a running guest running; the Device tab
// opens it again.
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
            alert = "This build has no guest: the iOS Simulator, or a build without the guest's frameworks "
                + "(app/scripts/build-core.sh --runtime)."
            return
        }
        selectVMImage(image)
        var config = GuestConfiguration(kernel: runtime.kernel, gfx: runtime.gfx, instance: paths.instance(for: image),
                                        logs: paths.logs(for: image), image: image.dir.lastPathComponent)
        config.vcpus = launchOptions.vcpus > 0 ? launchOptions.vcpus : GuestConfiguration.appVcpus
        config.adbPort = launchOptions.adbPort
        config.readbackPeriod = launchOptions.readbackPeriod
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
