// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest in the app (README.md, The guest on the iPhone; The guest on
// the Simulator): skipped unless the test runner's environment has
// VAN_UI_GUEST=1 (xcodebuild TEST_RUNNER_VAN_UI_GUEST=1: scripts/test.sh
// --simulator-only with a guest image, scripts/device-ui-test.sh), which
// needs a build with the guest's frameworks for its SDK and the image in
// the app's store. As a user starts it: the Device tab, then Start; Android
// boots in the app (SELinux enforcing, 4 vCPUs) and its launcher has the
// focus (a screenshot is attached); the guest screen closed and opened
// again (Show Android) shows the launcher's last frame at once, though the
// idle launcher posts none (a screenshot); a real tap on the launcher's
// Phone icon goes through UIKit's touches to the guest and the dialer takes
// the focus (a screenshot; the tap at the icon's guest pixel in the display
// of the guest's size, as `wm size` reports it, whichever display Settings
// chose); a tap on the dialer's search field (where
// uiautomator has it) focuses a text field, the keyboard button shows the
// iOS keyboard (the display shrinks above it: any keyboard, also another
// app's keyboard extension, which XCUITest does not list among the
// app's keyboards), and text typed on it reaches the field: "android" as keys,
// then CJK text (世界) through the guest's clipboard and paste (a
// screenshot); with VAN_UI_PINYIN=1 (TEST_RUNNER_VAN_UI_PINYIN=1:
// scripts/test.sh sets it once it set the Simulator's keyboard to Pinyin;
// device-ui-test.sh --pinyin, with Apple's Pinyin the iPhone's current
// keyboard) a composition typed on the Pinyin keyboard's
// keys is shown over the display, nothing reaches the guest until its
// candidate is chosen (every read for 3 s), and then the candidate (你好,
// not the text the guest's clipboard still holds) does (screenshots);
// without it the test says it did not check that. Then the app goes to the
// background for 60 s (the home button) and comes back: the same guest
// runs on, answers adb, and its display presents frames again (counted by
// the display, not the frames the guest posted, which come in the
// background too; a screenshot); whether iOS suspended the process
// meanwhile is not checked (README.md). The guest's state is
// read through its adb forward on 127.0.0.1:VAN_UI_ADB_PORT (default
// 15555; GuestAdb), its window hierarchy from a uiautomator dump written
// anew for every read. Each wait is bounded.
import CoreGraphics
import UIKit
import XCTest

final class GuestUITests: XCTestCase {
    private static let latin = "android"
    /// Pasted; the composition then commits 你好, which differs from it
    private static let cjk = "世界"
    private static let candidate = "你好"
    /// How long the app stays in the background
    private static let backgroundSeconds: TimeInterval = 60

    private var port: UInt16 = 15555
    private var pinyin = false
    /// The guest display's pixels, as the guest reports them once it booted
    /// (Settings' Display: 720 x 1280 by default, also 1080 x 1920 or 1080 x
    /// 2340), in which uiautomator's bounds and the touches are
    private var guestSize = CGSize.zero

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
        let size = try sh("wm size")
        guestSize = try XCTUnwrap(Self.physicalSize(size), "the guest display's size: \(size)")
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

