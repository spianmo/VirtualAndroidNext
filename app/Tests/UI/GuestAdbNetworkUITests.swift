// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network in the app (README.md, Guest screen: the settings
// sheet's Developer section and the approval prompt), with the guest
// running: skipped unless VAN_UI_GUEST=1, as GuestUITests (a build with the
// guest's frameworks, the image in the app's store). The app runs with
// -VANAdbThisHost YES, so a computer on this host (the test runner: in the
// Simulator the Mac, whose Wi-Fi address the app listens on) may ask.
//
// In English: the switch, off, then on: its status line names the
// address (adb connect <Wi-Fi IPv4>:<port>; a screenshot); a computer of
// the test's (NetworkAdbComputer, a key of its own) connects to it and the
// prompt shows its address, its key's fingerprint and the name it gives
// itself, Always allow off, Allow active after a moment (a screenshot);
// Allow with Always allow turned on: the computer signs,
// reaches the guest's adbd and
// `getprop ro.build.version.sdk` answers the image's API level; the sheet
// lists it (a screenshot); it connects again without a question; Revoke
// disconnects it; the switch off. In Simplified Chinese
// (VAN_UI_LANGUAGE=zh-Hans or the second test): the same section and
// prompt (screenshots), Deny: the computer never reaches adbd. Each wait is
// bounded.
import XCTest

final class GuestAdbNetworkUITests: XCTestCase {
    private enum Language {
        case english, chinese
        var arguments: [String] {
            switch self {
            case .english: ["-AppleLanguages", "(en)", "-AppleLocale", "en_US"]
            case .chinese: ["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"]
            }
        }
        var tag: String { self == .english ? "en" : "zh-Hans" }
    }

