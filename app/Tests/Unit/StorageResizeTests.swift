// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's storage resize (StorageResize, the Storage sheet's
// model): the slider's maximum (the images library's, at most 256 GiB,
// whole GiB, never below the current size, none without root access), its
// steps (whole GiB, coarser for a large range; the sizes below the current
// one not choosable), the row's state of a pending, retried or failed grow
// with the runtime's reason, where the row offers Resize, while the watch
// of a started guest goes on, the refusals the sheet's Save uses (Android
// running, not larger, no disk, a fixed size, no root), the sheet's
// sentences for the library's errors (busy, stuck, busy while a snapshot is
// taken or restored, no space, refused, other); and the grow through the
// model on a prepared synthetic instance (images C API 6): refused while a
// run holds the disk's lock or another holder the instance's lock (a
// snapshot operation, a prepare, a start), the disk grown and measured
// with its pending grow, retry and cancel through the model refused while
// the disk or the instance is locked, then a retry and a cancel, and a
// Play Store image (no root) refused.
import Foundation
import VanImages
import XCTest

@MainActor
final class StorageResizeTests: XCTestCase {
    private let gib: UInt64 = 1 << 30

    private func info(size: UInt64, max: UInt64, fixed: Bool = false, noRoot: Bool = false,
                      grow: Images.UserdataInfo.Grow? = nil) -> Images.UserdataInfo {
        Images.UserdataInfo(exists: true, size: size, allocated: size / 10, fixed: fixed, noRoot: noRoot,
                            available: max - size, maxSize: max, margin: 2 * gib, grow: grow)
    }

    func testTheSlidersMaximum() {
        XCTAssertEqual(StorageResize.maximum(info(size: 6 * gib, max: 40 * gib + (300 << 20))), 40 * gib,
                       "down to a whole GiB")
        XCTAssertEqual(StorageResize.maximum(info(size: 6 * gib, max: 900 * gib)), 256 * gib, "at most 256 GiB")
        XCTAssertEqual(StorageResize.maximum(info(size: 6 * gib, max: 6 * gib + (500 << 20))), 6 * gib,
                       "never below the current size")
        XCTAssertEqual(StorageResize.maximum(info(size: 300 * gib, max: 400 * gib)), 300 * gib,
                       "a disk larger than the cap stays")
        XCTAssertEqual(StorageResize.maximum(info(size: 6 * gib, max: 40 * gib, fixed: true)), 6 * gib)
        XCTAssertEqual(StorageResize.maximum(info(size: 6 * gib, max: 40 * gib, noRoot: true)), 6 * gib)
        XCTAssertEqual(StorageResize.maximum(Images.UserdataInfo()), 0, "no disk")
    }

    func testTheSlidersSteps() {
        // 6 GiB of at most 40 GiB: 1 GiB steps, 1..5 below (hatched), then 6..40
        var s = StorageResize.steps(current: 6 * gib, maximum: 40 * gib)
        XCTAssertEqual(s.step, gib)
        XCTAssertEqual(s.currentIndex, 5)
        XCTAssertEqual(s.sizes.first, gib)
        XCTAssertEqual(s.sizes[s.currentIndex], 6 * gib)
        XCTAssertEqual(s.sizes.last, 40 * gib)
        XCTAssertEqual(s.sizes.count, 40)
        XCTAssertEqual(s.label(3), "4")
        XCTAssertNil(s.label(4), "a minor tick")
        // up to 256 GiB: 4 GiB steps, at most 64 of them
        s = StorageResize.steps(current: 6 * gib, maximum: 256 * gib)
        XCTAssertEqual(s.step, 4 * gib)
        XCTAssertEqual(s.sizes[s.currentIndex], 6 * gib, "an odd current size is a step of its own")
        XCTAssertEqual(s.sizes[s.currentIndex + 1], 8 * gib)
        XCTAssertEqual(s.sizes.last, 256 * gib)
        XCTAssertLessThanOrEqual(s.sizes.count, 66)
        XCTAssertEqual(s.label(s.sizes.firstIndex(of: 16 * gib)!), "16")
        // a maximum off the steps is the last size
        s = StorageResize.steps(current: 6 * gib, maximum: 130 * gib)
        XCTAssertEqual(s.step, 4 * gib)
        XCTAssertEqual(s.sizes.last, 130 * gib)
        XCTAssertEqual(s.sizes[s.sizes.count - 2], 128 * gib)
        // no room: the current size alone
        s = StorageResize.steps(current: 6 * gib, maximum: 6 * gib)
        XCTAssertEqual(s.sizes.count - 1, s.currentIndex)
        // a disk below a GiB (the tests' 64 MiB)
        s = StorageResize.steps(current: 64 << 20, maximum: 3 * gib)
        XCTAssertEqual(s.currentIndex, 0)
        XCTAssertEqual(s.sizes, [64 << 20, gib, 2 * gib, 3 * gib])
        // strictly increasing everywhere
        for (current, most) in [(6 * gib, 40 * gib), (7 * gib, 256 * gib), (gib / 2, 200 * gib)] {
            let t = StorageResize.steps(current: current, maximum: most)
            XCTAssertEqual(t.sizes, t.sizes.sorted())
            XCTAssertEqual(Set(t.sizes).count, t.sizes.count)
        }
    }

