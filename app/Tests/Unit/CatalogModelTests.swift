// SPDX-License-Identifier: GPL-2.0-or-later
//
// The library model over the synthetic SDK repository, parsed by the images
// library through its C API: fetching and caching, the default selection,
// grouping by Android version and the filters.
import Foundation
import XCTest

@MainActor
final class CatalogModelTests: XCTestCase {
    private func loadFixture(cache: URL) async throws -> LoadedCatalog {
        let service = CatalogService(cacheDir: cache, profiles: try Fixtures.profiles())
        return try await service.fetchLive(base: Fixtures.repository)
    }

    /// The library's reasons in the user's language: every reason of an
    /// unsupported image of the fixture is one of the kinds the app says
    /// itself (none shown in the library's English), each kind with the
    /// image's own fields; a supported image's reason is its tier
    func testSupportReasonsAreTheApps() async throws {
        let snap = try await loadFixture(cache: try Fixtures.scratch(self)).snapshot
        let unsupported = snap.images.filter { !$0.supported }
        XCTAssertFalse(unsupported.isEmpty)
        for image in unsupported {
            XCTAssertFalse(image.supportReason.isEmpty, image.path)
            XCTAssertNotNil(SupportReason.kind(image.supportReason),
                            "\(image.path): \(image.supportReason) is a kind the app says itself")
        }
        XCTAssertTrue(unsupported.contains { SupportReason.kind($0.supportReason) == .pageSize }, "a 16 KiB image")
        XCTAssertTrue(unsupported.contains { SupportReason.kind($0.supportReason) == .belowAPI28 }, "below API 28")
        // 28-32: their profiles' notes, each in the app's words
        let byAPI = Dictionary(grouping: unsupported.filter { $0.tag == "default" }, by: \.apiMajor)
        for (api, kind) in [(28, SupportReason.Kind.selinuxPolicy), (29, .selinuxPolicy), (30, .ionAndPipeAdb),
                            (31, .multipleVcpus), (32, .multipleVcpus)] {
            let image = try XCTUnwrap(byAPI[api]?.first, "API \(api) default is unsupported")
            XCTAssertEqual(SupportReason.kind(image.supportReason), kind, "API \(api)")
            XCTAssertNotEqual(image.localizedSupportReason, image.supportReason, "API \(api): the app's words")
        }
        XCTAssertTrue(snap.images.filter { $0.apiMajor >= 33 && $0.pageSize == 4096 && $0.tag == "default" }
            .allSatisfy(\.supported), "33-37 supported")
        let supported = try XCTUnwrap(snap.images.first { $0.supported })
        XCTAssertNil(SupportReason.kind(supported.supportReason), "a tier: shown as the Status")
        XCTAssertEqual(supported.localizedSupportReason, supported.supportReason)

        // each kind, as the library words it (images/src/catalog.cpp)
        func text(_ reason: String) -> String {
            SupportReason.text(reason, abi: "x86_64", apiMajor: 27, android: "8.1")
        }
        XCTAssertEqual(text("ABI x86_64 is not arm64-v8a"), "ABI x86_64 is not arm64-v8a")
        XCTAssertEqual(text("16 KiB page-size image (page_size_16kb); the kernel offers 4 KiB guest pages only"),
                       "16 KiB page-size image: the kernel offers 4 KiB guest pages only")
        XCTAssertEqual(text("API 27 (Android 8.1) is below 28 and not supported yet"),
                       "API 27 (Android 8.1) is below 28 and not supported yet")
        XCTAssertEqual(text("no profiles loaded"), "The app's profiles are missing.")
        XCTAssertEqual(text("no profile for API 38.0"), "No profile for API 38.0")
        XCTAssertEqual(text("form factor 'android-wear' has no profile (phone images only)"),
                       "No profile for the form factor android-wear: phone images only")
        XCTAssertEqual(text("profile marks API 29 unsupported"), "The profile of API 29 marks it unsupported")
        func note(_ reason: String, android: String) -> String {
            SupportReason.text(reason, abi: "arm64-v8a", apiMajor: 0, android: android)
        }
        XCTAssertEqual(note("Android 12 and 12L run corrupted on more than one vCPU (ART and system_server crash); "
                            + "not supported until that is fixed", android: "12L"),
                       "Android 12L crashes on more than one vCPU; not supported until that is fixed")
        XCTAssertEqual(note("Android 11 needs the ION allocator and adb over the goldfish pipe, which the kernel and "
                            + "the runtime do not have", android: "11"),
                       "Android 11 needs the ION memory allocator and adb over the goldfish pipe, which the app's "
                       + "kernel and runtime do not have")
        XCTAssertEqual(note("Android 10's SELinux policy cannot run enforcing on this kernel", android: "10"),
                       "The SELinux policy of Android 10 cannot run in enforcing mode on the app's kernel")
        XCTAssertEqual(text("a profile's own note"), "a profile's own note", "another kind: as it is")
        XCTAssertEqual(text("tier 1 (profile api37.0)"), "tier 1 (profile api37.0)")
    }

