// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network on the iPhone with a computer on the network
// (README.md, The guest on the iPhone: scripts/device-adb-network-test.sh,
// which runs this test and Google's adb on the Mac): skipped unless
// VAN_UI_ADB_DEVICE=1. The test does the iPhone's side and says where it is
// with lines "ADBNET <step> ..." on standard output, which the script reads
// in xcodebuild's output and answers with adb on the Mac:
//
//  1. English, the settings sheet's Developer section; the switch on
//     (`switch on|off`: as it was), its address (`address <ip>:<port>`);
//     the log bundle's share sheet up.
//  2. A computer with a new key connects: the prompt over the share sheet
//     (`prompt <fingerprint>`), Deny (`denied`); the address refused line.
//  3. The Mac's trusted key connects: in without a question, listed under
//     Connected now (`trusted-in`), then gone (`trusted-out`).
//  4. A second new key: the prompt (`prompt-b <fingerprint>`), Always allow
//     and Allow (`allowed-b`); remembered under Allowed computers; the
//     guest screen with it connected; Revoke (`revoked-b`).
//  5. That key again: asked again (`asked-again-b`), Deny (`denied-b`).
//  6. Simplified Chinese, the app launched again and the guest booted
//     (`zh-ready`): that key once more, the prompt over the guest screen
//     (`prompt-zh`), Allow (once; `allowed-once-b`), the banner, Connected
//     now, Disconnect (`disconnected-b`); the switch as it was (`done`).
//
// Screenshots of each step are attached. Each wait is bounded.
import XCTest

final class GuestAdbNetworkDeviceUITests: XCTestCase {
    override func setUpWithError() throws {
        continueAfterFailure = false
        guard ProcessInfo.processInfo.environment["VAN_UI_ADB_DEVICE"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_ADB_DEVICE=1 (scripts/device-adb-network-test.sh)")
        }
    }

