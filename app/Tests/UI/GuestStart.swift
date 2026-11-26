// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's start as a user makes it (the Device tab, then Start), with
// the system's permission prompts the start may show before the boot
// (README.md, Host bridges: the camera, the microphone, the location the
// instance's switches allow, and Motion & Fitness for a device's
// barometer) answered with Allow or OK (in English or in Simplified
// Chinese, the device's language). scripts/test.sh grants them in the
// Simulator beforehand (simctl privacy; it has no barometer), so none
// shows there; on an iPhone the first start asks. The guest screen's
// elements are found by identifier (the app is localized), the states
// before the boot too (the state shown over the display,
// guest.state.<GuestStatus.id>, which a start must show once). The Device
// features card's Keyboard row (README.md, Keyboard) is found on the
// Device tab's page scrolled until it is clear of the floating bar, its
// choices by their order (iOS, then Android), each tapped once the page
// stopped scrolling and again while a tap did not select it. Shared by
// the guest's UI tests.
import Foundation
import XCTest

enum GuestStart {
    /// The guest's states before the boot (the identifiers of the state
    /// shown over the display: guest.state.<GuestStatus.id>)
    static let beforeBoot = ["guest.state.preparing", "guest.state.settlingPeripherals"]
    /// Every state shown over the display until the guest's first frame
    static let shownStates = beforeBoot + ["guest.state.loadingKernel", "guest.state.booting"]

    /// A permission prompt's button that allows, in the languages of the
    /// devices the tests run on (English; Simplified Chinese: the prompts
    /// are in the device's language), the most permissive first
    static let allowButtons = ["Allow While Using App", "Allow", "OK", "使用App时允许", "使用 App 时允许", "允许", "好"]

    /// Taps Start on the Device tab (the third) and returns the guest
    /// screen (`guest.screen`) once the start is past the permission
    /// prompts, which it allows
    @MainActor
    static func start(_ app: XCUIApplication) -> XCUIElement {
        let deviceTab = app.tabBars.buttons.element(boundBy: 2)
        XCTAssertTrue(deviceTab.waitForExistence(timeout: 60), "the Device tab")
        deviceTab.tap()
        let start = app.buttons["device.start"]
        XCTAssertTrue(start.waitForExistence(timeout: 30), "Start")
        let enabled = XCTNSPredicateExpectation(predicate: NSPredicate(format: "isEnabled == true"), object: start)
        XCTAssertEqual(XCTWaiter.wait(for: [enabled], timeout: 30), .completed, "Start enabled")
        start.tap()
        let screen = element(app, "guest.screen")
        XCTAssertTrue(screen.waitForExistence(timeout: 60), "the guest screen")
        allowPrompts(app, timeout: 600)
        return screen
    }

    /// Allows the system's permission prompts until the start is past them
    /// (a state of the start seen over the display, then no state before
    /// the boot; up to `timeout`). A state over the display that is none of
    /// shownStates, none seen at all (identifiers the app no longer sets) or
    /// the start's failure fails the test. Reads only, no touch on the app:
    /// XCTest's own handler of an interrupting prompt would deny it.
    @MainActor
    static func allowPrompts(_ app: XCUIApplication, timeout: TimeInterval) {
        let springboard = XCUIApplication(bundleIdentifier: "com.apple.springboard")
        let state = app.staticTexts.matching(NSPredicate(format: "identifier IN %@", beforeBoot)).firstMatch
        let shown = app.staticTexts.matching(NSPredicate(format: "identifier BEGINSWITH %@", "guest.state.")).firstMatch
        let failed = element(app, "guest.error")
        var seen = false
        let end = Date().addingTimeInterval(timeout)
        while Date() < end {
            let alert = springboard.alerts.firstMatch
            if alert.exists {
                if let allow = allowButtons.map({ alert.buttons[$0] }).first(where: \.exists) {
                    allow.tap()
                }
                Thread.sleep(forTimeInterval: 1)
                continue
            }
            if failed.exists {
                XCTFail("the start failed: \(failed.label)")
                return
            }
            if !seen, shown.exists {
                let id = shown.identifier
                XCTAssertTrue(shownStates.contains(id), "a state of the start over the display: \(id)")
                seen = true
            }
            if seen, !state.exists { return }
            Thread.sleep(forTimeInterval: 0.5)
        }
        XCTAssertTrue(seen, "a state of the start (\(shownStates.joined(separator: ", "))) over the display")
    }

