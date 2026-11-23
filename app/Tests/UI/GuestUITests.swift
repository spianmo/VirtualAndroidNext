// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest in the app (README.md, The guest on the iPhone; The guest on
// the Simulator): skipped unless the test runner's environment has
// VAN_UI_GUEST=1 (xcodebuild TEST_RUNNER_VAN_UI_GUEST=1: scripts/test.sh
// --simulator-only with a guest image, scripts/device-ui-test.sh), which
// needs a build with the guest's frameworks for its SDK and the image in
// the app's store. As a user starts it: the Device tab, then Start; Android
// boots in the app (SELinux enforcing, 4 vCPUs) and its launcher has the
// focus (a screenshot is attached); a real tap on the launcher's Phone
// icon goes through UIKit's touches to the guest and the dialer takes the
// focus (a screenshot); a tap on the dialer's search field (where
// uiautomator has it) focuses a text field, the keyboard button shows the
// iOS keyboard, and text typed on it reaches the field: "android" as keys,
// then CJK text through the guest's clipboard and paste (a screenshot);
// with VAN_UI_PINYIN=1 (TEST_RUNNER_VAN_UI_PINYIN=1: scripts/test.sh sets
// it once it set the Simulator's keyboard to Pinyin; device-ui-test.sh
// --pinyin) a composition typed on the Pinyin keyboard's keys is shown over
// the display, nothing reaches the guest until its candidate is chosen,
// and then the candidate does (screenshots); without it the test says it
// did not check that. The
// guest's state is read through its adb forward on
// 127.0.0.1:VAN_UI_ADB_PORT (default 15555; GuestAdb). Each wait is
// bounded.
import XCTest

final class GuestUITests: XCTestCase {
    /// The display's guest pixels (the default display, 720 x 1280)
    private static let guestSize = CGSize(width: 720, height: 1280)
    private static let latin = "android"
    private static let cjk = "你好"

