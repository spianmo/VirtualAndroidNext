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
// elements are found by identifier (the app is localized); the states
// before the boot by the guest's state details shown over the display,
// which stay English (GuestSession.detail). Shared by the guest's UI
// tests.
import Foundation
import XCTest

enum GuestStart {
    /// The guest's states before the boot (GuestSession.detail)
    static let beforeBoot = ["Preparing the instance", "Settling the host's peripherals"]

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
    /// (no state before the boot over the display; up to `timeout`). Reads
    /// only, no touch on the app: XCTest's own handler of an interrupting
    /// prompt would deny it.
    @MainActor
    static func allowPrompts(_ app: XCUIApplication, timeout: TimeInterval) {
        let springboard = XCUIApplication(bundleIdentifier: "com.apple.springboard")
        let state = app.staticTexts.matching(NSPredicate(format: "label IN %@", beforeBoot)).firstMatch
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
            if !state.exists { return }
            Thread.sleep(forTimeInterval: 0.5)
        }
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
}
