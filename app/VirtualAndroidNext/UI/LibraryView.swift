// SPDX-License-Identifier: GPL-2.0-or-later
//
// The image library: the selected image (Android 17 unless the user picked
// another), then every arm64-v8a image grouped by Android version.
import SwiftUI

struct ImageRoute: Hashable {
    var id: CatalogImage.ID
}

struct LibraryView: View {
    @EnvironmentObject private var model: AppModel
    @State private var licenseRequest: CatalogImage?
    @State private var path: [ImageRoute] = []

    var body: some View {
        NavigationStack(path: $path) {
            List {
                CatalogStatusSection()
                if let selected = model.selectedImage {
                    Section {
                        SelectedImageCard(image: selected, isDefault: model.isDefaultSelected,
                                          requestDownload: { licenseRequest = selected },
                                          showDetails: { path.append(ImageRoute(id: selected.id)) })
                    } header: {
                        Text("Selected image")
                    }
                }
                ForEach(model.sections) { section in
                    Section {
                        ForEach(section.images) { image in
                            NavigationLink(value: ImageRoute(id: image.id)) {
                                CatalogRow(image: image, selected: image.id == model.selectedImage?.id)
                            }
                            .accessibilityIdentifier("catalogRow.\(image.path)")
                        }
                    } header: {
                        HStack(alignment: .firstTextBaseline) {
                            Text(verbatim: section.title)
                            Spacer()
                            Text(verbatim: section.subtitle).font(.caption.monospacedDigit())
                        }
                        .accessibilityElement(children: .combine)
                        .accessibilityIdentifier("section.\(section.id)")
                    }
                }
                if model.snapshot != nil && model.sections.isEmpty {
                    Text("No image matches the filters.")
                        .foregroundStyle(.secondary)
                }
            }
            .listStyle(.insetGrouped)
            .navigationTitle("Android images")
            .navigationDestination(for: ImageRoute.self) { route in
                ImageDetailView(imageID: route.id)
            }
            .toolbar {
                ToolbarItem(placement: .primaryAction) { FilterMenu() }
            }
            .refreshable { await model.refreshCatalog() }
            .sheet(item: $licenseRequest) { image in
                LicenseSheet(image: image)
            }
        }
    }
}

struct CatalogStatusSection: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        switch model.catalogState {
        case .idle, .loading:
            Section {
                HStack(spacing: 12) {
                    ProgressView()
                    Text("Loading the catalog from \(hostLabel)…", comment: "The catalog's repository host")
                }
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("catalog.loading")
            }
        case .failed(let message):
            Section {
                VStack(alignment: .leading, spacing: 8) {
                    Label("The catalog could not be loaded", systemImage: "wifi.exclamationmark")
                        .font(.headline)
                    Text(verbatim: message).font(.footnote).foregroundStyle(.secondary)
                    CapsuleButton("Try again") { Task { await model.refreshCatalog() } }
                }
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("catalog.error")
            }
        case .loaded:
            if let snapshot = model.snapshot {
                let problems = snapshot.warnings.count + snapshot.skipped.count
                if snapshot.source.isCache || problems > 0 || model.profilesError != nil {
                    Section {
                        if snapshot.source.isCache {
                            Label {
                                Text("Offline: showing the catalog saved \(snapshot.source.fetched.formatted(date: .abbreviated, time: .shortened)).",
                                     comment: "The date and time of the cached catalog")
                            } icon: {
                                Image(systemName: "icloud.slash")
                            }
                            .font(.footnote)
                            .foregroundStyle(Theme.warning)
                            .accessibilityIdentifier("catalog.offline")
                        }
                        if problems > 0 {
                            DisclosureGroup {
                                ForEach(Array(snapshot.warnings.enumerated()), id: \.offset) {
                                    Text(verbatim: $0.element).font(.caption2)
                                }
                                if !snapshot.skipped.isEmpty {
                                    // the images library's reasons (English) under the app's line
                                    Text("Packages the images library skipped:",
                                         comment: "Catalog problems; the library's reasons follow, one per package")
                                        .font(.caption)
                                    ForEach(Array(snapshot.skipped.enumerated()), id: \.offset) {
                                        Text(verbatim: $0.element).font(.caption2).foregroundStyle(.secondary)
                                    }
                                }
                            } label: {
                                Text("\(problems) index problems", comment: "A count of problems in the indexes")
                            }
                            .font(.footnote)
                        }
                        if let e = model.profilesError {
                            // the reason on its own lines (a title and the library's words)
                            VStack(alignment: .leading, spacing: 2) {
                                Text("Profiles not loaded; support tiers are unknown.",
                                     comment: "The profiles' failure; its reason follows")
                                    .font(.footnote)
                                Text(verbatim: e).font(.caption2)
                            }
                            .foregroundStyle(Theme.danger)
                        }
                    }
                }
            }
        }
    }

    private var hostLabel: String {
        guard let base = model.repositoryBase else {
            return String(localized: "the repository", comment: "Loading the catalog from …")
        }
        return base.isFileURL ? String(localized: "a local mirror", comment: "Where an image comes from")
                              : (base.host ?? base.absoluteString)
    }
}

