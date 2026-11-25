// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's files as the app models them (README.md, Guest screen: Apps
// and the file browser): the runtime's records as entries (names with
// spaces, CJK, a line break, bytes that are no UTF-8), paths of the shared
// storage and their breadcrumbs, the sort (folders first, name, date, size,
// either way, kept), the names an import takes beside a folder's
// ("name (1).ext"), the symbols, the free space's format, the installer's
// outcome in words, an APK's dex code size from its zip directory and the
// verify filter's choice; the browser's model (GuestFolderModel) and the
// installer (GuestApkInstaller) on a fake guest: listing, hidden files, a
// folder without access, the guest not running, a new folder, rename,
// delete, an import with its conflicts renamed and its progress, an export
// of a file and of a folder (a zip archive), an install's result.
import Combine
import Foundation
import XCTest

final class GuestFilesTests: XCTestCase {
    private static let root = GuestPath.storageRoot

    // ---- the records ----

    func testRecordsBecomeEntries() {
        let folder = Self.root + "/Download"
        let space = GuestFileEntry(folder: folder, nameBytes: Array("my file.txt".utf8), type: 1, size: 12,
                                   mtime: 1_700_000_000, symlink: false)
        XCTAssertEqual(space.name, "my file.txt")
        XCTAssertEqual(space.kind, .file)
        XCTAssertEqual(space.size, 12)
        XCTAssertEqual(space.modified, Date(timeIntervalSince1970: 1_700_000_000))
        XCTAssertEqual(space.path, folder + "/my file.txt")
        XCTAssertTrue(space.exactName)
        XCTAssertFalse(space.isHidden)

        let cjk = GuestFileEntry(folder: folder, nameBytes: Array("照片 2026.jpg".utf8), type: 1, size: 1, mtime: 0,
                                 symlink: false)
        XCTAssertEqual(cjk.name, "照片 2026.jpg")
        XCTAssertTrue(cjk.exactName)

        let newline = GuestFileEntry(folder: folder, nameBytes: Array("two\nlines".utf8), type: 1, size: 1, mtime: 0,
                                     symlink: false)
        XCTAssertEqual(newline.name, "two\nlines")
        XCTAssertTrue(newline.exactName)

        // bytes that are no UTF-8: shown, but never named in an operation
        let latin1 = GuestFileEntry(folder: folder, nameBytes: [0x63, 0x61, 0x66, 0xE9], type: 1, size: 1, mtime: 0,
                                    symlink: false)
        XCTAssertFalse(latin1.exactName)
        XCTAssertTrue(latin1.name.hasPrefix("caf"))

        // a folder has no size; a link has its target's type; other types
        let dir = GuestFileEntry(folder: Self.root, nameBytes: Array("DCIM".utf8), type: 2, size: 3488, mtime: 0,
                                 symlink: false)
        XCTAssertEqual(dir.kind, .folder)
        XCTAssertEqual(dir.size, 0)
        let link = GuestFileEntry(folder: Self.root, nameBytes: Array("link".utf8), type: 2, size: 0, mtime: 0,
                                  symlink: true)
        XCTAssertEqual(link.kind, .folder)
        XCTAssertTrue(link.isLink)
        let fifo = GuestFileEntry(folder: Self.root, nameBytes: Array("pipe".utf8), type: 0, size: 0, mtime: 0,
                                  symlink: false)
        XCTAssertEqual(fifo.kind, .other)

        let hidden = GuestFileEntry(folder: Self.root, name: ".nomedia", kind: .file)
        XCTAssertTrue(hidden.isHidden)
        XCTAssertTrue(GuestFileEntry(folder: Self.root, name: "App.APK", kind: .file).isAPK)
        XCTAssertFalse(GuestFileEntry(folder: Self.root, name: "x.apk", kind: .folder).isAPK)
    }

    // ---- paths ----

    func testPathsAndBreadcrumbs() {
        XCTAssertEqual(GuestPath.join(Self.root, "a b"), Self.root + "/a b")
        XCTAssertEqual(GuestPath.join("/", "data"), "/data")
        XCTAssertEqual(GuestPath.parent(Self.root + "/Download/x.txt"), Self.root + "/Download")
        XCTAssertEqual(GuestPath.parent("/data"), "/")
        XCTAssertEqual(GuestPath.name(Self.root + "/Download/x.txt"), "x.txt")
        XCTAssertTrue(GuestPath.isRoot(Self.root))
        XCTAssertTrue(GuestPath.inStorage(Self.root))
        XCTAssertFalse(GuestPath.inStorage(Self.root, rootOK: false))
        XCTAssertTrue(GuestPath.inStorage(Self.root + "/DCIM"))
        XCTAssertFalse(GuestPath.inStorage(Self.root + "0/DCIM"), "a sibling with a longer name")
        XCTAssertFalse(GuestPath.inStorage("/data/local/tmp"))

        XCTAssertEqual(GuestPath.crumbs(Self.root), [GuestPath.Crumb(title: nil, path: Self.root)])
        XCTAssertEqual(GuestPath.crumbs(Self.root + "/Pictures/Screenshots 2026"), [
            GuestPath.Crumb(title: nil, path: Self.root),
            GuestPath.Crumb(title: "Pictures", path: Self.root + "/Pictures"),
            GuestPath.Crumb(title: "Screenshots 2026", path: Self.root + "/Pictures/Screenshots 2026"),
        ])
        XCTAssertEqual(GuestPath.crumbs("/data/local"), [GuestPath.Crumb(title: "/data/local", path: "/data/local")])

        XCTAssertTrue(GuestPath.validName("Notes 2026 (1).txt"))
        XCTAssertTrue(GuestPath.validName("文档"))
        for bad in ["", ".", "..", "a/b", "a\0b", String(repeating: "x", count: 256),
                    String(repeating: "文", count: 86)] {  // 258 bytes
            XCTAssertFalse(GuestPath.validName(bad), bad)
        }
        XCTAssertTrue(GuestPath.validName(String(repeating: "x", count: 255)))
    }

