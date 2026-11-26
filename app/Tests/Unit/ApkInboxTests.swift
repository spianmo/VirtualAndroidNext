// SPDX-License-Identifier: GPL-2.0-or-later
//
// APK files opened from other apps (Model/ApkInbox.swift, README.md Open
// in), without a guest: a file made the app's own at once (copied, the
// sender's kept; iOS's copy in Documents/Inbox or tmp/<bundle id>-Inbox
// moved and the empty folder removed, never a file put there meanwhile;
// iOS's copy removed when it cannot be taken; the Inbox's leftovers swept
// but for the files being taken), its manifest's package and version read
// from a deflated AndroidManifest.xml of Android's binary XML
// (Guest/ApkManifest.swift), damaged binary XML read as none, without a
// trap; asked about; Install starting Android once on a stand-in device and
// waiting for it to run, the installs one at a time in the order answered
// with the app's copies (the second waiting as queued), each copy deleted
// at its end; a second file installed without another start; the verify
// filter on an iPhone for an APK with a baseline profile only; Cancel of a
// question and of a running install;
// no device, a start refused, a start that fails, Android that stops, a
// start past the bound; the installer's refusal in its words; the question,
// the details, the states and the failures in English and Chinese from
// the test bundle's catalog; Info.plist's APK type and document type
// (Support/Info.plist); -VANOpenURL's path; a change of the device
// redrawing the question.
import Combine
import Compression
import Foundation
import XCTest

/// The guest's files for the inbox: installs recorded with whether the
/// app's copy was there, a result, a delay
final class InboxFiles: GuestFileService, @unchecked Sendable {
    private let lock = NSLock()
    private var _installed: [(name: String, existed: Bool, verify: Bool)] = []
    private var _result = GuestInstallResult(installed: true, package: "org.example.app", version: "2.1",
                                             message: "Success", dexopt: "speed-profile")
    private var _delayMs: UInt64 = 0
    private var _active = 0, _maxActive = 0

    private func locked<T>(_ body: () -> T) -> T {
        lock.lock()
        defer { lock.unlock() }
        return body()
    }

    var installed: [(name: String, existed: Bool, verify: Bool)] { locked { _installed } }
    var result: GuestInstallResult {
        get { locked { _result } }
        set { locked { _result = newValue } }
    }
    var delayMs: UInt64 {
        get { locked { _delayMs } }
        set { locked { _delayMs = newValue } }
    }
    /// The most installs that ran at the same time
    var maxActive: Int { locked { _maxActive } }

    private func fail<T>() throws -> T { throw GuestFileError(.guest, "not used") }
    func list(_ folder: String) async throws -> [GuestFileEntry] { try fail() }
    func stat(_ path: String) async throws -> GuestFileEntry? { try fail() }
    func space(_ path: String) async throws -> (available: UInt64, total: UInt64) { try fail() }
    func makeFolder(_ path: String) async throws { try fail() as Void }
    func rename(_ from: String, to: String) async throws { try fail() as Void }
    func remove(_ path: String) async throws { try fail() as Void }
    func push(_ host: URL, to guest: String, progress: @escaping GuestFileProgress) async throws { try fail() as Void }
    func pull(_ guest: String, to host: URL, progress: @escaping GuestFileProgress) async throws { try fail() as Void }
    func install(host: URL?, guest: String?, verify: Bool, progress: @escaping GuestFileProgress) async throws
        -> GuestInstallResult {
        let url = try XCTUnwrap(host)
        locked {
            _installed.append((url.lastPathComponent, FileManager.default.fileExists(atPath: url.path), verify))
            _active += 1
            _maxActive = max(_maxActive, _active)
        }
        defer { locked { _active -= 1 } }
        _ = progress(.copy, 50, 100)
        let end = Date().addingTimeInterval(Double(delayMs) / 1000)
        // ends at its task's cancel (the transfer queue's), as the runtime's does
        while Date() < end {
            if Task.isCancelled || !progress(.install, 0, 0) { throw GuestFileError(.cancelled, "cancelled") }
            try? await Task.sleep(nanoseconds: 20_000_000)
        }
        return result
    }
}

