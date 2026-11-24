// SPDX-License-Identifier: GPL-2.0-or-later
//
// The About sheet behind the Device tab's info button: the app's version,
// the image the device boots, the app's licence, and the notices of the
// embedded binaries the build ships (Acknowledgements/ in the bundle,
// app/README.md "The guest's frameworks"), each readable in full.
import SwiftUI

/// The app's name and version as the bundle has them
enum AboutInfo {
    static var appName: String {
        let info = Bundle.main.localizedInfoDictionary ?? [:]
        let base = Bundle.main.infoDictionary ?? [:]
        return (info["CFBundleDisplayName"] ?? base["CFBundleDisplayName"] ?? base["CFBundleName"]) as? String
            ?? "VirtualAndroid"
    }

    static var version: String {
        let info = Bundle.main.infoDictionary
        let short = info?["CFBundleShortVersionString"] as? String ?? "?"
        let build = info?["CFBundleVersion"] as? String ?? "?"
        return "\(short) (\(build))"
    }

    /// Acknowledgements/ of the bundle; nil in a build that embeds no guest
    static var notices: URL? {
        guard let url = Bundle.main.url(forResource: "Acknowledgements", withExtension: nil),
              FileManager.default.fileExists(atPath: url.appendingPathComponent("README.txt").path) else {
            return nil
        }
        return url
    }
}

struct AboutSheet: View {
    @Environment(\.dismiss) private var dismiss
    let image: InstalledImage?

    var body: some View {
        NavigationStack {
            List {
                Section {
                    VStack(spacing: 6) {
                        IconTile(systemImage: "iphone.gen3", style: .accent)
                            .scaleEffect(1.6)
                            .padding(.vertical, 12)
                        Text(verbatim: AboutInfo.appName).font(.title2.weight(.bold))
                        Text("Version \(AboutInfo.version)", comment: "About: the app's version")
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                            .accessibilityIdentifier("about.version")
                    }
                    .frame(maxWidth: .infinity)
                    .listRowBackground(Color.clear)
                }
                if let image {
                    Section("Virtual device") {
                        LabeledContent("Android") { Text(verbatim: image.versionLabel) }
                        LabeledContent("Image") { Text(verbatim: "\(image.tag) r\(image.revision)") }
                        LabeledContent("Profile") {
                            Text(verbatim: image.profileID.isEmpty ? "–" : image.profileID).font(.body.monospaced())
                        }
                    }
                }
                LicenceSection()
            }
            .navigationTitle("About")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                        .accessibilityIdentifier("about.done")
                }
            }
        }
        .tint(Theme.accentText)
    }
}

/// The app's licence, the notices it ships, the images' licences
struct LicenceSection: View {
    var body: some View {
        Section {
            Text("""
                \(AboutInfo.appName) is free software under the GNU GPL, version 2 or later. Android system \
                images are not part of it: each user downloads them from Google under the licence shown \
                before the download.
                """, comment: "About: the app's name")
                .font(.footnote)
                .foregroundStyle(.secondary)
            LabeledContent("Images library API") { Text(verbatim: "\(Images.apiVersion)") }
            if let notices = AboutInfo.notices {
                NavigationLink {
                    NoticesView(directory: notices)
                } label: {
                    Label("Notices of the embedded software", systemImage: "doc.text")
                }
                .accessibilityIdentifier("about.notices")
            } else {
                Text("This build embeds no guest, so it ships no notices of other software.")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            }
        } header: {
            Text("Licences")
        }
    }
}

/// The files of Acknowledgements/, README.txt first, each opened in full
struct NoticesView: View {
    let directory: URL

    private var files: [String] {
        let fm = FileManager.default
        guard let e = fm.enumerator(at: directory, includingPropertiesForKeys: [.isRegularFileKey]) else { return [] }
        var out: [String] = []
        for case let url as URL in e where (try? url.resourceValues(forKeys: [.isRegularFileKey]))?.isRegularFile == true {
            out.append(String(url.path.dropFirst(directory.path.count + 1)))
        }
        return out.sorted { a, b in
            a == "README.txt" ? true : (b == "README.txt" ? false : a.localizedStandardCompare(b) == .orderedAscending)
        }
    }

    var body: some View {
        List(files, id: \.self) { name in
            NavigationLink {
                NoticeTextView(file: directory.appendingPathComponent(name), title: name)
            } label: {
                Text(verbatim: name).font(.callout.monospaced())
            }
        }
        .navigationTitle("Notices")
        .navigationBarTitleDisplayMode(.inline)
    }
}

/// One notice file (the licences are their authors' texts, in English)
struct NoticeTextView: View {
    let file: URL
    let title: String

    var body: some View {
        ScrollView {
            Text(verbatim: (try? String(contentsOf: file, encoding: .utf8)) ?? "")
                .font(.caption.monospaced())
                .textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding()
        }
        .navigationTitle(Text(verbatim: title))
        .navigationBarTitleDisplayMode(.inline)
    }
}
