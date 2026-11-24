// SPDX-License-Identifier: GPL-2.0-or-later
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
            ContentUnavailableView("Image not in the catalog", systemImage: "questionmark.square.dashed",
                                   description: Text(imageID))
        }
    }

    private func content(_ image: CatalogImage) -> some View {
        List {
            Section {
                VStack(alignment: .leading, spacing: 6) {
                    Text(image.versionLabel).font(.title3.weight(.semibold))
                    Text(image.tagLabel).foregroundStyle(.secondary)
                    HStack(spacing: 4) {
                        SupportBadge(tier: image.tier)
                        Badge(verbatim: image.pageSizeLabel)
                        if image.preview { Badge(verbatim: "Preview", color: .purple) }
                        if image.id == model.snapshot?.defaultImage?.id {
                            Badge(verbatim: "Default", color: .accentColor)
                        }
                    }
                }
                if image.id == model.selectedImage?.id {
                    Label("Selected", systemImage: "checkmark.circle.fill")
                        .foregroundStyle(Color.accentColor)
                        .accessibilityIdentifier("detail.selected")
                } else {
                    Button("Select this image") { model.select(image) }
                        .accessibilityIdentifier("detail.select")
                }
                DownloadControls(image: image, requestDownload: { licenseRequest = image }, idPrefix: "detail")
                if image.supported, model.installedImage(for: image) == nil, let available = model.storage?.available,
                   available < StorageUsage.spaceNeeded(for: image) {
                    Label("About \(ByteFormat.string(StorageUsage.spaceNeeded(for: image))) of free space is "
                          + "needed to download and install it; \(ByteFormat.string(available)) is free.",
                          systemImage: "externaldrive.badge.exclamationmark")
                        .font(.footnote)
                        .foregroundStyle(.orange)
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
                row("Status", image.supported ? "Tier \(image.tier) (profile \(image.profileID))" : "Unsupported")
                if !image.supportReason.isEmpty { row("Reason", image.supportReason) }
                row("Guest page size", image.pageSizeLabel)
            }
            Section("Archive") {
                row("Size", ByteFormat.string(image.size))
                row("SHA-1", image.sha1, mono: true)
                row("URL", image.url, mono: true)
            }
            Section("Licence") {
                row("Licence", image.licenseID, mono: true)
                if let warning = Images.licenseWarning(image.licenseID) {
                    Text(warning).font(.footnote).foregroundStyle(.orange)
                }
                Button("Read the licence") { showLicense = true }
            }
        }
        .navigationTitle("API \(image.apiLevel) \(image.tag)")
        .navigationBarTitleDisplayMode(.inline)
        .sheet(item: $licenseRequest) { image in
            LicenseSheet(image: image)
        }
        .sheet(isPresented: $showLicense) {
            LicenseTextView(image: image)
        }
    }

    private func row(_ label: String, _ value: String, mono: Bool = false) -> some View {
        LabeledContent(label) {
            Text(value)
                .font(mono ? .footnote.monospaced() : .body)
                .multilineTextAlignment(.trailing)
                .textSelection(.enabled)
        }
    }

    private func channelName(_ i: Int) -> String {
        ["stable", "beta", "dev", "canary"].indices.contains(i) ? ["stable", "beta", "dev", "canary"][i] : "?"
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
                Text(model.licenseText(for: image) ?? "The index has no text for \(image.licenseID).")
                    .font(.footnote.monospaced())
                    .textSelection(.enabled)
                    .padding()
            }
            .navigationTitle(image.licenseID)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                }
            }
        }
    }
}