/// A stand-in device: its Android's state, its starts
@MainActor
final class InboxDevice: ApkInstallDevice {
    var deviceName: String? = "Android 17 · API 37.0"
    var android: ApkAndroidState = .stopped
    var starts = 0
    var refuse: String?
    /// what a start leads to, after `after` seconds
    var startsInto: ApkAndroidState = .running
    var after: Double = 0.2
    let service = InboxFiles()

    func startAndroid() -> String? {
        if let refuse { return refuse }
        starts += 1
        android = .busy
        let into = startsInto, delay = after
        Task { @MainActor in
            try? await Task.sleep(for: .seconds(delay))
            self.android = into
        }
        return nil
    }

    var files: any GuestFileService { service }
    var onDevice = false
}

@MainActor
final class ApkInboxTests: XCTestCase {
    private var scratch: URL!
    private let en = Locale(identifier: "en_US")
    private let zh = Locale(identifier: "zh_Hans_CN")

    override func setUp() async throws {
        scratch = FileManager.default.temporaryDirectory.appendingPathComponent("ApkInboxTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
    }

    override func tearDown() async throws {
        try? FileManager.default.removeItem(at: scratch)
    }

    private func inbox(_ device: InboxDevice?, timeout: TimeInterval = 30) -> ApkInbox {
        let i = ApkInbox(folder: scratch.appendingPathComponent("copies"), systemInbox: scratch.appendingPathComponent("Inbox"),
                         temporary: scratch, startTimeout: timeout, pollInterval: .milliseconds(20))
        i.device = device
        return i
    }

    private func file(_ name: String, _ data: Data = Data("PK not really".utf8), in dir: String = "sender") throws -> URL {
        let d = scratch.appendingPathComponent(dir)
        try FileManager.default.createDirectory(at: d, withIntermediateDirectories: true)
        let url = d.appendingPathComponent(name)
        try data.write(to: url)
        return url
    }

    /// Waits (bounded) until `pred` holds
    private func until(_ what: String, timeout: TimeInterval = 10, _ pred: () -> Bool) async {
        let end = Date().addingTimeInterval(timeout)
        while !pred() {
            if Date() > end { return XCTFail("timed out: \(what)") }
            try? await Task.sleep(for: .milliseconds(10))
        }
    }

    private func state(_ i: ApkInbox, _ id: UUID) -> ApkInboxItem.State? { i.items.first { $0.id == id }?.state }

    private func lproj(_ language: String) throws -> Bundle {
        let url = try XCTUnwrap(Bundle(for: Self.self).url(forResource: language, withExtension: "lproj"))
        return try XCTUnwrap(Bundle(url: url))
    }

    // MARK: The copy

    func testReceivedFileIsCopiedAndTheSendersKept() async throws {
        let i = inbox(InboxDevice())
        let src = try file("K-9 Mail.apk")
        let id = i.receive(src)
        XCTAssertEqual(state(i, id), .receiving)
        await until("asked") { state(i, id) == .asking }
        let item = try XCTUnwrap(i.items.first)
        let copy = try XCTUnwrap(item.file)
        XCTAssertTrue(copy.path.hasPrefix(i.folder.path + "/"))
        XCTAssertEqual(try Data(contentsOf: copy), try Data(contentsOf: src))
        XCTAssertTrue(FileManager.default.fileExists(atPath: src.path), "the sender's file stays")
        XCTAssertEqual(item.size, 13)
        XCTAssertNil(item.manifest)
        XCTAssertEqual(item.title, "K-9 Mail")
        XCTAssertTrue(i.shown && i.busy)
    }

    func testFileInTheSystemInboxIsMoved() async throws {
        let i = inbox(InboxDevice())
        let src = try file("app.apk", in: "Inbox")
        let id = i.receive(src)
        await until("asked") { state(i, id) == .asking }
        XCTAssertFalse(FileManager.default.fileExists(atPath: src.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: scratch.appendingPathComponent("Inbox").path),
                       "the empty Inbox goes")
        XCTAssertTrue(FileManager.default.fileExists(atPath: try XCTUnwrap(i.items.first?.file).path))
    }

    func testFileInATemporaryInboxIsMoved() async throws {
        // iOS's copy in tmp/<bundle id>-Inbox (Files, import pickers)
        let i = inbox(InboxDevice())
        let src = try file("app.apk", in: "dev.virtualandroid.next-Inbox")
        let id = i.receive(src)
        await until("asked") { state(i, id) == .asking }
        XCTAssertFalse(FileManager.default.fileExists(atPath: src.path), "iOS's copy is moved, not copied")
        XCTAssertFalse(FileManager.default.fileExists(atPath: src.deletingLastPathComponent().path),
                       "the empty folder goes")
        XCTAssertTrue(FileManager.default.fileExists(atPath: try XCTUnwrap(i.items.first?.file).path))
        // only a `*-Inbox` folder of tmp is iOS's; a file directly in tmp
        // or in another folder there is the sender's
        let temporary = URL(fileURLWithPath: "/t")
        XCTAssertEqual(ApkInbox.systemFolder(of: URL(fileURLWithPath: "/t/a-Inbox/x.apk"), inbox: nil,
                                             temporary: temporary)?.path, "/t/a-Inbox")
        XCTAssertEqual(ApkInbox.systemFolder(of: URL(fileURLWithPath: "/t/a-Inbox/sub/x.apk"), inbox: nil,
                                             temporary: temporary)?.path, "/t/a-Inbox")
        for path in ["/t/x.apk", "/t/-Inbox/x.apk", "/t/ApkInbox/x.apk", "/u/a-Inbox/x.apk", "/t/a-Inbox"] {
            XCTAssertNil(ApkInbox.systemFolder(of: URL(fileURLWithPath: path), inbox: nil, temporary: temporary), path)
        }
        XCTAssertEqual(ApkInbox.systemFolder(of: URL(fileURLWithPath: "/d/Inbox/x.apk"),
                                             inbox: URL(fileURLWithPath: "/d/Inbox"), temporary: nil)?.path, "/d/Inbox")
    }

    func testSystemCopyThatCannotBeTakenIsRemoved() async throws {
        let i = inbox(InboxDevice())
        // the app's folder is a file: no copy can be made there
        try Data("x".utf8).write(to: i.folder)
        let src = try file("app.apk", in: "Inbox")
        let id = i.receive(src)
        await until("failed") { if case .failed(.receive) = state(i, id) { true } else { false } }
        XCTAssertFalse(FileManager.default.fileExists(atPath: src.path), "iOS's copy does not stay behind")
        XCTAssertFalse(FileManager.default.fileExists(atPath: scratch.appendingPathComponent("Inbox").path))
        // the sender's own file stays when its copy fails
        let own = try file("own.apk")
        let other = i.receive(own)
        await until("failed") { if case .failed(.receive) = state(i, other) { true } else { false } }
        XCTAssertTrue(FileManager.default.fileExists(atPath: own.path))
    }

    func testEmptyFolderRemovalKeepsWhatIsInIt() throws {
        // the Inbox's removal after a move: a file iOS put there meanwhile
        // (another open-in) stays, with its folder
        let full = scratch.appendingPathComponent("Inbox")
        let late = try file("late.apk", in: "Inbox")
        XCTAssertFalse(ApkInbox.removeIfEmpty(full))
        XCTAssertTrue(FileManager.default.fileExists(atPath: late.path))
        try FileManager.default.removeItem(at: late)
        XCTAssertTrue(ApkInbox.removeIfEmpty(full))
        XCTAssertFalse(FileManager.default.fileExists(atPath: full.path))
        XCTAssertFalse(ApkInbox.removeIfEmpty(full), "nothing to remove")
    }

    func testSweepOfTheSystemInbox() async throws {
        let i = inbox(InboxDevice())
        let left = try file("left.apk", in: "Inbox"), upper = try file("UPPER.APK", in: "Inbox")
        let other = try file("notes.txt", in: "Inbox"), launch = try file("launch.apk", in: "Inbox")
        i.sweepSystemInbox(keeping: [launch])
        XCTAssertFalse(FileManager.default.fileExists(atPath: left.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: upper.path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: other.path), "only APKs")
        XCTAssertTrue(FileManager.default.fileExists(atPath: launch.path), "the launch's file waits")
        try FileManager.default.removeItem(at: other)
        // a file being taken is not swept; the Inbox goes once empty
        let id = i.receive(launch)
        i.sweepSystemInbox()
        await until("asked") { state(i, id) == .asking }
        XCTAssertNotNil(i.items.first { $0.id == id }?.file)
        i.sweepSystemInbox()
        XCTAssertFalse(FileManager.default.fileExists(atPath: scratch.appendingPathComponent("Inbox").path))
        // no Inbox: nothing to do
        i.sweepSystemInbox()
    }

    func testOpenURLLaunchArgument() {
        let docs = URL(fileURLWithPath: "/data/Documents")
        XCTAssertEqual(LaunchOptions.openURL("Inbox/k9.apk", documents: docs).path, "/data/Documents/Inbox/k9.apk")
        XCTAssertEqual(LaunchOptions.openURL("/tmp/x.apk", documents: docs).path, "/tmp/x.apk")
    }

    func testDeviceChangeRedrawsTheQuestion() {
        let i = inbox(InboxDevice())
        var changes = 0
        let watch = i.objectWillChange.sink { changes += 1 }
        i.deviceChanged()
        XCTAssertEqual(changes, 1)
        XCTAssertEqual(i.deviceName, "Android 17 · API 37.0")
        // the device set after a file came (a cold start's open-in)
        i.device = nil
        XCTAssertNil(i.deviceName)
        i.device = InboxDevice()
        XCTAssertEqual(changes, 3)
        watch.cancel()
    }

    func testMissingFileFails() async throws {
        let i = inbox(InboxDevice())
        let id = i.receive(scratch.appendingPathComponent("gone.apk"))
        await until("failed") { if case .failed(.receive) = state(i, id) { true } else { false } }
        XCTAssertFalse(i.busy)
    }

    // MARK: Installs

    func testInstallStartsAndroidOnceAndInstallsInOrder() async throws {
        let device = InboxDevice()
        let i = inbox(device)
        let a = i.receive(try file("a.apk")), b = i.receive(try file("b.apk"))
        await until("both asked") { i.asking.count == 2 }
        let copyA = try XCTUnwrap(i.items[0].file)
        device.service.delayMs = 600
        i.install(a)
        XCTAssertEqual(state(i, a), .startingAndroid)
        await until("started") { device.starts == 1 }
        await until("a installing") {
            switch state(i, a) {
            case .copying, .installing, .queued: true
            default: false
            }
        }
        // b answered while a installs: no second start, after a (it waits
        // as queued while a runs)
        i.install(b)
        await until("b queued") { state(i, b) == .queued }
        try? await Task.sleep(for: .milliseconds(200))
        XCTAssertFalse(i.items[0].ended, "a still installs")
        XCTAssertEqual(state(i, b), .queued, "b waits for a")
        await until("both installed", timeout: 20) {
            if case .installed = state(i, b), case .installed = state(i, a) { true } else { false }
        }
        XCTAssertEqual(device.starts, 1)
        XCTAssertEqual(device.service.installed.map(\.name), ["a.apk", "b.apk"])
        XCTAssertEqual(device.service.maxActive, 1, "one install at a time")
        XCTAssertTrue(device.service.installed.allSatisfy(\.existed), "the app's copies were installed")
        XCTAssertFalse(device.service.installed.contains { $0.verify })
        XCTAssertFalse(FileManager.default.fileExists(atPath: copyA.path), "the copy goes at the end")
        XCTAssertNil(i.items[0].file)
        XCTAssertFalse(i.busy)
        i.clearEnded()
        XCTAssertFalse(i.shown)
    }

    func testRunningAndroidIsNotStartedAgain() async throws {
        let device = InboxDevice()
        device.android = .running
        let i = inbox(device)
        let id = i.receive(try file("a.apk"), install: true)
        await until("installed") { if case .installed = state(i, id) { true } else { false } }
        XCTAssertEqual(device.starts, 0)
    }

    func testVerifyFilterOnADeviceForABaselineProfile() async throws {
        // an iPhone's install of an APK with a baseline profile: verify,
        // as its .dm's speed-profile compile is not measured there; one
        // without a profile as before (its dex is small); a Mac never
        let device = InboxDevice()
        device.android = .running
        device.onDevice = true
        let i = inbox(device)
        let profiled = Self.zip(["classes.dex": Data(count: 300), "assets/dexopt/baseline.prof": Data(count: 40)])
        let a = i.receive(try file("a.apk", profiled), install: true)
        await until("a installed") { if case .installed = state(i, a) { true } else { false } }
        let b = i.receive(try file("b.apk", Self.zip(["classes.dex": Data(count: 300)])), install: true)
        await until("b installed") { if case .installed = state(i, b) { true } else { false } }
        device.onDevice = false
        let c = i.receive(try file("c.apk", profiled), install: true)
        await until("c installed") { if case .installed = state(i, c) { true } else { false } }
        XCTAssertEqual(device.service.installed.map(\.name), ["a.apk", "b.apk", "c.apk"])
        XCTAssertEqual(device.service.installed.map(\.verify), [true, false, false])
    }

    func testCancel() async throws {
        let device = InboxDevice()
        device.android = .running
        let i = inbox(device)
        let a = i.receive(try file("a.apk"))
        await until("asked") { state(i, a) == .asking }
        let copy = try XCTUnwrap(i.items[0].file)
        i.cancel(a)
        XCTAssertEqual(state(i, a), .cancelled)
        XCTAssertFalse(FileManager.default.fileExists(atPath: copy.path))
        // a running install's transfer
        device.service.delayMs = 5000
        let b = i.receive(try file("b.apk"), install: true)
        await until("b installing") { state(i, b) == .installing }
        i.cancel(b)
        await until("b cancelled") { state(i, b) == .cancelled }
        XCTAssertTrue(device.service.installed.map(\.name) == ["b.apk"])
        XCTAssertTrue(i.items.allSatisfy { $0.file == nil })
    }

    func testFailures() async throws {
        // no device
        let none = inbox(nil)
        var id = none.receive(try file("a.apk"), install: true)
        await until("no device") { state(none, id) == .failed(.noDevice) }
        let noImage = InboxDevice()
        noImage.deviceName = nil
        let i0 = inbox(noImage)
        id = i0.receive(try file("a.apk"), install: true)
        await until("no image") { state(i0, id) == .failed(.noDevice) }
        // a start refused
        let refused = InboxDevice()
        refused.refuse = "This build cannot run Android."
        let i1 = inbox(refused)
        id = i1.receive(try file("a.apk"), install: true)
        await until("refused") { state(i1, id) == .failed(.cannotStart("This build cannot run Android.")) }
        // a start that fails, one that stops
        let failing = InboxDevice()
        failing.startsInto = .failed("Not enough memory to start Android.")
        let i2 = inbox(failing)
        id = i2.receive(try file("a.apk"), install: true)
        await until("start failed") { state(i2, id) == .failed(.startFailed("Not enough memory to start Android.")) }
        let stopping = InboxDevice()
        stopping.startsInto = .stopped
        let i3 = inbox(stopping)
        id = i3.receive(try file("a.apk"), install: true)
        await until("stopped") { state(i3, id) == .failed(.stopped) }
        // past the bound
        let slow = InboxDevice()
        slow.after = 60
        let i4 = inbox(slow, timeout: 0.3)
        id = i4.receive(try file("a.apk"), install: true)
        await until("timeout") { state(i4, id) == .failed(.timeout(minutes: 1)) }
        // the installer's refusal
        let device = InboxDevice()
        device.android = .running
        device.service.result = GuestInstallResult(installed: false, code: "INSTALL_FAILED_VERSION_DOWNGRADE",
                                                   message: "Failure [INSTALL_FAILED_VERSION_DOWNGRADE]")
        let i5 = inbox(device)
        id = i5.receive(try file("a.apk"), install: true)
        await until("refused by the installer") { if case .failed(.installer) = state(i5, id) { true } else { false } }
        let item = try XCTUnwrap(i5.items.first)
        XCTAssertEqual(ApkInboxText.state(item, locale: en),
                       "Not installed: A newer version of this app is installed in Android.")
    }

    // MARK: Words

    func testWordsInEnglishAndChinese() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        var item = ApkInboxItem(id: UUID(), name: "K-9 Mail.apk", size: 11_252_580,
                                manifest: ApkManifest(package: "com.fsck.k9", versionName: "25.0"), state: .asking)
        XCTAssertEqual(ApkInboxText.question(item, device: "Android 17 · API 37.0", bundle: enB, locale: en),
                       "Install “K-9 Mail” on Android 17 · API 37.0?")
        XCTAssertEqual(ApkInboxText.question(item, device: "Android 17 · API 37.0", bundle: zhB, locale: zh),
                       "要在 Android 17 · API 37.0 上安装“K-9 Mail”吗？")
        XCTAssertTrue(ApkInboxText.details(item, bundle: enB, locale: en).hasPrefix("com.fsck.k9 · version 25.0 · "))
        XCTAssertTrue(ApkInboxText.details(item, bundle: zhB, locale: zh).hasPrefix("com.fsck.k9 · 版本 25.0 · "))
        item.manifest = ApkManifest(package: "com.fsck.k9", versionName: "25.0", label: "K-9")
        XCTAssertEqual(item.title, "K-9")
        let cases: [(ApkInboxItem.State, String, String)] = [
            (.receiving, "Receiving the file…", "正在接收文件…"),
            (.asking, "Waiting for your answer", "等待你的选择"),
            (.startingAndroid, "Starting Android…", "正在启动 Android…"),
            (.queued, "Waiting for other transfers…", "正在等待其他传输…"),
            (.copying(0.42), "Copying to Android… 42%", "正在拷贝到 Android… 42%"),
            (.copying(nil), "Copying to Android…", "正在拷贝到 Android…"),
            (.installing, "Installing…", "正在安装…"),
            (.cancelled, "Cancelled.", "已取消。"),
            (.failed(.noDevice), "Not installed: No Android device is installed. Install an image on the Images tab first.",
             "未安装：尚未安装 Android 设备。请先在“镜像”标签页安装一个镜像。"),
            (.failed(.startFailed("x")), "Not installed: Android did not start: x", "未安装：Android 未能启动：x"),
            (.failed(.stopped), "Not installed: Android stopped before the app was installed.",
             "未安装：应用安装完成前 Android 已停止。"),
            (.failed(.timeout(minutes: 10)), "Not installed: Android did not start within 10 minutes.",
             "未安装：Android 未在 10 分钟内启动。"),
            (.failed(.receive("gone")), "Not installed: The file could not be received: gone", "未安装：无法接收此文件：gone"),
        ]
        for (s, english, chinese) in cases {
            item.state = s
            XCTAssertEqual(ApkInboxText.state(item, bundle: enB, locale: en), english, "\(s)")
            XCTAssertEqual(ApkInboxText.state(item, bundle: zhB, locale: zh), chinese, "\(s)")
        }
    }

