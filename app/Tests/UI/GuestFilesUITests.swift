// SPDX-License-Identifier: GPL-2.0-or-later
//
// The settings sheet's Apps and File browser in the app (README.md, Guest
// screen: Apps and the file browser): skipped unless the test runner's
// environment has VAN_UI_GUEST=1, as GuestUITests (VAN_UI_LANGUAGE runs the
// app in another language, such as zh-Hans). The system's document picker
// is not driven: the app takes the files of a folder of this runner's as
// picked (-VANPickerDirectory, Debug builds; the Simulator, whose apps read
// the Mac's files), a text file, a 512 MiB file and the image's own
// BasicDreams.apk (read from the guest's /system through adb).
//
// The guest booted as a user starts it (GuestStart), the sheet (the panel's
// gear) shows Apps (Install APK…) and File browser (Internal storage:
// screenshots); Internal storage pushes the browser with the storage's
// folders (Download among them), its … menu has Select All and Sort By
// (screenshots); in Download, emptied through adb first, Import copies the
// three files in (the progress in the floating bar: a screenshot when the
// big file's copy is caught), they are listed (a screenshot) and adb sees
// them with their sizes; the text file renamed through its context menu
// (four characters deleted: the Simulator's keyboard composes Pinyin) and
// deleted there (confirmed), the big file deleted in selection mode, each
// as adb sees it; a tap on the APK offers its install, which replaces the
// image's BasicDreams (pm path in /data/app; the result's alert: a
// screenshot); back on the sheet, Install APK… installs the picked APK
// again (the result row: a screenshot). The guest's state is read through
// its adb forward (GuestAdb). Each wait is bounded.
import Foundation
import XCTest

final class GuestFilesUITests: XCTestCase {
    private static let package = "com.android.dreams.basic"
    private static let systemApk = "/system/app/BasicDreams/BasicDreams.apk"
    private static let text = "van-files-uitest.txt"
    private static let big = "van-files-big.bin"
    private static let bigSize: UInt64 = 512 << 20
    private static let apk = "BasicDreams.apk"
    private static let download = "/sdcard/Download"

