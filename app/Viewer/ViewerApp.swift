// SPDX-License-Identifier: GPL-2.0-or-later
//
// The macOS development viewer: boots an installed stock image in this
// process through the runtime's C API (van/vm.h) and shows the live guest
// display with input, the clipboard both ways and a log bundle export.
// Ad hoc signed, no team. The image is the directory of an installed image
// (vanimg install, or the iOS app's store); the -VANImage <dir> argument
// picks one at launch, -VANAutoStart YES boots it, -VANVcpus N offers the
// kernel N vCPUs (default: the runtime's, 4 with at least 4 performance
// cores, else 1).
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
    @State private var autoStarted = false

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 8) {
                Button("Image…") { chooseImage() }
                    .disabled(session.isActive)
                Text(session.image?.lastPathComponent ?? "No image")
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .foregroundStyle(.secondary)
                Spacer()
                Text(session.detail)
                    .lineLimit(1)
                    .accessibilityIdentifier("state")
                if session.isActive {
                    Button("Stop") { session.stop() }
                } else {
                    Button("Start") { session.start() }
                        .disabled(session.image == nil)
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
                session.start()
            }
        }
    }

    private func chooseImage() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.message = "Choose an installed image (a directory with manifest.json)"
        if panel.runModal() == .OK, let url = panel.url { session.image = url }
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
