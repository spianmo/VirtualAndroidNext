// SPDX-License-Identifier: GPL-2.0-or-later
//
// Opt-in checks against a real repository, skipped unless
// VAN_APP_LIVE_REPOSITORY names its base URL (xcodebuild passes it as
// TEST_RUNNER_VAN_APP_LIVE_REPOSITORY). They read the catalog and transfer a
// few MB of the default archive (pause, resume, cancel); nothing is
// installed.
import Foundation
import XCTest

@MainActor
final class LiveRepositoryTests: XCTestCase {
    private func liveBase() throws -> URL {
        let value = ProcessInfo.processInfo.environment["VAN_APP_LIVE_REPOSITORY"] ?? ""
        guard let base = RepositorySetting.normalized(value), !base.isFileURL else {
            throw XCTSkip("VAN_APP_LIVE_REPOSITORY is not set")
        }
        return base
    }

    func testLiveCatalog() async throws {
        let base = try liveBase()
        let service = CatalogService(cacheDir: try Fixtures.scratch(self).appendingPathComponent("cache"),
                                     profiles: try Fixtures.profiles())
        let snap = try await service.fetchLive(base: base).snapshot
        print("live catalog: \(snap.images.count) arm64-v8a images, \(snap.warnings.count) warnings, "
              + "\(snap.skipped.count) skipped; default \(snap.defaultImage?.id ?? "none")")
        XCTAssertGreaterThan(snap.images.count, 100)
        let d = try XCTUnwrap(snap.defaultImage)
        XCTAssertEqual(d.path, Fixtures.defaultPath)
        XCTAssertGreaterThanOrEqual(d.revision, 6)
        XCTAssertEqual(d.tier, 1)
        XCTAssertTrue(snap.images.allSatisfy { $0.url.hasPrefix(base.absoluteString) })
        XCTAssertTrue(snap.images.filter { $0.pageSize == 16384 }.allSatisfy { !$0.supported })
        let tiers = ["28": 3, "29": 3, "30": 2, "31": 2, "32": 2, "33": 1, "34": 1, "35": 1, "36": 1, "37.0": 1]
        for (api, tier) in tiers {
            let image = snap.image(path: "system-images;android-\(api);default;arm64-v8a")
            XCTAssertEqual(image?.tier, tier, "API \(api)")
        }
        for image in snap.images {
            XCTAssertNotNil(snap.licenseText(for: image), image.path)
        }
        let sections = snap.sections(CatalogFilters(showUnsupported: false))
        XCTAssertEqual(sections.first?.id, "37.0")
        XCTAssertEqual(sections.first?.title, "Android 17")
    }

    func testLiveDownloadPausesAndResumes() async throws {
        let base = try liveBase()
        let root = try Fixtures.scratch(self, "live")
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: root, repositoryOverride: base))
        await model.start()
        let image = try XCTUnwrap(model.selectedImage)
        let downloads = model.downloads
        func received() -> Int64 {
            switch downloads.jobs[image.id]?.phase {
            case .downloading(let r, _), .paused(let r, _): return r
            default: return -1
            }
        }
        model.acceptLicenseAndDownload(image, licenseText: try XCTUnwrap(model.licenseText(for: image)))
        try await Fixtures.wait(timeout: 120, "4 MB of the archive") { received() >= 4 << 20 }
        downloads.pause(image.id)
        try await Fixtures.wait(timeout: 30, "the pause") {
            if case .paused = downloads.jobs[image.id]?.phase { return true }
            return false
        }
        let paused = received()
        XCTAssertTrue(FileManager.default.fileExists(atPath: downloads.resumeDataURL(for: image).path))

        model.resumeDownload(image.id)
        var lowest = Int64.max
        do {
            try await Fixtures.wait(timeout: 120, "1 MB more after resuming") {
                let r = received()
                if r > 0 {
                    lowest = min(lowest, r)
                }
                return r >= paused + (1 << 20)
            }
        } catch {
            XCTFail("after resuming: \(String(describing: downloads.jobs[image.id]?.phase))")
            downloads.cancel(image.id)
            throw error
        }
        XCTAssertGreaterThanOrEqual(lowest, paused, "the transfer continued instead of starting over")
        downloads.cancel(image.id)
        XCTAssertNil(downloads.jobs[image.id])
        try await Task.sleep(nanoseconds: 500_000_000)
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: model.paths.downloads.path), [])
        XCTAssertTrue(model.installed.isEmpty)
    }
}