    // ---- the sort ----

    private func entries() -> [GuestFileEntry] {
        let day: TimeInterval = 86_400
        return [
            GuestFileEntry(folder: Self.root, name: "file10.txt", kind: .file, size: 300, modified: Date(timeIntervalSince1970: 3 * day)),
            GuestFileEntry(folder: Self.root, name: "Music", kind: .folder, modified: Date(timeIntervalSince1970: 1 * day)),
            GuestFileEntry(folder: Self.root, name: "file2.txt", kind: .file, size: 300, modified: Date(timeIntervalSince1970: 1 * day)),
            GuestFileEntry(folder: Self.root, name: "alarms", kind: .folder, modified: Date(timeIntervalSince1970: 2 * day)),
            GuestFileEntry(folder: Self.root, name: "big.bin", kind: .file, size: 9000, modified: Date(timeIntervalSince1970: 2 * day)),
        ]
    }

    func testSortFoldersFirstByNameDateOrSize() {
        func names(_ s: GuestFileSort) -> [String] { s.sorted(entries()).map(\.name) }
        XCTAssertEqual(names(GuestFileSort(field: .name, ascending: true)),
                       ["alarms", "Music", "big.bin", "file2.txt", "file10.txt"])
        XCTAssertEqual(names(GuestFileSort(field: .name, ascending: false)),
                       ["Music", "alarms", "file10.txt", "file2.txt", "big.bin"])
        XCTAssertEqual(names(GuestFileSort(field: .modified, ascending: true)),
                       ["Music", "alarms", "file2.txt", "big.bin", "file10.txt"])
        XCTAssertEqual(names(GuestFileSort(field: .modified, ascending: false)),
                       ["alarms", "Music", "file10.txt", "big.bin", "file2.txt"])
        // folders by name among themselves; equal sizes by name
        XCTAssertEqual(names(GuestFileSort(field: .size, ascending: true)),
                       ["alarms", "Music", "file2.txt", "file10.txt", "big.bin"])
        XCTAssertEqual(names(GuestFileSort(field: .size, ascending: false)),
                       ["alarms", "Music", "big.bin", "file2.txt", "file10.txt"])
    }

    func testSortIsKept() throws {
        let suite = "GuestFilesTests-\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
        defer { defaults.removePersistentDomain(forName: suite) }
        XCTAssertEqual(GuestFileSort.load(defaults), GuestFileSort(field: .name, ascending: true))
        GuestFileSort(field: .size, ascending: false).save(defaults)
        XCTAssertEqual(GuestFileSort.load(defaults), GuestFileSort(field: .size, ascending: false))
        defaults.set("nonsense", forKey: "GuestFilesSortField")
        XCTAssertEqual(GuestFileSort.load(defaults).field, .name)
    }

    // ---- names an import takes ----

    func testConflictingNamesAreNumbered() {
        XCTAssertEqual(GuestFileNames.unique("a.txt", taken: []), "a.txt")
        XCTAssertEqual(GuestFileNames.unique("a.txt", taken: ["a.txt"]), "a (1).txt")
        XCTAssertEqual(GuestFileNames.unique("a.txt", taken: ["a.txt", "a (1).txt", "A (2).TXT"]), "a (3).txt",
                       "compared without case")
        XCTAssertEqual(GuestFileNames.unique("A.TXT", taken: ["a.txt"]), "A (1).TXT")
        XCTAssertEqual(GuestFileNames.unique("README", taken: ["README"]), "README (1)")
        XCTAssertEqual(GuestFileNames.unique(".nomedia", taken: [".nomedia"]), ".nomedia (1)", "a leading dot is no extension")
        XCTAssertEqual(GuestFileNames.unique("a (3).txt", taken: ["a (3).txt"]), "a (4).txt", "counts on from n")
        XCTAssertEqual(GuestFileNames.unique("照片.jpg", taken: ["照片.jpg"]), "照片 (1).jpg")
        XCTAssertEqual(GuestFileNames.unique("v(2).txt", taken: ["v(2).txt"]), "v(2) (1).txt", "no space: not a count")
        XCTAssertEqual(GuestFileNames.unique("x.tar.gz", taken: ["x.tar.gz"]), "x.tar (1).gz")
    }

