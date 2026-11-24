// SPDX-License-Identifier: GPL-2.0-or-later
//
// Fetches the SDK catalog: the newest site list that exists
// (addons_list-7.xml, ...), then every system-image index it names, from
// Google's repository or a mirror with its layout. Parsing is the images
// library's. A successful fetch is cached on disk; when the repository does
// not answer, the cached catalog is used instead.
import Foundation

struct LoadedCatalog: Sendable {
    let catalog: ImageCatalog
    let snapshot: CatalogSnapshot
}

enum CatalogFetchError: LocalizedError, Equatable {
    case notFound(String)
    case http(String, Int)
    case noSiteList(String)
    case noIndex(String)

    var errorDescription: String? {
        switch self {
        case .notFound(let u):
            return String(localized: "\(u) does not exist", comment: "Catalog error; a URL")
        case .http(let u, let code):
            return String(localized: "\(u) answered HTTP \(code)", comment: "Catalog error; a URL and the HTTP status")
        case .noSiteList(let base):
            return String(localized: "no site list (addons_list-N.xml) could be read from \(base)",
                          comment: "Catalog error; the repository URL")
        case .noIndex(let base):
            return String(localized: "no system-image index could be read from \(base)",
                          comment: "Catalog error; the repository URL")
        }
    }
}

/// The cache: index files below the cache directory, in the repository's
/// layout, and catalog.json naming the files of the last successful fetch.
struct CatalogCacheManifest: Codable, Equatable {
    var format = 1
    var fetched: Date
    var base: String
    var siteList: String
    var indexes: [String]
}