    // MARK: The manifest

    func testManifestOfABinaryXmlInADeflatedEntry() throws {
        let xml = Self.binaryManifest(package: "org.example.app", version: "3.2.1", label: "Example 例")
        XCTAssertEqual(ApkManifest.parse(xml), ApkManifest(package: "org.example.app", versionName: "3.2.1",
                                                           label: "Example 例"))
        let apk = try file("example.apk", Self.zip(["classes.dex": Data(count: 300), "AndroidManifest.xml": xml]))
        XCTAssertEqual(ApkManifest.read(apk)?.package, "org.example.app")
        XCTAssertEqual(ApkManifest.read(apk)?.versionName, "3.2.1")
        XCTAssertNil(ApkManifest.read(try file("text.apk", Data("not a zip archive at all, plain text".utf8))))
        XCTAssertNil(ApkManifest.read(try file("nomanifest.apk", Self.zip(["classes.dex": Data(count: 30)]))))
        XCTAssertNil(ApkManifest.parse(Data([1, 2, 3, 4, 5, 6, 7, 8])))
    }

    func testDamagedManifestsAreNoneNotATrap() async throws {
        func u16(_ v: Int) -> [UInt8] { [UInt8(v & 0xff), UInt8(v >> 8 & 0xff)] }
        func u32(_ v: Int) -> [UInt8] { u16(v & 0xffff) + u16(v >> 16 & 0xffff) }
        func xml(_ parts: [[UInt8]]) -> Data {
            let chunks = Array(parts.joined())
            let file: [[UInt8]] = [u16(0x0003), u16(8), u32(8 + chunks.count), chunks]
            return Data(file.joined())
        }
        let zeros = [UInt8](repeating: 0, count: 28)
        let none = 0xffff_ffff
        let damaged: [(String, Data)] = [
            // an element whose header (4096) is past its chunk (36)
            ("header past the chunk", xml([u16(0x0102), u16(0x1000), u32(36), zeros])),
            // the last chunk: an element's header of its whole size
            ("header of the chunk's size", xml([u16(0x0102), u16(36), u32(36), zeros])),
            // a string pool shorter than its header
            ("pool shorter than its header", xml([u16(0x0001), u16(28), u32(8)])),
            // a pool's string count past the chunk
            ("pool count past the chunk", xml([u16(0x0001), u16(28), u32(32), u32(1000), u32(0), u32(0x100), u32(32),
                                               u32(0), u32(0)])),
            // an element's attribute count past the chunk
            ("attributes past the chunk", xml([u16(0x0102), u16(16), u32(36), u32(1), u32(none), u32(none), u32(3),
                                               u16(20), u16(20), u16(1000), u16(0), u16(0), u16(0)])),
        ]
        for (what, data) in damaged {
            XCTAssertNil(ApkManifest.parse(data), what)
        }
        // through the inbox: the file asked about without a manifest, the
        // app alive
        let i = inbox(InboxDevice())
        let apk = try file("damaged.apk", Self.zip(["classes.dex": Data(count: 30), "AndroidManifest.xml": damaged[0].1]))
        XCTAssertNil(ApkManifest.read(apk))
        let id = i.receive(apk)
        await until("asked") { state(i, id) == .asking }
        XCTAssertNil(i.items.first?.manifest)
        // a real manifest cut at every length, and with each byte set to
        // values that make sizes and offsets wrong: never a trap
        let good = [UInt8](Self.binaryManifest(package: "org.example.app", version: "3.2.1", label: "Example 例"))
        for n in 0..<good.count {
            _ = ApkManifest.parse(Data(good[0..<n]))
        }
        for at in 0..<good.count {
            for v: UInt8 in [0x00, 0x01, 0x08, 0x10, 0x14, 0x1c, 0x24, 0x7f, 0x80, 0xff] {
                var b = good
                b[at] = v
                _ = ApkManifest.parse(Data(b))
            }
        }
        XCTAssertEqual(ApkManifest.parse(Data(good))?.package, "org.example.app")
    }

