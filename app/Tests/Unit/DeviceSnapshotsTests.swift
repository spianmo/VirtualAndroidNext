// SPDX-License-Identifier: GPL-2.0-or-later
//
// The devices' snapshots through the app's model (DeviceSnapshots over the
// images library's C API) on the synthetic image: take, list, rename,
// restore, delete, the Snapshots row's summary, the failures in plain words
// (the instance in use, another revision), the free-space rule, the
// instance's usage without its snapshots' shared blocks, Erase keeping the
// snapshots and the image's deletion taking them, the log lines and the
// launch arguments. With Android running (a stand-in session that holds
// the instance's lock as the runtime does): take and restore stop it and
// wait for the stop; their refusals (too little space, another revision, a
// damaged snapshot, a storage resize pending) come before the stop. Which
// operations hold the instance's lock (the Storage sheet's busy words).
// The low-space warning.
import Foundation
import VanImages
import XCTest

/// A guest session as the snapshots see it: while active it holds the
/// instance's lock, as the runtime does, and its stop lets go of the lock
/// before it reports the stop (after `stopDelay`; never when `stopsItself`
/// is false)
@MainActor
private final class StandInGuest: SnapshotGuest {
    let snapshotDevice: String?
    private(set) var isActive = false
    private(set) var stops = 0
    var stopsItself = true
    var stopDelay: Duration = .milliseconds(500)
    /// Called at each stop (while the operation that asked for it runs)
    var onStop: (() -> Void)?
    private let lockPath: String
    private var lock: Int32 = -1

    init(device: String, instance: URL) {
        snapshotDevice = device
        lockPath = instance.appendingPathComponent("instance.lock").path
    }

    /// As a start: the lock taken, active; false when the lock is held
    func start() -> Bool {
        lock = open(lockPath, O_RDWR | O_CREAT, 0o644)
        guard lock >= 0, flock(lock, LOCK_EX | LOCK_NB) == 0 else { return false }
        isActive = true
        return true
    }

    func stop() {
        stops += 1
        onStop?()
        guard stopsItself else { return }
        let delay = stopDelay
        Task { @MainActor in
            try? await Task.sleep(for: delay)
            self.end()
        }
    }