    private var port: UInt16 = 15555
    private var language: String?
    private var picker: URL?

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        language = env["VAN_UI_LANGUAGE"].flatMap { $0.isEmpty ? nil : $0 }
    }

    override func tearDown() {
        if let picker { try? FileManager.default.removeItem(at: picker) }
        super.tearDown()
    }

    @MainActor
    func testBrowseImportRenameDeleteAndInstall() throws {
        XCUIDevice.shared.orientation = .portrait
        // the picked files: the text and the big file now, the APK once the
        // guest runs
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("van-files-\(UUID().uuidString)",
                                                                                isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        picker = dir
        try Data("VirtualAndroidNext files test\n".utf8).write(to: dir.appendingPathComponent(Self.text))
        let bigURL = dir.appendingPathComponent(Self.big)
        XCTAssertTrue(FileManager.default.createFile(atPath: bigURL.path, contents: nil))
        let handle = try FileHandle(forWritingTo: bigURL)
        try handle.truncate(atOffset: Self.bigSize)
        try handle.close()

        let app = XCUIApplication()
        app.launchArguments = ["-VANAdbPort", String(port), "-VANPickerDirectory", dir.path, "-VANPanelIdleSeconds", "0"]
        if let language { app.launchArguments += ["-AppleLanguages", "(\(language))"] }
        app.launch()
        _ = GuestStart.start(app)
        XCTAssertTrue(GuestStart.running(app, timeout: 900), "the guest runs")
        let booted = GuestAdb.poll(port: port, "getprop sys.boot_completed; ls -d \(Self.download)", timeout: 600,
                                   interval: 3) { $0.hasPrefix("1\n") && $0.contains(Self.download) }
        XCTAssertTrue(booted.ok, "the boot completed and the storage is mounted: \(booted.last)")

        // the image's own app as the APK, Download emptied of this test's
        // files, BasicDreams as the image has it
        let bytes = try GuestAdb.shellData(port: port, "cat \(Self.systemApk)", timeout: 120)
        XCTAssertEqual(String(bytes.count), try sh("stat -c %s \(Self.systemApk)"), "the APK read whole")
        try Data(bytes).write(to: dir.appendingPathComponent(Self.apk))
        _ = try sh("rm -rf \(Self.download)/BasicDreams* \(Self.download)/van-files-*; "
                   + "pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")
        XCTAssertEqual(try sh("pm path \(Self.package)"), "package:\(Self.systemApk)")

        // the sheet: Apps and File browser
        openSettings(app)
        let files = element(app, "guest.settings.files")
        XCTAssertTrue(files.waitForExistence(timeout: 10), "File browser's Internal storage")
        XCTAssertTrue(element(app, "guest.settings.installApk").exists, "Apps' Install APK…")
        XCTAssertTrue(files.isEnabled, "the browser while the guest runs")
        attach(XCUIScreen.main.screenshot(), "settings sheet")

        // the browser at the storage's root
        files.tap()
        let downloadRow = element(app, "guest.files.item.Download")
        XCTAssertTrue(downloadRow.waitForExistence(timeout: 60), "the storage's Download folder")
        XCTAssertTrue(element(app, "guest.files.item.DCIM").exists, "DCIM")
        XCTAssertTrue(element(app, "guest.files.title").exists, "the header's title")
        XCTAssertTrue(element(app, "guest.files.location").exists, "the location")
        attach(XCUIScreen.main.screenshot(), "browser root")

        // the … menu: Select All, Sort By
        element(app, "guest.files.menu").tap()
        XCTAssertTrue(element(app, "guest.files.selectAll").waitForExistence(timeout: 10), "Select All")
        attach(XCUIScreen.main.screenshot(), "more menu")
        element(app, "guest.files.sort").tap()
        Thread.sleep(forTimeInterval: 1)
        attach(XCUIScreen.main.screenshot(), "sort menu")
        // closed by taps beside it (the submenu first, then the menu: the
        // open submenu hides Select All), the header's room after Back
        let backFrame = element(app, "guest.files.back").frame
        for _ in 0..<4 where !downloadRow.isHittable {
            app.coordinate(withNormalizedOffset: .zero)
                .withOffset(CGVector(dx: backFrame.maxX + 12, dy: backFrame.midY)).tap()
            Thread.sleep(forTimeInterval: 1)
        }
        XCTAssertTrue(downloadRow.isHittable, "the menu closed")

        // Download: empty, then the three files imported
        downloadRow.tap()
        XCTAssertTrue(element(app, "guest.files.empty").waitForExistence(timeout: 60), "Download is empty")
        element(app, "guest.files.import").tap()
        if element(app, "guest.files.progress").waitForExistence(timeout: 30) {
            attach(XCUIScreen.main.screenshot(), "import progress")
        } else {
            note("the import's progress was not caught")
        }
        let textRow = element(app, "guest.files.item." + Self.text)
        XCTAssertTrue(textRow.waitForExistence(timeout: 600), "the text file listed")
        let bigRow = element(app, "guest.files.item." + Self.big)
        let apkRow = element(app, "guest.files.item." + Self.apk)
        XCTAssertTrue(bigRow.exists && apkRow.exists, "the big file and the APK listed")
        XCTAssertFalse(element(app, "guest.files.progress").exists, "the import ended")
        attach(XCUIScreen.main.screenshot(), "folder")
        let sizes = try sh("stat -c '%s %n' \(Self.download)/*")
        XCTAssertTrue(sizes.contains("\(Self.bigSize) \(Self.download)/\(Self.big)"), sizes)
        XCTAssertTrue(sizes.contains("\(bytes.count) \(Self.download)/\(Self.apk)"), sizes)
        XCTAssertEqual(try sh("cat \(Self.download)/\(Self.text)"), "VirtualAndroidNext files test")
        XCTAssertEqual(try sh("cmp \(Self.download)/\(Self.apk) \(Self.systemApk) && echo same"), "same")

        // rename (its context menu): the extension deleted
        textRow.press(forDuration: 1.2)
        let rename = element(app, "guest.files.rename")
        XCTAssertTrue(rename.waitForExistence(timeout: 10), "the context menu's Rename")
        rename.tap()
        let named = element(app, "guest.files.name")
        let field = named.waitForExistence(timeout: 10) ? named : app.alerts.firstMatch.textFields.firstMatch
        XCTAssertTrue(field.waitForExistence(timeout: 10), "the name field")
        // the alert's field has the focus, the caret after the name
        if !((field.value(forKey: "hasKeyboardFocus") as? Bool) ?? false) { field.tap() }
        field.typeText(String(repeating: XCUIKeyboardKey.delete.rawValue, count: 4))
        dialogButton(app, "guest.files.rename.confirm", titles: ["Rename", "重命名"]).tap()
        let stem = String(Self.text.dropLast(4))
        let renamedRow = element(app, "guest.files.item." + stem)
        XCTAssertTrue(renamedRow.waitForExistence(timeout: 60), "renamed to \(stem)")
        XCTAssertFalse(textRow.exists)
        XCTAssertEqual(try sh("ls \(Self.download) | grep van-files-uitest"), stem)

        // delete (its context menu), confirmed
        renamedRow.press(forDuration: 1.2)
        let delete = element(app, "guest.files.delete")
        XCTAssertTrue(delete.waitForExistence(timeout: 10), "the context menu's Delete")
        delete.tap()
        let confirm = dialogButton(app, "guest.files.delete.confirm", titles: ["Delete", "删除"])
        XCTAssertTrue(confirm.exists, "the delete's confirmation")
        confirm.tap()
        XCTAssertTrue(gone(renamedRow, timeout: 60), "the renamed file deleted")
        XCTAssertEqual(try sh("ls \(Self.download) | grep -c van-files-uitest; true"), "0")

        // selection mode: the big file deleted
        element(app, "guest.files.menu").tap()
        let select = element(app, "guest.files.select")
        XCTAssertTrue(select.waitForExistence(timeout: 10), "Select")
        select.tap()
        bigRow.tap()
        let deleteSelected = element(app, "guest.files.deleteSelected")
        XCTAssertTrue(deleteSelected.waitForExistence(timeout: 10) && deleteSelected.isEnabled, "Delete of the selection")
        deleteSelected.tap()
        let confirmSelected = dialogButton(app, "guest.files.delete.confirm", titles: ["Delete", "删除"])
        XCTAssertTrue(confirmSelected.exists, "the delete's confirmation")
        confirmSelected.tap()
        XCTAssertTrue(gone(bigRow, timeout: 60), "the big file deleted")
        XCTAssertEqual(try sh("ls \(Self.download)"), Self.apk)

        // a tap on the APK offers its install
        apkRow.tap()
        let install = dialogButton(app, "guest.files.install.confirm", titles: ["Install", "安装"])
        XCTAssertTrue(install.exists, "Install")
        install.tap()
        // the result's alert, Installed or Not installed (by its OK's
        // identifier, else by its title)
        let ok = element(app, "guest.files.installed.ok")
        let failed = element(app, "guest.files.notInstalled.ok")
        let installedAlert = { ok.exists || app.alerts["Installed"].exists || app.alerts["已安装"].exists }
        let refusedAlert = { failed.exists || app.alerts["Not installed"].exists || app.alerts["未安装"].exists }
        let end = Date().addingTimeInterval(600)
        while !installedAlert() && !refusedAlert() && Date() < end { Thread.sleep(forTimeInterval: 1) }
        Thread.sleep(forTimeInterval: 1)
        attach(XCUIScreen.main.screenshot(), "install result")
        XCTAssertTrue(installedAlert(), "installed (\(refusedAlert() ? "the installer refused" : "timed out"))")
        XCTAssertTrue(try sh("pm path \(Self.package)").hasPrefix("package:/data/app/"), "an update of the image's app")
        (ok.exists ? ok : app.alerts.firstMatch.buttons.firstMatch).tap()

        // back on the sheet: Install APK… with the picked APK
        _ = try sh("pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")
        XCTAssertEqual(try sh("pm path \(Self.package)"), "package:\(Self.systemApk)")
        let back = element(app, "guest.files.back")
        back.tap()
        XCTAssertTrue(downloadRow.waitForExistence(timeout: 30), "the storage's root again")
        back.tap()
        let installApk = element(app, "guest.settings.installApk")
        XCTAssertTrue(installApk.waitForExistence(timeout: 10), "the sheet again")
        installApk.tap()
        let done = element(app, "guest.install.done")
        let refused = element(app, "guest.install.failed")
        let end2 = Date().addingTimeInterval(600)
        while !done.exists && !refused.exists && Date() < end2 { Thread.sleep(forTimeInterval: 1) }
        attach(XCUIScreen.main.screenshot(), "install result (sheet)")
        XCTAssertTrue(done.exists, "installed from the sheet: \(refused.exists ? refused.label : "timed out")")
        XCTAssertTrue(try sh("pm path \(Self.package)").hasPrefix("package:/data/app/"), "installed again")

        // the guest as it was
        _ = try sh("rm -f \(Self.download)/\(Self.apk); pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")
        element(app, "guest.settings.done").tap()
    }

    // ---- helpers ----

    /// The settings sheet (the panel's gear; the panel opened from its
    /// handles when it is collapsed)
    @MainActor
    private func openSettings(_ app: XCUIApplication) {
        _ = GuestStart.runs(app)
        let gear = element(app, "guest.settings")
        XCTAssertTrue(gear.waitForExistence(timeout: 10), "the panel's gear")
        gear.tap()
        XCTAssertTrue(element(app, "guest.settings.done").waitForExistence(timeout: 10), "the settings sheet")
    }

    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any).matching(identifier: id).firstMatch
    }

    /// A system dialog's button: by its identifier, else (a dialog that
    /// does not pass identifiers on) by its English or Chinese title in an
    /// alert or an action sheet
    @MainActor
    private func dialogButton(_ app: XCUIApplication, _ id: String, titles: [String]) -> XCUIElement {
        let byID = element(app, id)
        let end = Date().addingTimeInterval(10)
        while Date() < end {
            if byID.exists { return byID }
            for title in titles {
                if app.alerts.buttons[title].exists { return app.alerts.buttons[title] }
                if app.sheets.buttons[title].exists { return app.sheets.buttons[title] }
                // a button of that title without an identifier (not the
                // bar's or a context menu's)
                let bare = app.buttons.matching(NSPredicate(format: "label == %@ AND identifier == ''", title))
                if bare.count == 1 { return bare.firstMatch }
            }
            Thread.sleep(forTimeInterval: 0.5)
        }
        return byID
    }

    @MainActor
    private func gone(_ element: XCUIElement, timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while element.exists {
            if Date() >= end { return false }
            Thread.sleep(forTimeInterval: 0.5)
        }
        return true
    }

    /// A shell command's output in the guest, trimmed
    private func sh(_ command: String) throws -> String {
        try GuestAdb.shell(port: port, command, timeout: 60).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    @MainActor
    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }

    @MainActor
    private func note(_ text: String) {
        let a = XCTAttachment(string: text)
        a.name = "note: " + text
        a.lifetime = .keepAlways
        add(a)
    }
}