    /// Android's binary XML (AOSP ResourceTypes.h layouts): a UTF-8 string
    /// pool, the resource map, <manifest package versionName> and
    /// <application label>
    static func binaryManifest(package: String, version: String, label: String) -> Data {
        func u16(_ v: Int) -> [UInt8] { [UInt8(v & 0xff), UInt8(v >> 8 & 0xff)] }
        func u32(_ v: Int) -> [UInt8] { u16(v & 0xffff) + u16(v >> 16 & 0xffff) }
        let strings = ["versionName", "label", "package", "manifest", "application", package, version, label]
        var pool: [UInt8] = []
        var offsets: [Int] = []
        for s in strings {
            offsets.append(pool.count)
            let b = Array(s.utf8)
            pool += [UInt8(s.utf16.count), UInt8(b.count)] + b + [0]
        }
        while pool.count % 4 != 0 { pool.append(0) }
        let poolHeader = 28
        let none = 0xffff_ffff
        let poolParts: [[UInt8]] = [u16(0x0001), u16(poolHeader), u32(poolHeader + 4 * strings.count + pool.count),
                                    u32(strings.count), u32(0), u32(0x100), u32(poolHeader + 4 * strings.count), u32(0),
                                    offsets.flatMap { u32($0) }, pool]
        let poolChunk = Array(poolParts.joined())
        let resmapParts: [[UInt8]] = [u16(0x0180), u16(8), u32(16), u32(0x0101_021c), u32(0x0101_0001)]
        let resmap = Array(resmapParts.joined())
        func attr(_ name: Int, raw: Int, type: Int = 0x03, data: Int) -> [UInt8] {
            let parts: [[UInt8]] = [u32(none), u32(name), u32(raw), u16(8), [0, UInt8(type)], u32(data)]
            return Array(parts.joined())
        }
        func element(_ name: Int, _ attrs: [[UInt8]]) -> [UInt8] {
            let bodyParts: [[UInt8]] = [u32(none), u32(name), u16(20), u16(20), u16(attrs.count), u16(0), u16(0), u16(0),
                                        Array(attrs.joined())]
            let body = Array(bodyParts.joined())
            let parts: [[UInt8]] = [u16(0x0102), u16(16), u32(16 + body.count), u32(1), u32(none), body]
            return Array(parts.joined())
        }
        let manifest = element(3, [attr(2, raw: 5, data: 5), attr(0, raw: 6, data: 6)])
        // the label as a typed string without a raw value
        let application = element(4, [attr(1, raw: none, type: 0x03, data: 7)])
        let body = poolChunk + resmap + manifest + application
        let file: [[UInt8]] = [u16(0x0003), u16(8), u32(8 + body.count), body]
        return Data(file.joined())
    }