    @MainActor
    func testAComputerOnTheNetwork() throws {
        // 1. English, the sheet open, the switch on
        var app = launch(["-AppleLanguages", "(en)", "-AppleLocale", "en_US"])
        openDeveloperSection(app)
        let toggle = app.switches["guest.settings.adbNetwork"]
        let wasOn = toggle.value as? String == "1"
        mark("switch \(wasOn ? "on" : "off")")
        if !wasOn { tapSwitch(toggle) }
        let (address, port) = try statusAddress(app)
        shot(app, "developer on (en)")
        // the log bundle's share sheet up: the prompt must come over it
        let export = element(app, "guest.settings.export")
        scrollTo(app, export)
        export.tap()
        let close = shareSheetClose(app)
        XCTAssertTrue(close.waitForExistence(timeout: 30), "the share sheet")
        mark("address \(address):\(port)")

        // 2. a new computer: Deny
        let prompt = element(app, "guest.adb.prompt")
        XCTAssertTrue(prompt.waitForExistence(timeout: 180), "the prompt")
        XCTAssertTrue(prompt.isHittable, "over the share sheet")
        let first = fingerprint(app)
        mark("prompt \(first)")
        shot(app, "prompt over the share sheet (en)")
        element(app, "guest.adb.prompt.deny").tap()
        XCTAssertTrue(gone(prompt, 10), "the prompt went")
        mark("denied")
        if close.exists { close.tap() }
        XCTAssertTrue(gone(close, 10), "the share sheet closed")
        scrollTo(app, toggle)
        let refusal = element(app, "guest.settings.adbNetwork.refusal")
        XCTAssertTrue(refusal.waitForExistence(timeout: 5), "the refused address")
        XCTAssertTrue(refusal.label.contains("Denied"), refusal.label)
        shot(app, "developer denied (en)")

        // 3. the Mac's trusted key: in without a question
        let connection = element(app, "guest.settings.adbNetwork.connection")
        let end = Date().addingTimeInterval(240)
        while !connection.exists && Date() < end {
            XCTAssertFalse(prompt.exists, "a trusted key is not asked about")
            RunLoop.current.run(until: Date().addingTimeInterval(1))
        }
        XCTAssertTrue(connection.exists, "the trusted computer connected")
        XCTAssertTrue(connection.label.contains("always allowed"), connection.label)
        mark("trusted-in")
        shot(app, "developer connected (en)")
        XCTAssertTrue(gone(connection, 90), "the trusted computer left")
        mark("trusted-out")

        // 4. a second new key: Always allow, remembered, Revoke
        XCTAssertTrue(prompt.waitForExistence(timeout: 180), "the second key's prompt")
        let second = fingerprint(app)
        XCTAssertNotEqual(second, first)
        mark("prompt-b \(second)")
        let always = app.switches["guest.adb.prompt.always"]
        XCTAssertEqual(always.value as? String, "0", "Always allow off for each question")
        tapSwitch(always)
        XCTAssertEqual(always.value as? String, "1")
        shot(app, "prompt always (en)")
        let allow = element(app, "guest.adb.prompt.allow")
        XCTAssertTrue(allow.waitForEnabled(5), "Allow active after a moment")
        allow.tap()
        mark("allowed-b")
        let prefix = String(second.prefix(23))
        let rows = app.descendants(matching: .any).matching(identifier: "guest.settings.adbNetwork.computer")
        let remembered = rows.containing(NSPredicate(format: "label CONTAINS %@", prefix)).firstMatch
        XCTAssertTrue(remembered.waitForExistence(timeout: 60), "remembered under Allowed computers")
        XCTAssertTrue(connection.waitForExistence(timeout: 30), "connected now")
        scrollTo(app, remembered)
        shot(app, "developer remembered (en)")
        element(app, "guest.settings.done").tap()
        RunLoop.current.run(until: Date().addingTimeInterval(1.5))
        shot(app, "guest screen with a computer connected (en)")
        openDeveloperSection(app)
        scrollTo(app, remembered)
        let index = try XCTUnwrap(rows.allElementsBoundByIndex.firstIndex { $0.label.contains(prefix) })
        app.descendants(matching: .any).matching(identifier: "guest.settings.adbNetwork.revoke")
            .element(boundBy: index).tap()
        mark("revoked-b")
        XCTAssertTrue(gone(remembered, 10), "no longer listed")

        // 5. asked again
        XCTAssertTrue(waitForPrompt(app, second, 180), "asked again after Revoke")
        mark("asked-again-b")
        shot(app, "asked again after Revoke (en)")
        element(app, "guest.adb.prompt.deny").tap()
        XCTAssertTrue(gone(prompt, 10))
        mark("denied-b")

        // 6. Simplified Chinese: the prompt over the guest screen, Allow once,
        // the banner, Disconnect
        app.terminate()
        app = launch(["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"])
        mark("zh-ready")
        XCTAssertTrue(waitForPrompt(app, second, 300), "the prompt in Chinese")
        mark("prompt-zh")
        shot(app, "prompt (zh-Hans)")
        let allowZh = element(app, "guest.adb.prompt.allow")
        XCTAssertTrue(allowZh.waitForEnabled(5))
        allowZh.tap()
        mark("allowed-once-b")
        let banner = element(app, "guest.adb.arrival")
        if banner.waitForExistence(timeout: 5) { shot(app, "banner (zh-Hans)") }
        openDeveloperSection(app)
        let once = app.descendants(matching: .any).matching(identifier: "guest.settings.adbNetwork.connection")
            .containing(NSPredicate(format: "label CONTAINS %@", "仅允许本次")).firstMatch
        XCTAssertTrue(once.waitForExistence(timeout: 30), "connected now, allowed this time")
        scrollTo(app, once)
        shot(app, "developer connected (zh-Hans)")
        let connections = app.descendants(matching: .any).matching(identifier: "guest.settings.adbNetwork.connection")
        let at = try XCTUnwrap(connections.allElementsBoundByIndex.firstIndex { $0.label.contains("仅允许本次") })
        app.descendants(matching: .any).matching(identifier: "guest.settings.adbNetwork.disconnect")
            .element(boundBy: at).tap()
        XCTAssertTrue(gone(once, 10), "disconnected")
        mark("disconnected-b")
        if !wasOn {
            scrollTo(app, toggle)
            tapSwitch(app.switches["guest.settings.adbNetwork"])
        }
        mark("done")
    }

