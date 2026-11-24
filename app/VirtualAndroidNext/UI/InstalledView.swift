// SPDX-License-Identifier: GPL-2.0-or-later
//
// Downloads in progress, installed images (delete) and storage usage.
import SwiftUI

struct InstalledView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var downloads: DownloadManager
    let openDevice: () -> Void
    @State private var pendingDelete: InstalledImage?

    var body: some View {
        NavigationStack {
            List {
                if !downloads.jobs.isEmpty {
                    Section("Downloads") {
                        ForEach(downloads.jobs.values.sorted { $0.image.path < $1.image.path }) { job in
                            VStack(alignment: .leading, spacing: 6) {
                                Text(job.image.versionLabel).font(.headline)
                                Text("\(job.image.tagLabel) · r\(job.image.revision)")
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                                JobProgressView(job: job)
                            }
                            .padding(.vertical, 2)
                        }
                    }
                }
                Section("Installed images") {
                    if model.installed.isEmpty {
                        Text("No image is installed. Download one from the Images tab.")
                            .foregroundStyle(.secondary)
                            .accessibilityIdentifier("installed.empty")
                    }
                    ForEach(model.installed) { image in
                        InstalledRow(image: image, size: model.storage?.perImage[image.dir.path])
                            .swipeActions {
                                Button("Delete", role: .destructive) { pendingDelete = image }
                            }
                            .contextMenu {
                                Button("Use on the Device tab") {
                                    model.selectVMImage(image)
                                    openDevice()
                                }
                                Button("Delete", role: .destructive) { pendingDelete = image }
                            }
                    }
                }
                StorageSection()
            }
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

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Android \(image.android.isEmpty ? "?" : image.android) · API \(image.apiLevel)")
                .font(.headline)
            Text("\(image.tag) · r\(image.revision) · \(image.abi)")
                .font(.caption)
                .foregroundStyle(.secondary)
            HStack(spacing: 4) {
                SupportBadge(tier: image.tier)
                if image.verified {
                    Badge(verbatim: "SHA-1 verified", color: .green)
                } else {
                    Badge(verbatim: "Unverified", color: .red)
                }
                if let size {
                    Text(ByteFormat.string(size)).font(.caption).foregroundStyle(.secondary)
                }
            }
            if image.tier == 0 && !image.supportReason.isEmpty {
                Text(image.supportReason).font(.caption2).foregroundStyle(.orange)
            }
        }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("installedRow.\(image.storeID)")
    }
}

struct StorageSection: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        Section {
            if let s = model.storage {
                LabeledContent("Installed images", value: ByteFormat.string(s.images))
                LabeledContent("Virtual device data", value: ByteFormat.string(s.instances))
                LabeledContent("Downloads in progress", value: ByteFormat.string(s.downloads))
                LabeledContent("Catalog cache", value: ByteFormat.string(s.cache))
                LabeledContent("Total", value: ByteFormat.string(s.total))
                if let free = s.available {
                    LabeledContent("Free on this device", value: ByteFormat.string(free))
                }
            } else {
                ProgressView()
            }
        } header: {
            Text("Storage")
        } footer: {
            Text("Sizes count allocated space; disk images are sparse files.")
        }
    }
}

extension InstalledImage {
    /// "Android 17 · API 37.0"
    var versionLabel: String {
        "Android \(android.isEmpty ? "?" : android) · API \(apiLevel)"  // i18n-verbatim: the brand and its version
    }
}
