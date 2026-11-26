// SPDX-License-Identifier: GPL-2.0-or-later
//
// The settings sheet's Apps and File browser in the app (README.md, Guest
// screen: Apps and the file browser), in the Simulator and on an iPhone:
// skipped unless the test runner's environment has VAN_UI_GUEST=1, as
// GuestUITests (VAN_UI_LANGUAGE runs the app in another language, such as
// zh-Hans). The system's document picker is driven only to see that it
// stays: the first Install APK… and the first Import show it
// (-VANPickerSystemFirst), the test waits 3 s, in which the sheet's
// statistics reload its rows three times (a picker hung on a row of the
// Form ended with that reload), sees it still there and cancels it; every
// later pick takes the files of a folder as picked (-VANPickerDirectory,
// Debug builds): in the Simulator a folder of this runner's, made here (a
// text file, a 512 MiB file and the image's own BasicDreams.apk, read from
// the guest's /system through adb); on an iPhone, whose app cannot read
// the runner's files, the folder below the app's temporary directory that
// scripts/device-ui-test.sh filled (VAN_UI_PICKER: the text file, a 100 MiB
// file and, with --files-apk, the APK).
//
// The guest booted as a user starts it (GuestStart), the sheet (the panel's
// gear) shows Apps (Install APK…) and File browser (Internal storage:
// screenshots); Internal storage pushes the browser with the storage's
// folders (Download among them), its … menu has Select All and Sort By
// (screenshots); the test's own folder in Download (van-uitest-<id>, made
// through adb; the guest's other files are not touched), empty, then
// Import copies the files in (the transfers' progress in the floating bar:
// a screenshot when it is caught); while they are copied the browser goes
// on: Back lists Download and the test's folder lists again with the APK
// in (it comes first), each within 10 s (a screenshot; whether the copy
// still ran then is noted); they are listed (a screenshot), the transfers'
// list shows them done (a screenshot), and adb sees them with their sizes;
// the big file deleted in selection mode, as adb sees it; a tap on the APK
// offers its install,
// which replaces the image's BasicDreams (pm path in /data/app; the
// result's alert: a screenshot); back on the sheet, Install APK… installs
// the picked APK again (the result row: a screenshot); last (a third-party
// keyboard on an iPhone may fail it), back in the test's folder, the text
// file renamed through its context menu (four characters deleted: the
// Simulator's keyboard composes Pinyin) and deleted there (confirmed),
// each as adb sees it. Then the test's folder is removed and BasicDreams is the image's again. A second launch in dark
// mode at an accessibility text size takes screenshots of the sheet's Apps
// and File browser, the browser's root and the test's folder with a file.
// The guest's state is read through its adb forward (GuestAdb). Each wait
// is bounded.
import Foundation
import XCTest

final class GuestFilesUITests: XCTestCase {
    private static let package = "com.android.dreams.basic"
    private static let systemApk = "/system/app/BasicDreams/BasicDreams.apk"
    private static let text = "van-files-uitest.txt"
    private static let big = "van-files-big.bin"
    private static let apk = "BasicDreams.apk"