    func testTheRowsState() {
        XCTAssertEqual(StorageResize.state(nil), .none)
        XCTAssertEqual(StorageResize.state(Images.UserdataInfo()), .none)
        XCTAssertEqual(StorageResize.state(info(size: 6 * gib, max: 40 * gib)), .ready)
        XCTAssertEqual(StorageResize.state(info(size: 6 * gib, max: 6 * gib, fixed: true)), .fixed)
        XCTAssertEqual(StorageResize.state(info(size: 6 * gib, max: 6 * gib, noRoot: true)), .noRoot)
        var g = Images.UserdataInfo.Grow(from: 6 * gib, to: 7 * gib, attempts: 0, maxAttempts: 3, failed: false,
                                         error: "", backup: true)
        XCTAssertEqual(StorageResize.state(info(size: 7 * gib, max: 40 * gib, grow: g)), .pending(to: 7 * gib))
        g.attempts = 1
        g.error = "resize2fs exited with 1"
        g.reason = "resize_failed"
        XCTAssertEqual(StorageResize.state(info(size: 7 * gib, max: 40 * gib, grow: g)),
                       .retrying(to: 7 * gib, why: .resizeFailed))
        g.attempts = 3
        g.failed = true
        g.reason = "no_su"
        XCTAssertEqual(StorageResize.state(info(size: 7 * gib, max: 40 * gib, grow: g)),
                       .failed(to: 7 * gib, why: .noSu))
        // a pending grow on an image without root (an older grow): its
        // state, so the sheet can cancel it
        XCTAssertEqual(StorageResize.state(info(size: 7 * gib, max: 7 * gib, noRoot: true, grow: g)),
                       .failed(to: 7 * gib, why: .noSu))

        // the runtime's reasons; one without a reason (an older record)
        let reasons: [String: StorageResize.Why] = [
            "no_su": .noSu, "no_root": .noRoot, "no_answer": .noAnswer, "unsupported": .unsupported,
            "interrupted": .interrupted, "resize_failed": .resizeFailed, "": .other, "later": .other,
        ]
        for (reason, why) in reasons {
            XCTAssertEqual(StorageResize.Why(reason: reason), why, reason)
            XCTAssertFalse(why.text.isEmpty)
            XCTAssertFalse(why.text.contains("resize2fs"), "no tool names in the sheet")
        }

        // Resize on the row: a disk that grows, or a pending grow to cancel
        XCTAssertTrue(StorageResize.offersResize(.ready))
        XCTAssertTrue(StorageResize.offersResize(.pending(to: 7 * gib)))
        XCTAssertTrue(StorageResize.offersResize(.retrying(to: 7 * gib, why: .interrupted)))
        XCTAssertTrue(StorageResize.offersResize(.failed(to: 7 * gib, why: .noSu)))
        XCTAssertFalse(StorageResize.offersResize(.none))
        XCTAssertFalse(StorageResize.offersResize(.fixed))
        XCTAssertFalse(StorageResize.offersResize(.noRoot))

        // the watch of a started guest: on while pending or retried (a try
        // in progress reads as retrying), off once applied or given up
        XCTAssertTrue(StorageResize.keepsWatching(.pending(to: 7 * gib)))
        XCTAssertTrue(StorageResize.keepsWatching(.retrying(to: 7 * gib, why: .interrupted)))
        XCTAssertFalse(StorageResize.keepsWatching(.ready))
        XCTAssertFalse(StorageResize.keepsWatching(.failed(to: 7 * gib, why: .resizeFailed)))
        XCTAssertFalse(StorageResize.keepsWatching(.none))
    }

    func testTheRefusals() {
        let i = info(size: 6 * gib, max: 40 * gib)
        XCTAssertNil(StorageResize.refusal(i, size: 7 * gib, guestActive: false))
        XCTAssertEqual(StorageResize.refusal(i, size: 7 * gib, guestActive: true), .running)
        XCTAssertEqual(StorageResize.refusal(i, size: 6 * gib, guestActive: false), .notLarger)
        XCTAssertEqual(StorageResize.refusal(i, size: 41 * gib, guestActive: false), .tooLarge)
        XCTAssertEqual(StorageResize.refusal(nil, size: 7 * gib, guestActive: false), .noDisk)
        XCTAssertEqual(StorageResize.refusal(info(size: 6 * gib, max: 6 * gib, fixed: true), size: 7 * gib,
                                             guestActive: false), .fixed)
        XCTAssertEqual(StorageResize.refusal(info(size: 6 * gib, max: 40 * gib, noRoot: true), size: 7 * gib,
                                             guestActive: false), .noRoot)
    }

