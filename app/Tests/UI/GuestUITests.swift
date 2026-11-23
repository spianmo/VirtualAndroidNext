// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest on an iPhone (README.md, The guest on the iPhone): skipped
// unless the test runner's environment has VAN_UI_GUEST=1 (xcodebuild
// TEST_RUNNER_VAN_UI_GUEST=1; app/scripts/device-ui-test.sh), which needs
// the device build with the guest's frameworks and the image pushed into
// the app's store (app/scripts/push-image.sh). As a user starts it: the
// Device tab, then Start; Android boots in the app, the launcher is drawn
// (a device screenshot is attached), and a real tap on the launcher's
// Phone icon in the display goes through UIKit's touches to the guest (a
// screenshot after it is attached; the activity it starts is in the
// guest's logcat). Each wait is bounded.
import XCTest

final class GuestUITests: XCTestCase {
    /// The display's guest pixels (the default display, 720 x 1280)
    private static let guestSize = CGSize(width: 720, height: 1280)
    /// The stock launcher's Phone icon in the hotseat at 720 x 1280, 320 dpi
    private static let phoneIcon = CGPoint(x: 102, y: 1018)

    override func setUpWithError() throws {
        continueAfterFailure = false
        guard ProcessInfo.processInfo.environment["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest on an iPhone")
        }
    }

    @MainActor
    func testBootShowsTheLauncherAndATapOpensPhone() throws {
        let app = XCUIApplication()
        // (Debug builds only; Release ignores them)
        var arguments = ["-VANReadbackPeriod", "10"]
        if let port = ProcessInfo.processInfo.environment["VAN_UI_ADB_PORT"] {
            arguments += ["-VANAdbPort", port]
        }
        app.launchArguments = arguments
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
        // the launcher settles after the boot completed
        Thread.sleep(forTimeInterval: 30)
        attach(XCUIScreen.main.screenshot(), "launcher")

        let display = app.descendants(matching: .any)["guest.display"]
        XCTAssertTrue(display.exists, "the display")
        let frame = display.frame
        let scale = min(frame.width / Self.guestSize.width, frame.height / Self.guestSize.height)
        let shown = CGSize(width: Self.guestSize.width * scale, height: Self.guestSize.height * scale)
        let x = (frame.width - shown.width) / 2 + Self.phoneIcon.x * scale
        let y = (frame.height - shown.height) / 2 + Self.phoneIcon.y * scale
        display.coordinate(withNormalizedOffset: .zero).withOffset(CGVector(dx: x, dy: y)).tap()
        Thread.sleep(forTimeInterval: 20)
        attach(XCUIScreen.main.screenshot(), "after the tap on Phone")
        XCTAssertEqual(state.label, "Running")
    }

    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}
