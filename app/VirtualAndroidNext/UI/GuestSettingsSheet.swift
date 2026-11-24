// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's settings (README.md, Guest screen), behind the
// panel's gear: a grouped sheet of what this app can do for the running
// guest. Android: its state, boot time, vCPUs, display and the display of
// its next start; Clipboard: the host's text pasted into the guest;
// Diagnostics: the log bundle and the renderer's readback as a PNG; then
// Restart, Stop and Close. The host bridges' sections join between
// Diagnostics and the power section (hostSections).
import SwiftUI
import UIKit

struct GuestSettingsSheet: View {
    @EnvironmentObject private var session: GuestSession
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    /// The power menu's actions (GuestScreen's)
    var power: (GuestPowerAction) -> Void
    @State private var shared: ShareItem?
    @State private var message: String?
    @State private var confirmStop = false

    private var running: Bool { session.phase == .running }

    var body: some View {
        NavigationStack {
            Form {
                guestSection
                displaySection
                clipboardSection
                diagnosticsSection
                hostSections
                powerSection
            }
            .navigationTitle(Text("Settings"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    doneButton
                }
            }
        }
        .presentationDragIndicator(.visible)
        .sheet(item: $shared) { item in ActivityView(items: [item.url]) }
        .alert("VirtualAndroidNext", isPresented: Binding(get: { message != nil }, set: { if !$0 { message = nil } })) {
            Button("OK", role: .cancel) { message = nil }
        } message: {
            Text(message ?? "")
        }
        .confirmationDialog(Text("Stop Android?"), isPresented: $confirmStop, titleVisibility: .visible) {
            Button("Stop", role: .destructive) { power(.stop) }
                .accessibilityIdentifier("guest.settings.stop.confirm")
        } message: {
            Text("Cuts the guest's power, as pulling a phone's battery would.")
        }
    }

    @ViewBuilder
    private var doneButton: some View {
        let button = Button {
            dismiss()
        } label: {
            Image(systemName: "checkmark")
        }
        .accessibilityLabel(Text("Done"))
        .accessibilityIdentifier("guest.settings.done")
        if #available(iOS 26.0, *) {
            button.buttonStyle(.glassProminent)
        } else {
            button.buttonStyle(.borderedProminent).buttonBorderShape(.circle)
        }
    }

    // ---- Android ----

    private var guestSection: some View {
        Section {
            LabeledContent {
                Text(GuestScreen.phaseTitle(session.phase))
            } label: {
                Label("State", systemImage: "circle.fill")
                    .labelStyle(StatusLabelStyle(color: GuestScreen.phaseColor(session.phase)))
            }
            .accessibilityIdentifier("guest.settings.state")
            if let s = session.bootSeconds {
                LabeledContent {
                    Text("\(Int(s.rounded())) s")
                } label: {
                    Label("Booted in", systemImage: "timer")
                }
                .accessibilityIdentifier("guest.settings.boot")
            }
            if session.vcpus > 0 {
                LabeledContent {
                    Text(session.vcpus, format: .number)
                } label: {
                    Label("vCPUs", systemImage: "cpu")
                }
                .accessibilityIdentifier("guest.settings.vcpus")
            }
            HStack {
                Label("Frames", systemImage: "photo.stack")
                Spacer()
                Text(verbatim: "\(session.frames)")
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .accessibilityIdentifier("guest.settings.frames")
            }
            LabeledContent {
                Text(verbatim: "\(Int(session.guestSize.width)) × \(Int(session.guestSize.height))")
            } label: {
                Label("Display", systemImage: "rectangle.portrait")
            }
            .accessibilityIdentifier("guest.settings.displaySize")
        } header: {
            Text("Android")
        }
    }

    /// The display of the guest's next start (the launch option)
    private var displaySection: some View {
        Section {
            Picker(selection: $model.settings.chosenSkin) {
                ForEach(AppSettings.displaySkins, id: \.self) { skin in
                    Text(verbatim: model.settings.choice(for: skin).title).tag(skin)
                }
            } label: {
                Text("At the next start")
            }
            .pickerStyle(.inline)
            .labelsHidden()
            .accessibilityIdentifier("guest.settings.display")
            if displayPending {
                Button {
                    power(.restart)
                } label: {
                    Label("Restart to apply", systemImage: "arrow.clockwise")
                }
                .accessibilityIdentifier("guest.settings.apply")
            }
        } header: {
            Text("At the next start")
        } footer: {
            Text("A new display applies at the guest's next start (Restart).")
        }
    }

    /// The display of the next start differs from the guest's now
    private var displayPending: Bool {
        guard session.isActive, session.frames > 0 else { return false }
        let wh = model.settings.display.skin.split(separator: "x").compactMap { Double($0) }
        return wh.count == 2 && (wh[0] != session.guestSize.width || wh[1] != session.guestSize.height)
    }

    // ---- Clipboard ----

    private var clipboardSection: some View {
        Section {
            Button {
                session.pasteHostClipboard()
            } label: {
                Label("Paste the clipboard", systemImage: "doc.on.clipboard")
            }
            .disabled(!running)
            .accessibilityIdentifier("guest.settings.paste")
        } header: {
            Text("Clipboard")
        } footer: {
            Text("The text this device copied, typed into Android's focused field. What Android copies comes here by itself.")
        }
    }

    // ---- Diagnostics ----

    private var diagnosticsSection: some View {
        Section {
            Button {
                share { try GuestFiles.logBundle(session) }
            } label: {
                Label("Export log bundle", systemImage: "square.and.arrow.up")
            }
            .accessibilityIdentifier("guest.settings.export")
            Button {
                share { try GuestFiles.screenshot(session) }
            } label: {
                Label("Save screenshot", systemImage: "camera")
            }
            .disabled(!running)
            .accessibilityIdentifier("guest.settings.screenshot")
        } header: {
            Text("Diagnostics")
        }
    }

    // ---- the host bridges (sensors, camera, audio): their sections go here ----

    @ViewBuilder
    private var hostSections: some View {
        EmptyView()
    }

    // ---- power ----

    private var powerSection: some View {
        Section {
            Button {
                power(.restart)
            } label: {
                Label("Restart", systemImage: "arrow.clockwise")
            }
            .disabled(session.phase == .stopping || session.phase == .starting)
            .accessibilityIdentifier("guest.settings.restart")
            Button(role: .destructive) {
                confirmStop = true
            } label: {
                Label("Stop", systemImage: "stop.fill")
            }
            .disabled(!session.isActive || session.phase == .stopping)
            .accessibilityIdentifier("guest.settings.stop")
            Button {
                power(.close)
            } label: {
                Label("Close", systemImage: "chevron.down")
            }
            .accessibilityIdentifier("guest.settings.close")
        } footer: {
            Text("Close goes back to the library; Android keeps running.")
        }
    }

    private func share(_ make: () throws -> URL) {
        do {
            shared = ShareItem(url: try make())
        } catch {
            message = error.localizedDescription
        }
    }
}

/// A label whose icon is a small dot of the state's colour
private struct StatusLabelStyle: LabelStyle {
    var color: Color

    func makeBody(configuration: Configuration) -> some View {
        HStack {
            configuration.icon
                .font(.system(size: 10))
                .foregroundStyle(color)
                .frame(width: 28)
            configuration.title
        }
    }
}