    func testTheSheetsSentences() {
        let busy = ImagesError(code: Int32(VAN_IMG_ERR_BUSY), message: "Android is running on this device: stop it first")
        let space = ImagesError(code: Int32(VAN_IMG_ERR_NO_SPACE),
                                message: "not enough free space: growing to 8 GiB needs 4 GiB free")
        let refused = ImagesError(code: Int32(VAN_IMG_ERR_ARGUMENT), message: "no grow of the storage is pending")
        let io = ImagesError(code: Int32(VAN_IMG_ERR_FAILED), message: "cannot stat userdata.img")
        XCTAssertEqual(StorageResize.message(for: busy, action: .grow, stuck: false),
                       String(localized: "Android is running on this device: stop it first."))
        let stuck = StorageResize.message(for: busy, action: .retry, stuck: true)
        XCTAssertTrue(stuck.contains("Quit and reopen"), stuck)
        // a snapshot of the device taken or restored meanwhile (its hold on
        // the instance's lock): the sheet's own words, for each action
        for action in [StorageResize.Action.grow, .retry, .cancel] {
            XCTAssertEqual(StorageResize.message(for: busy, action: action, stuck: false, snapshotting: true),
                           "A snapshot of this device is being taken or restored. Try again once it has finished.")
        }
        XCTAssertEqual(StorageResize.message(for: refused, action: .cancel, stuck: false, snapshotting: true),
                       String(localized: "No resize of the storage is pending."), "only a busy one")
        let s = StorageResize.message(for: space, action: .grow, stuck: false)
        XCTAssertFalse(s.contains("growing to") || s.contains(":"), "not the library's English: \(s)")
        XCTAssertEqual(s, String(localized: "There is not enough free space for this size."))
        XCTAssertEqual(StorageResize.message(for: refused, action: .retry, stuck: false),
                       String(localized: "No resize of the storage is pending."))
        XCTAssertEqual(StorageResize.message(for: refused, action: .grow, stuck: false),
                       String(localized: "The storage cannot grow to this size."))
        XCTAssertTrue(StorageResize.message(for: io, action: .cancel, stuck: false).hasSuffix("cannot stat userdata.img"))
    }