    /// A zip archive with deflated entries (Compression's raw DEFLATE)
    static func zip(_ entries: [String: Data]) -> Data {
        func u16(_ v: Int) -> [UInt8] { [UInt8(v & 0xff), UInt8(v >> 8 & 0xff)] }
        func u32(_ v: Int) -> [UInt8] { u16(v & 0xffff) + u16(v >> 16 & 0xffff) }
        var out: [UInt8] = [], dir: [UInt8] = []
        for (name, data) in entries.sorted(by: { $0.key < $1.key }) {
            var packed = [UInt8](repeating: 0, count: data.count + 1024)
            let n = data.withUnsafeBytes { src in
                compression_encode_buffer(&packed, packed.count, src.bindMemory(to: UInt8.self).baseAddress!, data.count,
                                          nil, COMPRESSION_ZLIB)
            }
            packed = Array(packed[0..<n])
            let at = out.count, nameBytes = Array(name.utf8)
            let local: [[UInt8]] = [u32(0x0403_4b50), u16(20), u16(0), u16(8), u32(0), u32(0), u32(packed.count),
                                    u32(data.count), u16(nameBytes.count), u16(0), nameBytes, packed]
            out.append(contentsOf: local.joined())
            let central: [[UInt8]] = [u32(0x0201_4b50), u16(20), u16(20), u16(0), u16(8), u32(0), u32(0),
                                      u32(packed.count), u32(data.count), u16(nameBytes.count), u16(0), u16(0),
                                      u16(0), u16(0), u32(0), u32(at), nameBytes]
            dir.append(contentsOf: central.joined())
        }
        let dirAt = out.count
        let end: [[UInt8]] = [dir, u32(0x0605_4b50), u16(0), u16(0), u16(entries.count), u16(entries.count),
                              u32(dir.count), u32(dirAt), u16(0)]
        out.append(contentsOf: end.joined())
        return Data(out)
    }