        // the guest screen closed and opened again while the launcher posts
        // nothing: the last frame on the display at once
        let display = app.descendants(matching: .any)["guest.display"]
        XCTAssertTrue(display.exists, "the display")
        let before = Self.lit(display)
        XCTAssertGreaterThan(before, 0.2, "the launcher on the display (lit share \(before))")
        app.buttons["guest.close"].tap()
        let show = app.buttons["device.show"]
        XCTAssertTrue(show.waitForExistence(timeout: 20), "Show Android")
        show.tap()
        XCTAssertTrue(display.waitForExistence(timeout: 20), "the display again")
        Thread.sleep(forTimeInterval: 2)
        let after = Self.lit(display)
        attach(XCUIScreen.main.screenshot(), "opened again")
        XCTAssertGreaterThan(after, 0.2, "the last frame on the display opened again (lit share \(after), "
                             + "\(before) before it closed)")
        XCTAssertEqual(state.label, "Running")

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
        let fullHeight = display.frame.height
        app.buttons["guest.keyboard"].tap()
        XCTAssertTrue(Self.wait(timeout: 20) { display.frame.height < fullHeight * 0.8 },
                      "the iOS keyboard: the display above it (\(display.frame.height) of \(fullHeight) points high)")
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
        XCTAssertTrue(Self.wait(timeout: 20) { display.frame.height >= fullHeight - 1 },
                      "the keyboard hidden: the display as high again (\(display.frame.height) of \(fullHeight) points)")
        XCTAssertEqual(state.label, "Running")
        try background(app, display: display, state: state)
    }

    /// The app in the background for `backgroundSeconds` (the home button)
    /// and back: the same process and guest (Running, the guest's boot id
    /// as before), the guest answers adb with its boot completed, and its
    /// display presents frames again: the display's count of presented
    /// frames, read once the app is back, grows after the guest's Home key
    /// (the launcher has the focus), and the display is lit (a screenshot;
    /// the counts as an activity). The guest's own frame number would not
    /// show it: frames the guest posted in the background raise it, though
    /// none is presented
    @MainActor
    private func background(_ app: XCUIApplication, display: XCUIElement, state: XCUIElement) throws {
        let boot = try sh("cat /proc/sys/kernel/random/boot_id")
        let posted = Self.framesPosted(app)
        XCUIDevice.shared.press(.home)
        // (the application's state reaches the test on the main run loop)
        let left = expectation(for: NSPredicate(format: "state != %d", XCUIApplication.State.runningForeground.rawValue),
                               evaluatedWith: app)
        wait(for: [left], timeout: 30)
        Thread.sleep(forTimeInterval: Self.backgroundSeconds)
        app.activate()
        XCTAssertTrue(app.wait(for: .runningForeground, timeout: 60), "the app on the screen again")
        XCTAssertTrue(display.waitForExistence(timeout: 30), "the display as it was left")
        let back = Self.presented(display)
        XCTAssertGreaterThanOrEqual(back, 0, "the display's count of presented frames: "
                                    + ((display.value as? String) ?? "none"))
        XCTAssertTrue(state.waitForExistence(timeout: 30), "the guest screen as it was left")
        XCTAssertEqual(state.label, "Running", "the same guest, still running")
        XCTAssertEqual(try sh("getprop sys.boot_completed"), "1")
        XCTAssertEqual(try sh("cat /proc/sys/kernel/random/boot_id"), boot, "the guest did not boot again")
        app.buttons["guest.key.home"].tap()
        let launcher = focused(contains: "com.android.launcher3/", timeout: 60)
        XCTAssertTrue(launcher.ok, "the launcher has the focus after Home: \(launcher.last)")
        XCTAssertTrue(Self.wait(timeout: 30) { Self.presented(display) > back && Self.lit(display) > 0.2 },
                      "frames presented after the return (\(Self.presented(display)) by the display, \(back) when "
                      + "the app was back; the guest posted \(Self.framesPosted(app)), \(posted) before the "
                      + "background), the display lit (\(Self.lit(display)))")
        let counts = "frames presented: \(back) when the app was back, \(Self.presented(display)) after Home; "
            + "the guest's frame number \(posted) before the background, \(Self.framesPosted(app)) now"
        print("GuestUITests: \(counts)")
        XCTContext.runActivity(named: counts) { _ in }
        attach(XCUIScreen.main.screenshot(), "back from the background")
        XCTAssertEqual(state.label, "Running")
    }

    /// The frames the display presented (its accessibility value, "N
    /// frames presented"), -1 when it gives none
    @MainActor
    private static func presented(_ display: XCUIElement) -> Int {
        guard let value = display.value as? String, let m = value.firstMatch(of: /(\d+) frames presented/) else {
            return -1
        }
        return Int(m.1) ?? -1
    }

    /// The guest's frame number (the guest screen's status line, "N
    /// frames"): frames posted, also those that came in the background
    @MainActor
    private static func framesPosted(_ app: XCUIApplication) -> Int {
        let line = app.staticTexts.matching(NSPredicate(format: "label CONTAINS ' frames'")).firstMatch
        guard line.exists, let m = line.label.firstMatch(of: /(\d+) frames/) else { return 0 }
        return Int(m.1) ?? 0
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
        // nothing committed while composing: three reads of the field, a
        // second apart, each from a dump written anew (a failed dump, an
        // empty output, is read again), all of them the text typed before
        var reads: [String?] = []
        let readsEnd = Date().addingTimeInterval(30)
        while reads.count < 3, Date() < readsEnd {
            let out = try sh(Self.dump)
            if !out.isEmpty { reads.append(Self.focusedText(out)) }
            Thread.sleep(forTimeInterval: 1)
        }
        XCTAssertEqual(reads.count, 3, "three dumps of the guest's window hierarchy in 30 s")
        XCTAssertEqual(reads, [String?](repeating: typed, count: reads.count), "nothing committed while composing")
        let candidate = app.cells[Self.candidate].firstMatch
        XCTAssertTrue(candidate.waitForExistence(timeout: 10), "the candidate \(Self.candidate)")
        candidate.tap()
        XCTAssertTrue(overlay.waitForNonExistence(timeout: 10), "the composition committed")
        let committed = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            Self.focusedText($0) == typed + Self.candidate
        }
        XCTAssertTrue(committed.ok, "the field holds \(typed + Self.candidate): "
                      + "\(Self.focusedText(committed.last) ?? committed.last)")
        attach(XCUIScreen.main.screenshot(), "composition committed")
    }

    /// Polls `done` every half second until it holds, up to `timeout` s
    @MainActor
    private static func wait(timeout: TimeInterval, _ done: () -> Bool) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while !done() {
            if Date() >= end { return false }
            RunLoop.current.run(until: Date().addingTimeInterval(0.5))
        }
        return true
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

    /// The window hierarchy (uiautomator), from a dump written anew: empty
    /// when the dump wrote nothing (uiautomator reports success all the
    /// same, and an earlier dump's file would be read)
    private static let dump = "f=/data/local/tmp/van-ui.xml; rm -f $f; uiautomator dump $f >/dev/null 2>&1; "
        + "[ -s $f ] && cat $f"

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

    /// The physical size of `wm size`'s output ("Physical size: 1080x1920")
    static func physicalSize(_ out: String) -> CGSize? {
        guard let m = out.firstMatch(of: /Physical size: (\d+)x(\d+)/),
              let w = Double(m.1), let h = Double(m.2), w > 0, h > 0 else { return nil }
        return CGSize(width: w, height: h)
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

    /// The share of an element's pixels on screen that are not black
    @MainActor
    private static func lit(_ element: XCUIElement) -> Double {
        guard let image = element.screenshot().image.cgImage else { return 0 }
        let w = 36, h = 64
        var pixels = [UInt8](repeating: 0, count: w * h * 4)
        let drawn = pixels.withUnsafeMutableBytes { buffer -> Bool in
            guard let context = CGContext(data: buffer.baseAddress, width: w, height: h, bitsPerComponent: 8,
                                          bytesPerRow: w * 4, space: CGColorSpaceCreateDeviceRGB(),
                                          bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return false }
            context.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
            return true
        }
        guard drawn else { return 0 }
        var n = 0
        for i in stride(from: 0, to: pixels.count, by: 4) where max(pixels[i], pixels[i + 1], pixels[i + 2]) > 40 {
            n += 1
        }
        return Double(n) / Double(w * h)
    }

    /// A tap at a guest pixel of the display (aspect-fit in the element)
    @MainActor
    private func tap(_ display: XCUIElement, at p: CGPoint) {
        let frame = display.frame
        let scale = min(frame.width / guestSize.width, frame.height / guestSize.height)
        let shown = CGSize(width: guestSize.width * scale, height: guestSize.height * scale)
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
