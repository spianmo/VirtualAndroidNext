// SPDX-License-Identifier: GPL-2.0-or-later
//
// The devices' snapshots through the app's model (DeviceSnapshots over the
// images library's C API) on the synthetic image: take, list, rename,
// restore, delete, the Snapshots row's summary, the failures in plain words
// (the instance in use, another revision), the free-space rule, the
// instance's usage without its snapshots' shared blocks, Erase keeping the
// snapshots and the image's deletion taking them, the log lines and the
// launch arguments.
import Foundation
import XCTest

@MainActor
final class DeviceSnapshotsTests: XCTestCase {
    private struct Setup {
        let model: AppModel
        let image: InstalledImage
        let instance: URL
    }

    /// The synthetic image installed and its device prepared (64 MiB of
    /// userdata)
    private func prepared() async throws -> Setup {
        let dir = try Fixtures.scratch(self, "snapshots")
        let repo = try Fixtures.syntheticRepository(in: dir)
        let root = dir.appendingPathComponent("data", isDirectory: true)
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: root, repositoryOverride: repo))
        await model.start()
        let catalogImage = try XCTUnwrap(model.selectedImage)
        let catalog = try XCTUnwrap(model.loadedCatalog?.catalog)
        let request = Images.InstallRequest(source: Fixtures.syntheticArchive, store: model.paths.store,
                                            packagePath: catalogImage.path, revision: catalogImage.revision,
                                            licenseSHA1: nil)
        _ = try Images.install(request, catalog: catalog, profiles: model.profiles)
        model.refreshInstalled()
        let image = try XCTUnwrap(model.installedImage(for: catalogImage))
        model.settings.userdataMiB = 64
        await model.prepareBootPlan(for: image)
        guard case .ready = model.bootPlan else {
            XCTFail("boot plan: \(model.bootPlan)")
            throw CancellationError()
        }
        return Setup(model: model, image: image, instance: model.paths.instance(for: image))
    }

    private func write(_ text: String, to file: URL, at offset: UInt64) throws {
        let h = try FileHandle(forWritingTo: file)
        try h.seek(toOffset: offset)
        try h.write(contentsOf: Data(text.utf8))
        try h.synchronize()
        try h.close()
    }

    private func read(_ file: URL, at offset: UInt64, count: Int) throws -> String {
        let h = try FileHandle(forReadingFrom: file)
        defer { try? h.close() }
        try h.seek(toOffset: offset)
        return String(decoding: try h.read(upToCount: count) ?? Data(), as: UTF8.self)
    }

    func testTakeListRenameRestoreDelete() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        let userdata = s.instance.appendingPathComponent("userdata.img")
        await snapshots.reload(s.image)
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots, [])
        XCTAssertEqual(DeviceSnapshots.summary(snapshots.listing(for: s.image)), "None")

        try write("marker one", to: userdata, at: 16 << 20)
        let taken = await snapshots.take(s.image, name: "  ", session: nil)
        XCTAssertTrue(taken, "\(String(describing: snapshots.problem))")
        XCTAssertNil(snapshots.running)
        let first = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)
        let year = String(Calendar.current.component(.year, from: first.created))
        XCTAssertTrue(first.name.contains(year), "a blank name: the date (\(first.name))")
        XCTAssertEqual(first.files, ["userdata.img", "cache.img", "metadata.img", "instance.json"])
        XCTAssertEqual(first.storeID, s.image.storeID)
        XCTAssertEqual(first.revision, s.image.revision)
        XCTAssertTrue(first.creator.hasPrefix("VirtualAndroidNext "), first.creator)
        XCTAssertGreaterThanOrEqual(first.size, 64 << 20)
        // the manifest as the library wrote it
        let manifest = s.instance.appendingPathComponent("snapshots/\(first.id)/manifest.json")
        let json = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: manifest)) as? [String: Any])
        XCTAssertEqual(json["name"] as? String, first.name)
        XCTAssertEqual((json["image"] as? [String: Any])?["store_id"] as? String, s.image.storeID)

        let summary = DeviceSnapshots.summary(snapshots.listing(for: s.image))
        // (the test bundle has no catalog: the key's plural form)
        XCTAssertTrue(summary.hasPrefix("1 snapshot") && summary.contains(", latest "), summary)
        if snapshots.listing(for: s.image)?.cloning == true {
            XCTAssertEqual(snapshots.listing(for: s.image)?.own[first.id], 0, "a fresh clone holds nothing of its own")
            XCTAssertTrue(DeviceSnapshots.sizeText(first, own: 0).hasSuffix("shares its space with the device"))
        }

        do {

            let done = await snapshots.rename(s.image, id: first.id, to: "Before the update")

            XCTAssertTrue(done)

        }
        XCTAssertEqual(snapshots.listing(for: s.image)?.latest?.name, "Before the update")
        do {
            let done = await snapshots.rename(s.image, id: first.id, to: "\u{7}")
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.title, "Cannot rename the snapshot")
        snapshots.problem = nil

        // the device goes on; a second snapshot is the newest
        try write("marker two", to: userdata, at: 16 << 20)
        do {
            let done = await snapshots.take(s.image, name: "After", session: nil)
            XCTAssertTrue(done)
        }
        let listing = try XCTUnwrap(snapshots.listing(for: s.image))
        XCTAssertEqual(listing.snapshots.map(\.name), ["After", "Before the update"])
        XCTAssertTrue(DeviceSnapshots.summary(listing).hasPrefix("2 snapshots, latest "), DeviceSnapshots.summary(listing))
        if listing.cloning {
            let own = try XCTUnwrap(listing.own[first.id])
            XCTAssertGreaterThan(own, 0, "the first snapshot holds the block the device wrote over")
            XCTAssertTrue(DeviceSnapshots.sizeText(first, own: own).contains("of its own"))
        }

        // restore the first: the marker as it was
        do {
            let done = await snapshots.restore(s.image, id: first.id, session: nil)
            XCTAssertTrue(done)
        }
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 10), "marker one")
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots.count, 2, "the snapshot stays")
        // the next start's prepare boots that storage (nothing made anew)
        await s.model.prepareBootPlan(for: s.image)
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 10), "marker one")

        // the usage: the device's files without its snapshots
        let usage = InstanceUsage.measure(s.instance)
        XCTAssertLessThan(usage.allocated, StorageUsage.allocatedSize(s.instance), "the snapshots left out")

        // the log
        let log = try String(contentsOf: s.model.paths.logs(for: s.image).appendingPathComponent("snapshots.log"),
                             encoding: .utf8)
        XCTAssertTrue(log.contains("take: \(first.id)"), log)
        XCTAssertTrue(log.contains("rename: \(first.id) to \"Before the update\""), log)
        XCTAssertTrue(log.contains("rename failed"), log)
        XCTAssertTrue(log.contains("restore: \(first.id)"), log)

        for snap in snapshots.listing(for: s.image)?.snapshots ?? [] {
            do {
                let done = await snapshots.delete(s.image, id: snap.id)
                XCTAssertTrue(done)
            }
        }
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots, [])
    }

    /// Refusals in plain words: the device in use (the lock a running
    /// guest holds), another image revision
    func testRefusalsInPlainWords() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        do {
            let done = await snapshots.take(s.image, name: "One", session: nil)
            XCTAssertTrue(done)
        }
        let one = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)

        let lock = open(s.instance.appendingPathComponent("instance.lock").path, O_RDWR | O_CREAT, 0o644)
        XCTAssertGreaterThanOrEqual(lock, 0)
        XCTAssertEqual(flock(lock, LOCK_EX | LOCK_NB), 0)
        do {
            let done = await snapshots.take(s.image, name: "Two", session: nil)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.title, "Cannot take the snapshot")
        XCTAssertEqual(snapshots.problem?.message,
                       "Android is using the device's storage. Stop Android, wait until it has stopped and try again.")
        snapshots.problem = nil
        do {
            let done = await snapshots.restore(s.image, id: one.id, session: nil)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.title, "Cannot restore the snapshot")
        snapshots.problem = nil
        // the start's prepare refuses too
        await s.model.prepareBootPlan(for: s.image)
        XCTAssertNotNil(s.model.bootPlan.failureMessage)
        close(lock)

        // the instance now of another revision (boot.json)
        let bootJSON = s.instance.appendingPathComponent("boot.json")
        let text = try String(contentsOf: bootJSON, encoding: .utf8)
        try text.replacingOccurrences(of: "\"revision\": \(s.image.revision)",
                                      with: "\"revision\": \(s.image.revision + 1)")
            .write(to: bootJSON, atomically: true, encoding: .utf8)
        do {
            let done = await snapshots.restore(s.image, id: one.id, session: nil)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.message, """
            This snapshot was taken with another revision of the Android image. It can be restored only on a \
            device of that image.
            """)
        snapshots.problem = nil
        try text.write(to: bootJSON, atomically: true, encoding: .utf8)

        XCTAssertEqual(SnapshotFailure(ImagesError(code: 7, message: "full")), .diskFull)
        XCTAssertEqual(SnapshotFailure(ImagesError(code: 2, message: "cancelled")), .cancelled)
        XCTAssertEqual(SnapshotFailure(ImagesError(code: 1, message: "an I/O error")), .other("an I/O error"))
        XCTAssertEqual(DeviceSnapshots.problem(.deleting, .other("an I/O error")).message, "an I/O error")
    }

    /// Erase keeps the device's snapshots; deleting the image deletes them
    func testEraseKeepsAndDeleteTakesTheSnapshots() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        let userdata = s.instance.appendingPathComponent("userdata.img")
        try write("kept data", to: userdata, at: 16 << 20)
        do {
            let done = await snapshots.take(s.image, name: "Kept", session: nil)
            XCTAssertTrue(done)
        }
        await s.model.erase(s.image)
        XCTAssertNotEqual(try read(userdata, at: 16 << 20, count: 9), "kept data", "erased")
        await snapshots.reload(s.image)
        let kept = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)
        XCTAssertEqual(kept.name, "Kept")
        do {
            let done = await snapshots.restore(s.image, id: kept.id, session: nil)
            XCTAssertTrue(done)
        }
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 9), "kept data", "brought back")

        s.model.delete(s.image)
        XCTAssertFalse(FileManager.default.fileExists(atPath: s.instance.path), "the instance with its snapshots")
        XCTAssertNil(snapshots.listing(for: s.image))
    }

    func testFreeSpaceRule() {
        XCTAssertEqual(DeviceSnapshots.spaceNeeded(deviceAllocated: 6 << 30, canClone: true), DeviceSnapshots.reserveBytes)
        XCTAssertEqual(DeviceSnapshots.spaceNeeded(deviceAllocated: 6 << 30, canClone: false),
                       (6 << 30) + DeviceSnapshots.reserveBytes)
    }

    func testLaunchArguments() throws {
        let suite = "van-snapshot-launch-\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
        defer { defaults.removePersistentDomain(forName: suite) }
        XCTAssertFalse(LaunchOptions.fromArguments(defaults).hasSnapshotActions)
        defaults.set("device check", forKey: "VANSnapshotTake")
        defaults.set(" ", forKey: "VANSnapshotRestore")
        defaults.set("old", forKey: "VANSnapshotDelete")
        let o = LaunchOptions.fromArguments(defaults)
        XCTAssertEqual(o.snapshotTake, "device check")
        XCTAssertNil(o.snapshotRestore, "blank: none")
        XCTAssertEqual(o.snapshotDelete, "old")
        XCTAssertTrue(o.hasSnapshotActions)
    }

    /// The launch actions in their order: take, restore the newest of the
    /// name, delete every one of the name
    func testLaunchActions() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        let userdata = s.instance.appendingPathComponent("userdata.img")
        try write("launch one", to: userdata, at: 16 << 20)
        await snapshots.runLaunchActions(take: "check", restore: nil, delete: nil, image: s.image)
        try write("launch two", to: userdata, at: 16 << 20)
        // as at a launch: nothing listed yet, and the Device tab's row lists
        // the snapshots meanwhile (a listing newer than the one the actions
        // read, which is then not published): they act on what they read
        snapshots.forget(s.image)
        let actions = Task {
            await snapshots.runLaunchActions(take: nil, restore: "check", delete: "check", image: s.image)
        }
        await Task.yield()
        snapshots.refresh(s.image)
        await actions.value
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 10), "launch one")
        await snapshots.reload(s.image)
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots, [])
        let log = try String(contentsOf: s.model.paths.logs(for: s.image).appendingPathComponent("snapshots.log"),
                             encoding: .utf8)
        XCTAssertTrue(log.contains("launch argument: take \"check\""), log)
        XCTAssertTrue(log.contains("launch argument: restore \"check\""), log)
        XCTAssertTrue(log.contains("launch argument: delete \"check\""), log)
    }
}