    // ---- steps ----

    @MainActor
    private func launch(_ language: [String]) -> XCUIApplication {
        let app = XCUIApplication()
        app.launchArguments = ["-VANPanelIdleSeconds", "0"] + language
        app.launch()
        _ = GuestStart.start(app)
        XCTAssertTrue(GuestStart.running(app, timeout: 900), "the guest runs")
        return app
    }

    /// The settings sheet, scrolled to its Developer section
    @MainActor
    private func openDeveloperSection(_ app: XCUIApplication) {
        let gear = element(app, "guest.settings")
        if !gear.waitForExistence(timeout: 5) {
            let handle = element(app, "guest.panel.handle")
            if handle.exists { handle.tap() }
        }
        XCTAssertTrue(gear.waitForExistence(timeout: 10), "the gear")
        gear.tap()
        XCTAssertTrue(app.collectionViews.firstMatch.waitForExistence(timeout: 10), "the sheet")
        scrollTo(app, app.switches["guest.settings.adbNetwork"])
    }

    /// Scrolls the sheet until the element is in its upper half (bounded)
    @MainActor
    private func scrollTo(_ app: XCUIApplication, _ e: XCUIElement) {
        let sheet = app.collectionViews.firstMatch
        for _ in 0..<10 where !(e.exists && e.isHittable) {
            if e.exists && e.frame.minY < sheet.frame.minY {
                sheet.swipeDown(velocity: .slow)
            } else {
                sheet.swipeUp(velocity: .slow)
            }
        }
        XCTAssertTrue(e.isHittable, "\(e)")
    }

    @MainActor
    private func statusAddress(_ app: XCUIApplication) throws -> (String, UInt16) {
        let line = app.staticTexts.matching(NSPredicate(format: "identifier == %@ AND label BEGINSWITH %@",
                                                        "guest.settings.adbNetwork.state", "adb connect ")).firstMatch
        XCTAssertTrue(line.waitForExistence(timeout: 30), "the address")
        let target = line.label.dropFirst("adb connect ".count).split(separator: ":")
        return (String(target[0]), try XCTUnwrap(UInt16(target[1])))
    }

    @MainActor
    private func fingerprint(_ app: XCUIApplication) -> String {
        element(app, "guest.adb.prompt.fingerprint").label
    }

    /// The prompt for the key with that fingerprint (another one's is
    /// left as it is)
    @MainActor
    private func waitForPrompt(_ app: XCUIApplication, _ fingerprint: String, _ timeout: TimeInterval) -> Bool {
        let prompt = element(app, "guest.adb.prompt")
        let end = Date().addingTimeInterval(timeout)
        while Date() < end {
            if prompt.exists && self.fingerprint(app) == fingerprint { return true }
            RunLoop.current.run(until: Date().addingTimeInterval(1))
        }
        return false
    }

    /// The share sheet's close button (in the app's languages)
    @MainActor
    private func shareSheetClose(_ app: XCUIApplication) -> XCUIElement {
        app.buttons.matching(NSPredicate(format: "label IN %@ OR identifier == %@", ["Close", "关闭"],
                                         "header.closeButton")).firstMatch
    }

    @MainActor
    private func gone(_ e: XCUIElement, _ timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while e.exists {
            if Date() >= end { return false }
            RunLoop.current.run(until: Date().addingTimeInterval(0.5))
        }
        return true
    }

    @MainActor
    private func tapSwitch(_ toggle: XCUIElement) {
        toggle.coordinate(withNormalizedOffset: CGVector(dx: 0.95, dy: 0.5)).tap()
    }

    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any)[id]
    }

    private func mark(_ line: String) {
        print("ADBNET \(line)")
        fflush(stdout)
    }

    @MainActor
    private func shot(_ app: XCUIApplication, _ name: String) {
        let a = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}
