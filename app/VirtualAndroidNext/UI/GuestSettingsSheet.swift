// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's settings (README.md, Guest screen), behind the
// panel's gear: a grouped sheet of what this app can do for the running
// guest. Android: its state, boot time, vCPUs, frames and display; Apps
// and the file browser (UI/GuestFiles/GuestFilesSections.swift);
// Statistics: the app's CPU share with a sparkline, its memory against its
// limit, the guest's frame rate, sampled once a second while shown, the
// guest's vibrations this device's haptics played and the seconds of the
// guest's sound its speaker played since the start, and the overlay on
// the display; Developer: ADB over the network (GuestDeveloperSection);
// the display of its next start; Keyboard: the iOS keyboard or the image's
// own Android keyboard (the default), at once (the instance's choice);
// Clipboard: the host's text pasted into the guest; Diagnostics: the log
// bundle and the renderer's readback as a PNG; then Restart, Stop and
// Close. The host bridges' sections join between Diagnostics and the
// power section (hostSections): Calls (GuestCallsSection: the outgoing
// calls' choice, a simulated incoming call, the in-call state line).
import SwiftUI
import UIKit

struct GuestSettingsSheet: View {
    @EnvironmentObject private var session: GuestSession
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var stats: GuestStatsMonitor
    @Environment(\.dismiss) private var dismiss
    /// The power menu's actions (GuestScreen's)
    var power: (GuestPowerAction) -> Void
    @State private var shared: ShareItem?
    @State private var message: String?
    @State private var confirmStop = false
    /// The pickers and share sheets of Apps and the file browser, shown
    /// from here (UI/GuestFiles/GuestSheetPresenter.swift)
    @StateObject private var presenter = GuestSheetPresenter()

    private var running: Bool { session.phase == .running }
    private var host: String { UIDevice.current.localizedModel }

    var body: some View {
        NavigationStack {
            Form {
                guestSection
                // Apps and the file browser (UI/GuestFiles)
                GuestAppsSection(service: session.files, presenter: presenter)
                GuestFilesSection(presenter: presenter) { presenter.leave { dismiss() } }
                statisticsSection
                GuestDeveloperSection()
                displaySection
                keyboardSection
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
        .guestSheetPresentations(presenter)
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
            presenter.leave { dismiss() }
        } label: {
            Image(systemName: "checkmark")
        }
        .accessibilityLabel(Text("Done"))
        .accessibilityIdentifier("guest.settings.done")
        // white on the accent's fill shade (the root's tint is its text
        // shade, light in dark mode)
        .tint(Theme.accent)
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
                Text(session.frames, format: .number)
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

    // ---- Statistics (sampled while the sheet is up) ----

    private var statisticsSection: some View {
        let s = stats.stats
        return Section {
            HStack {
                Label("CPU", systemImage: "cpu")
                Spacer()
                Sparkline(values: s.cpuHistory)
                    .frame(width: 64, height: 18)
                Text(verbatim: s.cpuText())
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .frame(minWidth: 44, alignment: .trailing)
                    .accessibilityIdentifier("guest.settings.cpu")
            }
            HStack {
                Label("Memory", systemImage: "memorychip")
                Spacer()
                if let share = s.memoryShare {
                    MeterBar(share: share)
                        .frame(width: 64)
                }
                Text(verbatim: s.memoryText())
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .accessibilityIdentifier("guest.settings.memory")
            }
            HStack {
                Label("Frame rate", systemImage: "gauge.with.dots.needle.33percent")
                Spacer()
                Group {
                    if let fps = s.framesPerSecond {
                        Text("\(fps) fps")
                    } else {
                        Text(verbatim: "–")
                    }
                }
                .foregroundStyle(.secondary)
                .monospacedDigit()
                .accessibilityIdentifier("guest.settings.fps")
            }
            HStack {
                Label("Vibrations", systemImage: "iphone.radiowaves.left.and.right")
                Spacer()
                Text(session.vibrations, format: .number)
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .accessibilityIdentifier("guest.settings.vibrations")
            }
            HStack {
                Label("Sound played", systemImage: "speaker.wave.2")
                Spacer()
                Text("\(session.soundSeconds, format: .number.precision(.fractionLength(1))) s")
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .accessibilityIdentifier("guest.settings.sound")
            }
            Toggle(isOn: $model.settings.statsOverlay) {
                Label("Show on screen", systemImage: "rectangle.inset.topleading.filled")
            }
            .accessibilityIdentifier("guest.settings.overlay")
        } header: {
            Text("Statistics")
        } footer: {
            let sampled = Text("This app's CPU share of all \(s.cores) cores and its memory against what iOS lets it use, sampled once a second while shown.")
            let since = Text("Since the start: Android's vibrations this \(host)'s haptics played and the seconds of Android's sound its speaker played.",
                             comment: "Guest settings; the host device's model")
            if s.memoryShare == nil {
                sampled + Text(verbatim: " ") + Text("No memory limit here (the Simulator).") + Text(verbatim: " ") + since
            } else {
                sampled + Text(verbatim: " ") + since
            }
        }
        .onAppear { stats.acquire() }
        .onDisappear { stats.release() }
    }

    // ---- Keyboard ----

    /// The guest's keyboard from now on (README.md, Keyboard), kept as the
    /// instance's choice; the panel's keyboard button stays the iOS keyboard's
    private var keyboardSection: some View {
        Section {
            GuestKeyboardPicker(selection: Binding(
                get: { session.keyboard ?? .appDefault },
                set: { choice in
                    if let instance = session.configuration?.image {
                        model.setKeyboard(choice, for: instance, session: session)
                    } else {
                        session.setKeyboard(choice)
                    }
                }))
                .accessibilityIdentifier("guest.settings.keyboard")
        } header: {
            Text("Keyboard")
        } footer: {
            VStack(alignment: .leading, spacing: 6) {
                Text("""
                    Android's own keyboard types English (Latin letters) only. For Chinese, use the iOS keyboard \
                    from the panel, or install an input method with Install APK… and choose it in Android's \
                    settings.
                    """, comment: "The guest settings sheet's Keyboard section's footer")
                if let note = keyboardLevelNote {
                    Text(note).accessibilityIdentifier("guest.settings.keyboard.note")
                }
            }
        }
    }

    /// The running device's level's keyboard note (GuestKeyboardChoice.levelNote)
    private var keyboardLevelNote: LocalizedStringResource? {
        guard let name = session.configuration?.image,
              let image = model.installed.first(where: { $0.dir.lastPathComponent == name }) else { return nil }
        return GuestKeyboardChoice.levelNote(apiMajor: image.apiMajor, android: image.android)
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
        // the calls (UI/GuestCallsViews.swift)
        GuestCallsSection()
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

/// The keyboard's choice as a segmented control (the Device tab's and the
/// sheet's): the iOS keyboard, then the Android keyboard
/// (GuestKeyboardChoice.allCases' order, which the UI tests count on)
struct GuestKeyboardPicker: View {
    @Binding var selection: GuestKeyboardChoice

    var body: some View {
        Picker(selection: $selection) {
            ForEach(GuestKeyboardChoice.allCases) { choice in
                Text(choice.title).tag(choice)
            }
        } label: {
            Text("Keyboard")
        }
        .pickerStyle(.segmented)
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