    /// The grow through the model on a prepared synthetic instance
    func testGrowThroughTheModel() async throws {
        let dir = try Fixtures.scratch(self, "storage-grow")
        let repo = try Fixtures.syntheticRepository(in: dir)
        let root = dir.appendingPathComponent("data", isDirectory: true)
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: root, repositoryOverride: repo))
        await model.start()
        let image = try XCTUnwrap(model.selectedImage)
        let catalog = try XCTUnwrap(model.loadedCatalog?.catalog)
        let request = Images.InstallRequest(source: Fixtures.syntheticArchive, store: model.paths.store,
                                            packagePath: image.path, revision: image.revision, licenseSHA1: nil)
        _ = try Images.install(request, catalog: catalog, profiles: model.profiles)
        model.refreshInstalled()
        let installed = try XCTUnwrap(model.installedImage(for: image))
        model.settings.userdataMiB = 64
        await model.prepareBootPlan(for: installed)
        let instance = model.paths.instance(for: installed)
        let name = instance.lastPathComponent

        var u = try Images.userdataInfo(instance: instance)
        XCTAssertTrue(u.exists)
        XCTAssertEqual(u.size, 64 << 20)
        XCTAssertNil(u.grow)
        XCTAssertGreaterThanOrEqual(u.maxSize, u.size)
        XCTAssertEqual(u.margin, 2 * gib)

        // a run holds the disk (the runtime's lock): refused, nothing changed
        let disk = instance.appendingPathComponent("userdata.img")
        let fd = open(disk.path, O_RDWR)
        XCTAssertGreaterThanOrEqual(fd, 0)
        XCTAssertEqual(flock(fd, LOCK_EX | LOCK_NB), 0)
        do {
            try await model.growStorage(installed, to: 128 << 20)
            XCTFail("a grow while the disk is locked")
        } catch let e as ImagesError {
            XCTAssertTrue(e.isBusy, e.message)
        }
        close(fd)
        XCTAssertEqual(try Images.userdataInfo(instance: instance).size, 64 << 20)

        // another holder of the instance's lock (a snapshot taken or
        // restored, a prepare, a start): refused too, nothing changed
        let lockPath = instance.appendingPathComponent("instance.lock").path
        let instanceLock = open(lockPath, O_RDWR | O_CREAT, 0o644)
        XCTAssertGreaterThanOrEqual(instanceLock, 0)
        XCTAssertEqual(flock(instanceLock, LOCK_EX | LOCK_NB), 0)
        do {
            try await model.growStorage(installed, to: 128 << 20)
            XCTFail("a grow while the instance is locked")
        } catch let e as ImagesError {
            XCTAssertTrue(e.isBusy, e.message)
        }
        close(instanceLock)
        XCTAssertEqual(try Images.userdataInfo(instance: instance).size, 64 << 20)
        XCTAssertNil(try Images.userdataInfo(instance: instance).grow)

        // not larger: the library's refusal
        do {
            try await model.growStorage(installed, to: 64 << 20)
            XCTFail("a grow to the same size")
        } catch let e as ImagesError {
            XCTAssertEqual(e.code, Int32(VAN_IMG_ERR_ARGUMENT))
        }

        // the grow: rounded up to a whole MiB, pending, measured
        let grown = try await model.growStorage(installed, to: (100 << 20) + 1)
        XCTAssertEqual(grown, 101 << 20)
        try await Fixtures.wait(timeout: 30, "the grown disk measured") {
            model.storage?.perInstance[name]?.userdataSize == 101 << 20
        }
        let usage = try XCTUnwrap(model.storage?.perInstance[name])
        XCTAssertEqual(StorageResize.state(usage.userdata), .pending(to: 101 << 20))
        u = try Images.userdataInfo(instance: instance)
        XCTAssertEqual(u.grow?.from, 64 << 20)
        XCTAssertEqual(u.grow?.attempts, 0)
        XCTAssertEqual(u.grow?.maxAttempts, 3)

        // a prepare keeps the grown disk and its grow
        await model.prepareBootPlan(for: installed)
        XCTAssertEqual(try Images.userdataInfo(instance: instance).size, 101 << 20)
        XCTAssertNotNil(try Images.userdataInfo(instance: instance).grow)

        XCTAssertEqual(u.grow?.cancelSize, 64 << 20)
        XCTAssertEqual(u.grow?.resized, false)

        // retry and cancel while a run holds the disk: busy, nothing changed
        let held = open(disk.path, O_RDWR)
        XCTAssertEqual(flock(held, LOCK_EX | LOCK_NB), 0)
        for action in [StorageResize.Action.retry, .cancel] {
            do {
                if action == .retry {
                    try await model.retryStorageGrow(installed)
                } else {
                    try await model.cancelStorageGrow(installed)
                }
                XCTFail("\(action) while the disk is locked")
            } catch let e as ImagesError {
                XCTAssertTrue(e.isBusy, e.message)
            }
        }
        close(held)
        XCTAssertEqual(try Images.userdataInfo(instance: instance).size, 101 << 20)
        // ... and while another holder has the instance's lock
        let heldInstance = open(lockPath, O_RDWR | O_CREAT, 0o644)
        XCTAssertEqual(flock(heldInstance, LOCK_EX | LOCK_NB), 0)
        for action in [StorageResize.Action.retry, .cancel] {
            do {
                if action == .retry {
                    try await model.retryStorageGrow(installed)
                } else {
                    try await model.cancelStorageGrow(installed)
                }
                XCTFail("\(action) while the instance is locked")
            } catch let e as ImagesError {
                XCTAssertTrue(e.isBusy, e.message)
            }
        }
        close(heldInstance)
        XCTAssertEqual(try Images.userdataInfo(instance: instance).size, 101 << 20)
        XCTAssertEqual(try Images.userdataInfo(instance: instance).grow?.to, 101 << 20)

        // retry and cancel (the disk back to its size before: no try yet)
        try await model.retryStorageGrow(installed)
        try await model.cancelStorageGrow(installed)
        u = try Images.userdataInfo(instance: instance)
        XCTAssertNil(u.grow)
        XCTAssertEqual(u.size, 64 << 20)
        do {
            try await model.retryStorageGrow(installed)
            XCTFail("no grow to retry")
        } catch let e as ImagesError {
            XCTAssertTrue(e.isRefused, e.message)
        }

        // a Play Store image (a user build without su): no grow
        let boot = instance.appendingPathComponent("boot.json")
        let text = try String(contentsOf: boot, encoding: .utf8)
        XCTAssertTrue(text.contains(";default;"))
        try text.replacingOccurrences(of: ";default;", with: ";google_apis_playstore;")
            .write(to: boot, atomically: true, encoding: .utf8)
        u = try Images.userdataInfo(instance: instance)
        XCTAssertTrue(u.noRoot)
        XCTAssertEqual(StorageResize.state(u), .noRoot)
        do {
            try await model.growStorage(installed, to: 128 << 20)
            XCTFail("a grow without root")
        } catch let e as ImagesError {
            XCTAssertTrue(e.isRefused, e.message)
        }
    }
}