    /// The lock let go, then inactive
    func end() {
        if lock >= 0 {
            close(lock)
            lock = -1
        }
        isActive = false
    }
}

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

        // restore the first: the marker as it was, in another file
        let fileBefore = try XCTUnwrap(DeviceSnapshots.fileNumber(userdata))
        do {
            let done = await snapshots.restore(s.image, id: first.id, session: nil)
            XCTAssertTrue(done)
        }
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 10), "marker one")
        let fileAfter = try XCTUnwrap(DeviceSnapshots.fileNumber(userdata))
        XCTAssertNotEqual(fileAfter, fileBefore)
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
        XCTAssertTrue(log.contains("userdata.img file \(fileBefore) before, \(fileAfter) after"), log)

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

        XCTAssertEqual(SnapshotFailure(ImagesError(code: Int32(VAN_IMG_ERR_NO_SPACE), message: "full")), .diskFull)
        XCTAssertEqual(SnapshotFailure(ImagesError(code: Int32(VAN_IMG_ERR_BUSY), message: "in use")), .inUse)
        XCTAssertEqual(SnapshotFailure(ImagesError(code: Int32(VAN_IMG_ERR_OTHER_IMAGE), message: "other")), .otherImage)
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

    /// Take and restore while Android runs the device: it is stopped
    /// (once each), the operation waits for the stop and then succeeds; a
    /// guest of another device is left alone; one that does not stop fails
    /// the take in plain words
    func testTakeAndRestoreWhileAndroidRuns() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        let userdata = s.instance.appendingPathComponent("userdata.img")
        let guest = StandInGuest(device: s.image.dir.lastPathComponent, instance: s.instance)

        try write("running one", to: userdata, at: 16 << 20)
        XCTAssertTrue(guest.start())
        do {
            let done = await snapshots.take(s.image, name: "While running", session: guest)
            XCTAssertTrue(done, "\(String(describing: snapshots.problem))")
        }
        XCTAssertEqual(guest.stops, 1)
        XCTAssertFalse(guest.isActive)
        let taken = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)
        XCTAssertEqual(taken.name, "While running")

        XCTAssertTrue(guest.start())
        try write("running two", to: userdata, at: 16 << 20)
        do {
            let done = await snapshots.restore(s.image, id: taken.id, session: guest)
            XCTAssertTrue(done, "\(String(describing: snapshots.problem))")
        }
        XCTAssertEqual(guest.stops, 2)
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 11), "running one")

        // Android of another device runs: not stopped
        let other = StandInGuest(device: "another-device", instance: s.instance.deletingLastPathComponent())
        XCTAssertTrue(other.start())
        do {
            let done = await snapshots.take(s.image, name: "Other running", session: other)
            XCTAssertTrue(done)
        }
        XCTAssertEqual(other.stops, 0)
        XCTAssertTrue(other.isActive)
        other.end()

        // Android does not stop: the take gives up, in plain words
        XCTAssertTrue(guest.start())
        guest.stopsItself = false
        snapshots.stopWait = 1
        do {
            let done = await snapshots.take(s.image, name: "Never stopped", session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(guest.stops, 3)
        XCTAssertEqual(snapshots.problem?.message,
                       "Android is using the device's storage. Stop Android, wait until it has stopped and try again.")
        snapshots.problem = nil
        guest.end()
        snapshots.stopWait = 60
        guest.stopsItself = true
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots.map(\.name), ["Other running", "While running"])

        // the launch actions with the session (-VANSnapshotWhileRunning):
        // the take stops Android, the restore and the delete follow
        XCTAssertTrue(guest.start())
        await snapshots.runLaunchActions(take: "Launch", restore: "Launch", delete: "Launch", image: s.image,
                                         session: guest)
        XCTAssertEqual(guest.stops, 4)
        XCTAssertFalse(guest.isActive)
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots.map(\.name), ["Other running", "While running"])

        let log = try String(contentsOf: s.model.paths.logs(for: s.image).appendingPathComponent("snapshots.log"),
                             encoding: .utf8)
        XCTAssertTrue(log.contains("stopping Android first"), log)
        XCTAssertTrue(log.contains("launch arguments while Android runs"), log)
        XCTAssertTrue(log.contains("launch argument: restore \"Launch\""), log)
    }

    /// The refusals come before Android is stopped: too little free space
    /// (take), another revision and a damaged snapshot (restore) leave it
    /// running and the device unchanged
    func testRefusalsLeaveAndroidRunning() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        let userdata = s.instance.appendingPathComponent("userdata.img")
        do {
            let done = await snapshots.take(s.image, name: "Kept", session: nil)
            XCTAssertTrue(done)
        }
        let kept = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)
        try write("current data", to: userdata, at: 16 << 20)
        let guest = StandInGuest(device: s.image.dir.lastPathComponent, instance: s.instance)
        XCTAssertTrue(guest.start())

        // 1 MiB free
        snapshots.measureSpace = { instance in
            var space = DeviceSnapshots.space(instance)
            space.available = 1 << 20
            return space
        }
        do {
            let done = await snapshots.take(s.image, name: "No room", session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(guest.stops, 0, "refused before the stop")
        XCTAssertTrue(guest.isActive)
        XCTAssertEqual(snapshots.problem?.title, "Cannot take the snapshot")
        XCTAssertTrue(snapshots.problem?.message.hasPrefix("A snapshot needs about ") == true,
                      "\(String(describing: snapshots.problem))")
        snapshots.problem = nil
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots.count, 1, "nothing taken")
        snapshots.measureSpace = { DeviceSnapshots.space($0) }

        // another revision
        let bootJSON = s.instance.appendingPathComponent("boot.json")
        let text = try String(contentsOf: bootJSON, encoding: .utf8)
        try text.replacingOccurrences(of: "\"revision\": \(s.image.revision)",
                                      with: "\"revision\": \(s.image.revision + 1)")
            .write(to: bootJSON, atomically: true, encoding: .utf8)
        do {
            let done = await snapshots.restore(s.image, id: kept.id, session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(guest.stops, 0, "refused before the stop")
        XCTAssertEqual(snapshots.problem?.message, DeviceSnapshots.problem(.restoring, .otherImage).message)
        snapshots.problem = nil
        try text.write(to: bootJSON, atomically: true, encoding: .utf8)

        // a damaged snapshot (a file of another length)
        let cache = s.instance.appendingPathComponent("snapshots/\(kept.id)/cache.img")
        let h = try FileHandle(forWritingTo: cache)
        try h.truncate(atOffset: 4096)
        try h.close()
        do {
            let done = await snapshots.restore(s.image, id: kept.id, session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(guest.stops, 0, "refused before the stop")
        XCTAssertTrue(snapshots.problem?.message.contains("damaged") == true, "\(String(describing: snapshots.problem))")
        snapshots.problem = nil
        XCTAssertTrue(guest.isActive)
        guest.end()
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 12), "current data", "the device unchanged")
    }

    /// A storage resize waits for the next start (the Storage sheet grew the
    /// disk): take and restore are refused in plain words before Android is
    /// stopped, the device, its pending grow and its snapshots unchanged;
    /// once the resize is cancelled both work again. A grow record the
    /// library cannot read counts as pending.
    func testRefusedWhileAStorageResizeIsPending() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        let userdata = s.instance.appendingPathComponent("userdata.img")
        do {
            let done = await snapshots.take(s.image, name: "Before the resize", session: nil)
            XCTAssertTrue(done)
        }
        let before = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)
        try await s.model.growStorage(s.image, to: 128 << 20)
        try write("grown device", to: userdata, at: 16 << 20)
        XCTAssertNotNil(try Images.userdataInfo(instance: s.instance).grow)
        let fileBefore = DeviceSnapshots.fileNumber(userdata)
        // words that fit every state of the grow (pending, tried again,
        // given up; Android running or stopped): no "start Android"
        let pending = """
            A resize of the device's storage has not finished yet. Try again once it has applied or has been \
            cancelled (Storage, Resize).
            """
        XCTAssertEqual(DeviceSnapshots.problem(.taking, .growPending).message, pending)

        // Android runs the device: not stopped
        let guest = StandInGuest(device: s.image.dir.lastPathComponent, instance: s.instance)
        XCTAssertTrue(guest.start())
        do {
            let done = await snapshots.take(s.image, name: "During the resize", session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.title, "Cannot take the snapshot")
        XCTAssertEqual(snapshots.problem?.message, pending)
        snapshots.problem = nil
        do {
            let done = await snapshots.restore(s.image, id: before.id, session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.title, "Cannot restore the snapshot")
        XCTAssertEqual(snapshots.problem?.message, pending)
        snapshots.problem = nil
        XCTAssertEqual(guest.stops, 0, "refused before the stop")
        XCTAssertTrue(guest.isActive)
        guest.end()

        // Android stopped: the same
        do {
            let done = await snapshots.take(s.image, name: "During the resize", session: nil)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.message, pending)
        snapshots.problem = nil
        do {
            let done = await snapshots.restore(s.image, id: before.id, session: nil)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.message, pending)
        snapshots.problem = nil
        // nothing changed
        XCTAssertEqual(snapshots.listing(for: s.image)?.snapshots.map(\.name), ["Before the resize"])
        XCTAssertEqual(DeviceSnapshots.fileNumber(userdata), fileBefore)
        XCTAssertEqual(try read(userdata, at: 16 << 20, count: 12), "grown device")
        let info = try Images.userdataInfo(instance: s.instance)
        XCTAssertEqual(info.size, 128 << 20)
        XCTAssertEqual(info.grow?.to, 128 << 20)
        let log = try String(contentsOf: s.model.paths.logs(for: s.image).appendingPathComponent("snapshots.log"),
                             encoding: .utf8)
        XCTAssertTrue(log.contains("take failed: growPending"), log)
        XCTAssertTrue(log.contains("restore failed: growPending"), log)

        // the library's refusal by its words; another refusal stays the library's
        XCTAssertEqual(SnapshotFailure(ImagesError(code: Int32(VAN_IMG_ERR_ARGUMENT),
                                                   message: "cannot take a snapshot: a storage resize is pending: x")),
                       .growPending)
        XCTAssertEqual(SnapshotFailure(ImagesError(code: Int32(VAN_IMG_ERR_ARGUMENT), message: "no snapshot x")),
                       .other("no snapshot x"))

        // cancelled: take and restore work again
        try await s.model.cancelStorageGrow(s.image)
        XCTAssertNil(try Images.userdataInfo(instance: s.instance).grow)
        do {
            let done = await snapshots.take(s.image, name: "After the cancel", session: nil)
            XCTAssertTrue(done, "\(String(describing: snapshots.problem))")
        }
        do {
            let done = await snapshots.restore(s.image, id: before.id, session: nil)
            XCTAssertTrue(done, "\(String(describing: snapshots.problem))")
        }
        XCTAssertEqual(try Images.userdataInfo(instance: s.instance).size, 64 << 20)

        // a record the library cannot read is a pending grow too: refused
        // before the stop
        XCTAssertFalse(DeviceSnapshots.growPending(s.instance))
        let record = s.instance.appendingPathComponent("userdata-grow.json")
        try Data("{\"format\": 9}".utf8).write(to: record)
        XCTAssertThrowsError(try Images.userdataInfo(instance: s.instance))
        XCTAssertTrue(DeviceSnapshots.growPending(s.instance))
        XCTAssertTrue(guest.start())
        do {
            let done = await snapshots.take(s.image, name: "Unreadable record", session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.message, pending)
        snapshots.problem = nil
        do {
            let done = await snapshots.restore(s.image, id: before.id, session: guest)
            XCTAssertFalse(done)
        }
        XCTAssertEqual(snapshots.problem?.message, pending)
        snapshots.problem = nil
        XCTAssertEqual(guest.stops, 0, "refused before the stop")
        guest.end()
        try FileManager.default.removeItem(at: record)
        XCTAssertFalse(DeviceSnapshots.growPending(s.instance))
    }

    /// The Storage sheet's words for a busy grow, retry or cancel name a
    /// snapshot operation only while one holds the instance's lock: a take
    /// or a restore of the device (also while it stops Android), not a
    /// rename or a delete, not one of another device
    func testOnlyTakeAndRestoreHoldTheInstanceLock() async throws {
        for (kind, holds) in [(DeviceSnapshots.Kind.taking, true), (.restoring, true), (.renaming, false),
                              (.deleting, false)] {
            XCTAssertEqual(DeviceSnapshots.holdsInstanceLock(.init(instance: "a", kind: kind), device: "a"), holds,
                           "\(kind)")
            XCTAssertFalse(DeviceSnapshots.holdsInstanceLock(.init(instance: "b", kind: kind), device: "a"),
                           "\(kind) of another device")
        }
        XCTAssertFalse(DeviceSnapshots.holdsInstanceLock(nil, device: "a"))

        let s = try await prepared()
        let snapshots = s.model.snapshots
        XCTAssertFalse(snapshots.holdsInstanceLock(s.image))
        let guest = StandInGuest(device: s.image.dir.lastPathComponent, instance: s.instance)
        guest.stopDelay = .milliseconds(50)
        var seen: [Bool] = []
        guest.onStop = { seen.append(snapshots.holdsInstanceLock(s.image)) }
        XCTAssertTrue(guest.start())
        do {
            let done = await snapshots.take(s.image, name: "Held", session: guest)
            XCTAssertTrue(done, "\(String(describing: snapshots.problem))")
        }
        let taken = try XCTUnwrap(snapshots.listing(for: s.image)?.latest)
        XCTAssertTrue(guest.start())
        do {
            let done = await snapshots.restore(s.image, id: taken.id, session: guest)
            XCTAssertTrue(done, "\(String(describing: snapshots.problem))")
        }
        XCTAssertEqual(seen, [true, true], "a take and a restore hold it while they stop Android")
        XCTAssertFalse(snapshots.holdsInstanceLock(s.image))
        XCTAssertTrue(guest.start())
        do {
            let done = await snapshots.rename(s.image, id: taken.id, to: "Renamed while Android runs")
            XCTAssertTrue(done)
        }
        XCTAssertTrue(guest.isActive, "a rename takes no lock")
        guest.end()
    }

    /// The listing's free space, and the warning when little is left while
    /// a snapshot shares blocks with the device
    func testLowSpaceWarning() async throws {
        let s = try await prepared()
        let snapshots = s.model.snapshots
        var listing = await snapshots.reload(s.image)
        XCTAssertNotNil(listing.available)
        XCTAssertFalse(listing.sharesBlocks)
        listing.available = 1 << 20
        XCTAssertFalse(DeviceSnapshots.lowSpace(listing), "no snapshot: no warning")
        do {
            let done = await snapshots.take(s.image, name: "Shared", session: nil)
            XCTAssertTrue(done)
        }
        listing = try XCTUnwrap(snapshots.listing(for: s.image))
        XCTAssertNotNil(listing.available)
        let shares = listing.sharesBlocks
        XCTAssertEqual(shares, listing.cloning)
        listing.available = DeviceSnapshots.reserveBytes - 1
        XCTAssertEqual(DeviceSnapshots.lowSpace(listing), shares)
        listing.available = DeviceSnapshots.reserveBytes
        XCTAssertFalse(DeviceSnapshots.lowSpace(listing))
        listing.available = nil
        XCTAssertFalse(DeviceSnapshots.lowSpace(listing))
        XCTAssertFalse(DeviceSnapshots.lowSpace(nil))
        if shares {
            listing.own = ["a": 3, "b": 4]
            XCTAssertEqual(listing.pinned, 7)
        }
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
        XCTAssertFalse(o.snapshotsWhileRunning)
        defaults.set(true, forKey: "VANSnapshotWhileRunning")
        XCTAssertTrue(LaunchOptions.fromArguments(defaults).snapshotsWhileRunning)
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