    private var port: UInt16 = 15555
    private var pinyin = false

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        pinyin = env["VAN_UI_PINYIN"] == "1"
    }

    @MainActor
    func testBootShowsTheLauncherAndATapOpensPhone() throws {
        let app = XCUIApplication()
        // (Debug builds only; Release ignores them)
        app.launchArguments = ["-VANReadbackPeriod", "10", "-VANAdbPort", String(port)]
        app.launch()
        let deviceTab = app.tabBars.buttons["Device"]
        XCTAssertTrue(deviceTab.waitForExistence(timeout: 60), "the Device tab")
        deviceTab.tap()
        let start = app.buttons["device.start"]
        XCTAssertTrue(start.waitForExistence(timeout: 30), "Start")
        let enabled = expectation(for: NSPredicate(format: "isEnabled == true"), evaluatedWith: start)
        wait(for: [enabled], timeout: 30)
        start.tap()
        let state = app.staticTexts["guest.state"]
        XCTAssertTrue(state.waitForExistence(timeout: 60), "the guest screen")
        let running = expectation(for: NSPredicate(format: "label == 'Running'"), evaluatedWith: state)
        wait(for: [running], timeout: 900)

        // the guest as it booted
        XCTAssertEqual(try sh("getenforce"), "Enforcing")
        XCTAssertEqual(try sh("nproc"), "4", "the runtime's default vCPUs")
        // the launcher settles after the boot completed: it has the focus
        // (no dialog over it, such as an ANR's) and its hotseat's Phone icon
        // is laid out
        let launcher = focused(contains: "com.android.launcher3/", timeout: 180)
        XCTAssertTrue(launcher.ok, "the launcher has the focus: \(launcher.last)")
        let hotseat = GuestAdb.poll(port: port, Self.dump, timeout: 180, interval: 3) {
            Self.phoneIcon(in: $0) != nil
        }
        let icon = try XCTUnwrap(Self.phoneIcon(in: hotseat.last), "the launcher's Phone icon: \(hotseat.last)")
        Thread.sleep(forTimeInterval: 10)
        attach(XCUIScreen.main.screenshot(), "launcher")

        let display = app.descendants(matching: .any)["guest.display"]
        XCTAssertTrue(display.exists, "the display")
        tap(display, at: icon)
        let dialer = focused(contains: "com.android.dialer/", timeout: 120)
        XCTAssertTrue(dialer.ok, "the dialer has the focus after the tap on Phone at \(icon): \(dialer.last); "
                      + "the guest's last touches: \(touches())")
        Thread.sleep(forTimeInterval: 5)
        attach(XCUIScreen.main.screenshot(), "after the tap on Phone")
        XCTAssertEqual(state.label, "Running")

        // text: the search field, then the iOS keyboard
        let dialerScreen = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            Self.searchField(in: $0) != nil
        }
        let search = try XCTUnwrap(Self.searchField(in: dialerScreen.last), "the dialer's search field")
        tap(display, at: search)
        let focused = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) { Self.focusedText($0) != nil }
        XCTAssertTrue(focused.ok, "a focused text field after the tap on the search field at \(search); "
                      + "the guest's last touches: \(touches())")
        app.buttons["guest.keyboard"].tap()
        XCTAssertTrue(app.keyboards.firstMatch.waitForExistence(timeout: 20), "the iOS keyboard")
        app.typeText(Self.latin)
        let typed = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            Self.focusedText($0) == Self.latin
        }
        XCTAssertTrue(typed.ok, "the field holds \(Self.latin): \(Self.focusedText(typed.last) ?? typed.last)")
        app.typeText(Self.cjk)
        let pasted = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            Self.focusedText($0) == Self.latin + Self.cjk
        }
        XCTAssertTrue(pasted.ok, "the field holds \(Self.latin + Self.cjk): \(Self.focusedText(pasted.last) ?? pasted.last)")
        attach(XCUIScreen.main.screenshot(), "typed into the dialer's search")
        try compose(app, after: Self.latin + Self.cjk)
        app.buttons["guest.keyboard"].tap()
        XCTAssertTrue(app.keyboards.firstMatch.waitForNonExistence(timeout: 20), "the keyboard hidden")
        XCTAssertEqual(state.label, "Running")
    }

    /// An input method's composition, with VAN_UI_PINYIN=1: the current
    /// keyboard is Pinyin, whose keys n, i, h, a, o compose "ni hao"
    /// (marked text: shown over the display, nothing sent), and whose
    /// candidate 你好 commits it (pasted). Without it the test notes that it
    /// did not run this.
    @MainActor
    private func compose(_ app: XCUIApplication, after typed: String) throws {
        guard pinyin else {
            let note = "no composition checked: VAN_UI_PINYIN is not 1 (scripts/test.sh sets it with the Simulator's keyboard)"
            print("GuestUITests: \(note)")
            XCTContext.runActivity(named: note) { _ in }
            return
        }
        let keyboard = app.keyboards.firstMatch
        for k in ["n", "i", "h", "a", "o"] {
            XCTAssertTrue(keyboard.keys[k].waitForExistence(timeout: 10), "the key \(k)")
            keyboard.keys[k].tap()
        }
        let overlay = app.staticTexts["guest.composition"]
        if !overlay.waitForExistence(timeout: 10) {
            attach(XCUIScreen.main.screenshot(), "no composition")
            XCTFail("the composition over the display: the keys composed nothing, so the current keyboard is "
                    + "not Pinyin or something covers its keys (scripts/test.sh sets the Simulator's keyboards); "
                    + "the keyboard shows: \(Self.labels(keyboard))")
            return
        }
        // (the input method separates the syllables with a space of its own)
        XCTAssertEqual(String(overlay.label.filter(\.isLetter)), "nihao")
        attach(XCUIScreen.main.screenshot(), "composing")
        XCTAssertEqual(Self.focusedText(try sh(Self.dump)), typed, "nothing committed while composing")
        let candidate = app.cells["你好"].firstMatch
        XCTAssertTrue(candidate.waitForExistence(timeout: 10), "the candidate 你好")
        candidate.tap()
        XCTAssertTrue(overlay.waitForNonExistence(timeout: 10), "the composition committed")
        let committed = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            Self.focusedText($0) == typed + "你好"
        }
        XCTAssertTrue(committed.ok, "the field holds \(typed)你好: \(Self.focusedText(committed.last) ?? committed.last)")
        attach(XCUIScreen.main.screenshot(), "composition committed")
    }

    /// What a keyboard shows (its keys' and other elements' labels), for a
    /// failure's message
    @MainActor
    private static func labels(_ keyboard: XCUIElement) -> String {
        let all = keyboard.descendants(matching: .any).allElementsBoundByIndex.prefix(80)
        let labels = all.map(\.label).filter { !$0.isEmpty }
        return labels.isEmpty ? "(nothing)" : labels.joined(separator: ", ")
    }

    // ---- the guest, through its adb forward ----

    /// A command's output, trimmed
    private func sh(_ command: String) throws -> String {
        try GuestAdb.shell(port: port, command, timeout: 60).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// Waits until the window with the input focus names `name`
    private func focused(contains name: String, timeout: TimeInterval) -> (ok: Bool, last: String) {
        GuestAdb.poll(port: port, "dumpsys window | grep -E 'mCurrentFocus'", timeout: timeout, interval: 3) {
            $0.contains(name)
        }
    }

    /// The input dispatcher's last motion events (their actions and
    /// pointers in display pixels), for a failure's message
    private func touches() -> String {
        let out = (try? sh("dumpsys input | grep -A12 RecentQueue | grep -oE 'action=[A-Z_]+|pointers=\\[[^]]*\\]'"))
        return out?.replacingOccurrences(of: "\n", with: " ") ?? "(none read)"
    }

    /// The window hierarchy (uiautomator)
    private static let dump =
        "uiautomator dump /data/local/tmp/van-ui.xml >/dev/null 2>&1; cat /data/local/tmp/van-ui.xml"

    /// The nodes of a uiautomator dump, each node's attributes
    static func nodes(_ xml: String) -> [[String: String]] {
        guard let node = try? NSRegularExpression(pattern: "<node [^>]*>"),
              let attribute = try? NSRegularExpression(pattern: "([A-Za-z-]+)=\"([^\"]*)\"")
        else { return [] }
        var out: [[String: String]] = []
        for m in node.matches(in: xml, range: NSRange(xml.startIndex..., in: xml)) {
            guard let r = Range(m.range, in: xml) else { continue }
            let n = String(xml[r])
            var a: [String: String] = [:]
            for p in attribute.matches(in: n, range: NSRange(n.startIndex..., in: n)) {
                guard let k = Range(p.range(at: 1), in: n), let v = Range(p.range(at: 2), in: n) else { continue }
                a[String(n[k])] = String(n[v])
                    .replacingOccurrences(of: "&quot;", with: "\"").replacingOccurrences(of: "&lt;", with: "<")
                    .replacingOccurrences(of: "&gt;", with: ">").replacingOccurrences(of: "&amp;", with: "&")
            }
            out.append(a)
        }
        return out
    }

    /// The centre of a node's bounds ("[x1,y1][x2,y2]", display pixels)
    static func center(_ node: [String: String]) -> CGPoint? {
        let v = (node["bounds"] ?? "").split(whereSeparator: { "[],".contains($0) }).compactMap { Double($0) }
        guard v.count == 4, v[2] > v[0], v[3] > v[1] else { return nil }
        return CGPoint(x: (v[0] + v[2]) / 2, y: (v[1] + v[3]) / 2)
    }

    /// The launcher's Phone icon
    static func phoneIcon(in xml: String) -> CGPoint? {
        nodes(xml).first {
            $0["package"] == "com.android.launcher3" && ($0["content-desc"] == "Phone" || $0["text"] == "Phone")
        }.flatMap(center)
    }

    /// The dialer's search field (its collapsed bar on the main screen)
    static func searchField(in xml: String) -> CGPoint? {
        nodes(xml).first {
            $0["package"] == "com.android.dialer" && $0["clickable"] == "true"
                && (($0["text"] ?? "") + ($0["content-desc"] ?? "") + ($0["resource-id"] ?? ""))
                    .lowercased().contains("search")
        }.flatMap(center)
    }

    /// The text of the focused text field in a uiautomator dump, nil when
    /// none is focused
    static func focusedText(_ xml: String) -> String? {
        nodes(xml).first { $0["class"] == "android.widget.EditText" && $0["focused"] == "true" }?["text"]
    }

    // ---- the app ----

    /// A tap at a guest pixel of the display (aspect-fit in the element)
    @MainActor
    private func tap(_ display: XCUIElement, at p: CGPoint) {
        let frame = display.frame
        let scale = min(frame.width / Self.guestSize.width, frame.height / Self.guestSize.height)
        let shown = CGSize(width: Self.guestSize.width * scale, height: Self.guestSize.height * scale)
        let x = (frame.width - shown.width) / 2 + p.x * scale
        let y = (frame.height - shown.height) / 2 + p.y * scale
        display.coordinate(withNormalizedOffset: .zero).withOffset(CGVector(dx: x, dy: y)).tap()
    }

    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}
