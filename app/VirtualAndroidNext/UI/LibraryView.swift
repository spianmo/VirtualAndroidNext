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
                    Section("Selected image") {
                        SelectedImageCard(image: selected, isDefault: model.isDefaultSelected,
                                          requestDownload: { licenseRequest = selected },
                                          showDetails: { path.append(ImageRoute(id: selected.id)) })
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
                            Text(section.title)
                            Spacer()
                            Text(section.subtitle).font(.caption.monospacedDigit())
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
                    Text("Loading the catalog from \(hostLabel)…")
                }
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("catalog.loading")
            }
        case .failed(let message):
            Section {
                VStack(alignment: .leading, spacing: 8) {
                    Label("The catalog could not be loaded", systemImage: "wifi.exclamationmark")
                        .font(.headline)
                    Text(message).font(.footnote).foregroundStyle(.secondary)
                    Button("Try again") { Task { await model.refreshCatalog() } }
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
                            Label("Offline: showing the catalog saved \(snapshot.source.fetched.formatted(date: .abbreviated, time: .shortened)).",
                                  systemImage: "icloud.slash")
                                .font(.footnote)
                                .foregroundStyle(.orange)
                                .accessibilityIdentifier("catalog.offline")
                        }
                        if problems > 0 {
                            DisclosureGroup("\(problems) index problem(s)") {
                                ForEach(Array((snapshot.warnings + snapshot.skipped).enumerated()), id: \.offset) {
                                    Text($0.element).font(.caption2)
                                }
                            }
                            .font(.footnote)
                        }
                        if let e = model.profilesError {
                            Text("Profiles not loaded (\(e)); support tiers are unknown.")
                                .font(.footnote)
                                .foregroundStyle(.red)
                        }
                    }
                }
            }
        }
    }

    private var hostLabel: String {
        guard let base = model.repositoryBase else { return "the repository" }
        return base.isFileURL ? "a local mirror" : (base.host ?? base.absoluteString)
    }
}

struct SelectedImageCard: View {
    @EnvironmentObject private var model: AppModel
    let image: CatalogImage
    let isDefault: Bool
    let requestDownload: () -> Void
    let showDetails: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                Text(image.versionLabel)
                    .font(.title3.weight(.semibold))
                    .accessibilityIdentifier("selectedImage.title")
                Spacer()
                if isDefault {
                    Badge(verbatim: "Default", color: .accentColor)
                        .accessibilityIdentifier("selectedImage.default")
                }
            }
            HStack(spacing: 6) {
                Text(image.tag)
                    .font(.subheadline.monospaced())
                    .accessibilityIdentifier("selectedImage.tag")
                Text("· \(image.tagLabel)")
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
            HStack(spacing: 6) {
                SupportBadge(tier: image.tier)
                Badge(verbatim: image.pageSizeLabel)
                Text("r\(image.revision) · \(ByteFormat.string(image.size))")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            DownloadControls(image: image, requestDownload: requestDownload, idPrefix: "selectedImage")
            // A button, not a NavigationLink: a link would turn the whole
            // row, download button included, into one tap target.
            Button("Details", action: showDetails)
                .buttonStyle(.borderless)
                .font(.footnote)
                .accessibilityIdentifier("selectedImage.details")
        }
        .padding(.vertical, 4)
    }
}

struct CatalogRow: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var downloads: DownloadManager
    let image: CatalogImage
    let selected: Bool

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            VStack(alignment: .leading, spacing: 3) {
                Text(image.tagLabel)
                    .font(.body)
                    .lineLimit(2)
                Text("\(image.tag) · r\(image.revision) · \(ByteFormat.string(image.size)) · \(image.pageSizeLabel)")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                HStack(spacing: 4) {
                    SupportBadge(tier: image.tier)
                    if image.preview {
                        Badge(verbatim: "Preview", color: .purple)
                    }
                    if image.isExtension {
                        Badge(verbatim: "Extension", color: .indigo)
                    }
                    if image.licenseWarning {
                        Badge(verbatim: "Restricted licence", color: .orange)
                    }
                }
                if !image.supported {
                    Text(image.supportReason)
                        .font(.caption2)
                        .foregroundStyle(.orange)
                }
                if let job = downloads.jobs[image.id], let f = job.fraction {
                    ProgressView(value: f).progressViewStyle(.linear)
                }
            }
            Spacer(minLength: 4)
            if model.installedImage(for: image) != nil {
                Image(systemName: "internaldrive.fill").foregroundStyle(.green)
                    .accessibilityLabel("Installed")
            }
            if selected {
                Image(systemName: "checkmark.circle.fill").foregroundStyle(Color.accentColor)
                    .accessibilityLabel("Selected")
            }
        }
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
                    Toggle("\(tag.display) (\(tag.count))", isOn: Binding(
                        get: { model.settings.filters.tags.contains(tag.id) },
                        set: { on in
                            if on {
                                model.settings.filters.tags.insert(tag.id)
                            } else {
                                model.settings.filters.tags.remove(tag.id)
                            }
                        }))
                }
            }
        } label: {
            Label("Filter", systemImage: "line.3.horizontal.decrease.circle")
        }
        .accessibilityIdentifier("filterMenu")
    }
}
