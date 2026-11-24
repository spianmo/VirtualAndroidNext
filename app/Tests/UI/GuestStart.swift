// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's start as a user makes it (the Device tab, then Start), with
// the system's permission prompts the start may show before the boot
// (README.md, Host bridges: the camera, the microphone, the location the
// instance's switches allow) answered with Allow (in English or in
// Simplified Chinese, the device's language). scripts/test.sh grants
// them in the Simulator beforehand (simctl privacy), so none shows there;
// on an iPhone the first start asks. Shared by the guest's UI tests.
import Foundation
import XCTest

enum GuestStart {
    /// The states before the boot (GuestSession)
    static let beforeBoot: Set<String> = ["Preparing the instance", "Settling the host's peripherals"]

    /// A permission prompt's button that allows, in the languages of the
    /// devices the tests run on (English; Simplified Chinese: the prompts
    /// are in the device's language), the most permissive first
    static let allowButtons = ["Allow While Using App", "Allow", "OK", "使用App时允许", "使用 App 时允许", "允许", "好"]

    /// Taps Start on the Device tab and returns the guest screen's state
    /// (the boot under way), the prompts allowed
    @MainActor
    static func start(_ app: XCUIApplication) -> XCUIElement {
        // the third tab, whatever the device's language calls it
        let deviceTab = app.tabBars.buttons.element(boundBy: 2)
        XCTAssertTrue(deviceTab.waitForExistence(timeout: 60), "the Device tab")
        deviceTab.tap()
        let start = app.buttons["device.start"]
        XCTAssertTrue(start.waitForExistence(timeout: 30), "Start")
        let enabled = XCTNSPredicateExpectation(predicate: NSPredicate(format: "isEnabled == true"), object: start)
        XCTAssertEqual(XCTWaiter.wait(for: [enabled], timeout: 30), .completed, "Start enabled")
        start.tap()
        let state = app.staticTexts["guest.state"]
        XCTAssertTrue(state.waitForExistence(timeout: 60), "the guest screen")
        allowPrompts(app, state: state, timeout: 600)
        return state
    }

    /// Allows the system's permission prompts until the start is past them
    /// (up to `timeout`)
    @MainActor
    static func allowPrompts(_ app: XCUIApplication, state: XCUIElement, timeout: TimeInterval) {
        let springboard = XCUIApplication(bundleIdentifier: "com.apple.springboard")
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
            if !state.exists || !beforeBoot.contains(state.label) { return }
            Thread.sleep(forTimeInterval: 0.5)
        }
    }
}