    private var port: UInt16 = 15555
    private var language: String?
    /// The runner's folder of picked files (the Simulator), removed after
    private var picker: URL?
    /// The folder below the app's temporary directory that the device
    /// script filled (an iPhone)
    private var staged: String?
    /// The test's own folder in the guest's Download
    private let folderName = "van-uitest-" + String(UUID().uuidString.prefix(8)).lowercased()
    private var folder: String { "/sdcard/Download/" + folderName }
    private var bigSize: UInt64 { staged == nil ? 512 << 20 : 100 << 20 }

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        language = env["VAN_UI_LANGUAGE"].flatMap { $0.isEmpty ? nil : $0 }
        staged = env["VAN_UI_PICKER"].flatMap { $0.isEmpty ? nil : $0 }
    }

    override func tearDown() {
        if let picker { try? FileManager.default.removeItem(at: picker) }
        // the test's folder and BasicDreams as the image has it (a guest
        // that still answers)
        _ = try? sh("rm -rf \(folder); pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")
        super.tearDown()
    }

    @MainActor
    func testBrowseImportRenameDeleteAndInstall() throws {
        XCUIDevice.shared.orientation = .portrait
        // the picked files: in the Simulator the text and the big file now,
        // the APK once the guest runs; on an iPhone the device script's
        let pickerArgument: String
        var dir: URL?
        if let staged {
            pickerArgument = staged
        } else {
            let made = FileManager.default.temporaryDirectory.appendingPathComponent("van-files-\(UUID().uuidString)",
                                                                                     isDirectory: true)
            try FileManager.default.createDirectory(at: made, withIntermediateDirectories: true)
            picker = made
            dir = made
            pickerArgument = made.path
            try Data("VirtualAndroidNext files test\n".utf8).write(to: made.appendingPathComponent(Self.text))
            let bigURL = made.appendingPathComponent(Self.big)
            XCTAssertTrue(FileManager.default.createFile(atPath: bigURL.path, contents: nil))
            let handle = try FileHandle(forWritingTo: bigURL)
            try handle.truncate(atOffset: bigSize)
            try handle.close()
        }

        let app = XCUIApplication()
        app.launchArguments = ["-VANAdbPort", String(port), "-VANPickerDirectory", pickerArgument,
                               "-VANPickerSystemFirst", "YES", "-VANPanelIdleSeconds", "0"]
        if let language { app.launchArguments += ["-AppleLanguages", "(\(language))"] }
        app.launch()
        _ = GuestStart.start(app)
        XCTAssertTrue(GuestStart.running(app, timeout: 900), "the guest runs")
        let booted = storageMounted()
        XCTAssertTrue(booted.ok, "the boot completed and the storage is mounted: \(booted.last)")

        // the image's own app as the APK (in the Simulator), the test's
        // folder (earlier runs' removed), BasicDreams as the image has it
        let bytes = try GuestAdb.shellData(port: port, "cat \(Self.systemApk)", timeout: 120)
        XCTAssertEqual(String(bytes.count), try sh("stat -c %s \(Self.systemApk)"), "the APK read whole")
        if let dir { try Data(bytes).write(to: dir.appendingPathComponent(Self.apk)) }
        _ = try sh("rm -rf /sdcard/Download/van-uitest-*; "
                   + "pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")
        XCTAssertEqual(try sh("mkdir \(folder) && echo made"), "made", "the test's folder made")
        XCTAssertEqual(try sh("pm path \(Self.package)"), "package:\(Self.systemApk)")
        XCTAssertEqual(try sh("ls -a \(folder) | grep -vc '^\\.\\.\\?$'; true"), "0", "the test's folder, empty")

        // the sheet: Apps and File browser
        openSettings(app)
        let files = element(app, "guest.settings.files")
        XCTAssertTrue(files.waitForExistence(timeout: 10), "File browser's Internal storage")
        let installApk = element(app, "guest.settings.installApk")
        XCTAssertTrue(installApk.exists, "Apps' Install APK…")
        XCTAssertTrue(files.isEnabled, "the browser while the guest runs")
        attach(XCUIScreen.main.screenshot(), "settings sheet")

        // Install APK…'s system picker stays while the statistics reload
        // the sheet's rows (once a second), then is cancelled
        installApk.tap()
        pickerStays(app, "Install APK…")
        XCTAssertTrue(files.waitForExistence(timeout: 10), "the sheet after the picker")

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

        // the test's folder in Download: empty; Import's system picker
        // stays; then the files imported
        downloadRow.tap()
        let ours = element(app, "guest.files.item." + folderName)
        XCTAssertTrue(reveal(app, ours, timeout: 60), "the test's folder in Download")
        ours.tap()
        XCTAssertTrue(element(app, "guest.files.empty").waitForExistence(timeout: 60), "the test's folder is empty")
        let importButton = element(app, "guest.files.import")
        XCTAssertTrue(importButton.waitForExistence(timeout: 10), "Import")
        importButton.tap()
        pickerStays(app, "Import")
        XCTAssertTrue(importButton.waitForExistence(timeout: 10), "the browser after the picker")
        importButton.tap()
        let progress = element(app, "guest.files.progress")
        if progress.waitForExistence(timeout: 30) {
            attach(XCUIScreen.main.screenshot(), "import progress")
            // the browser beside the copy: Download listed, the test's
            // folder again, each within 10 s
            element(app, "guest.files.back").tap()
            XCTAssertTrue(ours.waitForExistence(timeout: 10), "Download listed during the import")
            let during = progress.exists
            attach(XCUIScreen.main.screenshot(), "Download during the import")
            ours.tap()
            // the APK comes first (the picked files by name) and is small:
            // listed while the big file is copied
            XCTAssertTrue(element(app, "guest.files.item." + Self.apk).waitForExistence(timeout: 10),
                          "the test's folder listed again during the import")
            note(during ? "Download was listed while the import ran"
                 : "the import had ended before Download was listed")
        } else {
            note("the import's progress was not caught")
        }
        let textRow = element(app, "guest.files.item." + Self.text)
        XCTAssertTrue(textRow.waitForExistence(timeout: 600), "the text file listed")
        let bigRow = element(app, "guest.files.item." + Self.big)
        let apkRow = element(app, "guest.files.item." + Self.apk)
        XCTAssertTrue(bigRow.waitForExistence(timeout: 600) && apkRow.waitForExistence(timeout: 600),
                      "the big file and the APK listed")
        let ended = gone(progress, timeout: 600)
        XCTAssertTrue(ended, "the import ended")
        attach(XCUIScreen.main.screenshot(), "folder")
        // the transfers' list: the three imports done
        let transfersButton = element(app, "guest.files.transfers")
        XCTAssertTrue(transfersButton.waitForExistence(timeout: 10), "the transfers' button")
        transfersButton.tap()
        XCTAssertTrue(element(app, "guest.transfers.list").waitForExistence(timeout: 10), "the transfers' list")
        for name in [Self.text, Self.big, Self.apk] {
            XCTAssertTrue(element(app, "guest.transfers.item." + name).exists, "\(name) in the transfers' list")
        }
        attach(XCUIScreen.main.screenshot(), "transfers")
        element(app, "guest.transfers.done").tap()
        XCTAssertTrue(gone(element(app, "guest.transfers.list"), timeout: 10), "the transfers' list closed")
        let sizes = try sh("stat -c '%s %n' \(folder)/*")
        XCTAssertTrue(sizes.contains("\(bigSize) \(folder)/\(Self.big)"), sizes)
        XCTAssertTrue(sizes.contains("\(bytes.count) \(folder)/\(Self.apk)"), sizes)
        XCTAssertEqual(try sh("cat \(folder)/\(Self.text)"), "VirtualAndroidNext files test")
        XCTAssertEqual(try sh("cmp \(folder)/\(Self.apk) \(Self.systemApk) && echo same"), "same")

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
        XCTAssertEqual(try sh("ls \(folder) | grep -c van-files-big; true"), "0")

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
        XCTAssertTrue(ours.waitForExistence(timeout: 30), "Download again")
        back.tap()
        XCTAssertTrue(downloadRow.waitForExistence(timeout: 30), "the storage's root again")
        back.tap()
        XCTAssertTrue(installApk.waitForExistence(timeout: 10), "the sheet again")
        installApk.tap()
        let done = element(app, "guest.install.done")
        let refused = element(app, "guest.install.failed")
        let end2 = Date().addingTimeInterval(600)
        while !done.exists && !refused.exists && Date() < end2 { Thread.sleep(forTimeInterval: 1) }
        attach(XCUIScreen.main.screenshot(), "install result (sheet)")
        XCTAssertTrue(done.exists, "installed from the sheet: \(refused.exists ? refused.label : "timed out")")
        XCTAssertTrue(try sh("pm path \(Self.package)").hasPrefix("package:/data/app/"), "installed again")

        _ = try sh("pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")

        // last, as a third-party keyboard on an iPhone may fail it: the
        // browser again, the text file renamed and deleted there
        XCTAssertTrue(files.waitForExistence(timeout: 10) && files.isEnabled, "Internal storage after the install")
        files.tap()
        XCTAssertTrue(reveal(app, downloadRow, timeout: 60), "the storage's Download folder again")
        downloadRow.tap()
        XCTAssertTrue(reveal(app, ours, timeout: 60), "the test's folder again")
        ours.tap()
        XCTAssertTrue(textRow.waitForExistence(timeout: 60), "the text file listed again")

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
        XCTAssertEqual(try sh("ls \(folder) | grep van-files-uitest"), stem)

        // delete (its context menu), confirmed
        renamedRow.press(forDuration: 1.2)
        let delete = element(app, "guest.files.delete")
        XCTAssertTrue(delete.waitForExistence(timeout: 10), "the context menu's Delete")
        delete.tap()
        let confirm = dialogButton(app, "guest.files.delete.confirm", titles: ["Delete", "删除"])
        XCTAssertTrue(confirm.exists, "the delete's confirmation")
        confirm.tap()
        XCTAssertTrue(gone(renamedRow, timeout: 60), "the renamed file deleted")
        XCTAssertEqual(try sh("ls \(folder) | grep -c van-files-uitest; true"), "0")
        XCTAssertEqual(try sh("ls \(folder)"), Self.apk)

        // the guest as it was
        _ = try sh("rm -rf \(folder); pm uninstall-system-updates \(Self.package) >/dev/null 2>&1; true")
        XCTAssertEqual(try sh("ls -d \(folder) 2>/dev/null; true"), "", "the test's folder removed")
    }

    /// The sheet's Apps and File browser, the browser's root and a folder
    /// with a file, in dark mode (the app's -VANAppearance) at an
    /// accessibility text size: screenshots of the layouts that stack
    /// there ("From Files" under Install APK…, a file's size and date on
    /// lines of their own)
    @MainActor
    func testSheetAndBrowserDarkAtAnAccessibilitySize() throws {
        XCUIDevice.shared.orientation = .portrait
        let app = XCUIApplication()
        app.launchArguments = ["-VANAdbPort", String(port), "-VANPanelIdleSeconds", "0", "-VANAppearance", "dark",
                               "-UIPreferredContentSizeCategoryName", "UICTContentSizeCategoryAccessibilityL"]
        if let language { app.launchArguments += ["-AppleLanguages", "(\(language))"] }
        app.launch()
        _ = GuestStart.start(app)
        XCTAssertTrue(GuestStart.running(app, timeout: 900), "the guest runs")
        let booted = storageMounted()
        XCTAssertTrue(booted.ok, "the boot completed and the storage is mounted: \(booted.last)")
        // the test's folder in Download with a file (earlier runs' removed)
        XCTAssertEqual(try sh("rm -rf /sdcard/Download/van-uitest-*; mkdir \(folder) && "
                              + "echo 'VirtualAndroidNext files test' > \(folder)/\(Self.text) && echo made"),
                       "made", "the test's folder with its file")

        // the sheet, scrolled to its Apps and File browser
        openSettings(app)
        let files = element(app, "guest.settings.files")
        let installApk = element(app, "guest.settings.installApk")
        let sheet = app.collectionViews.firstMatch
        for _ in 0..<8 where !(files.waitForExistence(timeout: 2) && files.isHittable) {
            guard sheet.exists else { break }
            sheet.swipeUp(velocity: .slow)
        }
        XCTAssertTrue(files.isHittable, "File browser's Internal storage on screen")
        XCTAssertTrue(installApk.exists, "Apps' Install APK…")
        attach(XCUIScreen.main.screenshot(), "settings sheet (dark, AX)")

        // the browser's root, then the test's folder in Download
        files.tap()
        let downloadRow = element(app, "guest.files.item.Download")
        XCTAssertTrue(downloadRow.waitForExistence(timeout: 60), "the storage's Download folder")
        attach(XCUIScreen.main.screenshot(), "browser root (dark, AX)")
        XCTAssertTrue(reveal(app, downloadRow, timeout: 60), "Download on screen")
        downloadRow.tap()
        let ours = element(app, "guest.files.item." + folderName)
        XCTAssertTrue(reveal(app, ours, timeout: 60), "the test's folder in Download")
        ours.tap()
        let textRow = element(app, "guest.files.item." + Self.text)
        XCTAssertTrue(textRow.waitForExistence(timeout: 60), "the test's file listed")
        attach(XCUIScreen.main.screenshot(), "folder (dark, AX)")

        _ = try sh("rm -rf \(folder)")
        XCTAssertEqual(try sh("ls -d \(folder) 2>/dev/null; true"), "", "the test's folder removed")
    }

    // ---- helpers ----

    /// The system's document picker, shown for `what`: still there 3 s
    /// later (the statistics reloaded the sheet's rows three times; a
    /// picker hung on a row of the Form ended with that), then cancelled
    @MainActor
    private func pickerStays(_ app: XCUIApplication, _ what: String) {
        let picker = element(app, "guest.documentPicker")
        XCTAssertTrue(picker.waitForExistence(timeout: 20), "\(what): the system's document picker")
        Thread.sleep(forTimeInterval: 3)
        XCTAssertTrue(picker.exists, "\(what): the document picker still shown 3 s later")
        attach(XCUIScreen.main.screenshot(), "document picker (\(what))")
        // its Cancel (the picker's own, in the device's language), else the
        // sheet swiped down
        for title in ["Cancel", "取消"] where picker.exists {
            let cancel = app.buttons[title]
            if cancel.exists, cancel.isHittable { cancel.tap() }
            _ = gone(picker, timeout: 5)
        }
        if picker.exists {
            let frame = picker.frame
            let top = app.coordinate(withNormalizedOffset: .zero).withOffset(CGVector(dx: frame.midX, dy: frame.minY + 20))
            top.press(forDuration: 0.05, thenDragTo: top.withOffset(CGVector(dx: 0, dy: frame.height * 0.8)))
        }
        XCTAssertTrue(gone(picker, timeout: 15), "\(what): the document picker cancelled")
    }

    /// The element scrolled into view (the folder's list swiped up, then
    /// down, a few times at most)
    @MainActor
    private func reveal(_ app: XCUIApplication, _ e: XCUIElement, timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        var swipes = 0
        while Date() < end {
            if e.exists, e.isHittable { return true }
            let list = element(app, "guest.files.list")
            if list.exists, swipes < 12 {
                if swipes < 8 { list.swipeUp() } else { list.swipeDown() }
                swipes += 1
            }
            Thread.sleep(forTimeInterval: 0.5)
        }
        return e.exists && e.isHittable
    }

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

    /// Until the boot completed and the shared storage is mounted (a
    /// folder of it there: the shell's stderr comes through adb, so an
    /// error's text never passes), at most 10 minutes; Android mounts it
    /// once the user is unlocked: a guest with a screen lock needs one
    /// unlock after its boot
    private func storageMounted() -> (ok: Bool, last: String) {
        GuestAdb.poll(port: port, "getprop sys.boot_completed; test -d /sdcard/Download && echo storage-mounted",
                      timeout: 600, interval: 3) { $0.hasPrefix("1\n") && $0.contains("storage-mounted") }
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
