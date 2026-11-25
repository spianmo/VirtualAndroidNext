// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the image library shows: every arm64-v8a package of the catalog
// (latest revision, both page sizes, previews included), the default image,
// the licence texts, and the filters and grouping applied to them.
import Foundation

enum CatalogSource: Equatable, Sendable {
    /// Fetched now from the repository at `base`.
    case live(base: String, fetched: Date)
    /// Read from the on-disk cache (the repository did not answer).
    case cache(base: String, fetched: Date)

    var fetched: Date {
        switch self {
        case .live(_, let d), .cache(_, let d): return d
        }
    }

    /// The repository the archive URLs point at.
    var base: String {
        switch self {
        case .live(let b, _), .cache(let b, _): return b
        }
    }

    var isCache: Bool {
        if case .cache = self { return true }
        return false
    }
}

struct CatalogSnapshot: Sendable {
    /// arm64-v8a packages, newest revision of each path.
    var images: [CatalogImage]
    /// Android 17 (API 37.0, default tag) or the library's fallback.
    var defaultImage: CatalogImage?
    /// Licence id -> full text from the index.
    var licenses: [String: String]
    /// Packages the library could not use.
    var skipped: [String]
    /// Indexes that could not be fetched or parsed.
    var warnings: [String]
    var source: CatalogSource

    /// The query behind `images`: everything a user may browse.
    static let browseQuery = CatalogQuery(abi: "arm64-v8a", pageSize: 0, includePreviews: true,
                                          maxChannel: 3, tag: nil, api: nil, latestOnly: true,
                                          supportedOnly: false)

    init(catalog: ImageCatalog, source: CatalogSource, warnings: [String] = []) {
        images = catalog.select(Self.browseQuery)
        defaultImage = catalog.defaultImage()
        var texts: [String: String] = [:]
        for id in Set(images.map(\.licenseID)) where !id.isEmpty {
            if let text = catalog.licenseText(id) {
                texts[id] = text
            }
        }
        licenses = texts
        skipped = catalog.skipped
        self.warnings = warnings
        self.source = source
    }

    func image(id: CatalogImage.ID) -> CatalogImage? {
        images.first { $0.id == id }
    }

    /// The newest revision listed for a package path.
    func image(path: String) -> CatalogImage? {
        images.filter { $0.path == path }.max { $0.revision < $1.revision }
    }

    func licenseText(for image: CatalogImage) -> String? {
        licenses[image.licenseID]
    }
}

/// The user's filters of the catalog list.
struct CatalogFilters: Codable, Equatable, Sendable {
    var showPreviews = false
    var showUnsupported = true
    /// Primary tags to show; empty: every tag.
    var tags: Set<String> = []

    init(showPreviews: Bool = false, showUnsupported: Bool = true, tags: Set<String> = []) {
        self.showPreviews = showPreviews
        self.showUnsupported = showUnsupported
        self.tags = tags
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        showPreviews = try c.decodeIfPresent(Bool.self, forKey: .showPreviews) ?? false
        showUnsupported = try c.decodeIfPresent(Bool.self, forKey: .showUnsupported) ?? true
        tags = try c.decodeIfPresent(Set<String>.self, forKey: .tags) ?? []
    }

    func accepts(_ image: CatalogImage) -> Bool {
        if image.preview && !showPreviews { return false }
        if !image.supported && !showUnsupported { return false }
        if !tags.isEmpty && !tags.contains(image.tag) { return false }
        return true
    }
}

/// One Android version: every listed image of an API major.minor level.
struct CatalogSection: Identifiable, Equatable, Sendable {
    /// "37.0", "36.1", "36.0"
    var id: String
    /// "Android 17"; the codename when the release has no name yet.
    var title: String
    /// "API 37.0"
    var subtitle: String
    var apiMajor: Int
    var apiMinor: Int
    var images: [CatalogImage]
}

struct TagOption: Identifiable, Equatable, Sendable {
    var id: String
    var display: String
    var count: Int
}

enum CatalogOrdering {
    /// Phone images first, in the order a user is most likely to want them.
    static let preferredTags = ["default", "google_apis", "google_apis_playstore", "aosp_atd", "google_atd"]