    // ---- symbols, sizes ----

    func testSymbols() {
        XCTAssertEqual(GuestFileSymbols.standardFolder("DCIM"), "camera")
        XCTAssertEqual(GuestFileSymbols.standardFolder("Download"), "arrow.down")
        XCTAssertEqual(GuestFileSymbols.standardFolder("Android"), "gearshape")
        XCTAssertEqual(GuestFileSymbols.standardFolder("Podcasts"), "mic")
        XCTAssertNil(GuestFileSymbols.standardFolder("download"), "the names as Android makes them")
        XCTAssertNil(GuestFileSymbols.standardFolder("Projects"))
        XCTAssertEqual(GuestFileSymbols.file("app.APK"), "shippingbox")
        XCTAssertEqual(GuestFileSymbols.file("IMG_0001.HEIC"), "photo")
        XCTAssertEqual(GuestFileSymbols.file("clip.mp4"), "film")
        XCTAssertEqual(GuestFileSymbols.file("song.flac"), "music.note")
        XCTAssertEqual(GuestFileSymbols.file("notes.txt"), "doc.text")
        XCTAssertEqual(GuestFileSymbols.file("backup.zip"), "doc.zipper")
        XCTAssertEqual(GuestFileSymbols.file("Makefile"), "doc")
        XCTAssertEqual(GuestFileSymbols.file("data.bin"), "doc")
    }

    func testTheFreeSpaceInBinaryUnits() {
        // the header's "N items · X free" (en)
        XCTAssertEqual(ByteFormat.binaryBytes(UInt64(7.5 * 1_073_741_824)), "7.5 GiB")
        XCTAssertEqual(ByteFormat.binaryBytes(512 << 20), "512 MiB")
    }

    // ---- the installer's outcome ----

    func testInstallOutcomeInWords() {
        XCTAssertEqual(GuestInstallResult(installed: true, package: "org.example.app", version: "1.2").text,
                       "org.example.app 1.2 is installed.")
        XCTAssertEqual(GuestInstallResult(installed: true, package: "org.example.app").text,
                       "org.example.app is installed.")
        XCTAssertEqual(GuestInstallResult(installed: true).text, "The app is installed.")
        XCTAssertEqual(GuestInstallResult(installed: false, code: "INSTALL_FAILED_VERSION_DOWNGRADE",
                                          message: "Failure [INSTALL_FAILED_VERSION_DOWNGRADE: ...]").text,
                       "A newer version of this app is installed in Android.")
        XCTAssertEqual(GuestInstallResult(installed: false, code: "INSTALL_PARSE_FAILED_NOT_APK").text,
                       "The file is not a valid Android app (APK).")
        XCTAssertEqual(GuestInstallResult(installed: false, code: "INSTALL_FAILED_NO_MATCHING_ABIS").text,
                       "The app has no code for this Android's processor (arm64).")
        // pm's own text for a code without words, and for none
        XCTAssertEqual(GuestInstallResult(installed: false, code: "INSTALL_FAILED_ABORTED",
                                          message: "Failure [INSTALL_FAILED_ABORTED]").text,
                       "Failure [INSTALL_FAILED_ABORTED]")
        XCTAssertEqual(GuestInstallResult(installed: false, message: "Failed to parse /data/local/tmp/x.apk").text,
                       "The file is not a valid Android app (APK).")
        XCTAssertEqual(GuestInstallResult(installed: false, message: "Error: something else").text,
                       "Error: something else")
    }

    func testRuntimeReasonsSortedIntoKinds() {
        XCTAssertEqual(GuestFileError(runtime: "the guest is not running").kind, .notRunning)
        XCTAssertEqual(GuestFileError(runtime: "the guest's adbd is not listening yet").kind, .notRunning)
        XCTAssertEqual(GuestFileError(runtime: "no access").kind, .noAccess)
        XCTAssertEqual(GuestFileError(runtime: "cancelled").kind, .cancelled)
        let other = GuestFileError(runtime: "a file is in the way")
        XCTAssertEqual(other.kind, .other)
        XCTAssertEqual(other.localizedDescription, "a file is in the way")
    }

    // ---- an APK's dex code ----