actor CatalogService {
    static let manifestName = "catalog.json"

    let cacheDir: URL
    let profiles: ProfileSet?
    private let session: URLSession

    init(cacheDir: URL, profiles: ProfileSet?, session: URLSession = CatalogService.makeSession()) {
        self.cacheDir = cacheDir
        self.profiles = profiles
        self.session = session
    }

    /// Every request has a deadline: 20 s without data, 120 s in total.
    static func makeSession() -> URLSession {
        let c = URLSessionConfiguration.ephemeral
        c.timeoutIntervalForRequest = 20
        c.timeoutIntervalForResource = 120
        c.requestCachePolicy = .reloadIgnoringLocalCacheData
        c.waitsForConnectivity = false
        c.httpMaximumConnectionsPerHost = 6
        return URLSession(configuration: c)
    }

    /// The live catalog, or the cached one when the repository fails. A
    /// cancelled load throws CancellationError and reads no cache.
    func load(base: URL) async throws -> LoadedCatalog {
        do {
            return try await fetchLive(base: base)
        } catch {
            try Task.checkCancellation()
            if let cached = try? loadCache(base: base) {
                return cached
            }
            throw error
        }
    }

    func fetchLive(base: URL) async throws -> LoadedCatalog {
        let baseString = base.absoluteString
        let google = Images.googleBaseURL
        let catalog = ImageCatalog(profiles: profiles)

        var listName: String?
        var listData = Data()
        var siteURLs: [String] = []
        for name in Images.siteListNames {
            guard let url = URL(string: name, relativeTo: base)?.absoluteURL else { continue }
            do {
                listData = try await fetch(url)
            } catch CatalogFetchError.notFound {
                continue
            }
            // Parsed as if from Google, so site and archive URLs are Google's
            // until substitute_base() rewrites them for a mirror.
            siteURLs = try catalog.addSiteList(url: google + name, data: listData)
            listName = name
            break
        }
        guard let listName else { throw CatalogFetchError.noSiteList(baseString) }

        var rels: [String] = []
        var warnings: [String] = []
        for site in siteURLs {
            guard site.hasPrefix(google) else {
                warnings.append(String(localized: "site outside the repository skipped: \(site)",
                                       comment: "Catalog problem; a URL"))
                continue
            }
            let rel = String(site.dropFirst(google.count))
            guard !rel.isEmpty, !rel.contains(".."), !rel.hasPrefix("/") else {
                warnings.append(String(localized: "site skipped: \(site)", comment: "Catalog problem; a URL"))
                continue
            }
            rels.append(rel)
        }

        let fetched = await withTaskGroup(of: (Int, Result<Data, Error>).self) { group in
            for (i, rel) in rels.enumerated() {
                guard let url = URL(string: rel, relativeTo: base)?.absoluteURL else { continue }
                group.addTask { [session] in
                    do {
                        return (i, .success(try await Self.fetch(url, session: session)))
                    } catch {
                        return (i, .failure(error))
                    }
                }
            }
            var out: [Int: Result<Data, Error>] = [:]
            for await (i, r) in group {
                out[i] = r
            }
            return out
        }

        var added: [(rel: String, data: Data)] = []
        for (i, rel) in rels.enumerated() {
            switch fetched[i] {
            case .success(let data):
                do {
                    try catalog.addIndex(url: google + rel, data: data)
                    added.append((rel, data))
                } catch {
                    warnings.append("\(rel): \(error.localizedDescription)")
                }
            case .failure(let error):
                warnings.append("\(rel): \(error.localizedDescription)")
            case nil:
                warnings.append(String(localized: "\(rel): bad URL", comment: "Catalog problem; an index path"))
            }
        }
        guard !added.isEmpty else { throw CatalogFetchError.noIndex(baseString) }
        if baseString != google {
            catalog.substituteBase(baseString)
        }

        let now = Date()
        try? writeCache(siteList: (listName, listData), indexes: added, base: baseString, fetched: now)
        let snapshot = CatalogSnapshot(catalog: catalog, source: .live(base: baseString, fetched: now),
                                       warnings: warnings)
        return LoadedCatalog(catalog: catalog, snapshot: snapshot)
    }

    /// The catalog of the last successful fetch, with archive URLs on `base`;
    /// nil when there is no cache.
    func loadCache(base: URL) throws -> LoadedCatalog? {
        let manifestURL = cacheDir.appendingPathComponent(Self.manifestName)
        guard FileManager.default.fileExists(atPath: manifestURL.path) else { return nil }
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .iso8601
        let manifest = try dec.decode(CatalogCacheManifest.self, from: Data(contentsOf: manifestURL))
        let google = Images.googleBaseURL
        let catalog = ImageCatalog(profiles: profiles)
        var warnings: [String] = []
        var count = 0
        for rel in manifest.indexes where !rel.contains("..") && !rel.hasPrefix("/") {
            do {
                let data = try Data(contentsOf: cacheDir.appendingPathComponent(rel))
                try catalog.addIndex(url: google + rel, data: data)
                count += 1
            } catch {
                warnings.append(String(localized: "cached \(rel): \(error.localizedDescription)",
                                       comment: "Catalog problem; an index path and the reason"))
            }
        }
        guard count > 0 else { return nil }
        let baseString = base.absoluteString
        if baseString != google {
            catalog.substituteBase(baseString)
        }
        let snapshot = CatalogSnapshot(catalog: catalog, source: .cache(base: baseString, fetched: manifest.fetched),
                                       warnings: warnings)
        return LoadedCatalog(catalog: catalog, snapshot: snapshot)
    }

    func clearCache() throws {
        let fm = FileManager.default
        if fm.fileExists(atPath: cacheDir.path) {
            try fm.removeItem(at: cacheDir)
        }
        try fm.createDirectory(at: cacheDir, withIntermediateDirectories: true)
    }

    private func writeCache(siteList: (String, Data), indexes: [(rel: String, data: Data)], base: String,
                            fetched: Date) throws {
        let fm = FileManager.default
        try fm.createDirectory(at: cacheDir, withIntermediateDirectories: true)
        for (rel, data) in [(siteList.0, siteList.1)] + indexes.map({ ($0.rel, $0.data) }) {
            let file = cacheDir.appendingPathComponent(rel)
            try fm.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
            try data.write(to: file, options: .atomic)
        }
        let manifest = CatalogCacheManifest(fetched: fetched, base: base, siteList: siteList.0,
                                            indexes: indexes.map(\.rel))
        let enc = JSONEncoder()
        enc.dateEncodingStrategy = .iso8601
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try enc.encode(manifest).write(to: cacheDir.appendingPathComponent(Self.manifestName), options: .atomic)
    }

    private func fetch(_ url: URL) async throws -> Data {
        try await Self.fetch(url, session: session)
    }

    /// GET with the session's deadlines; 404/403 and a missing file are
    /// `notFound` (try the next site list), other failures are errors.
    static func fetch(_ url: URL, session: URLSession) async throws -> Data {
        let data: Data
        let response: URLResponse
        do {
            (data, response) = try await session.data(from: url)
        } catch let e as URLError where e.code == .fileDoesNotExist {
            throw CatalogFetchError.notFound(url.absoluteString)
        }
        if let http = response as? HTTPURLResponse {
            if http.statusCode == 404 || http.statusCode == 403 {
                throw CatalogFetchError.notFound(url.absoluteString)
            }
            guard (200..<300).contains(http.statusCode) else {
                throw CatalogFetchError.http(url.absoluteString, http.statusCode)
            }
        }
        return data
    }
}
