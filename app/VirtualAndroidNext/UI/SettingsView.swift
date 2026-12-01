// SPDX-License-Identifier: GPL-2.0-or-later
//
// The settings every device shares: the repository, the storage size of
// new device data, the boot options, native code (NativeCodeView) and the
// bring-up options; the app's storage use; about and licences. A device's own settings (vCPUs, RAM,
// backup) are on the Device tab.
import SwiftUI

struct SettingsView: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Picker(selection: $model.settings.repository.choice) {
                        ForEach(RepositoryChoice.allCases) { Text(verbatim: $0.title).tag($0) }
                    } label: {
                        TileLabel("Source", systemImage: "network")
                    }
                    .accessibilityIdentifier("settings.repository")
                    if model.settings.repository.choice == .custom {
                        TextField(text: $model.settings.repository.customURL) {
                            Text(verbatim: "https://mirror.example.org/AndroidSDK/")
                        }
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .keyboardType(.URL)
                        .onSubmit { Task { await model.refreshCatalog() } }
                        if model.settings.repository.baseURL == nil {
                            Text("Enter an https URL with the layout of Google's repository.")
                                .font(.footnote)
                                .foregroundStyle(Theme.danger)
                        }
                    }
                    if let base = model.repositoryBase {
                        LabeledContent("Base URL") {
                            Text(verbatim: base.absoluteString).font(.caption.monospaced()).textSelection(.enabled)
                        }
                    }
                    if model.arguments.repositoryOverride != nil {
                        Text("Set for this run by the -VANRepositoryURL launch argument.")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                    Button("Reload the catalog") { Task { await model.refreshCatalog() } }
                } header: {
                    Text("Repository")
                } footer: {
                    Text("""
                        The catalog and the images come from Google's SDK repository or a mirror of it. Every \
                        archive is checked against the SHA-1 published in Google's index.
                        """)
                }

                Section {
                    Picker(selection: $model.settings.userdataMiB) {
                        ForEach(AppSettings.userdataChoices, id: \.self) { mib in
                            if mib == 0 {
                                Text("Profile default").tag(mib)
                            } else {
                                Text(verbatim: ByteFormat.mib(mib)).tag(mib)
                            }
                        }
                    } label: {
                        TileLabel("Storage size", systemImage: "internaldrive.fill")
                    }
                    .accessibilityIdentifier("settings.userdata")
                } header: {
                    Text("New device data")
                } footer: {
                    Text("""
                        The size of a device's userdata disk when its data is made: at its first start, or after \
                        Erase on the Device tab. Afterwards Resize on the Device tab's Storage row grows it.
                        """)
                }

                Section {
                    Toggle(isOn: $model.settings.bootAnimation) {
                        TileLabel("Boot animation", systemImage: "sparkles")
                    }
                    .accessibilityIdentifier("settings.bootAnimation")
                } header: {
                    Text("Boot options")
                } footer: {
                    Text("""
                        Without the boot animation Android spends no time drawing it. Applies at the next start; \
                        Android 13 and 14 keep it, as their display composer crashes without it.
                        """)
                }

                Section {
                    NavigationLink {
                        NativeCodeView()
                    } label: {
                        NativeCodeRow()
                    }
                    .accessibilityIdentifier("settings.nativeCode")
                } header: {
                    Text("Performance")
                } footer: {
                    Text("""
                        Native code runs Android's busiest code as native iPhone code, made on this device and \
                        signed with your development certificate.
                        """)
                }

                Section {
                    Toggle(isOn: $model.settings.selinuxPermissive) {
                        VStack(alignment: .leading, spacing: 2) {
                            TileLabel("SELinux permissive", systemImage: "lock.open.fill",
                                      style: model.settings.selinuxPermissive ? .warning : .neutral)
                            Group {
                                if model.settings.selinuxPermissive {
                                    Text("Bring-up only: denials are logged, not enforced")
                                } else {
                                    Text("Off: the profile's mode, enforcing by default")
                                }
                            }
                            .font(.caption)
                            .foregroundStyle(model.settings.selinuxPermissive ? Theme.warning : Color.secondary)
                        }
                    }
                    .accessibilityIdentifier("settings.selinuxPermissive")
                    Picker(selection: $model.settings.hwTimeoutMultiplier) {
                        ForEach(AppSettings.hwTimeoutMultiplierChoices, id: \.self) { n in
                            if n == 0 {
                                Text("Off").tag(n)
                            } else {
                                Text(verbatim: "\(n)×").tag(n)
                            }
                        }
                    } label: {
                        TileLabel("Timeout multiplier", systemImage: "timer", style: .neutral)
                    }
                    .accessibilityIdentifier("settings.hwTimeoutMultiplier")
                } header: {
                    Text("Bring-up options")
                } footer: {
                    Text("""
                        For bringing up the device, not for normal use. SELinux stays enforcing unless this is \
                        on (the API 28 and 29 profiles are permissive by themselves); only userdebug images \
                        honour it, not the Play Store images (user builds). The timeout multiplier sets \
                        ro.hw_timeout_multiplier through the debug ramdisk, which also marks the device \
                        unlocked (verified boot orange); it needs API 32 or later, and prepare refuses it on \
                        older images.
                        """)
                }

                StorageSection()

                Section {
                    LabeledContent("Version") { Text(verbatim: AboutInfo.version) }
                }
                LicenceSection()
            }
            .navigationTitle("Settings")
            .onAppear { model.native.refresh() }
            .onChange(of: model.settings.repository.choice) { _, _ in
                Task { await model.refreshCatalog() }
            }
        }
    }
}

/// A form row's label: an icon tile and the title
struct TileLabel: View {
    private let title: LocalizedStringKey
    private let systemImage: String
    private let style: IconTile.Style

    init(_ title: LocalizedStringKey, systemImage: String, style: IconTile.Style = .accent) {
        self.title = title
        self.systemImage = systemImage
        self.style = style
    }

    var body: some View {
        HStack(spacing: Theme.tileSpacing) {
            IconTile(systemImage: systemImage, style: style)
            Text(title)
        }
    }
}

/// What the app's data takes on disk, and the space left
struct StorageSection: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        Section {
            if let s = model.storage {
                LabeledContent("Installed images") { Text(verbatim: ByteFormat.string(s.images)) }
                LabeledContent("Virtual device data") { Text(verbatim: ByteFormat.string(s.instances)) }
                LabeledContent("Downloads in progress") { Text(verbatim: ByteFormat.string(s.downloads)) }
                LabeledContent("Catalog cache") { Text(verbatim: ByteFormat.string(s.cache)) }
                LabeledContent("Total") { Text(verbatim: ByteFormat.string(s.total)) }
                    .accessibilityIdentifier("settings.storageTotal")
                if let free = s.available {
                    LabeledContent("Free on this device") { Text(verbatim: ByteFormat.string(free)) }
                }
            } else {
                ProgressView()
            }
            Button("Clear the catalog cache") { Task { await model.clearCatalogCache() } }
        } header: {
            Text("Storage")
        } footer: {
            Text("""
                Sizes count allocated space; disk images are sparse files. Without a cache the catalog needs \
                the network at the next start.
                """)
        }
    }
}