    func testApkDexBytesFromItsZipDirectory() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("GuestFilesTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let apk = dir.appendingPathComponent("test.apk")
        try Self.storedZip([
            ("AndroidManifest.xml", 100), ("classes.dex", 1000), ("classes2.dex", 234),
            ("lib/arm64-v8a/classes.dex", 50), ("assets/classes9.dex.txt", 7),
        ]).write(to: apk)
        XCTAssertEqual(ApkArchive.dexBytes(apk), 1234)
        let text = dir.appendingPathComponent("not.apk")
        try Data("not a zip archive".utf8).write(to: text)
        XCTAssertNil(ApkArchive.dexBytes(text))
        XCTAssertNil(ApkArchive.dexBytes(dir.appendingPathComponent("missing.apk")))
        // crafted records: a ZIP64 directory past any offset, sizes that
        // overflow when added: no answer (or the largest), no trap
        let crafted = dir.appendingPathComponent("crafted.apk")
        try Self.zip64Tail(dirOffset: UInt64.max - 0x10, dirSize: 0x100).write(to: crafted)
        XCTAssertNil(ApkArchive.dexBytes(crafted))
        try Self.zip64Tail(dirOffset: 0x10, dirSize: UInt64.max - 0x8).write(to: crafted)
        XCTAssertNil(ApkArchive.dexBytes(crafted))
        try Self.zip64Tail(dirOffset: 0, dirSize: 0x100, locator: UInt64.max - 3).write(to: crafted)
        XCTAssertNil(ApkArchive.dexBytes(crafted))
        try Self.storedZip([("classes.dex", 0), ("classes2.dex", 0)], zip64Size: UInt64.max - 1).write(to: crafted)
        XCTAssertEqual(ApkArchive.dexBytes(crafted), UInt64.max, "the sizes' sum saturates")

        // the verify filter: an iPhone's install of much dex code only
        XCTAssertTrue(ApkArchive.installVerified(dexBytes: 16 << 20, apkBytes: 0, device: true))
        XCTAssertFalse(ApkArchive.installVerified(dexBytes: (16 << 20) - 1, apkBytes: 1 << 30, device: true))
        XCTAssertFalse(ApkArchive.installVerified(dexBytes: 1 << 30, apkBytes: 1 << 30, device: false))
        XCTAssertTrue(ApkArchive.installVerified(dexBytes: nil, apkBytes: 64 << 20, device: true))
        XCTAssertFalse(ApkArchive.installVerified(dexBytes: nil, apkBytes: (64 << 20) - 1, device: true))
    }

    /// A zip archive of stored entries of the given sizes (zero bytes);
    /// zip64Size: each entry's uncompressed size in a ZIP64 extra field
    /// instead (its 32-bit field 0xffffffff)
    private static func storedZip(_ files: [(String, Int)], zip64Size: UInt64? = nil) -> Data {
        var out = Data(), dir = Data()
        func le16(_ v: Int, _ d: inout Data) { d.append(UInt8(v & 0xff)); d.append(UInt8(v >> 8 & 0xff)) }
        func le32(_ v: Int, _ d: inout Data) { le16(v & 0xffff, &d); le16(v >> 16 & 0xffff, &d) }
        for (name, size) in files {
            let offset = out.count
            let n = Array(name.utf8)
            le32(0x0403_4b50, &out); le16(10, &out); le16(0, &out); le16(0, &out); le32(0, &out); le32(0, &out)
            le32(size, &out); le32(size, &out); le16(n.count, &out); le16(0, &out)
            out.append(contentsOf: n)
            out.append(Data(count: size))
            le32(0x0201_4b50, &dir); le16(20, &dir); le16(10, &dir); le16(0, &dir); le16(0, &dir); le32(0, &dir)
            le32(0, &dir); le32(size, &dir); le32(zip64Size == nil ? size : 0xffff_ffff, &dir); le16(n.count, &dir)
            le16(zip64Size == nil ? 0 : 12, &dir); le16(0, &dir)
            le16(0, &dir); le16(0, &dir); le32(0, &dir); le32(offset, &dir)
            dir.append(contentsOf: n)
            if let big = zip64Size {
                le16(1, &dir); le16(8, &dir)
                le32(Int(big & 0xffff_ffff), &dir); le32(Int(big >> 32), &dir)
            }
        }
        let dirOffset = out.count
        out.append(dir)
        le32(0x0605_4b50, &out); le16(0, &out); le16(0, &out); le16(files.count, &out); le16(files.count, &out)
        le32(dir.count, &out); le32(dirOffset, &out); le16(0, &out)
        return out
    }

    /// The end of a zip archive whose ZIP64 records name the directory
    /// (dirOffset, dirSize) and the ZIP64 record's offset (locator, else
    /// where it is)
    private static func zip64Tail(dirOffset: UInt64, dirSize: UInt64, locator: UInt64? = nil) -> Data {
        var out = Data(count: 100)
        func le(_ v: UInt64, _ bytes: Int) { for i in 0..<bytes { out.append(UInt8(v >> (8 * UInt64(i)) & 0xff)) } }
        let record = UInt64(out.count)
        le(0x0606_4b50, 4); le(44, 8); le(45, 2); le(45, 2); le(0, 4); le(0, 4)
        le(1, 8); le(1, 8); le(dirSize, 8); le(dirOffset, 8)
        le(0x0706_4b50, 4); le(0, 4); le(locator ?? record, 8); le(1, 4)
        le(0x0605_4b50, 4); le(0, 2); le(0, 2); le(0xffff, 2); le(0xffff, 2); le(0xffff_ffff, 4); le(0xffff_ffff, 4)
        le(0, 2)
        return out
    }