    // MARK: Info.plist

    func testInfoPlistDeclaresTheApkType() throws {
        let plist = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
            .appendingPathComponent("../../VirtualAndroidNext/Support/Info.plist").standardizedFileURL
        let info = try XCTUnwrap(PropertyListSerialization.propertyList(from: Data(contentsOf: plist), format: nil)
            as? [String: Any])
        let types = try XCTUnwrap(info["UTImportedTypeDeclarations"] as? [[String: Any]])
        let apk = try XCTUnwrap(types.first { $0["UTTypeIdentifier"] as? String == "com.android.package-archive" })
        XCTAssertEqual(apk["UTTypeConformsTo"] as? [String], ["public.zip-archive", "public.data"])
        let tags = try XCTUnwrap(apk["UTTypeTagSpecification"] as? [String: Any])
        XCTAssertEqual(tags["public.filename-extension"] as? [String], ["apk"])
        XCTAssertEqual(tags["public.mime-type"] as? [String], ["application/vnd.android.package-archive"])
        let docs = try XCTUnwrap(info["CFBundleDocumentTypes"] as? [[String: Any]])
        let doc = try XCTUnwrap(docs.first)
        XCTAssertEqual(doc["LSItemContentTypes"] as? [String], ["com.android.package-archive"])
        XCTAssertEqual(doc["CFBundleTypeRole"] as? String, "Viewer")
        XCTAssertEqual(doc["LSHandlerRank"] as? String, "Alternate")
        // iOS copies the file into the app's Inbox: no in-place opening
        XCTAssertEqual(info["LSSupportsOpeningDocumentsInPlace"] as? Bool, false)
    }
}