    override func setUpWithError() throws {
        continueAfterFailure = false
        guard ProcessInfo.processInfo.environment["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
    }

    @MainActor
    func testAllowAlwaysThenRevoke() throws {
        let app = launch(.english)
        let sheet = try openDeveloperSection(app)
        shot(app, "developer off (en)")
        let (address, port) = try switchOn(app, sheet)
        shot(app, "developer on (en)")

        // a new computer asks; allowed always it reaches the guest's adbd
        let computer = try NetworkAdbComputer()
        let first = Answer()
        DispatchQueue.global().async {
            first.set(Result { try computer.connect(address: address, port: port, allowed: 60) })
        }
        let prompt = element(app, "guest.adb.prompt")
        XCTAssertTrue(prompt.waitForExistence(timeout: 30), "the prompt")
        let fingerprint = element(app, "guest.adb.prompt.fingerprint")
        XCTAssertTrue(fingerprint.exists)
        XCTAssertEqual(fingerprint.label.split(separator: ":").count, 16, "an MD5 fingerprint: \(fingerprint.label)")
        XCTAssertTrue(element(app, "guest.adb.prompt.name").label.contains(computer.name), "the name it gives")
        shot(app, "prompt (en)")
        let always = app.switches["guest.adb.prompt.always"]
        XCTAssertEqual(always.value as? String, "0", "Always allow off for each question")
        tapSwitch(always)
        XCTAssertEqual(always.value as? String, "1", "Always allow on")
        shot(app, "prompt always (en)")
        let allow = element(app, "guest.adb.prompt.allow")
        XCTAssertTrue(allow.waitForEnabled(5), "Allow active after a moment")
        allow.tap()
        XCTAssertTrue(try first.wait(30), "the computer is in")
        XCTAssertFalse(prompt.exists, "the prompt went")
        let sdk = try computer.shell("getprop ro.build.version.sdk").trimmingCharacters(in: .whitespacesAndNewlines)
        XCTAssertFalse(sdk.isEmpty, "the guest's adbd answers")
        XCTAssertNotNil(Int(sdk), "an API level: \(sdk)")
        computer.disconnect()

        // remembered: listed, and in again without a question
        let row = element(app, "guest.settings.adbNetwork.computer")
        XCTAssertTrue(row.waitForExistence(timeout: 10), "the computer listed")
        if !row.isHittable { sheet.swipeUp(velocity: .slow) }
        shot(app, "developer remembered (en)")
        let again = Answer()
        DispatchQueue.global().async {
            again.set(Result { try computer.connect(address: address, port: port, allowed: 5) })
        }
        XCTAssertTrue(try again.wait(30), "in again")
        XCTAssertFalse(prompt.exists, "no question")
        // revoked: disconnected
        element(app, "guest.settings.adbNetwork.revoke").tap()
        XCTAssertTrue(computer.closed(within: 10), "revoked: disconnected")
        XCTAssertFalse(row.waitForExistence(timeout: 2), "no longer listed")
        try switchOff(app)
    }

    @MainActor
    func testChineseAndDeny() throws {
        let app = launch(.chinese)
        let sheet = try openDeveloperSection(app)
        shot(app, "developer off (zh-Hans)")
        let (address, port) = try switchOn(app, sheet)
        shot(app, "developer on (zh-Hans)")
        let computer = try NetworkAdbComputer()
        let answer = Answer()
        DispatchQueue.global().async {
            answer.set(Result { try computer.connect(address: address, port: port, allowed: 15) })
        }
        let prompt = element(app, "guest.adb.prompt")
        XCTAssertTrue(prompt.waitForExistence(timeout: 30), "the prompt")
        shot(app, "prompt (zh-Hans)")
        element(app, "guest.adb.prompt.deny").tap()
        XCTAssertFalse(try answer.wait(40), "denied: never at adbd")
        XCTAssertFalse(element(app, "guest.settings.adbNetwork.computer").exists, "not remembered")
        try switchOff(app)
    }

    // ---- steps ----

    @MainActor
    private func launch(_ language: Language) -> XCUIApplication {
        let app = XCUIApplication()
        app.launchArguments = ["-VANAdbThisHost", "YES", "-VANPanelIdleSeconds", "0"] + language.arguments
        app.launch()
        XCUIDevice.shared.orientation = .portrait
        _ = GuestStart.start(app)
        XCTAssertTrue(GuestStart.running(app, timeout: 900), "the guest runs")
        return app
    }

    /// The settings sheet, scrolled to its Developer section
    @MainActor
    private func openDeveloperSection(_ app: XCUIApplication) throws -> XCUIElement {
        let gear = element(app, "guest.settings")
        if !gear.waitForExistence(timeout: 5) {
            let handle = element(app, "guest.panel.handle")
            if handle.exists { handle.tap() }
        }
        XCTAssertTrue(gear.waitForExistence(timeout: 10), "the gear")
        gear.tap()
        let toggle = app.switches["guest.settings.adbNetwork"]
        let sheet = app.collectionViews.firstMatch
        XCTAssertTrue(sheet.waitForExistence(timeout: 10), "the sheet")
        // the section in the sheet's upper half: room for its status line
        // and its computers under the switch
        for _ in 0..<8 where !(toggle.exists && toggle.isHittable && toggle.frame.minY < sheet.frame.midY) {
            sheet.swipeUp(velocity: .slow)
        }
        XCTAssertTrue(toggle.isHittable, "the switch")
        return sheet
    }

    /// The switch on (off at first: off by default, and each test turns it
    /// off at its end); the address the status line names
    @MainActor
    private func switchOn(_ app: XCUIApplication, _ sheet: XCUIElement) throws -> (String, UInt16) {
        let toggle = app.switches["guest.settings.adbNetwork"]
        if toggle.value as? String == "1" {
            // left on by an earlier test that failed
            tapSwitch(toggle)
        }
        XCTAssertEqual(toggle.value as? String, "0", "off")
        XCTAssertFalse(element(app, "guest.settings.adbNetwork.state").waitForExistence(timeout: 2),
                       "off: no status line")
        tapSwitch(toggle)
        XCTAssertEqual(toggle.value as? String, "1", "on")
        let state = element(app, "guest.settings.adbNetwork.state")
        XCTAssertTrue(state.waitForExistence(timeout: 15), "the status line")
        // the status line's text (the footnote names adb connect too)
        let line = app.staticTexts.matching(NSPredicate(format: "identifier == %@ AND label MATCHES %@",
                                                        "guest.settings.adbNetwork.state",
                                                        ".*adb connect [0-9.]+:[0-9]+.*")).firstMatch
        if !line.waitForExistence(timeout: 20) { shot(app, "developer status") }
        XCTAssertTrue(line.exists, "the address: \(statusText(app))")
        let label = line.label
        let command = try XCTUnwrap(label.range(of: #"adb connect [0-9.]+:[0-9]+"#, options: .regularExpression)
            .map { String(label[$0]) }, "the address: \(label)")
        let target = command.dropFirst("adb connect ".count).split(separator: ":")
        let port = try XCTUnwrap(UInt16(target[1]))
        XCTAssertTrue((5555...5585).contains(port), "5555 or the next free port: \(port)")
        return (String(target[0]), port)
    }

    @MainActor
    private func switchOff(_ app: XCUIApplication) throws {
        let toggle = app.switches["guest.settings.adbNetwork"]
        for _ in 0..<4 where !toggle.isHittable { app.collectionViews.firstMatch.swipeDown(velocity: .slow) }
        tapSwitch(toggle)
        XCTAssertFalse(element(app, "guest.settings.adbNetwork.state").waitForExistence(timeout: 3),
                       "off: no status line")
        XCTAssertEqual(toggle.value as? String, "0")
    }

    /// A switch's own control (a Toggle with a label: its trailing end)
    @MainActor
    private func tapSwitch(_ toggle: XCUIElement) {
        toggle.coordinate(withNormalizedOffset: CGVector(dx: 0.95, dy: 0.5)).tap()
    }

    /// The status line's texts, for a failure's message
    @MainActor
    private func statusText(_ app: XCUIApplication) -> String {
        app.descendants(matching: .any).matching(identifier: "guest.settings.adbNetwork.state")
            .allElementsBoundByIndex.map(\.label).joined(separator: " | ")
    }

    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any)[id]
    }

    @MainActor
    private func shot(_ app: XCUIApplication, _ name: String) {
        let a = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}

extension XCUIElement {
    /// isEnabled within timeout (polled)
    func waitForEnabled(_ timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while !isEnabled {
            if Date() >= end { return false }
            Thread.sleep(forTimeInterval: 0.2)
        }
        return true
    }
}

/// A background step's result, waited for with a bound
private final class Answer: @unchecked Sendable {
    private let lock = NSCondition()
    private var result: Result<Bool, Error>?

    func set(_ r: Result<Bool, Error>) {
        lock.lock()
        result = r
        lock.broadcast()
        lock.unlock()
    }

    func wait(_ timeout: TimeInterval) throws -> Bool {
        let end = Date().addingTimeInterval(timeout)
        lock.lock()
        defer { lock.unlock() }
        while result == nil {
            if !lock.wait(until: end) { break }
        }
        guard let result else { throw NetworkAdbComputer.Failure(description: "no result within \(timeout) s") }
        return try result.get()
    }
}