    // ---- the browser's model on a fake guest ----

    @MainActor
    private func model(_ fake: FakeGuestFiles, folder: String = GuestPath.storageRoot) throws -> GuestFolderModel {
        let suite = "GuestFilesTests-\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
        addTeardownBlock { defaults.removePersistentDomain(forName: suite) }
        return GuestFolderModel(service: fake, folder: folder, defaults: defaults)
    }

    @MainActor
    private func until(_ what: String, timeout: TimeInterval = 10, _ ok: () -> Bool) async {
        let end = Date().addingTimeInterval(timeout)
        while !ok() {
            if Date() >= end {
                XCTFail("timed out: \(what)")
                return
            }
            try? await Task.sleep(nanoseconds: 10_000_000)
        }
    }

    @MainActor
    func testListsTheFolderHidesHiddenFilesAndNavigates() async throws {
        let fake = FakeGuestFiles()
        fake.folder("DCIM")
        fake.folder("Download")
        fake.file("Download/a b.txt", Data("hello".utf8))
        fake.file(".hidden", Data())
        let m = try model(fake)
        await m.reload()
        XCTAssertEqual(m.state, .loaded)
        XCTAssertEqual(m.entries.map(\.name), ["DCIM", "Download"])
        XCTAssertEqual(m.available, FakeGuestFiles.free)
        m.showHidden = true
        XCTAssertEqual(m.entries.map(\.name), ["DCIM", "Download", ".hidden"])
        m.showHidden = false

        m.open(Self.root + "/Download")
        XCTAssertEqual(m.state, .loading)
        await until("Download listed") { m.state == .loaded }
        XCTAssertEqual(m.entries.map(\.name), ["a b.txt"])
        XCTAssertEqual(m.entries.first?.size, 5)
        XCTAssertEqual(m.crumbs.count, 2)
        XCTAssertFalse(m.atRoot)
        XCTAssertTrue(m.up())
        await until("root listed") { m.state == .loaded }
        XCTAssertTrue(m.atRoot)
        XCTAssertFalse(m.up(), "the storage's root has no folder up")
    }

    @MainActor
    func testAFolderWithoutAccessAndNoGuest() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Android")
        fake.folder("Android/data")
        fake.denied.insert(Self.root + "/Android/data")
        let m = try model(fake, folder: Self.root + "/Android/data")
        await m.reload()
        guard case .failed(let e) = m.state else { return XCTFail("\(m.state)") }
        XCTAssertEqual(e.kind, .noAccess)
        XCTAssertEqual(e.localizedDescription, "No access to this folder.")

        let none = try model(FakeGuestFiles(running: false))
        await none.reload()
        guard case .failed(let n) = none.state else { return XCTFail("\(none.state)") }
        XCTAssertEqual(n.kind, .notRunning)

