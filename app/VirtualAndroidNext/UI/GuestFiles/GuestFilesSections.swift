// SPDX-License-Identifier: GPL-2.0-or-later
//
// The settings sheet's Apps and File browser sections (README.md, Guest
// screen): Install APK… (an APK picked in Files, copied into Android and
// installed, its progress and its outcome in the section), and Internal
// storage, which pushes the file browser (GuestFilesView) in the sheet.
// The document picker shows from the sheet's root (GuestSheetPresenter):
// one hung on a row of the Form ends when the statistics reload the rows.
import SwiftUI
import UniformTypeIdentifiers

struct GuestAppsSection: View {
    @EnvironmentObject private var session: GuestSession
    @StateObject private var installer: GuestApkInstaller
    @ObservedObject var presenter: GuestSheetPresenter

    init(service: any GuestFileService, presenter: GuestSheetPresenter) {
        _installer = StateObject(wrappedValue: GuestApkInstaller(service: service))
        self.presenter = presenter
    }

    private var running: Bool { session.phase == .running }
    private var enabled: Bool { running && !installer.working }

    @Environment(\.dynamicTypeSize) private var typeSize

    var body: some View {
        Section {
            Button {
                pick()
            } label: {
                // "From Files" beside the title, under it at accessibility
                // sizes (ValueRow's layout)
                let stacked = typeSize.isAccessibilitySize
                let layout = stacked ? AnyLayout(VStackLayout(alignment: .leading, spacing: 4))
                                     : AnyLayout(HStackLayout(alignment: .center, spacing: Theme.tileSpacing))
                layout {
                    HStack(spacing: Theme.tileSpacing) {
                        IconTile(systemImage: "arrow.down.to.line", style: enabled ? .accent : .neutral)
                        Text("Install APK…")
                            .foregroundStyle(enabled ? Theme.accentText : Color.secondary)
                            .layoutPriority(1)
                    }
                    if !stacked { Spacer(minLength: 8) }
                    // grey, not the button's tint
                    Text("From Files")
                        .foregroundStyle(Color(uiColor: .secondaryLabel))
                        .multilineTextAlignment(stacked ? .leading : .trailing)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .contentShape(Rectangle())
            }
            .disabled(!enabled)
            .accessibilityIdentifier("guest.settings.installApk")
            GuestInstallStatusRow(installer: installer)
        } header: {
            Text("Apps")
        } footer: {
            if running {
                Text("The app is copied into Android and installed there; an installed version of it is replaced.")
            } else {
                Text("Apps can be installed while Android runs.")
            }
        }
        .onChange(of: installer.working, initial: true) { _, working in presenter.setBusy("apps", working) }
        .onDisappear { presenter.setBusy("apps", false) }
    }

    private func pick() {
        installer.clear()
        if GuestPickerHook.takesFolder(apk: true) {
            if let apk = GuestPickerHook.files(apk: true).first { installer.install(host: apk, scoped: false) }
            return
        }
        let installer = installer
        presenter.picker = GuestPickRequest(types: GuestDocumentPicker.apkTypes) { urls in
            installer.install(host: urls[0], scoped: true)
        }
    }
}

/// An install's progress (with Cancel) or its outcome
struct GuestInstallStatusRow: View {
    @ObservedObject var installer: GuestApkInstaller

    static var slowStartText: String {
        String(localized: "Android could not compile it in time: it starts slowly until Android compiles it later.")
    }

    var body: some View {
        switch installer.state {
        case .idle:
            EmptyView()
        case .working(let t):
            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text(verbatim: t.name)
                        .lineLimit(1)
                        .truncationMode(.middle)
                    Spacer()
                    Button("Cancel", role: .cancel) { installer.cancel() }
                        .buttonStyle(.borderless)
                        .accessibilityIdentifier("guest.install.cancel")
                }
                if let f = t.fraction {
                    ProgressView(value: f)
                } else {
                    ProgressView().frame(maxWidth: .infinity, alignment: .leading)
                }
                Text(GuestTransferText.status(t))
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            }
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("guest.install.progress")
        case .done(let r):
            HStack(alignment: .firstTextBaseline, spacing: Theme.tileSpacing) {
                Image(systemName: r.installed ? "checkmark.circle.fill" : "exclamationmark.triangle.fill")
                    .foregroundStyle(r.installed ? Color.green : Theme.warning)
                VStack(alignment: .leading, spacing: 2) {
                    Text(verbatim: r.text)
                    if let detail = r.detail {
                        Text(verbatim: detail).font(.footnote).foregroundStyle(.secondary).lineLimit(4)
                    }
                    if r.slowStart {
                        Text(verbatim: Self.slowStartText)
                            .font(.footnote).foregroundStyle(.secondary)
                    }
                }
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier(r.installed ? "guest.install.done" : "guest.install.failed")
        case .failed(let e):
            HStack(alignment: .firstTextBaseline, spacing: Theme.tileSpacing) {
                Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Theme.warning)
                VStack(alignment: .leading, spacing: 2) {
                    Text(verbatim: e.localizedDescription)
                    if let detail = e.detail {
                        Text(verbatim: detail).font(.footnote).foregroundStyle(.secondary).lineLimit(4)
                    }
                }
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("guest.install.failed")
        }
    }
}

/// A transfer's state in words
enum GuestTransferText {
    static func status(_ t: GuestTransfer) -> String {
        switch (t.kind, t.phase) {
        case (.installing, .install):
            return String(localized: "Installing in Android…")
        case (.installing, .copy):
            return t.total > 0 ? String(localized: "Copying into Android: \(percent(t))")
                : String(localized: "Copying into Android…")
        case (.importing, _):
            return t.count > 1 ? String(localized: "Importing \(t.index) of \(t.count): \(percent(t))")
                : String(localized: "Importing: \(percent(t))")
        case (.exporting, _):
            return t.count > 1 ? String(localized: "Preparing \(t.index) of \(t.count): \(percent(t))")
                : String(localized: "Preparing: \(percent(t))")
        }
    }

    static func percent(_ t: GuestTransfer) -> String {
        (t.fraction ?? 0).formatted(.percent.precision(.fractionLength(0)))
    }
}

struct GuestFilesSection: View {
    @EnvironmentObject private var session: GuestSession
    @ObservedObject var presenter: GuestSheetPresenter
    /// Closes the settings sheet (the browser's Done)
    var done: () -> Void

    private var running: Bool { session.phase == .running }
    /// Not while the Apps section's install runs: the guest's files take one
    /// operation at a time
    private var enabled: Bool { running && !presenter.busy }

    var body: some View {
        Section {
            NavigationLink {
                GuestFilesView(service: session.files, presenter: presenter, done: done)
            } label: {
                HStack(spacing: Theme.tileSpacing) {
                    IconTile(systemImage: "folder.fill", style: enabled ? .accent : .neutral)
                    Text("Internal storage")
                }
            }
            .disabled(!enabled)
            .accessibilityIdentifier("guest.settings.files")
        } header: {
            Text("File browser")
        } footer: {
            if !running {
                Text("Android's files can be seen while it runs.")
            } else if presenter.busy {
                Text("The files can be seen once the install ends.")
            }
        }
    }
}
