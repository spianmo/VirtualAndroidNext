// SPDX-License-Identifier: GPL-2.0-or-later
//
// The download -> verify -> install -> prepare path of the app through the C
// API, on a synthetic image served from a file:// repository.
import Foundation
import XCTest

@MainActor
final class InstallPipelineTests: XCTestCase {
    private struct Setup {
        let root: URL
        let model: AppModel
        let image: CatalogImage
    }

    private func setup(sha1Override: String? = nil) async throws -> Setup {
        let dir = try Fixtures.scratch(self, "pipeline")
        let repo = try Fixtures.syntheticRepository(in: dir, sha1Override: sha1Override)
        let root = dir.appendingPathComponent("data", isDirectory: true)
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: root, repositoryOverride: repo))
        await model.start()
        XCTAssertEqual(model.catalogState, .loaded)
        let image = try XCTUnwrap(model.selectedImage)
        XCTAssertEqual(image.path, Fixtures.defaultPath)
        return Setup(root: root, model: model, image: image)
    }

    func testDownloadVerifyInstallPrepareAndDelete() async throws {
        let s = try await setup()
        let model = s.model
        let text = try XCTUnwrap(model.licenseText(for: s.image))
        model.acceptLicenseAndDownload(s.image, licenseText: text)
        XCTAssertTrue(ImageStore.licenseAccepted(store: model.paths.store, licenseID: s.image.licenseID,
                                                 textSHA1: Images.sha1Hex(text)))
        XCTAssertNotNil(model.downloads.jobs[s.image.id])
        try await Fixtures.wait(timeout: 60, "the install") {
            model.downloads.jobs[s.image.id] == nil
        }
        let installed = try XCTUnwrap(model.installedImage(for: s.image), "installed image")
        XCTAssertEqual(model.installed.count, 1)
        XCTAssertTrue(installed.verified)
        XCTAssertEqual(installed.sourceKind, "zip")
        XCTAssertEqual(installed.tier, 1)
        XCTAssertEqual(installed.profileID, "api37.0")
        XCTAssertEqual(installed.android, "17")
        XCTAssertEqual(installed.catalogID, s.image.id)
        XCTAssertEqual(installed.licenseSHA1, Images.sha1Hex(text))
        let leftovers = try FileManager.default.contentsOfDirectory(atPath: model.paths.downloads.path)
        XCTAssertEqual(leftovers, [], "the archive and the job record are removed after the install")
        XCTAssertEqual(model.vmImage?.id, installed.id)

        model.settings.userdataMiB = 64
        // A second prepare of the same instance while the first one runs
        // only shows the first one's progress.
        let first = Task { await model.prepareBootPlan(for: installed) }
        for _ in 0..<10_000 {
            if case .preparing = model.bootPlan { break }
            await Task.yield()
        }
        await model.prepareBootPlan(for: installed)
        guard case .preparing = model.bootPlan else {
            return XCTFail("the second prepare did not wait for the first one: \(model.bootPlan)")
        }
        await first.value
        guard case .ready(let plan, let json) = model.bootPlan else {
            return XCTFail("boot plan: \(model.bootPlan)")
        }
        XCTAssertEqual(json.lastPathComponent, "boot.json")
        XCTAssertEqual(json.deletingLastPathComponent().lastPathComponent, installed.dir.lastPathComponent)
        XCTAssertEqual(plan.format, 1)
        XCTAssertEqual(plan.profile, "api37.0")
        XCTAssertEqual(plan.tier, 1)
        XCTAssertEqual(plan.apiLevel, "37.0")
        XCTAssertEqual(plan.android, "17")
        XCTAssertEqual(plan.image.package, Fixtures.defaultPath)
        XCTAssertEqual(plan.image.revision, 6)
        XCTAssertFalse(plan.kernelCmdline.isEmpty)
        XCTAssertLessThan(plan.kernelCmdline.utf8.count, 4096)
        XCTAssertEqual(plan.propsDelivery, "bootconfig")
        XCTAssertEqual(plan.disks.map(\.slot), ["vda", "vdb", "vdc", "vdd", "vde"])
        XCTAssertEqual(plan.disks.map(\.role), ["system", "cache", "userdata", "metadata", "vendor"])
        XCTAssertEqual(plan.disks.map(\.mmio), (0..<5).map { 0xa003600 + UInt64($0) * 0x200 })
        XCTAssertEqual(plan.disks.map(\.readOnly), [true, false, false, false, true])
        for disk in plan.disks {
            XCTAssertTrue(FileManager.default.fileExists(atPath: disk.path), disk.path)
        }
        let initrd = try XCTUnwrap(plan.initrd)
        XCTAssertGreaterThan(initrd.bootconfigSize, 0)
        XCTAssertEqual(initrd.bootconfigOffset + initrd.bootconfigSize, initrd.size)
        XCTAssertEqual(plan.deviceTree.hardware, "ranchu")
        XCTAssertEqual(plan.transport.pipe, "vsock")
        XCTAssertFalse(plan.androidboot.isEmpty)
        let userdata = try XCTUnwrap(plan.disks.first { $0.role == "userdata" })
        let size = try FileManager.default.attributesOfItem(atPath: userdata.path)[.size] as? UInt64
        XCTAssertEqual(size, 64 << 20)

        model.delete(installed)
        XCTAssertTrue(model.installed.isEmpty)
        XCTAssertEqual(model.bootPlan, .none)
        XCTAssertFalse(FileManager.default.fileExists(atPath: installed.dir.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: model.paths.instance(for: installed).path))
    }

    func testChecksumMismatchDeletesTheDownload() async throws {
        let s = try await setup(sha1Override: String(repeating: "0", count: 40))
        let model = s.model
        model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(model.licenseText(for: s.image)))
        try await Fixtures.wait(timeout: 60, "the verification failure") {
            if case .failed = model.downloads.jobs[s.image.id]?.phase { return true }
            return false
        }
        guard case .failed(let message, let retry) = model.downloads.jobs[s.image.id]?.phase else {
            return XCTFail("no failure")
        }
        XCTAssertTrue(message.hasPrefix("Verification failed"), message)
        XCTAssertEqual(retry, .download)
        XCTAssertFalse(FileManager.default.fileExists(atPath: model.downloads.archiveURL(for: s.image).path))
        XCTAssertTrue(model.installed.isEmpty)
        model.downloads.cancel(s.image.id)
        XCTAssertNil(model.downloads.jobs[s.image.id])
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: model.paths.downloads.path), [])
    }

    /// Cancel while the job waits to be verified, then download again at
    /// once: the cancelled run must not touch the new job's files (the
    /// paths are the same). The install queue is held so the cancelled run
    /// is still pending when the new archive arrives.
    func testCancelWhileVerifyingThenRestartKeepsTheNewJob() async throws {
        let s = try await setup()
        let model = s.model
        let downloads = model.downloads
        let id = s.image.id
        let text = try XCTUnwrap(model.licenseText(for: s.image))
        let gate = DispatchSemaphore(value: 0)
        downloads.installQueue.async { _ = gate.wait(timeout: .now() + 120) }
        var released = false
        defer {
            if !released { gate.signal() }
        }

        model.acceptLicenseAndDownload(s.image, licenseText: text)
        try await Fixtures.wait(timeout: 60, "the first job to verify") {
            if case .verifying = downloads.jobs[id]?.phase { return true }
            return false
        }
        downloads.cancel(id)
        XCTAssertNil(downloads.jobs[id])
        XCTAssertEqual(try Fixtures.downloadFiles(model), [], "cancel deletes the job's files at once")

        model.acceptLicenseAndDownload(s.image, licenseText: text)
        try await Fixtures.wait(timeout: 60, "the new job to verify") {
            if case .verifying = downloads.jobs[id]?.phase { return true }
            return false
        }
        let base = "\(s.image.storeID)-r\(s.image.revision)"
        XCTAssertEqual(try Fixtures.downloadFiles(model), [base + ".job.json", base + ".zip"])

        gate.signal()
        released = true
        try await Fixtures.wait(timeout: 60, "the new job's install") {
            downloads.jobs[id] == nil
        }
        XCTAssertEqual(model.installed.map(\.catalogID), [id])
        XCTAssertEqual(try Fixtures.downloadFiles(model), [])
    }

    /// Pause after the transfer finished but before the main actor saw it:
    /// the complete archive is installed, not abandoned.
    func testPauseAfterTheTransferFinishedStillInstalls() async throws {
        let s = try await setup()
        let model = s.model
        let downloads = model.downloads
        let id = s.image.id
        let archive = downloads.archiveURL(for: s.image)
        model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(model.licenseText(for: s.image)))
        // Hold the main actor until the delegate moved the file into place,
        // so the completion cannot be handled before the pause.
        let deadline = Date().addingTimeInterval(60)
        while (try? FileManager.default.attributesOfItem(atPath: archive.path))?[.size] as? UInt64 != s.image.size {
            guard Date() < deadline else { return XCTFail("timed out waiting for the finished archive") }
            usleep(5_000)
        }
        guard case .downloading = downloads.jobs[id]?.phase else {
            return XCTFail("the completion was handled already: \(String(describing: downloads.jobs[id]))")
        }
        downloads.pause(id)
        try await Fixtures.wait(timeout: 60, "the install") {
            downloads.jobs[id] == nil
        }
        XCTAssertEqual(model.installed.map(\.catalogID), [id])
        XCTAssertEqual(try Fixtures.downloadFiles(model), [])
    }

    /// At launch: a job of an image that is installed already (the app
    /// stopped before its clean-up) and files without a job record are
    /// deleted; a paused job is restored with its files.
    func testRestoreDropsFinishedJobsAndOrphans() async throws {
        let s = try await setup()
        let model = s.model
        model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(model.licenseText(for: s.image)))
        try await Fixtures.wait(timeout: 60, "the install") {
            model.downloads.jobs[s.image.id] == nil
        }
        XCTAssertEqual(model.installed.count, 1)

        let dir = model.paths.downloads
        func write(_ name: String, _ data: Data) throws {
            try data.write(to: dir.appendingPathComponent(name))
        }
        let installedBase = "\(s.image.storeID)-r\(s.image.revision)"
        try write(installedBase + ".job.json", JSONEncoder().encode(JobRecord(image: s.image, licenseSHA1: "")))
        try write(installedBase + ".zip", Data(contentsOf: Fixtures.syntheticArchive))
        var paused = s.image
        paused.revision += 1
        let pausedBase = "\(paused.storeID)-r\(paused.revision)"
        try write(pausedBase + ".job.json", JSONEncoder().encode(JobRecord(image: paused, licenseSHA1: "")))
        try write(pausedBase + ".resume", Data("resume".utf8))
        try write("orphan-r1.zip", Data(count: 4096))
        try write("orphan-r2.resume", Data("resume".utf8))

        let relaunched = AppModel(paths: model.paths, profilesDirectory: Fixtures.profilesDirectory,
                                  launchOptions: model.launchOptions)
        await relaunched.start()
        XCTAssertEqual(Array(relaunched.downloads.jobs.keys), [paused.id])
        XCTAssertEqual(relaunched.downloads.jobs[paused.id]?.phase,
                       .paused(received: 0, expected: Int64(paused.size)))
        XCTAssertEqual(try Fixtures.downloadFiles(relaunched), [pausedBase + ".job.json", pausedBase + ".resume"])
    }

    func testMissingArchiveFailsTheDownload() async throws {
        let s = try await setup()
        try FileManager.default.removeItem(at: try XCTUnwrap(URL(string: s.image.url)))
        s.model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(s.model.licenseText(for: s.image)))
        try await Fixtures.wait(timeout: 60, "the download failure") {
            if case .failed = s.model.downloads.jobs[s.image.id]?.phase { return true }
            return false
        }
        XCTAssertTrue(s.model.installed.isEmpty)
    }

    func testDirectInstallVerifyAndCancel() async throws {
        let s = try await setup()
        let catalog = try XCTUnwrap(s.model.loadedCatalog?.catalog)
        let zip = Fixtures.syntheticArchive
        let size = try XCTUnwrap(FileManager.default.attributesOfItem(atPath: zip.path)[.size] as? UInt64)
        XCTAssertNoThrow(try Images.verify(file: zip, sha1: s.image.sha1, size: size))
        XCTAssertThrowsError(try Images.verify(file: zip, sha1: String(repeating: "f", count: 40), size: size)) {
            XCTAssertEqual(($0 as? ImagesError)?.code, 1)
        }

        let store = s.model.paths.store
        let request = Images.InstallRequest(source: zip, store: store, packagePath: s.image.path,
                                            revision: s.image.revision, licenseSHA1: nil)
        var calls = 0
        XCTAssertThrowsError(try Images.install(request, catalog: catalog, profiles: s.model.profiles) { _, _, _ in
            calls += 1
            return calls < 3
        }) { error in
            XCTAssertTrue((error as? ImagesError)?.isCancelled == true, "\(error)")
        }
        XCTAssertTrue(try ImageStore.list(store: store, profiles: nil).isEmpty)
        let partials = try FileManager.default.contentsOfDirectory(atPath: store.path).filter { $0.hasPrefix(".partial") }
        XCTAssertEqual(partials, [], "a cancelled install leaves nothing behind")

        var stages = Set<String>()
        let dir = try Images.install(request, catalog: catalog, profiles: s.model.profiles) { stage, _, _ in
            stages.insert(stage)
            return true
        }
        XCTAssertTrue(stages.contains("verify"), "\(stages)")
        XCTAssertEqual(dir.lastPathComponent, "\(s.image.storeID)-r\(s.image.revision)")
        let listed = try ImageStore.list(store: store, profiles: s.model.profiles)
        XCTAssertEqual(listed.map(\.dir.standardizedFileURL.path), [dir.standardizedFileURL.path])
        try ImageStore.remove(store: store, dir: dir)
        XCTAssertThrowsError(try ImageStore.remove(store: store, dir: dir))
        XCTAssertTrue(try ImageStore.list(store: store, profiles: nil).isEmpty)
    }
}