        let unavailable = GuestFolderModel(service: GuestFilesUnavailable())
        await unavailable.reload()
        guard case .failed(let u) = unavailable.state else { return XCTFail("\(unavailable.state)") }
        XCTAssertEqual(u.kind, .notRunning)
    }

    @MainActor
    func testNewFolderRenameAndDelete() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Documents")
        fake.folder("Documents/Old")
        fake.file("Documents/Old/inner.txt", Data("x".utf8))
        fake.file("Documents/note.txt", Data("note".utf8))
        let m = try model(fake, folder: Self.root + "/Documents")
        await m.reload()

        let made = await m.makeFolder(named: "  New 文件夹 ")
        XCTAssertTrue(made)
        XCTAssertTrue(fake.exists("Documents/New 文件夹"))
        let twice = await m.makeFolder(named: "new 文件夹")
        XCTAssertFalse(twice)
        XCTAssertEqual(m.notice, "An item named “new 文件夹” already exists.")
        m.notice = nil
        let bad = await m.makeFolder(named: "a/b")
        XCTAssertFalse(bad)
        XCTAssertEqual(m.notice, "That name cannot be used.")
        m.notice = nil

        let note = try XCTUnwrap(m.entries.first { $0.name == "note.txt" })
        let clash = await m.rename(note, to: "Old")
        XCTAssertFalse(clash, "another item of that name")
        m.notice = nil
        let renamed = await m.rename(note, to: "Notes (final).txt")
        XCTAssertTrue(renamed)
        XCTAssertNil(m.notice)
        XCTAssertTrue(fake.exists("Documents/Notes (final).txt"))
        XCTAssertFalse(fake.exists("Documents/note.txt"))
        XCTAssertTrue(m.entries.contains { $0.name == "Notes (final).txt" })
        let caseOnly = await m.rename(try XCTUnwrap(m.entries.first { $0.name == "Old" }), to: "OLD")
        XCTAssertTrue(caseOnly, "a change of case alone")

        m.selecting = true
        m.selection = Set(m.entries.map(\.id))
        await m.delete(m.entries.filter { m.selection.contains($0.id) })
        XCTAssertEqual(m.entries, [])
        XCTAssertFalse(fake.exists("Documents/OLD/inner.txt"), "a folder with everything in it")
        XCTAssertFalse(m.selecting)

        // a failure is the notice
        fake.failing = "a file is in the way"
        let failed = await m.makeFolder(named: "X")
        XCTAssertFalse(failed)
        XCTAssertEqual(m.notice, "a file is in the way")
    }

    @MainActor
    func testImportRenamesConflictsAndReportsProgress() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.file("Download/photo.jpg", Data("old".utf8))
        let host = FileManager.default.temporaryDirectory.appendingPathComponent("GuestFilesTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: host, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: host) }
        // in folders of their own (the host's volume may fold case)
        for sub in ["1", "2"] {
            try FileManager.default.createDirectory(at: host.appendingPathComponent(sub), withIntermediateDirectories: true)
        }
        let a = host.appendingPathComponent("1/photo.jpg"), b = host.appendingPathComponent("2/Photo.JPG")
        let c = host.appendingPathComponent("新 文件.txt")
        try Data(repeating: 7, count: 300_000).write(to: a)
        try Data("B".utf8).write(to: b)
        try Data("C".utf8).write(to: c)
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        var seen: [GuestTransfer] = []
        let watch = m.$transfer.sink { if let t = $0 { seen.append(t) } }
        defer { watch.cancel() }
        m.importFiles([a, b, c], scoped: false)
        XCTAssertNotNil(m.transfer)
        await until("the import ended") { m.transfer == nil }
        await until("listed after it") { m.entries.count == 4 }
        XCTAssertNil(m.notice)
        XCTAssertEqual(fake.data("Download/photo.jpg"), Data("old".utf8), "the folder's file stays")
        XCTAssertEqual(fake.data("Download/photo (1).jpg")?.count, 300_000)
        XCTAssertEqual(fake.data("Download/Photo (2).JPG"), Data("B".utf8))
        XCTAssertEqual(fake.data("Download/新 文件.txt"), Data("C".utf8))
        XCTAssertEqual(Set(seen.map(\.index)), [1, 2, 3])
        XCTAssertTrue(seen.allSatisfy { $0.count == 3 && $0.kind == .importing })
        XCTAssertTrue(seen.contains { $0.name == "photo (1).jpg" })
        XCTAssertTrue(seen.contains { ($0.fraction ?? 0) > 0 }, "the copy's progress")
    }

    @MainActor
    func testImportCancelledLeavesNoFile() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.slow = true
        let host = FileManager.default.temporaryDirectory.appendingPathComponent("GuestFilesTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: host, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: host) }
        let a = host.appendingPathComponent("big.bin")
        try Data(repeating: 1, count: 1_000_000).write(to: a)
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        m.importFiles([a], scoped: false)
        await until("the copy began") { (m.transfer?.done ?? 0) > 0 }
        m.cancelTransfer()
        await until("the import ended") { m.transfer == nil }
        XCTAssertNil(m.notice, "a cancel is no failure")
        XCTAssertFalse(fake.exists("Download/big.bin"))
    }

    /// The browser's end: its model's release, or its close(), ends the
    /// copy (the whole copy takes 0.3 s here)
    @MainActor
    func testReleaseOrCloseCancelsTheImport() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.slow = true
        let host = FileManager.default.temporaryDirectory.appendingPathComponent("GuestFilesTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: host, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: host) }
        let a = host.appendingPathComponent("big.bin")
        try Data(repeating: 1, count: 1_000_000).write(to: a)
        var m: GuestFolderModel? = try model(fake, folder: Self.root + "/Download")
        await m!.reload()
        m!.importFiles([a], scoped: false)
        await until("the copy began") { (m!.transfer?.done ?? 0) > 0 }
        weak var gone = m
        m = nil
        XCTAssertNil(gone, "the import holds the model")
        try await Task.sleep(nanoseconds: 1_000_000_000)
        XCTAssertFalse(fake.exists("Download/big.bin"), "the released model's import went on")

        let kept = try model(fake, folder: Self.root + "/Download")
        await kept.reload()
        kept.importFiles([a], scoped: false)
        await until("the second copy began") { (kept.transfer?.done ?? 0) > 0 }
        kept.close()
        await until("the second import ended") { kept.transfer == nil }
        XCTAssertNil(kept.notice, "a close is no failure")
        XCTAssertFalse(fake.exists("Download/big.bin"), "the closed model's import went on")
    }

    @MainActor
    func testReleaseCancelsTheInstall() async throws {
        let fake = FakeGuestFiles()
        fake.slow = true
        var installer: GuestApkInstaller? = GuestApkInstaller(service: fake, device: false)
        installer!.install(guest: GuestFileEntry(folder: Self.root, name: "app.apk", kind: .file, size: 1))
        await until("the install began") { fake.installs.count == 1 }
        weak var gone = installer
        installer = nil
        XCTAssertNil(gone, "the install holds the installer")
        await until("the install was cancelled") { fake.cancelledInstalls == 1 }
    }

    @MainActor
    func testExportAFileAndAFolderAsAnArchive() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Music")
        fake.folder("Music/Album")
        fake.file("Music/Album/1.mp3", Data(repeating: 1, count: 1000))
        fake.file("Music/Album/2.mp3", Data(repeating: 2, count: 2000))
        fake.file("Music/cover.jpg", Data("jpg".utf8))
        let m = try model(fake, folder: Self.root + "/Music")
        await m.reload()
        let cover = try XCTUnwrap(m.entries.first { $0.name == "cover.jpg" })
        let files = await m.export([cover])
        let file = try XCTUnwrap(files?.first)
        XCTAssertEqual(try Data(contentsOf: file), Data("jpg".utf8))
        XCTAssertEqual(file.lastPathComponent, "cover.jpg")

        let album = try XCTUnwrap(m.entries.first { $0.name == "Album" })
        let zips = await m.export([album])
        let zip = try XCTUnwrap(zips?.first)
        XCTAssertEqual(zip.lastPathComponent, "Album.zip")
        let head = try Data(contentsOf: zip).prefix(4)
        XCTAssertEqual(Array(head), [0x50, 0x4b, 0x03, 0x04], "a zip archive")
        XCTAssertNil(m.transfer)
        XCTAssertNil(m.notice)
    }

    @MainActor
    func testInstallerResultAndVerifyChoice() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.file("Download/app.apk", Data(repeating: 0, count: 100))
        let installer = GuestApkInstaller(service: fake, device: false)
        installer.install(guest: GuestFileEntry(folder: Self.root + "/Download", name: "app.apk", kind: .file, size: 100))
        XCTAssertTrue(installer.working)
        await until("the install ended") { !installer.working }
        XCTAssertEqual(installer.state, .done(GuestInstallResult(installed: true, package: "org.example.app",
                                                                  version: "1.0", message: "Success")))
        XCTAssertEqual(fake.installs.last?.guest, Self.root + "/Download/app.apk")
        XCTAssertEqual(fake.installs.last?.verify, false)

        // an iPhone's install of a big APK takes the verify filter
        let device = GuestApkInstaller(service: fake, device: true)
        device.install(guest: GuestFileEntry(folder: Self.root, name: "big.apk", kind: .file, size: 200 << 20))
        await until("the second install ended") { !device.working }
        XCTAssertEqual(fake.installs.last?.verify, true)

        // the installer's refusal is a result, the runtime's reason an error
        fake.installResult = GuestInstallResult(installed: false, code: "INSTALL_FAILED_OLDER_SDK",
                                                message: "Failure [INSTALL_FAILED_OLDER_SDK: ...]")
        installer.install(guest: GuestFileEntry(folder: Self.root, name: "old.apk", kind: .file, size: 1))
        await until("the refused install ended") { !installer.working }
        guard case .done(let r) = installer.state else { return XCTFail("\(installer.state)") }
        XCTAssertFalse(r.installed)
        XCTAssertEqual(r.text, "The app needs a newer version of Android.")
        fake.running = false
        installer.install(guest: GuestFileEntry(folder: Self.root, name: "x.apk", kind: .file, size: 1))
        await until("the failed install ended") { !installer.working }
        XCTAssertEqual(installer.state, .failed("Android is not running."))
        installer.clear()
        XCTAssertEqual(installer.state, .idle)
    }

    @MainActor
    func testTheProxyFollowsTheGuest() async throws {
        let proxy = GuestFilesProxy()
        do {
            _ = try await proxy.list(Self.root)
            XCTFail("no guest yet")
        } catch let e as GuestFileError {
            XCTAssertEqual(e.kind, .notRunning)
        }
        let fake = FakeGuestFiles()
        fake.folder("DCIM")
        proxy.target = fake
        let listed = try await proxy.list(Self.root)
        XCTAssertEqual(listed.map(\.name), ["DCIM"])
    }
}

