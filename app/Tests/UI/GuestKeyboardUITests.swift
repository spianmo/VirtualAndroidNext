// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's keyboard in the app (README.md, Keyboard): skipped unless
// the test runner's environment has VAN_UI_GUEST=1, as GuestUITests. The
// app runs in Simplified Chinese (VAN_UI_LANGUAGE: another language), so
// the run shows the keyboard's Chinese strings; the guest's UI is
// Android's own. As a user finds it: a launch with -VANForgetKeyboards YES
// leaves every instance's keyboard never chosen, and the Device features
// card's Keyboard shows the app's default, the Android keyboard, selected
// (a screenshot) before Start (GuestStart: the start's
// van_vm_host.keyboard); once Android runs, the runtime set the guest's
// show_ime_with_hard_keyboard to 1 through the guest's shell (dumpsys
// settings names com.android.shell); a tap on the
// launcher's Phone icon, then on the dialer's search field: the guest's
// own input method (LatinIME's keyboard view, com.android.inputmethod.latin,
// in a uiautomator dump of every window) shows itself in the display with
// its input view (dumpsys input_method), and a tap on its "g" key, where
// its keyboard view has it, types g into the field (a screenshot each).
// The settings sheet's Show on screen puts the statistics over the
// display. The panel's keyboard button, whose label names the iOS
// keyboard, opens it over LatinIME: a typed a follows the g, LatinIME's input view stays shown,
// and a tap on its g in the display, smaller now, types a second g (a
// screenshot); with VAN_UI_PINYIN=1 and the panel opened again by its
// handles (the tap on the display collapsed it), Pinyin's n, i compose,
// and the composition's bubble is at the display's top, below the
// statistics and clear of them and of LatinIME's keys, the open panel
// below its room (a screenshot), its candidate 你 committing it. Then the
// settings sheet's Show on screen goes off again and its Keyboard, which
// shows the Android keyboard (a screenshot), switches to the iOS keyboard
// during the run
// (van_vm_set_keyboard()): the setting is 0 again within 60 s,
// LatinIME's view hides on the field that has the focus within 20 s, and
// the next focus of a fresh dialer's search field shows no input view of
// LatinIME although the field asked for it; the iOS keyboard types
// "android" (keys) and 世界 (the guest's clipboard and paste) into it (a
// screenshot). Then the sheet's Keyboard back to the Android keyboard:
// the setting is 1 by the shell again within 60 s, LatinIME's view shows
// on the field that has the focus within 20 s, and a fresh dialer's
// search field shows LatinIME's keyboard view (a screenshot). At the end,
// passed or not, a launch with -VANForgetKeyboards YES leaves every
// instance's keyboard never chosen, so the shared app's later tests and
// runs start from the default (a failure before Show on screen went off
// leaves it on). Each wait is bounded; elements are found by identifier,
// the segmented controls' choices by their order (iOS, then Android:
// GuestStart.keyboardRow, GuestStart.choose).
import CoreGraphics
import UIKit
import XCTest

final class GuestKeyboardUITests: XCTestCase {
    private static let latin = "com.android.inputmethod.latin"
    private static let setting = "settings get secure show_ime_with_hard_keyboard && dumpsys settings 2>/dev/null | "
        + "grep -m 1 ' name:show_ime_with_hard_keyboard '"
    /// Every window's hierarchy (the input method's included), from a dump
    /// written anew
    private static let dumpAll = "f=/data/local/tmp/van-uiw.xml; rm -f $f; uiautomator dump --windows $f >/dev/null "
        + "2>&1; [ -s $f ] && cat $f"
    /// The active window's
    private static let dump = "f=/data/local/tmp/van-ui.xml; rm -f $f; uiautomator dump $f >/dev/null 2>&1; "
        + "[ -s $f ] && cat $f"
    /// The segmented controls' choices (GuestKeyboardChoice.allCases' order)
    private static let ios = GuestStart.iosKeyboard
    private static let android = GuestStart.androidKeyboard

