// SPDX-License-Identifier: GPL-2.0-or-later
//
// Launches the app on the synthetic SDK repository of images/fixtures
// (bundled with this test target, read through a file:// repository URL;
// on an iPhone, whose app cannot read the runner's bundle, the copy that
// scripts/device-ui-test.sh put below the app's temporary directory,
// VAN_UI_REPOSITORY; no network) with a fresh data directory.
import XCTest

final class LibraryUITests: XCTestCase {
    override func setUp() {
        continueAfterFailure = false
    }

    @MainActor
    private func launch() throws -> XCUIApplication {
        // the repository: VAN_UI_REPOSITORY, the directory below the app's
        // temporary directory where scripts/device-ui-test.sh put it (on an
        // iPhone the app cannot read this bundle), else this bundle's
        let repository: String
        if let relative = ProcessInfo.processInfo.environment["VAN_UI_REPOSITORY"], !relative.isEmpty {
            repository = relative
        } else {
            let bundle = Bundle(for: LibraryUITests.self)
            repository = try XCTUnwrap(bundle.url(forResource: "repository", withExtension: nil)).absoluteString
        }
        let app = XCUIApplication()
        app.launchArguments = [
            "-VANRepositoryURL", repository,
            // Relative: below the app's temporary directory, a fresh state.
            "-VANDataRoot", "uitest-\(UUID().uuidString)",
        ]
        app.launch()
        return app
    }

    @MainActor
    func testAndroid17IsPreselectedAndTheLicenceIsShownBeforeDownload() throws {
        let app = try launch()
        let title = app.staticTexts["selectedImage.title"]
        XCTAssertTrue(title.waitForExistence(timeout: 30), "the selected image card")
        XCTAssertEqual(title.label, "Android 17 · API 37.0")
        XCTAssertEqual(app.staticTexts["selectedImage.tag"].label, "default")
        XCTAssertTrue(app.staticTexts["selectedImage.default"].exists, "marked as the default")

        let download = app.buttons["selectedImage.download"]
        XCTAssertTrue(download.waitForExistence(timeout: 10))
        download.tap()

        let text = app.staticTexts["license.text"]
        XCTAssertTrue(text.waitForExistence(timeout: 10), "the licence sheet")
        XCTAssertTrue(text.label.contains("Synthetic SDK licence text"), text.label)
        XCTAssertEqual(app.staticTexts["license.id"].label, "Licence: android-sdk-license")
        XCTAssertFalse(app.descendants(matching: .any)["license.warning"].exists,
                       "the plain SDK licence has no ARM warning")
        XCTAssertTrue(app.buttons["license.accept"].isEnabled)

        app.buttons["license.decline"].tap()
        XCTAssertTrue(text.waitForNonExistence(timeout: 10), "declining closes the sheet")
        XCTAssertTrue(download.exists, "nothing was downloaded")
    }

    @MainActor
    func testRestrictedLicenceCarriesAWarning() throws {
        let app = try launch()
        XCTAssertTrue(app.staticTexts["selectedImage.title"].waitForExistence(timeout: 30))
        let row = app.buttons["catalogRow.system-images;android-37.0;google_apis;arm64-v8a"]
        for _ in 0..<8 where !(row.exists && row.isHittable) {
            app.swipeUp()
        }
        XCTAssertTrue(row.isHittable, "the API 37.0 google_apis row")
        row.tap()
        let download = app.buttons["detail.download"]
        XCTAssertTrue(download.waitForExistence(timeout: 10))
        download.tap()
        XCTAssertTrue(app.staticTexts["license.text"].waitForExistence(timeout: 10))
        XCTAssertEqual(app.staticTexts["license.id"].label, "Licence: android-sdk-arm-dbt-license")
        XCTAssertTrue(app.descendants(matching: .any)["license.warning"].exists, "the arm-dbt warning")
        app.buttons["license.decline"].tap()
    }

    /// The Device tab of a fresh data root: no image, Start disabled; a
    /// build without the guest's frameworks says so, one with them
    /// (VAN_UI_EXPECT_GUEST=1 in the runner's environment) does not
    @MainActor
    func testDeviceScreenCannotStartWithoutAnImage() throws {
        let app = try launch()
        XCTAssertTrue(app.staticTexts["selectedImage.title"].waitForExistence(timeout: 30))
        app.tabBars.buttons["Device"].tap()
        XCTAssertTrue(app.descendants(matching: .any)["device.noImage"].waitForExistence(timeout: 10), "no image")
        let unavailable = app.descendants(matching: .any)["device.engineUnavailable"]
        if ProcessInfo.processInfo.environment["VAN_UI_EXPECT_GUEST"] == "1" {
            XCTAssertFalse(unavailable.exists, "a build with the guest's frameworks")
            XCTAssertTrue(app.staticTexts["device.guestState"].exists, "the guest's state")
        } else {
            XCTAssertTrue(unavailable.exists, "a build without the guest's frameworks says so")
        }
        XCTAssertFalse(app.buttons["device.start"].isEnabled)
    }
}