/// The guest's storage in memory, as the runtime's operations reach it
final class FakeGuestFiles: GuestFileService, @unchecked Sendable {
    static let free: UInt64 = 7 << 30
    private let lock = NSLock()
    private var nodes: [String: Data?] = [GuestPath.storageRoot: nil]
    private var times: [String: Date] = [:]
    private var _running: Bool
    private var _denied: Set<String> = []
    private var _failing: String?
    private var _slow = false
    private var _installs: [(guest: String?, verify: Bool)] = []
    private var _cancelledInstalls = 0
    private var _installResult = GuestInstallResult(installed: true, package: "org.example.app", version: "1.0",
                                                    message: "Success")

    init(running: Bool = true) {
        _running = running
    }

    private func locked<T>(_ body: () throws -> T) rethrows -> T {
        lock.lock()
        defer { lock.unlock() }
        return try body()
    }

    var running: Bool {
        get { locked { _running } }
        set { locked { _running = newValue } }
    }
    var denied: Set<String> {
        get { locked { _denied } }
        set { locked { _denied = newValue } }
    }
    var failing: String? {
        get { locked { _failing } }
        set { locked { _failing = newValue } }
    }
    var slow: Bool {
        get { locked { _slow } }
        set { locked { _slow = newValue } }
    }
    var installs: [(guest: String?, verify: Bool)] { locked { _installs } }
    var cancelledInstalls: Int { locked { _cancelledInstalls } }
    var installResult: GuestInstallResult {
        get { locked { _installResult } }
        set { locked { _installResult = newValue } }
    }

