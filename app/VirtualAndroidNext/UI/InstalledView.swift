// SPDX-License-Identifier: GPL-2.0-or-later
//
// Downloads in progress and the installed images: their sizes, the one the
// Device tab boots, delete (with the virtual device made from it).
import SwiftUI

struct InstalledView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var downloads: DownloadManager
    let openDevice: () -> Void
    var openImages: () -> Void = {}
    @State private var pendingDelete: InstalledImage?

    var body: some View {
        NavigationStack {
            List {
                if !downloads.jobs.isEmpty {
                    Section("Downloads") {
                        ForEach(downloads.jobs.values.sorted { $0.image.path < $1.image.path }) { job in
                            HStack(alignment: .top, spacing: Theme.tileSpacing) {
                                IconTile(systemImage: "arrow.down.circle.fill")
                                VStack(alignment: .leading, spacing: 6) {
                                    Text(verbatim: job.image.versionLabel).font(.headline)
                                    Text(verbatim: "\(job.image.tagLabel) · r\(job.image.revision)")
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                    JobProgressView(job: job)
                                }
                            }
                            .padding(.vertical, 4)
                        }
                    }
                }
                if model.installed.isEmpty {
                    // the Device tab's empty state
                    Section {
                        EmptyStateCard(systemImage: "square.stack.3d.up.slash", title: "No image installed",
                                       message: "Download an Android image on the Images tab; the device boots it.",
                                       actionTitle: "Open Images", actionIdentifier: "installed.openImages",
                                       action: openImages)
                            .accessibilityElement(children: .contain)
                            .accessibilityIdentifier("installed.empty")
                            .listRowInsets(EdgeInsets())
                            .listRowBackground(Color.clear)
                    }
                }
                Section {
                    ForEach(model.installed) { image in
                        InstalledRow(image: image, size: model.storage?.perImage[image.dir.path],
                                     isDevice: image.id == model.vmImage?.id,
                                     use: {
                                         model.selectVMImage(image)
                                         openDevice()
                                     })
                            .swipeActions {
                                Button("Delete", role: .destructive) { pendingDelete = image }
                            }
                            .contextMenu {
                                Button("Use on the Device tab", systemImage: "iphone") {
                                    model.selectVMImage(image)
                                    openDevice()
                                }
                                Button("Delete", systemImage: "trash", role: .destructive) { pendingDelete = image }
                            }
                    }
                } header: {
                    if !model.installed.isEmpty {
                        Text("Installed images")
                    }
                } footer: {
                    if !model.installed.isEmpty {
                        Text("Sizes count allocated space. Swipe a row to delete its image.")
                    }
                }
            }
            .listStyle(.insetGrouped)
            .navigationTitle("Installed")
            .refreshable { model.refreshInstalled() }
            .confirmationDialog("Delete this image?", isPresented: Binding(
                get: { pendingDelete != nil }, set: { if !$0 { pendingDelete = nil } }),
                                titleVisibility: .visible, presenting: pendingDelete) { image in
                Button("Delete \(image.storeID) r\(image.revision)", role: .destructive) {
                    model.delete(image)
                }
            } message: { _ in
                Text("The image files and the virtual device data made from it are removed.")
            }
        }
    }
}

struct InstalledRow: View {
    let image: InstalledImage
    let size: UInt64?
    /// The Device tab boots this image
    let isDevice: Bool
    let use: () -> Void

    var body: some View {
        HStack(alignment: .center, spacing: Theme.tileSpacing) {
            IconTile(systemImage: "internaldrive.fill", style: image.tier > 0 ? .accent : .neutral)
            VStack(alignment: .leading, spacing: 4) {
                Text(verbatim: image.versionLabel)
                    .font(.headline)
                Text(verbatim: "\(image.tag) · r\(image.revision) · \(image.abi)")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                HStack(spacing: 4) {
                    SupportBadge(tier: image.tier)
                    if image.verified {
                        Badge("SHA-1 verified", color: .green)
                    } else {
                        Badge("Unverified", color: Theme.danger)
                    }
                    if let size {
                        Text(verbatim: ByteFormat.string(size)).font(.caption).foregroundStyle(.secondary)
                    }
                }
                if image.tier == 0 && !image.supportReason.isEmpty {
                    Text(verbatim: image.localizedSupportReason).font(.caption2).foregroundStyle(Theme.warning)
                }
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("installedRow.\(image.storeID)")
            Spacer(minLength: 4)
            if isDevice {
                Label("On the Device tab", systemImage: "checkmark.circle.fill")
                    .labelStyle(.iconOnly)
                    .foregroundStyle(Theme.accentText)
                    .font(.title3)
            } else {
                CapsuleButton("Use", action: use)
                    .accessibilityIdentifier("installedRow.use.\(image.storeID)")
            }
        }
        .padding(.vertical, 2)
    }
}

extension InstalledImage {
    /// "Android 17 · API 37.0"
    var versionLabel: String {
        "Android \(android.isEmpty ? "?" : android) · API \(apiLevel)"  // i18n-verbatim: the brand and its version
    }
}