    func testCAPIVersionMatchesHeader() {
        XCTAssertEqual(Images.apiVersion, Images.headerAPIVersion)
        XCTAssertEqual(Images.siteListNames.first, "addons_list-7.xml")
        XCTAssertEqual(Images.googleBaseURL, RepositorySetting.googleBase)
        XCTAssertEqual(Images.androidReleaseName(apiMajor: 37), "17")
        XCTAssertEqual(Images.sha1Hex("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d")
    }

    func testFixtureCatalogListsArm64ImagesWithMirrorURLs() async throws {
        let loaded = try await loadFixture(cache: try Fixtures.scratch(self))
        let snap = loaded.snapshot
        guard case .live(let base, _) = snap.source else { return XCTFail("not a live catalog") }
        XCTAssertEqual(base, Fixtures.repository.absoluteString)
        XCTAssertTrue(snap.warnings.isEmpty, "\(snap.warnings)")
        XCTAssertTrue(snap.skipped.isEmpty, "\(snap.skipped)")
        XCTAssertGreaterThan(snap.images.count, 15)
        XCTAssertTrue(snap.images.allSatisfy { $0.abi == "arm64-v8a" })
        XCTAssertTrue(snap.images.allSatisfy { $0.url.hasPrefix(Fixtures.repository.absoluteString) },
                      "archive URLs are rewritten to the repository base")
        XCTAssertTrue(snap.images.allSatisfy { $0.sha1.count == 40 })
        // The newest revision of each path only.
        let api37 = snap.images.filter { $0.path == Fixtures.defaultPath }
        XCTAssertEqual(api37.map(\.revision), [6])
        XCTAssertEqual(Set(snap.images.map(\.path)).count, snap.images.count)
        // Both page sizes are listed; 16 KiB images are unsupported.
        let k16 = snap.images.filter { $0.pageSize == 16384 }
        XCTAssertFalse(k16.isEmpty)
        XCTAssertTrue(k16.allSatisfy { !$0.supported && !$0.supportReason.isEmpty })
        XCTAssertTrue(snap.images.contains { $0.apiMajor < 28 && !$0.supported })
    }

    func testDefaultIsAndroid17() async throws {
        let snap = try await loadFixture(cache: try Fixtures.scratch(self)).snapshot
        let d = try XCTUnwrap(snap.defaultImage)
        XCTAssertEqual(d.path, Fixtures.defaultPath)
        XCTAssertEqual(d.revision, 6)
        XCTAssertEqual(d.android, "17")
        XCTAssertEqual(d.apiLevel, "37.0")
        XCTAssertEqual(d.tag, "default")
        XCTAssertEqual(d.tier, 1)
        XCTAssertEqual(d.profileID, "api37.0")
        XCTAssertEqual(d.pageSize, 4096)
        XCTAssertFalse(d.preview)
        XCTAssertFalse(d.licenseWarning)
        XCTAssertEqual(d.versionLabel, "Android 17 · API 37.0")
        XCTAssertEqual(snap.image(id: d.id), d)
    }

    func testModelPreselectsDefaultAndRemembersSelection() async throws {
        let root = try Fixtures.scratch(self, "root")
        let options = LaunchOptions(dataRoot: root, repositoryOverride: Fixtures.repository)
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: options)
        XCTAssertNil(model.selectedImage)
        await model.refreshCatalog()
        XCTAssertEqual(model.catalogState, .loaded)
        XCTAssertEqual(model.selectedImage?.path, Fixtures.defaultPath)
        XCTAssertTrue(model.isDefaultSelected)

        let other = try XCTUnwrap(model.snapshot?.image(path: "system-images;android-35;google_apis;arm64-v8a"))
        model.select(other)
        XCTAssertEqual(model.selectedImage?.id, other.id)
        XCTAssertFalse(model.isDefaultSelected)

        // A new model on the same data root restores the selection.
        let again = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: options)
        await again.refreshCatalog()
        XCTAssertEqual(again.selectedImage?.id, other.id)
        // Selecting the default stores no explicit choice.
        again.select(try XCTUnwrap(again.snapshot?.defaultImage))
        XCTAssertNil(again.settings.selectedPath)
        XCTAssertTrue(again.isDefaultSelected)
    }

    func testSectionsGroupByAndroidVersionNewestFirst() async throws {
        let snap = try await loadFixture(cache: try Fixtures.scratch(self)).snapshot
        let sections = snap.sections(CatalogFilters())
        XCTAssertGreaterThan(sections.count, 5)
        // The newest level is 37.2, published with 16 KiB pages only.
        XCTAssertEqual(sections.first?.id, "37.2")
        XCTAssertEqual(sections.first?.title, "Android 17")
        XCTAssertTrue(sections.first?.images.allSatisfy { !$0.supported } == true)
        let first = try XCTUnwrap(sections.first { $0.id == "37.0" })
        XCTAssertEqual(first.title, "Android 17")
        XCTAssertEqual(first.subtitle, "API 37.0")
        XCTAssertEqual(first.images.first?.path, Fixtures.defaultPath, "the default tag leads its version")
        // The fixture's Android 17 rows, in the order of the README contract.
        XCTAssertEqual(first.images.map { "\($0.tag)/\($0.pageSize)" },
                       ["default/4096", "google_apis/4096", "google_apis/16384", "android-wear/4096"])
        // Without unsupported images Android 17 (API 37.0) comes first.
        XCTAssertEqual(snap.sections(CatalogFilters(showUnsupported: false)).first?.id, "37.0")
        for (a, b) in zip(sections, sections.dropFirst()) {
            XCTAssertGreaterThan(a.apiMajor * 100 + a.apiMinor, b.apiMajor * 100 + b.apiMinor)
        }
        for s in sections {
            XCTAssertTrue(s.images.allSatisfy { $0.apiMajor == s.apiMajor && $0.apiMinor == s.apiMinor })
        }
        // Every filtered image appears exactly once.
        XCTAssertEqual(sections.flatMap(\.images).count, snap.filtered(CatalogFilters()).count)
        // 4 KiB before 16 KiB within a tag.
        let s37 = first.images.filter { $0.tag == "google_apis" }
        XCTAssertEqual(s37.map(\.pageSize), s37.map(\.pageSize).sorted())
        // API 36: the SDK-extension image joins its version.
        let s36 = try XCTUnwrap(sections.first { $0.id == "36.0" })
        XCTAssertEqual(s36.title, "Android 16")
        XCTAssertEqual(s36.subtitle, "API 36")
        XCTAssertTrue(s36.images.contains { $0.isExtension })
        XCTAssertTrue(s36.images.contains { !$0.isExtension })
        // 36.1 is a version of its own.
        XCTAssertNotNil(sections.first { $0.id == "36.1" })
        let s32 = try XCTUnwrap(sections.first { $0.id == "32.0" })
        XCTAssertEqual(s32.title, "Android 12L")
    }

    /// Every preferred tag, in the README's order, whatever order the
    /// catalog lists them in.
    func testRowOrderWithinAVersionIsTheContractOrder() async throws {
        var snap = try await loadFixture(cache: try Fixtures.scratch(self)).snapshot
        let base = try XCTUnwrap(snap.defaultImage)
        let contract = ["default/4096", "default/16384", "google_apis/4096", "google_apis/16384",
                        "google_apis_playstore/4096", "google_apis_playstore/16384", "aosp_atd/4096",
                        "google_atd/4096", "android-wear/4096"]
        snap.images = contract.reversed().enumerated().map { n, key in
            let parts = key.split(separator: "/")
            var image = base
            image.tag = String(parts[0])
            image.pageSize = UInt32(parts[1]) ?? 0
            // Paths sort against the contract, so only the tag and page size can order the rows.
            image.path = "system-images;android-37.0;\(n)-\(image.tag);arm64-v8a"
            return image
        }
        let section = try XCTUnwrap(snap.sections(CatalogFilters()).first { $0.id == "37.0" })
        XCTAssertEqual(section.images.map { "\($0.tag)/\($0.pageSize)" }, contract)
    }

    /// Settings switches the repository while a fetch still waits for the
    /// old one: the old fetch, which ends with the cache of the new one,
    /// must not replace the new catalog.
    func testAnOlderRefreshNeverReplacesANewerCatalog() async throws {
        let silent = try SilentListener()
        let root = try Fixtures.scratch(self, "root")
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory)
        model.settings.repository = RepositorySetting(choice: .custom, customURL: silent.url)
        let started = Date()
        let stale = Task { await model.refreshCatalog() }
        try await Fixtures.wait(timeout: 10, "the first refresh") { model.catalogState == .loading }
        try await Task.sleep(nanoseconds: 300_000_000)   // its request is waiting for an answer

        let fixture = Fixtures.repository.absoluteString
        model.settings.repository = RepositorySetting(choice: .custom, customURL: fixture)
        await model.refreshCatalog()
        XCTAssertEqual(model.catalogState, .loaded)
        XCTAssertEqual(model.snapshot?.source.base, fixture)
        XCTAssertEqual(model.snapshot?.source.isCache, false)

        await stale.value
        XCTAssertLessThan(Date().timeIntervalSince(started), 15, "the older fetch was cancelled, not timed out")
        XCTAssertEqual(model.catalogState, .loaded)
        let snap = try XCTUnwrap(model.snapshot)
        XCTAssertFalse(snap.source.isCache)
        XCTAssertEqual(snap.source.base, fixture)
        XCTAssertTrue(snap.images.allSatisfy { $0.url.hasPrefix(fixture) })

        // An unusable custom URL keeps nothing of the previous repository.
        model.settings.repository = RepositorySetting(choice: .custom, customURL: " ")
        await model.refreshCatalog()
        XCTAssertEqual(model.catalogState, .failed("The custom mirror URL is not valid."))
        XCTAssertNil(model.snapshot)
        XCTAssertNil(model.loadedCatalog)
        XCTAssertNil(model.selectedImage)
    }

    func testFilters() async throws {
        let loaded = try await loadFixture(cache: try Fixtures.scratch(self))
        let snap = loaded.snapshot

        let base = snap.filtered(CatalogFilters())
        XCTAssertFalse(base.contains { $0.preview }, "previews are hidden by default")
        XCTAssertTrue(base.contains { !$0.supported }, "unsupported images are listed by default")

        let withPreviews = snap.filtered(CatalogFilters(showPreviews: true))
        XCTAssertGreaterThan(withPreviews.count, base.count)
        XCTAssertEqual(withPreviews.count, snap.images.count)
        XCTAssertTrue(snap.sections(CatalogFilters(showPreviews: true)).flatMap(\.images).contains { $0.preview })

        // Hiding unsupported images keeps exactly what the library selects
        // as supported.
        let supported = snap.filtered(CatalogFilters(showPreviews: false, showUnsupported: false))
        XCTAssertTrue(supported.allSatisfy { $0.tier > 0 })
        var q = CatalogSnapshot.browseQuery
        q.includePreviews = false
        q.supportedOnly = true
        XCTAssertEqual(Set(supported.map(\.id)), Set(loaded.catalog.select(q).map(\.id)))
        XCTAssertTrue(supported.contains { $0.path == Fixtures.defaultPath })

        let google = snap.filtered(CatalogFilters(tags: ["google_apis"]))
        XCTAssertFalse(google.isEmpty)
        XCTAssertTrue(google.allSatisfy { $0.tag == "google_apis" })
        var qt = CatalogSnapshot.browseQuery
        qt.includePreviews = false
        qt.tag = "google_apis"
        XCTAssertEqual(Set(google.map(\.id)), Set(loaded.catalog.select(qt).map(\.id)))

        XCTAssertTrue(snap.filtered(CatalogFilters(tags: ["no-such-tag"])).isEmpty)
        let tags = snap.tags
        XCTAssertEqual(tags.first?.id, "default")
        XCTAssertTrue(tags.contains { $0.id == "google_apis" && $0.display == "Google APIs" })
        XCTAssertEqual(tags.map(\.count).reduce(0, +), snap.images.count)
    }

    func testLicencesAndWarnings() async throws {
        let snap = try await loadFixture(cache: try Fixtures.scratch(self)).snapshot
        let d = try XCTUnwrap(snap.defaultImage)
        XCTAssertEqual(d.licenseID, "android-sdk-license")
        XCTAssertTrue(try XCTUnwrap(snap.licenseText(for: d)).contains("Synthetic SDK licence text"))
        XCTAssertNil(Images.licenseWarning("android-sdk-license"))

        let google = try XCTUnwrap(snap.image(path: "system-images;android-35;google_apis;arm64-v8a"))
        XCTAssertEqual(google.licenseID, "android-sdk-arm-dbt-license")
        XCTAssertTrue(google.licenseWarning)
        XCTAssertNotNil(snap.licenseText(for: google))
        XCTAssertFalse(try XCTUnwrap(Images.licenseWarning(google.licenseID)).isEmpty)
        XCTAssertFalse(try XCTUnwrap(Images.licenseWarning("android-sdk-preview-license")).isEmpty)
        for image in snap.images {
            XCTAssertNotNil(snap.licenseText(for: image), "licence text of \(image.path)")
        }
    }

    func testOfflineFallsBackToTheCache() async throws {
        let dir = try Fixtures.scratch(self)
        let cache = dir.appendingPathComponent("cache")
        let service = CatalogService(cacheDir: cache, profiles: try Fixtures.profiles())
        let missing = dir.appendingPathComponent("no-repository/", isDirectory: true)

        // No cache yet: the failure is reported.
        do {
            _ = try await service.load(base: missing)
            XCTFail("loading without repository and cache succeeded")
        } catch {
            XCTAssertEqual(error as? CatalogFetchError, .noSiteList(missing.absoluteString))
        }

        let live = try await service.load(base: Fixtures.repository)
        XCTAssertFalse(live.snapshot.source.isCache)
        let offline = try await service.load(base: missing)
        guard case .cache(let base, let fetched) = offline.snapshot.source else {
            return XCTFail("expected the cached catalog")
        }
        XCTAssertEqual(base, missing.absoluteString)
        XCTAssertEqual(fetched.timeIntervalSince1970, live.snapshot.source.fetched.timeIntervalSince1970, accuracy: 1)
        XCTAssertEqual(offline.snapshot.images.map(\.id), live.snapshot.images.map(\.id))
        XCTAssertEqual(offline.snapshot.defaultImage?.id, live.snapshot.defaultImage?.id)
        XCTAssertTrue(offline.snapshot.images.allSatisfy { $0.url.hasPrefix(missing.absoluteString) },
                      "cached URLs point at the current repository")

        try await service.clearCache()
        do {
            _ = try await service.load(base: missing)
            XCTFail("the cleared cache was used")
        } catch {}
    }

    func testOlderSiteListIsUsedWhenNewerIsMissing() async throws {
        let dir = try Fixtures.scratch(self)
        let repo = dir.appendingPathComponent("repo", isDirectory: true)
        try FileManager.default.copyItem(at: Fixtures.repository, to: repo)
        try FileManager.default.removeItem(at: repo.appendingPathComponent("addons_list-7.xml"))
        let service = CatalogService(cacheDir: dir.appendingPathComponent("cache"), profiles: try Fixtures.profiles())
        let loaded = try await service.fetchLive(base: repo)
        // addons_list-3 names only the schema-1 index of sys-img/android.
        XCTAssertFalse(loaded.snapshot.images.isEmpty)
        XCTAssertTrue(loaded.snapshot.images.allSatisfy { $0.site == "sys-img/android" })
    }

    func testRepositorySettings() {
        XCTAssertEqual(RepositorySetting().baseURL?.absoluteString, RepositorySetting.googleBase)
        XCTAssertEqual(RepositorySetting(choice: .tencent).baseURL?.absoluteString, RepositorySetting.tencentBase)
        XCTAssertEqual(RepositorySetting.normalized("https://mirror.example.org/sdk")?.absoluteString,
                       "https://mirror.example.org/sdk/")
        XCTAssertNil(RepositorySetting.normalized("ftp://mirror.example.org/"))
        XCTAssertNil(RepositorySetting.normalized("https:///nohost"))
        XCTAssertNil(RepositorySetting(choice: .custom, customURL: " ").baseURL)

        // -VANRepositoryURL: a URL as above, a relative path below the
        // temporary directory
        let tmp = URL(fileURLWithPath: "/tmp/app tmp", isDirectory: true)
        XCTAssertEqual(LaunchOptions.repositoryOverride("uitest-repository", temporary: tmp)?.path,
                       "/tmp/app tmp/uitest-repository")
        XCTAssertEqual(LaunchOptions.repositoryOverride("uitest-repository", temporary: tmp)?.hasDirectoryPath, true)
        XCTAssertEqual(LaunchOptions.repositoryOverride("https://mirror.example.org/sdk", temporary: tmp)?
            .absoluteString, "https://mirror.example.org/sdk/")
        XCTAssertEqual(LaunchOptions.repositoryOverride("file:///srv/repository", temporary: tmp)?.absoluteString,
                       "file:///srv/repository/")
        XCTAssertNil(LaunchOptions.repositoryOverride("ftp://mirror.example.org/", temporary: tmp))
        XCTAssertNil(LaunchOptions.repositoryOverride("/srv/repository", temporary: tmp))
        XCTAssertNil(LaunchOptions.repositoryOverride(" ", temporary: tmp))

        var s = AppSettings()
        s.ramMiB = 4096
        s.filters.tags = ["default"]
        let data = try? JSONEncoder().encode(s)
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: data ?? Data()), s)
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: Data("{}".utf8)), AppSettings())
    }
}