    static func tagRank(_ tag: String) -> Int {
        preferredTags.firstIndex(of: tag) ?? preferredTags.count
    }

    /// Within a version: tag rank, 4 KiB before 16 KiB, stable before
    /// preview, base before extension images, then path.
    static func rowOrder(_ a: CatalogImage, _ b: CatalogImage) -> Bool {
        let ka = (tagRank(a.tag), a.tag, a.pageSize, a.preview ? 1 : 0, a.isExtension ? 1 : 0)
        let kb = (tagRank(b.tag), b.tag, b.pageSize, b.preview ? 1 : 0, b.isExtension ? 1 : 0)
        if ka != kb { return ka < kb }
        return a.path < b.path
    }
}

extension CatalogSnapshot {
    func filtered(_ f: CatalogFilters) -> [CatalogImage] {
        images.filter(f.accepts)
    }

    /// Filtered images grouped by Android version, newest first.
    func sections(_ f: CatalogFilters) -> [CatalogSection] {
        let groups = Dictionary(grouping: filtered(f)) { "\($0.apiMajor).\($0.apiMinor)" }
        return groups.map { key, images in
            let rows = images.sorted(by: CatalogOrdering.rowOrder)
            let first = rows[0]
            return CatalogSection(id: key, title: Self.versionTitle(rows), subtitle: "API " + Self.apiLabel(rows),
                                  apiMajor: first.apiMajor, apiMinor: first.apiMinor, images: rows)
        }
        .sorted { ($0.apiMajor, $0.apiMinor) > ($1.apiMajor, $1.apiMinor) }
    }

    /// Primary tags of the arm64 images, preferred phone tags first.
    var tags: [TagOption] {
        var display: [String: String] = [:]
        var count: [String: Int] = [:]
        for i in images {
            count[i.tag, default: 0] += 1
            if display[i.tag] == nil || display[i.tag]!.isEmpty {
                display[i.tag] = i.tagDisplay
            }
        }
        return count.keys
            .sorted { (CatalogOrdering.tagRank($0), $0) < (CatalogOrdering.tagRank($1), $1) }
            .map { TagOption(id: $0, display: display[$0].flatMap { $0.isEmpty ? nil : $0 } ?? $0,
                             count: count[$0] ?? 0) }
    }

    static func versionTitle(_ rows: [CatalogImage]) -> String {
        if let named = rows.first(where: { !$0.android.isEmpty }) {
            return "Android " + named.android  // i18n-verbatim: the brand and its version
        }
        if let code = rows.first(where: { !$0.codename.isEmpty }) {
            return String(localized: "Android \(code.codename.capitalized) (preview)",
                          comment: "Catalog section of a preview release; its codename")
        }
        return "Android (API \(rows[0].apiMajor))"  // i18n-verbatim: the brand and its version
    }

    /// The API level as published by the version's base image ("37.0",
    /// "36"), without the extension marker.
    static func apiLabel(_ rows: [CatalogImage]) -> String {
        let base = rows.first { !$0.isExtension && !$0.preview } ?? rows.first { !$0.isExtension } ?? rows[0]
        var level = base.apiLevel
        if level.hasSuffix("x") {
            level.removeLast()
        }
        if level.isEmpty || level.first?.isNumber != true {
            return base.apiMinor == 0 ? "\(base.apiMajor)" : "\(base.apiMajor).\(base.apiMinor)"
        }
        return level
    }
}

extension CatalogImage {
    /// "Android 17 · API 37.0"
    var versionLabel: String {
        let name = android.isEmpty ? (codename.isEmpty ? "Android" : "Android " + codename.capitalized)  // i18n-verbatim: the brand and its version
                                   : "Android " + android  // i18n-verbatim: the brand and its version
        return "\(name) · API \(apiLevel)"
    }

    var tagLabel: String { tagDisplay.isEmpty ? tag : tagDisplay }

    var pageSizeLabel: String {
        pageSize == 16384 ? String(localized: "16 KB pages", comment: "Guest page size")
                          : String(localized: "4 KB pages", comment: "Guest page size")
    }

    var supportLabel: String {
        supported ? String(localized: "Tier \(tier)", comment: "Support tier; its number")
                  : String(localized: "Unsupported", comment: "Support tier")
    }
}