    /// The guest runs: the panel's Back key is enabled (the panel opened
    /// from its handles when it is collapsed)
    @MainActor
    static func runs(_ app: XCUIApplication) -> Bool {
        let panel = element(app, "guest.panel")
        if !panel.exists {
            let handle = element(app, "guest.panel.handle")
            if handle.waitForExistence(timeout: 5) { handle.tap() }
            _ = panel.waitForExistence(timeout: 5)
        }
        let back = element(app, "guest.key.back")
        return back.exists && back.isEnabled
    }

    /// Waits until the guest runs, up to `timeout` seconds
    @MainActor
    static func running(_ app: XCUIApplication, timeout: TimeInterval) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while !runs(app) {
            if Date() >= end { return false }
            RunLoop.current.run(until: Date().addingTimeInterval(3))
        }
        return true
    }

    /// An element by its identifier, of any type
    @MainActor
    static func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any)[id]
    }

    // ---- the keyboard ----

    /// The Keyboard pickers' choices (GuestKeyboardChoice.allCases' order)
    static let iosKeyboard = 0
    static let androidKeyboard = 1

    /// The Device features card's Keyboard row (`device.keyboard`) on the
    /// Device tab (the third), its page scrolled until the row is clear of
    /// the floating bar (a tap under the bar lands on Start), its two
    /// choices named iOS and Android
    @MainActor
    static func keyboardRow(_ app: XCUIApplication) -> XCUIElement {
        let deviceTab = app.tabBars.buttons.element(boundBy: 2)
        XCTAssertTrue(deviceTab.waitForExistence(timeout: 60), "the Device tab")
        deviceTab.tap()
        XCTAssertTrue(app.buttons["device.start"].waitForExistence(timeout: 30), "the Device tab's Start")
        let picker = app.segmentedControls["device.keyboard"]
        let bar = app.buttons.matching(NSPredicate(format: "identifier IN {'device.start', 'device.show'}")).firstMatch
        func clear() -> Bool {
            guard picker.exists, picker.isHittable else { return false }
            return !bar.exists || picker.frame.maxY <= bar.frame.minY - 4
        }
        for _ in 0..<20 where !clear() {
            app.swipeUp(velocity: .slow)
        }
        settle(picker)
        XCTAssertTrue(clear(), "the Device features card's Keyboard above the floating bar")
        XCTAssertTrue(picker.buttons.element(boundBy: iosKeyboard).label.contains("iOS"), "the first choice: the iOS keyboard")
        XCTAssertTrue(picker.buttons.element(boundBy: androidKeyboard).label.contains("Android"),
                      "the second choice: the Android keyboard")
        return picker
    }

    /// A segmented control's choice at `index` selected: a tap on it, again
    /// while a tap did not select it (a tap on a page that still moves only
    /// stops it), up to three; whether it is so
    @MainActor
    static func choose(_ picker: XCUIElement, _ index: Int) -> Bool {
        let choice = picker.buttons.element(boundBy: index)
        guard choice.waitForExistence(timeout: 20) else { return false }
        for _ in 0..<3 {
            if choice.isSelected { return true }
            settle(picker)
            choice.tap()
            let end = Date().addingTimeInterval(5)
            while !choice.isSelected, Date() < end {
                RunLoop.current.run(until: Date().addingTimeInterval(0.5))
            }
            if choice.isSelected { return true }
        }
        return choice.isSelected
    }

    /// Waits (up to 3 s) until `e` stops moving: a swipe's scroll goes on
    /// after it, and a tap on a page still moving only stops it
    @MainActor
    static func settle(_ e: XCUIElement) {
        var last = e.exists ? e.frame : .null
        let end = Date().addingTimeInterval(3)
        while Date() < end {
            Thread.sleep(forTimeInterval: 0.25)
            let now = e.exists ? e.frame : .null
            if now == last { return }
            last = now
        }
    }
}
