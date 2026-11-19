// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI

struct SettingsView: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Picker("Source", selection: $model.settings.repository.choice) {
                        ForEach(RepositoryChoice.allCases) { Text($0.title).tag($0) }
                    }
                    .accessibilityIdentifier("settings.repository")
                    if model.settings.repository.choice == .custom {
                        TextField("https://mirror.example.org/AndroidSDK/", text: $model.settings.repository.customURL)
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                            .keyboardType(.URL)
                            .onSubmit { Task { await model.refreshCatalog() } }
                        if model.settings.repository.baseURL == nil {
                            Text("Enter an https URL with the layout of Google's repository.")
                                .font(.footnote)
                                .foregroundStyle(.red)
                        }
                    }
                    if let base = model.repositoryBase {
                        LabeledContent("Base URL") {
                            Text(base.absoluteString).font(.caption.monospaced()).textSelection(.enabled)
                        }
                    }
                    if model.launchOptions.repositoryOverride != nil {
                        Text("Set for this run by the -VANRepositoryURL launch argument.")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                    Button("Reload the catalog") { Task { await model.refreshCatalog() } }
                } header: {
                    Text("Repository")
                } footer: {
                    Text("The catalog and the images come from Google's SDK repository or a mirror of it. "
                         + "Every archive is checked against the SHA-1 published in Google's index.")
                }

                Section {
                    Picker("RAM", selection: $model.settings.ramMiB) {
                        ForEach(AppSettings.ramChoices, id: \.self) { mib in
                            Text(mib == 0 ? "Profile default" : ByteFormat.mib(UInt64(mib))).tag(mib)
                        }
                    }
                    .accessibilityIdentifier("settings.ram")
                    Picker("Userdata size", selection: $model.settings.userdataMiB) {
                        ForEach(AppSettings.userdataChoices, id: \.self) { mib in
                            Text(mib == 0 ? "Profile default" : ByteFormat.mib(mib)).tag(mib)
                        }
                    }
                    .accessibilityIdentifier("settings.userdata")
                    LabeledContent("This device's memory",
                                   value: ByteFormat.string(ProcessInfo.processInfo.physicalMemory))
                } header: {
                    Text("Virtual device")
                } footer: {
                    Text("Used the next time the boot plan is prepared. An existing userdata disk keeps its size "
                         + "until the device data is reset.")
                }

                Section("Storage") {
                    Button("Clear the catalog cache") { Task { await model.clearCatalogCache() } }
                    Text("Without a cache the catalog needs the network at the next start.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }

                Section("About") {
                    LabeledContent("Version", value: Self.version)
                    LabeledContent("Images library API", value: "\(Images.apiVersion)")
                    Text("VirtualAndroidNext is free software under the GNU GPL, version 2 or later. Android system "
                         + "images are not part of it: each user downloads them from Google under the licence shown "
                         + "before the download.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }
            }
            .navigationTitle("Settings")
            .onChange(of: model.settings.repository.choice) { _, _ in
                Task { await model.refreshCatalog() }
            }
        }
    }

    static var version: String {
        let info = Bundle.main.infoDictionary
        let short = info?["CFBundleShortVersionString"] as? String ?? "?"
        let build = info?["CFBundleVersion"] as? String ?? "?"
        return "\(short) (\(build))"
    }
}