    private var port: UInt16 = 15555
    private var pinyin = false
    /// The app's language (VAN_UI_LANGUAGE; Simplified Chinese by default,
    /// so the keyboard's Chinese strings are what the run shows)
    private var language = "zh-Hans"
    /// The guest display's pixels (wm size), in which uiautomator's bounds are
    private var guestSize = CGSize.zero

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        pinyin = env["VAN_UI_PINYIN"] == "1"
        if let l = env["VAN_UI_LANGUAGE"], !l.isEmpty { language = l }
    }

    override func tearDown() {
        // every instance's keyboard never chosen again, for the tests and
        // runs after this one (Debug builds)
        MainActor.assumeIsolated {
            let app = XCUIApplication()
            app.launchArguments = ["-VANForgetKeyboards", "YES"]
            app.launch()
            _ = app.tabBars.firstMatch.waitForExistence(timeout: 60)
            app.terminate()
        }
        super.tearDown()
    }

    @MainActor
    func testAndroidKeyboardByDefaultThenIOSAndBack() throws {
        let app = XCUIApplication()
        // (Debug builds only); every instance's keyboard never chosen; the
        // panel collapses only at a touch on the display
        app.launchArguments = ["-VANAdbPort", String(port), "-VANPanelIdleSeconds", "0", "-VANForgetKeyboards", "YES",
                               "-AppleLanguages", "(\(language))"]
        if language == "zh-Hans" { app.launchArguments += ["-AppleLocale", "zh_CN"] }
        app.launch()
        XCUIDevice.shared.orientation = .portrait
        // the Device features card's Keyboard: the default, the Android
        // keyboard, with nothing chosen; then Start (GuestStart)
        let row = GuestStart.keyboardRow(app)
        XCTAssertTrue(row.buttons.element(boundBy: Self.android).isSelected,
                      "never chosen: the Keyboard row shows the Android keyboard")
        XCTAssertFalse(row.buttons.element(boundBy: Self.ios).isSelected)
        attach(XCUIScreen.main.screenshot(), "keyboard by default")
        _ = GuestStart.start(app)
        XCTAssertTrue(running(app, timeout: 900), "the guest runs")
        let set = GuestAdb.poll(port: port, Self.setting, timeout: 180, interval: 3) {
            $0.hasPrefix("1") && $0.contains("pkg:com.android.shell ")
        }
        XCTAssertTrue(set.ok, "the runtime set show_ime_with_hard_keyboard to 1 at the boot: \(set.last)")
        let size = try GuestAdb.shell(port: port, "wm size", timeout: 60)
        guestSize = try XCTUnwrap(GuestUITests.physicalSize(size), "the guest display's size: \(size)")
        // the statistics over the display (the settings sheet's Show on screen)
        tapPanel(app, "guest.settings")
        let overlay = app.switches["guest.settings.overlay"]
        reveal(app, overlay)
        XCTAssertTrue(overlay.waitForExistence(timeout: 10), "Show on screen")
        XCTAssertTrue(Self.turn(overlay, on: true), "Show on screen on")
        app.buttons["guest.settings.done"].tap()
        XCTAssertTrue(element(app, "guest.stats").waitForExistence(timeout: 10), "the statistics over the display")

        // the dialer's search field: LatinIME shows itself
        let display = element(app, "guest.display")
        XCTAssertTrue(display.exists, "the display")
        try openDialerSearch(display)
        let shown = GuestAdb.poll(port: port, Self.dumpAll, timeout: 120, interval: 3) {
            Self.keyboardView(in: $0) != nil
        }
        let view = try XCTUnwrap(Self.keyboardView(in: shown.last), "LatinIME's keyboard view: \(shown.last.prefix(400))")
        let up = try imeState()
        XCTAssertTrue(up.shown, "LatinIME's input view shown: \(up.fields)")
        Thread.sleep(forTimeInterval: 3)
        attach(XCUIScreen.main.screenshot(), "Android keyboard")
        // its g: the middle of the second of its four key rows
        let g = CGPoint(x: view.midX, y: view.minY + view.height * 0.375)
        tap(display, at: g)
        let typed = GuestAdb.poll(port: port, Self.dump, timeout: 60, interval: 2) {
            GuestUITests.focusedText($0)?.lowercased() == "g"
        }
        XCTAssertTrue(typed.ok, "LatinIME's g at \(g) typed g: \(GuestUITests.focusedText(typed.last) ?? typed.last)")
        attach(XCUIScreen.main.screenshot(), "typed on the Android keyboard")

        // the iOS keyboard opened while LatinIME is up: both stay, and
        // either types into the same field; the panel's button names the
        // iOS keyboard (English and Simplified Chinese alike)
        let full = display.frame
        tapPanel(app, "guest.keyboard") { key in
            XCTAssertTrue(key.label.contains("iOS"), "the button names the iOS keyboard: \(key.label)")
        }
        XCTAssertTrue(app.keyboards.firstMatch.waitForExistence(timeout: 20), "the iOS keyboard over the Android one")
        app.typeText("a")
        let both = GuestAdb.poll(port: port, Self.dump, timeout: 60, interval: 2) {
            GuestUITests.focusedText($0)?.lowercased() == "ga"
        }
        XCTAssertTrue(both.ok, "the iOS keyboard's a after LatinIME's g: \(GuestUITests.focusedText(both.last) ?? both.last)")
        let still = try imeState()
        XCTAssertTrue(still.shown, "LatinIME's input view stays shown with the iOS keyboard up: \(still.fields)")
        // LatinIME's g in the display shrunk above the iOS keyboard
        XCTAssertLessThan(display.frame.height, full.height, "the display shrunk: \(display.frame) from \(full)")
        tap(display, at: g)
        let again = GuestAdb.poll(port: port, Self.dump, timeout: 60, interval: 2) {
            GuestUITests.focusedText($0)?.lowercased() == "gag"
        }
        XCTAssertTrue(again.ok, "LatinIME's g at \(screenPoint(display, of: g)) in \(display.frame) with the iOS keyboard up: "
                      + "\(GuestUITests.focusedText(again.last) ?? again.last)")
        XCTAssertTrue(app.keyboards.firstMatch.exists, "the iOS keyboard stays up")
        print("GuestKeyboardUITests: with both keyboards the display is \(display.frame), LatinIME's keys "
              + "\(screenRect(display, of: view))")
        attach(XCUIScreen.main.screenshot(), "both keyboards")
        try composeClearOfLatin(app, display, view, typed: "gag")
        tapPanel(app, "guest.keyboard")
        XCTAssertTrue(app.keyboards.firstMatch.waitForNonExistence(timeout: 20), "the iOS keyboard hidden")

        // the statistics off again, then back to the iOS keyboard during the
        // run (the settings sheet)
        tapPanel(app, "guest.settings")
        reveal(app, overlay)
        XCTAssertTrue(overlay.waitForExistence(timeout: 10), "Show on screen")
        XCTAssertTrue(Self.turn(overlay, on: false), "Show on screen off")
        let sheetPicker = app.segmentedControls["guest.settings.keyboard"]
        reveal(app, sheetPicker)
        XCTAssertTrue(sheetPicker.waitForExistence(timeout: 10), "the settings sheet's Keyboard")
        XCTAssertTrue(sheetPicker.buttons.element(boundBy: Self.android).isSelected, "the sheet shows the Android keyboard")
        attach(XCUIScreen.main.screenshot(), "keyboard in the settings")
        XCTAssertTrue(GuestStart.choose(sheetPicker, Self.ios), "the sheet's Keyboard shows the iOS keyboard")
        let done = app.buttons["guest.settings.done"]
        XCTAssertTrue(done.waitForExistence(timeout: 10), "the sheet's Done")
        done.tap()
        XCTAssertTrue(done.waitForNonExistence(timeout: 10), "the sheet closed")
        let unset = GuestAdb.poll(port: port, Self.setting, timeout: 60, interval: 2) { $0.hasPrefix("0") }
        XCTAssertTrue(unset.ok, "the runtime set show_ime_with_hard_keyboard to 0: \(unset.last)")
        // the field that has the focus: LatinIME's view hidden within 20 s
        var live = try imeState()
        let liveEnd = Date().addingTimeInterval(20)
        while live.shown, Date() < liveEnd {
            Thread.sleep(forTimeInterval: 2)
            live = try imeState()
        }
        XCTAssertFalse(live.shown, "LatinIME's view hidden on the focused field after the live change: \(live.fields)")
        // a fresh dialer (its search kept the text), from the launcher again
        _ = try GuestAdb.shell(port: port, "am force-stop com.android.dialer", timeout: 60)
        tapPanel(app, "guest.key.home")
        try openDialerSearch(display)
        Thread.sleep(forTimeInterval: 3)
        let hidden = try imeState()
        XCTAssertTrue(hidden.asked && !hidden.shown,
                      "the field asked for the input method and LatinIME's view stayed hidden: \(hidden.fields)")
        // the iOS keyboard types as before
        tapPanel(app, "guest.keyboard")
        XCTAssertTrue(app.keyboards.firstMatch.waitForExistence(timeout: 20), "the iOS keyboard")
        app.typeText("android")
        let keys = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            GuestUITests.focusedText($0) == "android"
        }
        XCTAssertTrue(keys.ok, "the field holds android: \(GuestUITests.focusedText(keys.last) ?? keys.last)")
        app.typeText("世界")
        let pasted = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            GuestUITests.focusedText($0) == "android世界"
        }
        XCTAssertTrue(pasted.ok, "the field holds android世界: \(GuestUITests.focusedText(pasted.last) ?? pasted.last)")
        attach(XCUIScreen.main.screenshot(), "iOS keyboard again")
        tapPanel(app, "guest.keyboard")
        XCTAssertTrue(app.keyboards.firstMatch.waitForNonExistence(timeout: 20), "the keyboard hidden")

        // back to the Android keyboard during the run (the settings sheet)
        tapPanel(app, "guest.settings")
        reveal(app, sheetPicker)
        XCTAssertTrue(sheetPicker.waitForExistence(timeout: 10), "the settings sheet's Keyboard")
        XCTAssertTrue(sheetPicker.buttons.element(boundBy: Self.ios).isSelected, "the sheet shows the iOS keyboard")
        XCTAssertTrue(GuestStart.choose(sheetPicker, Self.android), "the sheet's Keyboard shows the Android keyboard")
        XCTAssertTrue(done.waitForExistence(timeout: 10), "the sheet's Done")
        done.tap()
        XCTAssertTrue(done.waitForNonExistence(timeout: 10), "the sheet closed")
        let reset = GuestAdb.poll(port: port, Self.setting, timeout: 60, interval: 2) {
            $0.hasPrefix("1") && $0.contains("pkg:com.android.shell ")
        }
        XCTAssertTrue(reset.ok, "the runtime set show_ime_with_hard_keyboard to 1 again: \(reset.last)")
        // the field that has the focus: LatinIME's view shown within 20 s
        live = try imeState()
        let shownEnd = Date().addingTimeInterval(20)
        while !live.shown, Date() < shownEnd {
            Thread.sleep(forTimeInterval: 2)
            live = try imeState()
        }
        XCTAssertTrue(live.shown, "LatinIME's view shown on the focused field after the live change: \(live.fields)")
        // a fresh dialer's search field: LatinIME shows itself again
        _ = try GuestAdb.shell(port: port, "am force-stop com.android.dialer", timeout: 60)
        tapPanel(app, "guest.key.home")
        try openDialerSearch(display)
        let latinAgain = GuestAdb.poll(port: port, Self.dumpAll, timeout: 120, interval: 3) {
            Self.keyboardView(in: $0) != nil
        }
        XCTAssertNotNil(Self.keyboardView(in: latinAgain.last),
                        "LatinIME's keyboard view again: \(latinAgain.last.prefix(400))")
        XCTAssertTrue(try imeState().shown, "LatinIME's input view shown again")
        Thread.sleep(forTimeInterval: 3)
        attach(XCUIScreen.main.screenshot(), "Android keyboard again")
        XCTAssertTrue(running(app, timeout: 30), "still running")
    }

    // ---- steps ----

    /// From wherever the guest is: the launcher with the focus, a tap on its
    /// Phone icon, the dialer with the focus, a tap on its search field and
    /// a focused text field
    @MainActor
    private func openDialerSearch(_ display: XCUIElement) throws {
        let launcher = GuestAdb.poll(port: port, "dumpsys window | grep -E 'mCurrentFocus'", timeout: 180,
                                     interval: 3) { $0.contains("com.android.launcher3/") }
        XCTAssertTrue(launcher.ok, "the launcher has the focus: \(launcher.last)")
        let hotseat = GuestAdb.poll(port: port, Self.dump, timeout: 180, interval: 3) {
            GuestUITests.phoneIcon(in: $0) != nil
        }
        let icon = try XCTUnwrap(GuestUITests.phoneIcon(in: hotseat.last), "the launcher's Phone icon")
        tap(display, at: icon)
        let dialer = GuestAdb.poll(port: port, "dumpsys window | grep -E 'mCurrentFocus'", timeout: 120,
                                   interval: 3) { $0.contains("com.android.dialer/") }
        XCTAssertTrue(dialer.ok, "the dialer has the focus: \(dialer.last)")
        let screen = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            GuestUITests.searchField(in: $0) != nil || GuestUITests.focusedText($0) != nil
        }
        if GuestUITests.focusedText(screen.last) == nil {
            let search = try XCTUnwrap(GuestUITests.searchField(in: screen.last), "the dialer's search field")
            tap(display, at: search)
        }
        let focused = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            GuestUITests.focusedText($0) != nil
        }
        XCTAssertTrue(focused.ok, "a focused text field in the dialer's search")
    }

    /// The iOS keyboard's composition with the Android keyboard up
    /// (VAN_UI_PINYIN=1): the panel opened by its handles (a tap on the
    /// display collapsed it; the handles are no display), Pinyin's n, i
    /// compose; the bubble is at the display's top, below the statistics
    /// and clear of them and of LatinIME's keyboard view; the open panel is
    /// below the composition's room; nothing reached the field; the
    /// candidate 你 commits it
    @MainActor
    private func composeClearOfLatin(_ app: XCUIApplication, _ display: XCUIElement, _ view: CGRect,
                                     typed: String) throws {
        guard pinyin else {
            let note = "no composition checked: VAN_UI_PINYIN is not 1 (scripts/test.sh sets it with the Simulator's keyboard)"
            print("GuestKeyboardUITests: \(note)")
            XCTContext.runActivity(named: note) { _ in }
            return
        }
        let panel = openPanel(app)
        XCTAssertTrue(panel.exists, "the panel open before the composition")
        let keyboard = app.keyboards.firstMatch
        for k in ["n", "i"] {
            XCTAssertTrue(keyboard.keys[k].waitForExistence(timeout: 10), "the key \(k)")
            keyboard.keys[k].tap()
        }
        let bubble = app.staticTexts["guest.composition"]
        XCTAssertTrue(bubble.waitForExistence(timeout: 10),
                      "the composition over the display (scripts/test.sh makes Pinyin the Simulator's keyboard)")
        let latin = screenRect(display, of: view)
        let shown = display.frame
        XCTAssertFalse(bubble.frame.intersects(latin), "the composition \(bubble.frame) clear of LatinIME's keys \(latin)")
        XCTAssertLessThan(bubble.frame.midY, shown.midY, "the composition at the display's top: \(bubble.frame) in \(shown)")
        // the composition's room kept free: the open panel below it
        XCTAssertTrue(panel.waitForExistence(timeout: 5), "the panel still open with the composition")
        GuestStart.settle(panel)
        print("GuestKeyboardUITests: the composition \(bubble.frame), the open panel \(panel.frame)")
        XCTAssertFalse(panel.frame.intersects(bubble.frame), "the panel \(panel.frame) clear of the composition \(bubble.frame)")
        XCTAssertGreaterThanOrEqual(panel.frame.minY, bubble.frame.maxY,
                                    "the panel \(panel.frame) below the composition's room \(bubble.frame)")
        let stats = element(app, "guest.stats")
        XCTAssertTrue(stats.exists, "the statistics over the display")
        XCTAssertFalse(stats.frame.intersects(bubble.frame), "the composition \(bubble.frame) clear of the statistics \(stats.frame)")
        XCTAssertGreaterThanOrEqual(bubble.frame.minY, stats.frame.maxY, "the composition below the statistics")
        attach(XCUIScreen.main.screenshot(), "composition with the Android keyboard")
        let field = GuestAdb.poll(port: port, Self.dump, timeout: 30, interval: 2) { GuestUITests.focusedText($0) != nil }
        XCTAssertEqual(GuestUITests.focusedText(field.last)?.lowercased(), typed, "nothing committed while composing")
        let candidate = app.cells["你"].firstMatch
        XCTAssertTrue(candidate.waitForExistence(timeout: 10), "the candidate 你")
        candidate.tap()
        XCTAssertTrue(bubble.waitForNonExistence(timeout: 10), "the composition committed")
        let committed = GuestAdb.poll(port: port, Self.dump, timeout: 120, interval: 3) {
            GuestUITests.focusedText($0)?.lowercased() == typed + "你"
        }
        XCTAssertTrue(committed.ok, "the field holds \(typed)你: \(GuestUITests.focusedText(committed.last) ?? committed.last)")
    }

    /// LatinIME's state (dumpsys input_method): the manager's mInputShown
    /// (the field asked for the input method) and the input method's own
    /// mWindowVisible and mIsInputViewShown (its view shown)
    private func imeState() throws -> (asked: Bool, shown: Bool, fields: String) {
        let out = try GuestAdb.shell(port: port, "dumpsys input_method", timeout: 60)
        var manager: [String: String] = [:]
        var own: [String: String] = [:]
        var section: String?
        let field = try NSRegularExpression(pattern: "\\b(m[A-Za-z]+)=(\\S+)")
        for line in out.split(separator: "\n").map(String.init) {
            if line.hasPrefix("Input method service state for ") {
                section = String(line.dropFirst("Input method service state for ".count))
                continue
            }
            let isLatin = section?.hasPrefix(Self.latin + ".") ?? false
            guard section == nil || isLatin else { continue }
            for m in field.matches(in: line, range: NSRange(line.startIndex..., in: line)) {
                guard let k = Range(m.range(at: 1), in: line), let v = Range(m.range(at: 2), in: line) else { continue }
                if isLatin {
                    own[String(line[k])] = own[String(line[k])] ?? String(line[v])
                } else {
                    manager[String(line[k])] = manager[String(line[k])] ?? String(line[v])
                }
            }
        }
        let asked = manager["mInputShown"] == "true"
        let shown = own["mWindowVisible"] == "true" && own["mIsInputViewShown"] == "true"
        let fields = "mInputShown=\(manager["mInputShown"] ?? "?"), mWindowVisible=\(own["mWindowVisible"] ?? "?"), "
            + "mIsInputViewShown=\(own["mIsInputViewShown"] ?? "?")"
        return (asked, shown, fields)
    }

    /// LatinIME's keyboard view (its lowest one: the keys under the
    /// suggestion strip), display pixels
    static func keyboardView(in xml: String) -> CGRect? {
        let views = GuestUITests.nodes(xml).filter {
            $0["package"] == latin && $0["resource-id"] == latin + ":id/keyboard_view"
        }.compactMap { node -> CGRect? in
            let v = (node["bounds"] ?? "").split(whereSeparator: { "[],".contains($0) }).compactMap { Double($0) }
            guard v.count == 4, v[2] > v[0], v[3] > v[1] else { return nil }
            return CGRect(x: v[0], y: v[1], width: v[2] - v[0], height: v[3] - v[1])
        }
        return views.max { $0.minY < $1.minY }
    }

    // ---- the app ----

    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any)[id]
    }

    /// The panel, opened by a tap on its handles when it is collapsed
    @MainActor
    @discardableResult
    private func openPanel(_ app: XCUIApplication) -> XCUIElement {
        let panel = element(app, "guest.panel")
        if !panel.exists {
            let handle = element(app, "guest.panel.handle")
            if handle.waitForExistence(timeout: 5) { handle.tap() }
            _ = panel.waitForExistence(timeout: 5)
        }
        return panel
    }

    /// A tap on a key of the panel, opened first (openPanel); `check` looks
    /// at the key before the tap
    @MainActor
    private func tapPanel(_ app: XCUIApplication, _ id: String, check: ((XCUIElement) -> Void)? = nil) {
        openPanel(app)
        let key = element(app, id)
        XCTAssertTrue(key.waitForExistence(timeout: 5), "the panel's \(id)")
        check?(key)
        key.tap()
    }

    /// A row of the settings sheet scrolled into view (a list lays out the
    /// rows it shows): up to six swipes up on the sheet, then until the row
    /// stops moving
    @MainActor
    private func reveal(_ app: XCUIApplication, _ row: XCUIElement) {
        let sheet = app.collectionViews.firstMatch
        for _ in 0..<6 where !(row.waitForExistence(timeout: 2) && row.isHittable) {
            guard sheet.exists else { return }
            sheet.swipeUp(velocity: .slow)
        }
        GuestStart.settle(row)
    }

    /// A switch row of the settings sheet turned on or off (a tap on its
    /// switch at the row's trailing end, again while a tap did not turn it,
    /// up to three): whether it is so
    @MainActor
    private static func turn(_ row: XCUIElement, on: Bool) -> Bool {
        let want = on ? "1" : "0"
        for _ in 0..<3 {
            if (row.value as? String) == want { return true }
            row.coordinate(withNormalizedOffset: CGVector(dx: 0.92, dy: 0.5)).tap()
            if wait(timeout: 5, { (row.value as? String) == want }) { return true }
        }
        return (row.value as? String) == want
    }

    @MainActor
    private static func wait(timeout: TimeInterval, interval: TimeInterval = 0.5, _ done: () -> Bool) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while !done() {
            if Date() >= end { return false }
            RunLoop.current.run(until: Date().addingTimeInterval(interval))
        }
        return true
    }

    /// Waits until the guest runs (the panel's Back key enabled)
    @MainActor
    private func running(_ app: XCUIApplication, timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while Date() < end {
            let panel = element(app, "guest.panel")
            if !panel.exists {
                let handle = element(app, "guest.panel.handle")
                if handle.exists { handle.tap() }
            }
            let back = element(app, "guest.key.back")
            if back.exists && back.isEnabled { return true }
            RunLoop.current.run(until: Date().addingTimeInterval(3))
        }
        return false
    }

    /// A tap at a guest pixel of the display
    @MainActor
    private func tap(_ display: XCUIElement, at p: CGPoint) {
        let s = screenPoint(display, of: p)
        let frame = display.frame
        display.coordinate(withNormalizedOffset: .zero).withOffset(CGVector(dx: s.x - frame.minX, dy: s.y - frame.minY))
            .tap()
    }

    /// The screen point of a guest pixel of the display (aspect-fit in the
    /// element, which is where the display is drawn)
    @MainActor
    private func screenPoint(_ display: XCUIElement, of p: CGPoint) -> CGPoint {
        let frame = display.frame
        let scale = min(frame.width / guestSize.width, frame.height / guestSize.height)
        let shown = CGSize(width: guestSize.width * scale, height: guestSize.height * scale)
        return CGPoint(x: frame.minX + (frame.width - shown.width) / 2 + p.x * scale,
                       y: frame.minY + (frame.height - shown.height) / 2 + p.y * scale)
    }

    /// The screen rectangle of guest pixels of the display
    @MainActor
    private func screenRect(_ display: XCUIElement, of r: CGRect) -> CGRect {
        let a = screenPoint(display, of: r.origin)
        let b = screenPoint(display, of: CGPoint(x: r.maxX, y: r.maxY))
        return CGRect(x: a.x, y: a.y, width: b.x - a.x, height: b.y - a.y)
    }

    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}
