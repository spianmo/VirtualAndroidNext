// SPDX-License-Identifier: GPL-2.0-or-later
//
// One catalog image: select it, download it (after its licence), and what
// the index says of it (package, support, archive, licence).
import SwiftUI

struct ImageDetailView: View {
    @EnvironmentObject private var model: AppModel
    let imageID: CatalogImage.ID
    @State private var licenseRequest: CatalogImage?
    @State private var showLicense = false

    var body: some View {
        if let image = model.snapshot?.image(id: imageID) {
            content(image)
        } else {
            ContentUnavailableView {
                Label("Image not in the catalog", systemImage: "questionmark.square.dashed")
            } description: {
                Text(verbatim: imageID)
            }
        }
    }

    private func content(_ image: CatalogImage) -> some View {
        List {
            Section {
                HStack(alignment: .center, spacing: Theme.tileSpacing) {
                    IconTile(systemImage: "square.stack.3d.up.fill", style: image.supported ? .accent : .neutral)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(verbatim: image.versionLabel).font(.title3.weight(.semibold))
                        Text(verbatim: image.tagLabel).foregroundStyle(.secondary)
                        HStack(spacing: 4) {
                            SupportBadge(tier: image.tier)
                            Badge(verbatim: image.pageSizeLabel)
                            if image.preview { Badge("Preview", color: .purple) }
                            if image.id == model.snapshot?.defaultImage?.id {
                                Badge("Default", color: Theme.accentText)
                            }
                        }
                    }
                }
                if image.id == model.selectedImage?.id {
                    Label("Selected", systemImage: "checkmark.circle.fill")
                        .foregroundStyle(Theme.accentText)
                        .accessibilityIdentifier("detail.selected")
                } else {
                    Button("Select this image") { model.select(image) }
                        .accessibilityIdentifier("detail.select")
                }
                DownloadControls(image: image, requestDownload: { licenseRequest = image }, idPrefix: "detail")
                if image.supported, model.installedImage(for: image) == nil, let available = model.storage?.available,
                   available < StorageUsage.spaceNeeded(for: image) {
                    Label {
                        Text("""
                            About \(ByteFormat.string(StorageUsage.spaceNeeded(for: image))) of free space is \
                            needed to download and install it; \(ByteFormat.string(available)) is free.
                            """, comment: "Space needed and space free")
                    } icon: {
                        Image(systemName: "externaldrive.badge.exclamationmark")
                    }
                    .font(.footnote)
                    .foregroundStyle(Theme.warning)
                }
            }
            Section("Package") {
                row("Path", image.path, mono: true)
                row("Platform", image.platform)
                row("API level", image.apiLevel)
                row("Android", image.android.isEmpty ? "–" : image.android)
                if !image.codename.isEmpty { row("Codename", image.codename) }
                if image.extensionLevel > 0 { row("SDK extension", "\(image.extensionLevel)") }
                row("Tag", "\(image.tag) (\(image.tagLabel))")
                row("ABI", image.abi)
                row("Revision", "\(image.revision)")
                row("Channel", "\(image.channel) (\(channelName(image.channelIndex)))")
                if !image.vendor.isEmpty { row("Vendor", image.vendor) }
                row("Index", image.site)
            }
            Section("Support") {
                row("Status", image.supported
                    ? String(localized: "Tier \(image.tier) (profile \(image.profileID))", comment: "Support status")
                    : String(localized: "Unsupported", comment: "Support tier"))
                // a supported image's reason is its Status
                if !image.supported, !image.supportReason.isEmpty { row("Reason", image.localizedSupportReason) }
                row("Guest page size", image.pageSizeLabel)
            }
            Section("Archive") {
                row("Size", ByteFormat.string(image.size))
                row("SHA-1", image.sha1, mono: true)
                row("URL", image.url, mono: true)
            }
            Section("Licence") {
                row("Licence", image.licenseID, mono: true)
                if let warning = LicenseWarning.text(image.licenseID) {
                    Text(verbatim: warning).font(.footnote).foregroundStyle(Theme.warning)
                }
                Button("Read the licence") { showLicense = true }
            }
        }
        .listStyle(.insetGrouped)
        .navigationTitle(Text(verbatim: "API \(image.apiLevel) \(image.tag)"))
        .navigationBarTitleDisplayMode(.inline)
        .sheet(item: $licenseRequest) { image in
            LicenseSheet(image: image)
        }
        .sheet(isPresented: $showLicense) {
            LicenseTextView(image: image)
        }
    }

    /// A label of the catalog's fields and its value (data, not translated)
    private func row(_ label: LocalizedStringKey, _ value: String, mono: Bool = false) -> some View {
        LabeledContent {
            Text(verbatim: value)
                .font(mono ? .footnote.monospaced() : .body)
                .multilineTextAlignment(.trailing)
                .textSelection(.enabled)
        } label: {
            Text(label)
        }
    }

    /// The SDK repository's channel (0 stable .. 3 canary) in the user's language
    private func channelName(_ i: Int) -> String {
        switch i {
        case 0: String(localized: "stable", comment: "The SDK repository's channel 0")
        case 1: String(localized: "beta", comment: "The SDK repository's channel 1")
        case 2: String(localized: "dev", comment: "The SDK repository's channel 2")
        case 3: String(localized: "canary", comment: "The SDK repository's channel 3")
        default: "?"
        }
    }
}

/// The licence text alone, to read without downloading.
struct LicenseTextView: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    let image: CatalogImage

    var body: some View {
        NavigationStack {
            ScrollView {
                Group {
                    if let text = model.licenseText(for: image) {
                        Text(verbatim: text)
                    } else {
                        Text("The index has no text for \(image.licenseID).", comment: "A licence id")
                    }
                }
                .font(.footnote.monospaced())
                .textSelection(.enabled)
                .padding()
            }
            .navigationTitle(Text(verbatim: image.licenseID))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                }
            }
        }
        .tint(Theme.accentText)
    }
}
