// SPDX-License-Identifier: GPL-2.0-or-later
//
// The macOS development viewer: boots an installed stock image in this
// process through the runtime's C API (van/vm.h) and shows the live guest
// display with input, the clipboard both ways and a log bundle export.
// Ad hoc signed, no team. The guest is the shared GuestSession (module
// VanVM); the viewer prepares its instance in Application Support. The
// image is the directory of an installed image (vanimg install, or the iOS
// app's store); the -VANImage <dir> argument picks one at launch,
// -VANAutoStart YES boots it, -VANVcpus N offers the kernel N vCPUs
// (default: the runtime's, 4 with at least 4 cores, else 1).
import AppKit
import SwiftUI
import UniformTypeIdentifiers

@main
struct ViewerApp: App {
    @NSApplicationDelegateAdaptor(ViewerDelegate.self) private var delegate
    @StateObject private var session = GuestSession()

    var body: some Scene {
        WindowGroup("VirtualAndroidNext Viewer") {
            ViewerView()
                .environmentObject(session)
                .onAppear { delegate.session = session }
        }
        .defaultSize(width: 480, height: 900)
        .commands {
            CommandGroup(after: .saveItem) {
                Button("Export Log Bundle…") { ViewerView.exportLogs(session) }
                    .keyboardShortcut("e", modifiers: [.command, .shift])
            }
        }
    }
}

final class ViewerDelegate: NSObject, NSApplicationDelegate {
    weak var session: GuestSession?

    func applicationDidBecomeActive(_ notification: Notification) {
        // another application may have copied: the guest gets it
        MainActor.assumeIsolated { session?.syncHostClipboard() }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationWillTerminate(_ notification: Notification) {
        MainActor.assumeIsolated { session?.shutdown() }
    }
}

struct ViewerView: View {
    @EnvironmentObject private var session: GuestSession
    @AppStorage("VANImage") private var imagePath = ""
    @State private var autoStarted = false

    private var image: URL? { imagePath.isEmpty ? nil : URL(fileURLWithPath: imagePath, isDirectory: true) }

    static var support: URL {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        return base.appendingPathComponent("VirtualAndroidNextViewer", isDirectory: true)
    }

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 8) {
                Button("Image…") { chooseImage() }
                    .disabled(session.isActive)
                Text(image?.lastPathComponent ?? "No image")
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .foregroundStyle(.secondary)
                Spacer()
                Text(verbatim: session.status.text())
                    .lineLimit(1)
                    .accessibilityIdentifier("state")
                if session.isActive {
                    Button("Stop") { session.stop() }
                } else {
                    Button("Start") { start() }
                        .disabled(image == nil)
                        .keyboardShortcut("r", modifiers: .command)
                }
            }
            .padding(8)
            GuestDisplay()
                .frame(minWidth: 240, minHeight: 400)
            HStack {
                Text("Frames: \(session.frames)")
                if session.vcpus > 0 { Text("vCPUs: \(session.vcpus)") }
                Spacer()
                Text(session.renderer).lineLimit(1).truncationMode(.middle)
            }
            .font(.caption)
            .foregroundStyle(.secondary)
            .padding(.horizontal, 8)
            .padding(.vertical, 4)
        }
        .onAppear {
            if !autoStarted, UserDefaults.standard.bool(forKey: "VANAutoStart") {
                autoStarted = true
                start()
            }
        }
    }

    /// Prepares the image's instance (720 x 1280 at 320 dpi, no boot
    /// animation, the debug ramdisk's timeout multiplier 20 for an
    /// interpreted guest; the data is kept) and boots it
    private func start() {
        guard let image else { return }
        guard let runtime = GuestConfiguration.bundledRuntime(),
              let profiles = Bundle.main.url(forResource: "profiles", withExtension: nil) else {
            session.fail(GuestFailure(.noGuest, "the kernel package, the renderer or the profiles are not in the application"))
            return
        }
        let name = image.lastPathComponent
        var config = GuestConfiguration(
            kernel: runtime.kernel, gfx: runtime.gfx,
            instance: Self.support.appendingPathComponent("instances/\(name)", isDirectory: true),
            logs: Self.support.appendingPathComponent("logs/\(name)", isDirectory: true), image: image.path)
        // -VANVcpus N; 0 or none: the runtime's default
        config.vcpus = UInt64(max(0, UserDefaults.standard.integer(forKey: "VANVcpus")))
        let instance = config.instance
        session.start(config) {
            var settings = Images.PrepareSettings()
            settings.skin = "720x1280"
            settings.lcdDensity = 320
            settings.noBootAnimation = true
            settings.hwTimeoutMultiplier = 20
            settings.timezone = TimeZone.current.identifier
            _ = try Images.prepare(installed: image, instance: instance,
                                   profiles: try ProfileSet(directory: profiles), settings: settings)
        }
    }

    private func chooseImage() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.message = "Choose an installed image (a directory with manifest.json)"
        if panel.runModal() == .OK, let url = panel.url { imagePath = url.path }
    }

    @MainActor
    static func exportLogs(_ session: GuestSession) {
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.zip]
        panel.nameFieldStringValue = "VirtualAndroidNext-logs.zip"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try session.exportLogs(to: url)
        } catch {
            NSAlert(error: error).runModal()
        }
    }
}

/// The display view in SwiftUI
struct GuestDisplay: NSViewRepresentable {
    @EnvironmentObject private var session: GuestSession

    func makeNSView(context: Context) -> GuestDisplayView {
        let view = GuestDisplayView(frame: .zero)
        view.session = session
        session.display = view
        DispatchQueue.main.async { view.window?.makeFirstResponder(view) }
        return view
    }

    func updateNSView(_ view: GuestDisplayView, context: Context) {}
}