struct SelectedImageCard: View {
    @EnvironmentObject private var model: AppModel
    let image: CatalogImage
    let isDefault: Bool
    let requestDownload: () -> Void
    let showDetails: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .center, spacing: Theme.tileSpacing) {
                IconTile(systemImage: "square.stack.3d.up.fill", style: image.supported ? .accent : .neutral)
                VStack(alignment: .leading, spacing: 2) {
                    Text(verbatim: image.versionLabel)
                        .font(.title3.weight(.semibold))
                        .accessibilityIdentifier("selectedImage.title")
                    HStack(spacing: 6) {
                        Text(verbatim: image.tag)
                            .font(.subheadline.monospaced())
                            .accessibilityIdentifier("selectedImage.tag")
                        Text(verbatim: "· \(image.tagLabel)")
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                    }
                }
                Spacer(minLength: 4)
                if isDefault {
                    Badge("Default", color: Theme.accentText)
                        .accessibilityIdentifier("selectedImage.default")
                }
            }
            HStack(spacing: 6) {
                SupportBadge(tier: image.tier)
                Badge(verbatim: image.pageSizeLabel)
                Text(verbatim: "r\(image.revision) · \(ByteFormat.string(image.size))")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            HStack(alignment: .center) {
                DownloadControls(image: image, requestDownload: requestDownload, idPrefix: "selectedImage")
                Spacer(minLength: 8)
                // A button, not a NavigationLink: a link would turn the whole
                // row, download button included, into one tap target.
                CapsuleButton("Details", action: showDetails)
                    .accessibilityIdentifier("selectedImage.details")
            }
        }
        .padding(.vertical, 6)
    }
}

struct CatalogRow: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var downloads: DownloadManager
    let image: CatalogImage
    let selected: Bool

    var body: some View {
        HStack(alignment: .top, spacing: Theme.tileSpacing) {
            IconTile(systemImage: model.installedImage(for: image) != nil ? "internaldrive.fill" : "square.stack.3d.up",
                     style: image.supported ? .accent : .neutral)
            VStack(alignment: .leading, spacing: 3) {
                Text(verbatim: image.tagLabel)
                    .font(.body)
                    .lineLimit(2)
                Text(verbatim: "\(image.tag) · r\(image.revision) · \(ByteFormat.string(image.size)) · \(image.pageSizeLabel)")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                HStack(spacing: 4) {
                    SupportBadge(tier: image.tier)
                    if image.preview {
                        Badge("Preview", color: .purple)
                    }
                    if image.isExtension {
                        Badge("Extension", color: .gray)
                    }
                    if image.licenseWarning {
                        Badge("Restricted licence", color: Theme.warning)
                    }
                }
                if !image.supported {
                    Text(verbatim: image.localizedSupportReason)
                        .font(.caption2)
                        .foregroundStyle(Theme.warning)
                }
                if let job = downloads.jobs[image.id], let f = job.fraction {
                    UsageBar(fraction: f).padding(.top, 3)
                }
            }
            Spacer(minLength: 4)
            if model.installedImage(for: image) != nil {
                Image(systemName: "checkmark.seal.fill").foregroundStyle(.green)
                    .accessibilityLabel(Text("Installed"))
            }
            if selected {
                Image(systemName: "checkmark.circle.fill").foregroundStyle(Theme.accentText)
                    .accessibilityLabel(Text("Selected"))
            }
        }
        .padding(.vertical, 2)
    }
}

struct FilterMenu: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        Menu {
            Toggle("Show previews", isOn: $model.settings.filters.showPreviews)
            Toggle("Show unsupported", isOn: $model.settings.filters.showUnsupported)
            Section("Tags") {
                Button {
                    model.settings.filters.tags = []
                } label: {
                    if model.settings.filters.tags.isEmpty {
                        Label("All tags", systemImage: "checkmark")
                    } else {
                        Text("All tags")
                    }
                }
                ForEach(model.snapshot?.tags ?? []) { tag in
                    Toggle(isOn: Binding(
                        get: { model.settings.filters.tags.contains(tag.id) },
                        set: { on in
                            if on {
                                model.settings.filters.tags.insert(tag.id)
                            } else {
                                model.settings.filters.tags.remove(tag.id)
                            }
                        })) {
                        Text(verbatim: "\(tag.display) (\(tag.count))")
                    }
                }
            }
        } label: {
            Label("Filter", systemImage: "line.3.horizontal.decrease")
        }
        .accessibilityIdentifier("filterMenu")
    }
}