    private func full(_ rel: String) -> String { GuestPath.join(GuestPath.storageRoot, rel) }

    func folder(_ rel: String) {
        locked { nodes[full(rel)] = .some(nil) }
    }

    func file(_ rel: String, _ data: Data) {
        locked { nodes[full(rel)] = .some(data) }
    }

    func exists(_ rel: String) -> Bool { locked { nodes[full(rel)] != nil } }
    func data(_ rel: String) -> Data? { locked { nodes[full(rel)] ?? nil } }

    private func check() throws {
        try locked {
            if !_running { throw GuestFileError(runtime: "the guest is not running") }
            if let f = _failing { throw GuestFileError(runtime: f) }
        }
    }

    private func entry(_ path: String, _ node: Data?) -> GuestFileEntry {
        GuestFileEntry(folder: GuestPath.parent(path), name: GuestPath.name(path), kind: node == nil ? .folder : .file,
                       size: UInt64(node?.count ?? 0), modified: times[path] ?? Date(timeIntervalSince1970: 1_700_000_000))
    }

    func list(_ folder: String) async throws -> [GuestFileEntry] {
        try check()
        return try locked {
            if _denied.contains(folder) { throw GuestFileError(runtime: "no access") }
            guard let node = nodes[folder], node == nil else { throw GuestFileError(runtime: "not a folder") }
            return nodes.filter { GuestPath.parent($0.key) == folder && $0.key != folder }
                .map { entry($0.key, $0.value) }
        }
    }

    func stat(_ path: String) async throws -> GuestFileEntry? {
        try check()
        return locked { nodes[path].map { entry(path, $0) } }
    }

    func space(_ path: String) async throws -> (available: UInt64, total: UInt64) {
        try check()
        return (Self.free, 8 << 30)
    }

    func makeFolder(_ path: String) async throws {
        try check()
        try locked {
            if nodes[path] != nil { throw GuestFileError(runtime: "something is at \(path)") }
            nodes[path] = .some(nil)
        }
    }

    func rename(_ from: String, to: String) async throws {
        try check()
        try locked {
            guard nodes[from] != nil else { throw GuestFileError(runtime: "nothing at \(from)") }
            if nodes[to] != nil, from.lowercased() != to.lowercased() { throw GuestFileError(runtime: "something is at \(to)") }
            for (k, v) in nodes where k == from || k.hasPrefix(from + "/") {
                nodes[k] = nil
                nodes[to + k.dropFirst(from.count)] = v
            }
        }
    }

    func remove(_ path: String) async throws {
        try check()
        locked {
            for k in nodes.keys where k == path || k.hasPrefix(path + "/") { nodes[k] = nil }
        }
    }

    func push(_ host: URL, to guest: String, progress: @escaping GuestFileProgress) async throws {
        try check()
        let data = try Data(contentsOf: host)
        let total = UInt64(data.count)
        var done: UInt64 = 0
        while done < total {
            done = min(total, done + 65_536)
            // the task's cancel, as the runtime's service passes it on
            if Task.isCancelled || !progress(.copy, done, total) { throw GuestFileError(runtime: "cancelled") }
            if slow { try? await Task.sleep(nanoseconds: 20_000_000) }
        }
        locked { nodes[guest] = .some(data) }
        _ = progress(.copy, total, total)
    }

    func pull(_ guest: String, to host: URL, progress: @escaping GuestFileProgress) async throws {
        try check()
        guard let node = locked({ nodes[guest] }), let data = node else { throw GuestFileError(runtime: "not a file") }
        try FileManager.default.createDirectory(at: host.deletingLastPathComponent(), withIntermediateDirectories: true)
        try data.write(to: host)
        _ = progress(.copy, UInt64(data.count), UInt64(data.count))
    }

    func install(host: URL?, guest: String?, verify: Bool, progress: @escaping GuestFileProgress) async throws
        -> GuestInstallResult {
        try check()
        locked { _installs.append((guest, verify)) }
        _ = progress(.copy, 1, 1)
        _ = progress(.install, 0, 0)
        // a slow install (5 s) ends at its task's cancel
        for _ in 0..<(slow ? 250 : 0) {
            if Task.isCancelled {
                locked { _cancelledInstalls += 1 }
                throw GuestFileError(runtime: "cancelled")
            }
            try? await Task.sleep(nanoseconds: 20_000_000)
        }
        return installResult
    }
}
