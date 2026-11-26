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
// delete (a folder's a transfer), an import with its conflicts renamed and
// its progress, an export of a file and of a folder (a zip archive), an
// install's result; the transfers' queue (GuestTransferQueue): one at a
// time in their order, queued, running, done, failed and cancelled ones,
// a queued one's and a running one's cancel, more imports joining the
// queue, an install queued behind an import with its own progress, the
// browser listing, opening folders and renaming beside a running import,
// a second operation on the item a transfer works on (or on its folder)
// refused, the queue's release ending its transfers, the browser's not.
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

    func testSizesInBinaryUnitsThroughout() {
        // the header's "N items · X free" and the rows' sizes (en)
        let en = Locale(identifier: "en")
        XCTAssertEqual(GuestFileSize.text(UInt64(7.5 * 1_073_741_824), locale: en), "7.5 GiB")
        XCTAssertEqual(GuestFileSize.text(512 << 20, locale: en), "512 MiB")
        XCTAssertEqual(GuestFileSize.text(1536, locale: en), "1.5 KiB")
        XCTAssertEqual(GuestFileSize.text(2 << 30, locale: en), "2 GiB", "the archive's limit, round")
        XCTAssertTrue(GuestFileSize.text(30, locale: en).hasPrefix("30"))
        XCTAssertFalse(GuestFileSize.text(30, locale: en).contains("KB"))
    }

    // ---- the installer's outcome ----

    func testInstallOutcomeInWords() {
        XCTAssertEqual(GuestInstallResult(installed: true, package: "org.example.app", version: "1.2").text,
                       "org.example.app (version 1.2) is installed.")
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
        // general words for a code without words of its own, and for none:
        // pm's code or text as the detail
        let aborted = GuestInstallResult(installed: false, code: "INSTALL_FAILED_ABORTED",
                                         message: "Failure [INSTALL_FAILED_ABORTED]")
        XCTAssertEqual(aborted.text, "Android did not install the app.")
        XCTAssertEqual(aborted.detail, "INSTALL_FAILED_ABORTED")
        XCTAssertEqual(GuestInstallResult(installed: false, message: "Failed to parse /data/local/tmp/x.apk").text,
                       "The file is not a valid Android app (APK).")
        let other = GuestInstallResult(installed: false, message: "Error: something else")
        XCTAssertEqual(other.text, "Android did not install the app.")
        XCTAssertEqual(other.detail, "Error: something else")
        XCTAssertEqual(GuestInstallResult(installed: false, message: "the guest did not answer within 30 s").text,
                       "Android did not answer. Try again.")
        XCTAssertNil(GuestInstallResult(installed: true, package: "a.b").detail)
        XCTAssertTrue(GuestInstallResult(installed: true, dexopt: "run-from-apk").slowStart)
        XCTAssertFalse(GuestInstallResult(installed: true, dexopt: "verify").slowStart)
    }

    func testRuntimeReasonsSortedIntoKinds() {
        let kinds: [(String, GuestFileError.Kind)] = [
            ("the guest is not running", .notRunning), ("the guest's adbd is not listening yet", .notRunning),
            ("no access", .noAccess), ("cancelled", .cancelled), ("the guest stopped", .cancelled),
            ("too many file operations of the guest at once", .busy),
            ("the storage refused the name", .refusedName),
            ("the folder's path is too long for a push", .tooLong), ("a path over 1024 bytes", .tooLong),
            ("the name is too long", .tooLong),
            ("already exists", .exists), ("a folder has that name", .exists),
            ("mkdir: '/storage/emulated/0/x': File exists", .exists),
            ("no such file or folder", .notFound), ("mv: /storage/emulated/0/a: No such file or directory", .notFound),
            ("not permitted", .notPermitted), ("mkdir: '/storage/emulated/0/x': Permission denied", .notPermitted),
            ("not a folder", .notAFolder), ("not a file", .notAFile),
            ("rm: /storage/emulated/0/x/y: Permission denied\nsome of it could not be removed", .partlyRemoved),
            ("the guest did not answer within 30 s", .noAnswer), ("the guest's adbd closed the connection", .noAnswer),
            ("cannot open the host file: No such file or directory", .hostRead),
            ("writing the host file: No space left on device", .hostWrite),
            ("exit status 1", .guest), ("df gave no sizes", .guest),
        ]
        for (reason, kind) in kinds {
            XCTAssertEqual(GuestFileError(runtime: reason).kind, kind, reason)
        }
        // the user's words, the guest's as the detail
        let busy = GuestFileError(runtime: "too many file operations of the guest at once")
        XCTAssertEqual(busy.kind, .busy)
        XCTAssertEqual(busy.localizedDescription, "Android is busy. Try again in a moment.")
        XCTAssertNil(busy.detail)
        let guest = GuestFileError(runtime: "exit status 1")
        XCTAssertEqual(guest.localizedDescription, "Android could not do it.")
        XCTAssertEqual(guest.detail, "exit status 1")
        XCTAssertEqual(guest.fullText, "Android could not do it.\nexit status 1")
        let denied = GuestFileError(runtime: "mkdir: 'x': Permission denied")
        XCTAssertEqual(denied.localizedDescription, "Android does not allow this here.")
        XCTAssertEqual(denied.detail, "mkdir: 'x': Permission denied")
        // the app's own words as they are
        XCTAssertEqual(GuestFileError(.other, "a file is in the way").localizedDescription, "a file is in the way")
        XCTAssertNil(GuestFileError(.other, "a file is in the way").detail)
    }

    // ---- names the storage takes ----

    func testNamesTheStorageRefuses() {
        for bad in ["a*b", "a:b", "a?b", "a\"b", "a|b", "a<b>", "a\\b", "a\tb", "a\nb", "", ".", "..", "a/b",
                    String(repeating: "x", count: 256)] {
            XCTAssertFalse(GuestPath.validName(bad), bad)
        }
        for good in ["a b.txt", "it's", "$(id)", "日本語", "a,b", "#1", "a (1).txt", String(repeating: "x", count: 255)] {
            XCTAssertTrue(GuestPath.validName(good), good)
        }
        XCTAssertTrue(GuestPath.hasRefusedCharacters("a*b"))
        XCTAssertFalse(GuestPath.hasRefusedCharacters("a/b"))
        // an import's name as the storage takes it
        XCTAssertEqual(GuestPath.storageName("photo: 1?.jpg"), "photo_ 1_.jpg")
        XCTAssertEqual(GuestPath.storageName("a\nb|c.txt"), "a_b_c.txt")
        XCTAssertEqual(GuestPath.storageName("plain.txt"), "plain.txt")
        XCTAssertEqual(GuestPath.storageName(".."), "_..")
        let long = GuestPath.storageName(String(repeating: "日", count: 100) + ".tar.gz")
        XCTAssertLessThanOrEqual(long.utf8.count, 255)
        XCTAssertTrue(long.hasSuffix(".gz"))
        XCTAssertTrue(GuestPath.validName(long))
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
        XCTAssertEqual(ApkArchive.contents(apk), ApkArchive.Contents(dexBytes: 1234, baselineProfile: false))
        // the Android Gradle plugin's baseline profile (the .dm's source),
        // not another file of that name
        let profiled = dir.appendingPathComponent("profiled.apk")
        try Self.storedZip([
            ("classes.dex", 1000), ("assets/dexopt/baseline.prof", 64), ("assets/dexopt/baseline.profm", 8),
        ]).write(to: profiled)
        XCTAssertEqual(ApkArchive.contents(profiled), ApkArchive.Contents(dexBytes: 1000, baselineProfile: true))
        try Self.storedZip([("classes.dex", 1000), ("assets/baseline.prof", 64), ("baseline.prof", 64)]).write(to: profiled)
        XCTAssertEqual(ApkArchive.contents(profiled)?.baselineProfile, false)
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
        // a baseline profile on an iPhone: verify at any size (the .dm's
        // speed-profile compile is not measured there); on a Mac as before
        XCTAssertTrue(ApkArchive.installVerified(dexBytes: 1 << 20, apkBytes: 2 << 20, baselineProfile: true, device: true))
        XCTAssertFalse(ApkArchive.installVerified(dexBytes: 1 << 20, apkBytes: 2 << 20, baselineProfile: false, device: true))
        XCTAssertFalse(ApkArchive.installVerified(dexBytes: 1 << 20, apkBytes: 2 << 20, baselineProfile: true, device: false))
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
    private func model(_ fake: FakeGuestFiles, folder: String = GuestPath.storageRoot,
                       transfers: GuestTransferQueue? = nil) throws -> GuestFolderModel {
        let suite = "GuestFilesTests-\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
        addTeardownBlock { defaults.removePersistentDomain(forName: suite) }
        return GuestFolderModel(service: fake, transfers: transfers, folder: folder, defaults: defaults)
    }

    /// A folder of host files for an import (removed after the test)
    private func hostFiles(_ files: [(String, Data)]) throws -> [URL] {
        let host = FileManager.default.temporaryDirectory.appendingPathComponent("GuestFilesTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: host, withIntermediateDirectories: true)
        addTeardownBlock { try? FileManager.default.removeItem(at: host) }
        return try files.map { name, data in
            let url = host.appendingPathComponent(name)
            try data.write(to: url)
            return url
        }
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
        XCTAssertEqual(m.notice, GuestNotice("The folder was not created", "An item named “new 文件夹” already exists."))
        m.notice = nil
        let bad = await m.makeFolder(named: "a/b")
        XCTAssertFalse(bad)
        XCTAssertEqual(m.notice?.message, "That name cannot be used.")
        m.notice = nil
        let refused = await m.makeFolder(named: "sub*dir")
        XCTAssertFalse(refused, "the storage's refused characters")
        XCTAssertEqual(m.notice?.message, GuestPath.refusedNameText)
        XCTAssertFalse(fake.exists("Documents/sub*dir"))
        m.notice = nil

        let note = try XCTUnwrap(m.entries.first { $0.name == "note.txt" })
        let clash = await m.rename(note, to: "Old")
        XCTAssertFalse(clash, "another item of that name")
        m.notice = nil
        let starred = await m.rename(note, to: "x*y.txt")
        XCTAssertFalse(starred)
        XCTAssertEqual(m.notice?.title, "“note.txt” was not renamed")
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
        XCTAssertFalse(m.selecting)
        // the file at once, the folders (New 文件夹, OLD) as transfers
        XCTAssertFalse(fake.exists("Documents/Notes (final).txt"))
        XCTAssertEqual(m.transfers.items.map(\.progress.kind), [.deleting, .deleting])
        await until("the folder deleted") { m.entries.isEmpty }
        XCTAssertFalse(fake.exists("Documents/OLD/inner.txt"), "a folder with everything in it")
        XCTAssertEqual(m.transfers.items.map(\.state), [.done, .done])

        // a failure is the notice: in the user's words, the guest's as the detail
        fake.failing = "mkdir: 'X': Permission denied"
        let failed = await m.makeFolder(named: "X")
        XCTAssertFalse(failed)
        XCTAssertEqual(m.notice, GuestNotice("The folder was not created", "Android does not allow this here.",
                                             detail: "mkdir: 'X': Permission denied"))
        fake.failing = nil
        m.notice = nil
        fake.file("Documents/keep.txt", Data())
        await m.reload()
        fake.failing = "rm: x: Permission denied\nsome of it could not be removed"
        await m.delete(m.entries.filter { $0.name == "keep.txt" })
        XCTAssertEqual(m.notice?.title, "“keep.txt” was not deleted")
        XCTAssertEqual(m.notice?.message, "Some of it could not be deleted.")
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
        let d = host.appendingPathComponent("what? *now*.txt")
        try Data(repeating: 7, count: 300_000).write(to: a)
        try Data("B".utf8).write(to: b)
        try Data("C".utf8).write(to: c)
        try Data("D".utf8).write(to: d)
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        var seen: [GuestTransfer] = []
        let watch = m.transfers.$items.sink { items in
            for item in items where item.state == .running { seen.append(item.progress) }
        }
        defer { watch.cancel() }
        m.importFiles([a, b, c, d], scoped: false)
        XCTAssertEqual(m.transfers.items.count, 4, "a transfer per file")
        XCTAssertTrue(m.transfers.active)
        await until("the import ended") { !m.transfers.active }
        await until("listed after it") { m.entries.count == 5 }
        XCTAssertNil(m.notice)
        XCTAssertEqual(m.transfers.items.map(\.state), [.done, .done, .done, .done])
        XCTAssertEqual(fake.data("Download/photo.jpg"), Data("old".utf8), "the folder's file stays")
        XCTAssertEqual(fake.data("Download/photo (1).jpg")?.count, 300_000)
        XCTAssertEqual(fake.data("Download/Photo (2).JPG"), Data("B".utf8))
        XCTAssertEqual(fake.data("Download/新 文件.txt"), Data("C".utf8))
        XCTAssertEqual(fake.data("Download/what_ _now_.txt"), Data("D".utf8), "the storage's refused characters as _")
        XCTAssertEqual(Set(seen.map(\.index)), [1, 2, 3, 4])
        XCTAssertTrue(seen.allSatisfy { $0.count == 4 && $0.kind == .importing })
        XCTAssertTrue(seen.contains { $0.name == "photo (1).jpg" })
        XCTAssertTrue(seen.contains { ($0.fraction ?? 0) > 0 }, "the copy's progress")
    }

    /// Each imported file is listed once it is in, the rest still to come
    @MainActor
    func testImportListsEachFileAsItArrives() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.slowFrom = 2
        let urls = try hostFiles([("first.txt", Data("1".utf8)), ("second.bin", Data(repeating: 2, count: 1_000_000))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        XCTAssertTrue(m.entries.isEmpty)
        m.importFiles(urls, scoped: false)
        await until("the second file's copy began") {
            m.transfers.running?.progress.index == 2 && (m.transfers.running?.progress.done ?? 0) > 0
        }
        XCTAssertEqual(m.entries.map(\.name), ["first.txt"], "the first file listed during the second's copy")
        await until("the import ended") { !m.transfers.active }
        await until("both listed") { m.entries.count == 2 }
    }

    @MainActor
    func testImportCancelledLeavesNoFile() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.slow = true
        let urls = try hostFiles([("big.bin", Data(repeating: 1, count: 1_000_000))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        m.importFiles(urls, scoped: false)
        await until("the copy began") { (m.transfers.running?.progress.done ?? 0) > 0 }
        let id = try XCTUnwrap(m.transfers.running?.id)
        m.transfers.cancel(id)
        await until("the import ended") { !m.transfers.active }
        XCTAssertEqual(m.transfers.item(id)?.state, .cancelled)
        XCTAssertNil(m.notice, "a cancel is no failure")
        XCTAssertFalse(fake.exists("Download/big.bin"))
    }

    /// The queue: one at a time in the order they were asked for; a queued
    /// one's cancel takes it out before it began, a running one's ends its
    /// copy and the next one starts; a failure is its state (and the
    /// browser's notice); ended ones stay listed until cleared
    @MainActor
    func testTransfersRunOneAtATimeInTheirOrder() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.slow = true
        let urls = try hostFiles([("a.bin", Data(repeating: 1, count: 400_000)),
                                  ("b.bin", Data(repeating: 2, count: 400_000)),
                                  ("c.bin", Data(repeating: 3, count: 400_000)),
                                  ("d.bin", Data(repeating: 4, count: 400_000))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        var running: [String] = []
        var most = 0
        let watch = m.transfers.$items.sink { items in
            let now = items.filter { $0.state == .running }
            most = max(most, now.count)
            if let r = now.first, running.last != r.progress.name { running.append(r.progress.name) }
        }
        defer { watch.cancel() }
        m.importFiles(urls, scoped: false)
        let ids = m.transfers.items.map(\.id)
        XCTAssertEqual(m.transfers.items.map(\.state), [.queued, .queued, .queued, .queued])
        await until("a runs") { m.transfers.items.first?.state == .running }
        XCTAssertEqual(m.transfers.items.map(\.state), [.running, .queued, .queued, .queued])
        // c leaves the queue; a's copy is cancelled once it began
        m.transfers.cancel(ids[2])
        XCTAssertEqual(m.transfers.item(ids[2])?.state, .cancelled)
        await until("a's copy began") { (m.transfers.item(ids[0])?.progress.done ?? 0) > 0 }
        m.transfers.cancel(ids[0])
        await until("all ended") { !m.transfers.active }
        XCTAssertEqual(running, ["a.bin", "b.bin", "d.bin"], "one after the other, c never")
        XCTAssertEqual(most, 1, "never two at once")
        XCTAssertEqual(m.transfers.items.map(\.state), [.cancelled, .done, .cancelled, .done])
        XCTAssertFalse(fake.exists("Download/a.bin") || fake.exists("Download/c.bin"))
        XCTAssertTrue(fake.exists("Download/b.bin") && fake.exists("Download/d.bin"))
        XCTAssertEqual(fake.pushed.map { GuestPath.name($0) }, ["b.bin", "d.bin"])

        // a failure: its state, the notice; then Clear
        fake.slow = false
        fake.failing = "the guest did not answer within 30 s"
        m.importFiles(try hostFiles([("e.bin", Data("e".utf8))]), scoped: false)
        await until("the failed one ended") { !m.transfers.active }
        XCTAssertEqual(m.transfers.items.last?.state,
                       .failed(GuestFileError(.noAnswer, "the guest did not answer within 30 s")))
        XCTAssertEqual(m.notice?.title, "“e.bin” was not imported")
        XCTAssertEqual(GuestTransferText.status(try XCTUnwrap(m.transfers.items.last)), "Android did not answer. Try again.")
        fake.failing = nil
        m.transfers.clearEnded()
        XCTAssertTrue(m.transfers.items.isEmpty)
    }

    /// More files imported while an import runs join the queue behind it;
    /// a queued import keeps its folder (not the folder's files) from a
    /// second operation
    @MainActor
    func testMoreImportsJoinTheQueue() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.file("Download/keep.txt", Data("k".utf8))
        fake.slow = true
        let first = try hostFiles([("one.bin", Data(repeating: 1, count: 300_000))])
        let more = try hostFiles([("two.txt", Data("2".utf8)), ("one.bin", Data("again".utf8)),
                                  ("keep.txt", Data("new".utf8))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        m.importFiles(first, scoped: false)
        await until("the first copy began") { (m.transfers.running?.progress.done ?? 0) > 0 }
        m.importFiles(more, scoped: false)
        XCTAssertEqual(m.transfers.items.map(\.state), [.running, .queued, .queued, .queued])
        let keep = try XCTUnwrap(m.entries.first { $0.name == "keep.txt" })
        XCTAssertFalse(m.busy(keep), "the folder's file of the queued import's name")
        XCTAssertTrue(m.busy(GuestFileEntry(folder: Self.root, name: "Download", kind: .folder)), "its folder")
        await until("all ended") { !m.transfers.active }
        XCTAssertEqual(fake.pushed.map { GuestPath.name($0) }, ["one.bin", "two.txt", "one (1).bin", "keep (1).txt"],
                       "in order, each named when its copy began")
        XCTAssertEqual(fake.data("Download/keep.txt"), Data("k".utf8))
        await until("listed") { m.entries.count == 5 }
    }

    /// The browser beside a running import: listings, another folder, a
    /// rename and a new folder; the item the import works on (and the
    /// folder it is in) refused a second operation until it ended
    @MainActor
    func testTheBrowserStaysUsableBesideATransfer() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.folder("Music")
        fake.file("Music/song.mp3", Data("mp3".utf8))
        fake.file("Download/other.txt", Data("other".utf8))
        fake.slow = true
        let urls = try hostFiles([("movie.mkv", Data(repeating: 9, count: 3_000_000))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        m.importFiles(urls, scoped: false)
        await until("the copy began") { (m.transfers.running?.progress.done ?? 0) > 0 }
        let target = GuestFileEntry(folder: Self.root + "/Download", name: "movie.mkv", kind: .file, size: 3_000_000)
        let download = GuestFileEntry(folder: Self.root, name: "Download", kind: .folder)
        XCTAssertTrue(m.busy(target), "the import's file")
        XCTAssertTrue(m.busy(download), "the folder it is in")
        let other = try XCTUnwrap(m.entries.first { $0.name == "other.txt" })
        XCTAssertFalse(m.busy(other))

        // the same item refused, with the notice; nothing reached the guest
        let renamed = await m.rename(target, to: "film.mkv")
        XCTAssertFalse(renamed)
        XCTAssertEqual(m.notice, GuestNotice("“movie.mkv” was not renamed", GuestFolderModel.busyText))
        m.notice = nil
        await m.delete([target])
        XCTAssertEqual(m.notice, GuestNotice("“movie.mkv” was not deleted", GuestFolderModel.busyText))
        m.notice = nil
        m.export([target]) { _, _ in XCTFail("an export of the item being imported") }
        XCTAssertEqual(m.notice, GuestNotice("“movie.mkv” cannot be shared", GuestFolderModel.busyText))
        m.notice = nil
        XCTAssertEqual(m.transfers.items.count, 1, "nothing queued for the refusals")

        // the other operations go on beside it: a rename, a new folder, listings
        let ok = await m.rename(other, to: "renamed.txt")
        XCTAssertTrue(ok)
        XCTAssertTrue(fake.exists("Download/renamed.txt"))
        let made = await m.makeFolder(named: "New")
        XCTAssertTrue(made)
        XCTAssertTrue(m.transfers.active, "the import still runs")
        m.open(Self.root + "/Music")
        await until("another folder listed") { m.state == .loaded && m.entries.map(\.name) == ["song.mp3"] }
        XCTAssertTrue(m.transfers.active, "the import still runs")
        XCTAssertTrue(m.up())
        await until("the root listed") { m.state == .loaded && m.atRoot }
        await until("the import ended") { !m.transfers.active }
        XCTAssertFalse(m.busy(target), "free once it ended")
        XCTAssertEqual(fake.data("Download/movie.mkv")?.count, 3_000_000)
    }

    /// A rename or a new folder onto the name a running import copies to
    /// (its final rename would replace it: the runtime's mv -f), also in
    /// another case, is refused; the renamed file keeps its bytes
    @MainActor
    func testNothingTakesTheNameARunningImportCopiesTo() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.file("Download/notes.txt", Data("my notes".utf8))
        fake.slow = true
        let urls = try hostFiles([("movie.mkv", Data(repeating: 9, count: 3_000_000))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        m.importFiles(urls, scoped: false)
        await until("the copy began") { (m.transfers.running?.progress.done ?? 0) > 0 }
        let notes = try XCTUnwrap(m.entries.first { $0.name == "notes.txt" })
        for name in ["movie.mkv", "MOVIE.mkv"] {
            let renamed = await m.rename(notes, to: name)
            XCTAssertFalse(renamed, name)
            XCTAssertEqual(m.notice, GuestNotice("“notes.txt” was not renamed", GuestFolderModel.busyText))
            m.notice = nil
        }
        let made = await m.makeFolder(named: "Movie.MKV")
        XCTAssertFalse(made)
        XCTAssertEqual(m.notice, GuestNotice("The folder was not created", GuestFolderModel.busyText))
        m.notice = nil
        XCTAssertTrue(m.transfers.active, "the import still runs")
        await until("the import ended") { !m.transfers.active }
        XCTAssertEqual(m.transfers.items.map(\.state), [.done])
        XCTAssertEqual(fake.data("Download/movie.mkv")?.count, 3_000_000)
        XCTAssertEqual(fake.data("Download/notes.txt"), Data("my notes".utf8), "the other file as it was")
    }

    /// A rename that the guest made while the import's listing ran (the
    /// listing did not have it yet): the import takes another name
    @MainActor
    func testAnImportDoesNotChooseANameARenameJustCreated() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.file("Download/notes.txt", Data("my notes".utf8))
        let urls = try hostFiles([("report.pdf", Data("imported".utf8))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        let notes = try XCTUnwrap(m.entries.first { $0.name == "notes.txt" })
        // each listing answers what it read 0.5 s late
        fake.listDelay = 500_000_000
        m.importFiles(urls, scoped: false)
        await until("the import's listing runs") { fake.listing > 0 }
        let renamed = await m.rename(notes, to: "report.pdf")
        XCTAssertTrue(renamed, "nothing copies to that name yet")
        await until("the import ended") { !m.transfers.active }
        XCTAssertEqual(m.transfers.items.map(\.state), [.done])
        XCTAssertEqual(fake.pushed.map { GuestPath.name($0) }, ["report (1).pdf"])
        XCTAssertEqual(fake.data("Download/report.pdf"), Data("my notes".utf8), "the renamed file as it was")
        XCTAssertEqual(fake.data("Download/report (1).pdf"), Data("imported".utf8))
        fake.listDelay = 0
    }

    /// Nothing is made in a folder whose delete is queued (or runs): New
    /// Folder and Import there are refused, and the delete leaves nothing
    @MainActor
    func testNothingIsMadeInAFolderBeingDeleted() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Old")
        fake.file("Old/f.txt", Data("f".utf8))
        fake.slow = true
        let m = try model(fake, folder: Self.root)
        await m.reload()
        m.importFiles(try hostFiles([("big.bin", Data(repeating: 1, count: 4_000_000))]), scoped: false)
        await until("the import's copy began") { (m.transfers.running?.progress.done ?? 0) > 0 }
        let old = try XCTUnwrap(m.entries.first { $0.name == "Old" })
        await m.delete([old])
        XCTAssertNil(m.notice)
        XCTAssertEqual(m.transfers.items.map(\.state), [.running, .queued], "the delete queued")
        XCTAssertTrue(m.busy(old))
        m.open(Self.root + "/Old")
        await until("Old listed") { m.state == .loaded && m.entries.map(\.name) == ["f.txt"] }
        let made = await m.makeFolder(named: "New")
        XCTAssertFalse(made)
        XCTAssertEqual(m.notice, GuestNotice("The folder was not created", GuestFolderModel.folderBusyText))
        m.notice = nil
        m.importFiles(try hostFiles([("late.txt", Data("late".utf8))]), scoped: false)
        XCTAssertEqual(m.notice, GuestNotice("Nothing was imported", GuestFolderModel.folderBusyText))
        m.notice = nil
        XCTAssertEqual(m.transfers.items.count, 2, "nothing queued for the refusals")
        await until("all ended") { !m.transfers.active }
        XCTAssertEqual(m.transfers.items.map(\.state), [.done, .done])
        XCTAssertFalse(fake.exists("Old") || fake.exists("Old/New") || fake.exists("Old/late.txt"))
    }

    /// A queued import whose folder's listing fails when its turn came
    /// fails (with the notice) instead of guessing a name that its copy
    /// would replace; the browser showed another folder meanwhile
    @MainActor
    func testAnImportWhoseListingFailsFails() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.folder("DCIM")
        fake.file("Download/a.txt", Data("OLD USER FILE".utf8))
        fake.slowFrom = 1
        let urls = try hostFiles([("big2.bin", Data(repeating: 2, count: 3_000_000)), ("a.txt", Data("new".utf8))])
        let m = try model(fake, folder: Self.root + "/Download")
        await m.reload()
        m.importFiles(urls, scoped: false)
        await until("the first copy began") { (m.transfers.running?.progress.done ?? 0) > 0 }
        m.open(Self.root + "/DCIM")
        await until("DCIM listed") { m.state == .loaded && m.entries.isEmpty }
        fake.listFailures[Self.root + "/Download"] = "too many file operations of the guest at once"
        await until("all ended") { !m.transfers.active }
        XCTAssertEqual(m.transfers.items.map(\.state),
                       [.done, .failed(GuestFileError(runtime: "too many file operations of the guest at once"))])
        XCTAssertEqual(m.notice?.title, "“a.txt” was not imported")
        XCTAssertEqual(fake.data("Download/a.txt"), Data("OLD USER FILE".utf8), "the folder's file as it was")
        XCTAssertEqual(fake.pushed.map { GuestPath.name($0) }, ["big2.bin"])
    }

    /// Install APK queues behind a running import, with its own wait and
    /// progress; a queued install's cancel
    @MainActor
    func testAnInstallQueuesBehindAnImport() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.file("Download/app.apk", Data(repeating: 0, count: 100))
        fake.slow = true
        let queue = GuestTransferQueue()
        let m = try model(fake, folder: Self.root + "/Download", transfers: queue)
        await m.reload()
        let installer = GuestApkInstaller(service: fake, transfers: queue, device: false)
        var states: [String] = []
        let watch = installer.$state.sink { state in
            let word: String = switch state {
            case .idle: "idle"
            case .queued: "queued"
            case .working(let t): t.phase == .install ? "installing" : "copying"
            case .done: "done"
            case .failed: "failed"
            }
            if states.last != word { states.append(word) }
        }
        defer { watch.cancel() }
        m.importFiles(try hostFiles([("big.bin", Data(repeating: 1, count: 600_000))]), scoped: false)
        await until("the copy began") { (queue.running?.progress.done ?? 0) > 0 }
        fake.slow = false
        installer.install(guest: GuestFileEntry(folder: Self.root + "/Download", name: "app.apk", kind: .file, size: 100))
        XCTAssertTrue(installer.working)
        guard case .queued(let t) = installer.state else { return XCTFail("\(installer.state)") }
        XCTAssertEqual(t.name, "app.apk")
        XCTAssertEqual(fake.installs.count, 0, "not before the import ended")
        await until("the install ended") { !installer.working }
        XCTAssertEqual(fake.installs.count, 1)
        XCTAssertEqual(installer.state, .done(GuestInstallResult(installed: true, package: "org.example.app",
                                                                  version: "1.0", message: "Success")))
        XCTAssertEqual(states, ["idle", "queued", "copying", "installing", "done"])
        XCTAssertEqual(queue.items.map(\.progress.kind), [.importing, .installing])
        XCTAssertEqual(GuestTransferText.status(try XCTUnwrap(queue.items.last)),
                       "org.example.app (version 1.0) is installed.")

        // a queued install's cancel: never at the guest
        fake.slow = true
        m.importFiles(try hostFiles([("more.bin", Data(repeating: 1, count: 600_000))]), scoped: false)
        await until("the second copy began") { (queue.running?.progress.done ?? 0) > 0 }
        installer.install(guest: GuestFileEntry(folder: Self.root + "/Download", name: "app.apk", kind: .file, size: 100))
        guard case .queued = installer.state else { return XCTFail("\(installer.state)") }
        installer.cancel()
        XCTAssertEqual(installer.state, .idle)
        await until("the second import ended") { !queue.active }
        XCTAssertEqual(fake.installs.count, 1)
    }

    /// The transfers end with their queue (the sheet's), not with the
    /// browser: its model's release or close() leaves the import running
    @MainActor
    func testTheQueueEndsItsTransfersTheBrowserDoesNot() async throws {
        let fake = FakeGuestFiles()
        fake.folder("Download")
        fake.slow = true
        let urls = try hostFiles([("big.bin", Data(repeating: 1, count: 300_000))])
        let queue = GuestTransferQueue()
        var m: GuestFolderModel? = try model(fake, folder: Self.root + "/Download", transfers: queue)
        await m!.reload()
        m!.importFiles(urls, scoped: false)
        await until("the copy began") { (queue.running?.progress.done ?? 0) > 0 }
        m!.close()
        weak var gone = m
        m = nil
        XCTAssertNil(gone, "the import holds the model")
        await until("the import ended") { !queue.active }
        XCTAssertEqual(queue.items.first?.state, .done)
        XCTAssertEqual(fake.data("Download/big.bin")?.count, 300_000, "the import went on")

        var other: GuestTransferQueue? = GuestTransferQueue()
        let kept = try model(fake, folder: Self.root + "/Download", transfers: other)
        await kept.reload()
        kept.importFiles(try hostFiles([("second.bin", Data(repeating: 2, count: 1_000_000))]), scoped: false)
        await until("the second copy began") { (other?.running?.progress.done ?? 0) > 0 }
        weak var released = other
        other = nil
        XCTAssertNotNil(released, "the model holds its queue")
        _ = kept
        try await Task.sleep(nanoseconds: 1_200_000_000)
        XCTAssertTrue(fake.exists("Download/second.bin"), "a queue still held goes on")

        // a queue nobody holds: its release cancels the copy
        let urls3 = try hostFiles([("third.bin", Data(repeating: 3, count: 1_000_000))])
        var alone: GuestTransferQueue? = GuestTransferQueue()
        let service = fake
        alone!.add(.importing, name: "third.bin", paths: [Self.root + "/Download/third.bin"], work: { context in
            try await service.push(urls3[0], to: Self.root + "/Download/third.bin", progress: context.progress())
        })
        await until("the third copy began") { (alone?.running?.progress.done ?? 0) > 0 }
        weak var dropped = alone
        alone = nil
        XCTAssertNil(dropped, "the transfer holds its queue")
        try await Task.sleep(nanoseconds: 1_000_000_000)
        XCTAssertFalse(fake.exists("Download/third.bin"), "the released queue's transfer went on")
    }

    /// An install ends with its queue (the sheet's), not with its
    /// installer (its view's); its cancel ends it
    @MainActor
    func testAnInstallEndsWithItsQueue() async throws {
        let fake = FakeGuestFiles()
        fake.slow = true
        var queue: GuestTransferQueue? = GuestTransferQueue()
        var installer: GuestApkInstaller? = GuestApkInstaller(service: fake, transfers: queue, device: false)
        installer!.install(guest: GuestFileEntry(folder: Self.root, name: "app.apk", kind: .file, size: 1))
        await until("the install began") { fake.installs.count == 1 }
        installer = nil
        try await Task.sleep(nanoseconds: 200_000_000)
        XCTAssertEqual(fake.cancelledInstalls, 0, "the installer's release ended it")
        XCTAssertEqual(queue?.running?.progress.kind, .installing)
        queue = nil
        await until("the install was cancelled") { fake.cancelledInstalls == 1 }

        let other = GuestTransferQueue()
        let second = GuestApkInstaller(service: fake, transfers: other, device: false)
        second.install(guest: GuestFileEntry(folder: Self.root, name: "app.apk", kind: .file, size: 1))
        await until("the second install began") { fake.installs.count == 2 }
        second.cancel()
        await until("the second install was cancelled") { fake.cancelledInstalls == 2 }
        await until("its state") { second.state == .idle }
        XCTAssertEqual(other.items.first?.state, .cancelled)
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
        let box = SharedExports()
        let cover = try XCTUnwrap(m.entries.first { $0.name == "cover.jpg" })
        m.export([cover]) { urls, dir in box.shared.append((urls, dir)) }
        await until("the file's export") { box.shared.count == 1 }
        let file = try XCTUnwrap(box.shared[0].0.first)
        XCTAssertEqual(try Data(contentsOf: file), Data("jpg".utf8))
        XCTAssertEqual(file.lastPathComponent, "cover.jpg")

        let album = try XCTUnwrap(m.entries.first { $0.name == "Album" })
        m.export([album]) { urls, dir in box.shared.append((urls, dir)) }
        await until("the folder's export") { box.shared.count == 2 }
        let zip = try XCTUnwrap(box.shared[1].0.first)
        XCTAssertEqual(zip.lastPathComponent, "Album.zip")
        let archive = try Data(contentsOf: zip)
        XCTAssertEqual(Array(archive.prefix(4)), [0x50, 0x4b, 0x03, 0x04], "a zip archive")
        // every file of the folder in it, with its size
        let inside = Self.zipEntries(archive).filter { !$0.name.hasSuffix("/") }
        XCTAssertEqual(Dictionary(uniqueKeysWithValues: inside.map { ($0.name, $0.size) }),
                       ["Album/1.mp3": 1000, "Album/2.mp3": 2000])
        XCTAssertFalse(m.transfers.active)
        XCTAssertEqual(m.transfers.items.map(\.state), [.done, .done])
        XCTAssertEqual(GuestTransferText.status(m.transfers.items[1]), "Ready to share")
        XCTAssertNil(m.notice)
        // the pulled tree went; the first export's copy stays beside the second's
        XCTAssertFalse(FileManager.default.fileExists(atPath: zip.deletingLastPathComponent()
            .appendingPathComponent("tree").path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: file.path), "another export's share sheet may show it")
        // each share sheet's end removes its own copies
        for (_, dir) in box.shared { GuestHostFiles.removeExport(dir) }
        XCTAssertFalse(FileManager.default.fileExists(atPath: zip.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: file.path))

        // a failed export leaves nothing behind
        fake.failing = "the guest did not answer within 30 s"
        m.export([album]) { _, _ in XCTFail("a failed export shared") }
        await until("the failed export ended") { !m.transfers.active }
        XCTAssertEqual(m.notice?.title, "“Album” cannot be shared")
        XCTAssertEqual(m.notice?.message, "Android did not answer. Try again.")
        let left = (try? FileManager.default.contentsOfDirectory(atPath: GuestHostFiles.exportBase.path)) ?? []
        XCTAssertTrue(left.isEmpty, "\(left)")
    }

    /// What the exports gave the share sheet
    @MainActor
    private final class SharedExports {
        var shared: [([URL], URL)] = []
    }

    /// A zip archive's central directory: each entry's name and size
    private static func zipEntries(_ data: Data) -> [(name: String, size: Int)] {
        let b = [UInt8](data)
        func le16(_ i: Int) -> Int { Int(b[i]) | Int(b[i + 1]) << 8 }
        func le32(_ i: Int) -> Int { le16(i) | le16(i + 2) << 16 }
        guard b.count >= 22, let eocd = stride(from: b.count - 22, through: 0, by: -1).first(where: {
            b[$0] == 0x50 && b[$0 + 1] == 0x4b && b[$0 + 2] == 0x05 && b[$0 + 3] == 0x06
        }) else { return [] }
        var at = le32(eocd + 16), out: [(String, Int)] = []
        for _ in 0..<le16(eocd + 10) {
            guard at + 46 <= b.count, le32(at) == 0x0201_4b50 else { break }
            let n = le16(at + 28), e = le16(at + 30), c = le16(at + 32)
            out.append((String(decoding: b[(at + 46)..<(at + 46 + n)], as: UTF8.self), le32(at + 24)))
            at += 46 + n + e + c
        }
        return out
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
        XCTAssertEqual(installer.state, .failed(GuestFileError(.notRunning, "the guest is not running")))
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
    private var _slowFrom = 0
    private var _listFailures: [String: String] = [:]
    private var _listDelay: UInt64 = 0
    private var _listing = 0
    private var _pushes = 0
    private var _pushed: [String] = []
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
    /// The pushes from this one on (1: the first) are slow
    var slowFrom: Int {
        get { locked { _slowFrom } }
        set { locked { _slowFrom = newValue } }
    }
    /// Folders whose listing fails, with the runtime's words
    var listFailures: [String: String] {
        get { locked { _listFailures } }
        set { locked { _listFailures = newValue } }
    }
    /// A listing answers what it read this many nanoseconds late
    var listDelay: UInt64 {
        get { locked { _listDelay } }
        set { locked { _listDelay = newValue } }
    }
    /// The listings under way
    var listing: Int { locked { _listing } }
    var installs: [(guest: String?, verify: Bool)] { locked { _installs } }
    /// The guest paths pushed whole, in their order
    var pushed: [String] { locked { _pushed } }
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
        let (entries, delay) = try locked { () throws -> ([GuestFileEntry], UInt64) in
            if let f = _listFailures[folder] { throw GuestFileError(runtime: f) }
            if _denied.contains(folder) { throw GuestFileError(runtime: "no access") }
            guard let node = nodes[folder], node == nil else { throw GuestFileError(runtime: "not a folder") }
            _listing += 1
            return (nodes.filter { GuestPath.parent($0.key) == folder && $0.key != folder }
                .map { entry($0.key, $0.value) }, _listDelay)
        }
        if delay > 0 { try? await Task.sleep(nanoseconds: delay) }
        locked { _listing -= 1 }
        return entries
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
        let slow = locked { () -> Bool in
            _pushes += 1
            return _slow || (_slowFrom > 0 && _pushes >= _slowFrom)
        }
        var done: UInt64 = 0
        while done < total {
            done = min(total, done + 65_536)
            // the task's cancel, as the runtime's service passes it on
            if Task.isCancelled || !progress(.copy, done, total) { throw GuestFileError(runtime: "cancelled") }
            if slow { try? await Task.sleep(nanoseconds: 20_000_000) }
        }
        locked {
            nodes[guest] = .some(data)
            _pushed.append(guest)
        }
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
