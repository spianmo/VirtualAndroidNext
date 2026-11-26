// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab (the app's home) in English and in Simplified Chinese
// (-AppleLanguages, -AppleLocale), found by accessibility identifiers, with
// a few labels of each language checked (Language.labels, as the catalog
// has them): without an image Start is disabled and the empty state points
// to the Images tab, on the Installed tab too; with the image
// scripts/test.sh put into the app's store (VAN_UI_GUEST_IMAGE, the
// runner's VAN_UI_GUEST=1; skipped otherwise) the rows are there, the
// System sheet's sliders change its values, Save keeps them and Cancel
// does not, the Resolution sheet chooses another display, the Device
// features card has its eleven switches in order (camera first,
// Notifications to iPhone last), its Keyboard row (its two choices) and
// the four features without one (the card under it), a switch keeps its
// value over a relaunch, a reset location permission gives its row
// "iOS asks at the next start" (the location permission is left undecided:
// test.sh grants it again before the guest's tests), the Backup switch
// turns, Erase asks first and Cancel keeps the data. The app opens on the
// Device tab within seconds also when the repository does not answer (the
// tab does not wait for the catalog). The device's vCPUs, display,
// microphone and backup switches are put back as they were, also when a
// step fails (a teardown block; GuestUITests boots the same device). Every
// screen and sheet is attached as a screenshot, in light and dark (the
// app's -VANAppearance: the device's appearance is not changed) and at an
// accessibility text size.
import XCTest

final class HomeUITests: XCTestCase {
    enum Language: String, CaseIterable, Sendable {
        case english = "en"
        case chinese = "zh-Hans"

        var arguments: [String] {
            switch self {
            case .english: ["-AppleLanguages", "(en)", "-AppleLocale", "en_US"]
            case .chinese: ["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"]
            }
        }

        /// Labels of the Device tab and its sheets, as Localizable.xcstrings
        /// has them
        var labels: Labels {
            switch self {
            case .english:
                Labels(deviceTab: "Device", start: "Start", virtualMachine: "Virtual machine", save: "Save",
                       cancel: "Cancel", eraseTitle: "Erase this device?", openImages: "Open Images",
                       deviceFeatures: "Device features", asked: "iOS asks at the next start",
                       iosKeyboard: "iOS keyboard", androidKeyboard: "Android keyboard")
            case .chinese:
                Labels(deviceTab: "设备", start: "启动", virtualMachine: "虚拟机", save: "保存",
                       cancel: "取消", eraseTitle: "要抹掉此设备吗？", openImages: "打开“镜像”",
                       deviceFeatures: "设备功能", asked: "下次启动时 iOS 会询问",
                       iosKeyboard: "iOS 键盘", androidKeyboard: "Android 键盘")
            }
        }
    }

    struct Labels: Sendable {
        var deviceTab, start, virtualMachine, save, cancel, eraseTitle, openImages, deviceFeatures, asked: String
        var iosKeyboard, androidKeyboard: String
    }

    /// What testDeviceTab changes and puts back
    struct DeviceState: Sendable {
        /// The System sheet's vCPU value, and whether it is the default
        var vcpus: String
        var vcpusDefault: Bool
        /// The Resolution sheet's selected row ("resolution.<skin>") and the
        /// Device tab's Resolution row
        var resolutionRow: String
        var resolution: String
        /// The Backup switch's value
        var backup: String?
        /// The Device features card's microphone switch's value
        var microphone: String?
    }

    override func setUp() {
        continueAfterFailure = false
    }

    private var hasImage: Bool { ProcessInfo.processInfo.environment["VAN_UI_GUEST"] == "1" }

    /// The app in `language`: with a fresh data root (no image), or on the
    /// app's own data (the store test.sh put the image into); the
    /// repository is the bundled synthetic one (no network) unless
    /// `repository` names one; the opening tab is selected within
    /// `openWithin` seconds
    @MainActor
    private static func launch(_ language: Language, fresh: Bool, extra: [String] = [], repository named: String? = nil,
                               openWithin: TimeInterval = 30) throws -> XCUIApplication {
        let bundle = Bundle(for: HomeUITests.self)
        let repository: String
        if let named {
            repository = named
        } else if let relative = ProcessInfo.processInfo.environment["VAN_UI_REPOSITORY"], !relative.isEmpty {
            repository = relative
        } else {
            repository = try XCTUnwrap(bundle.url(forResource: "repository", withExtension: nil)).absoluteString
        }
        let app = XCUIApplication()
        app.launchArguments = language.arguments + ["-VANRepositoryURL", repository]
        if fresh {
            app.launchArguments += ["-VANDataRoot", "uitest-\(UUID().uuidString)"]
        }
        app.launchArguments += extra
        app.launch()
        let tab = app.tabBars.buttons.element(boundBy: 2)
        XCTAssertTrue(tab.waitForExistence(timeout: 60), "the tab bar")
        XCTAssertEqual(app.tabBars.buttons.count, 4, "four tabs")
        // the app opens on the Device tab once an image is installed, else
        // on Images
        let installed = !fresh && ProcessInfo.processInfo.environment["VAN_UI_GUEST"] == "1"
        let home = app.tabBars.buttons.element(boundBy: installed ? 2 : 0)
        let opened = XCTNSPredicateExpectation(predicate: NSPredicate(format: "isSelected == 1"), object: home)
        XCTAssertEqual(XCTWaiter.wait(for: [opened], timeout: openWithin), .completed,
                       installed ? "opened on the Device tab" : "opened on the Images tab")
        XCTAssertEqual(tab.label, language.labels.deviceTab, "the Device tab in \(language.rawValue)")
        tab.tap()
        return app
    }

    @MainActor
    private static func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any)[id].firstMatch
    }

    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        Self.element(app, id)
    }

    @MainActor
    private func shot(_ name: String, _ language: Language, dark: Bool = false) {
        let a = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        a.name = "home \(language.rawValue) \(dark ? "dark" : "light") \(name)"
        a.lifetime = .keepAlways
        add(a)
    }

    /// Taps a tick slider at a fraction of its width, in its 44 pt track
    @MainActor
    private static func tapSlider(_ slider: XCUIElement, at fraction: CGFloat) {
        let y = min(0.5, 22 / max(slider.frame.height, 1))
        slider.coordinate(withNormalizedOffset: CGVector(dx: fraction, dy: y)).tap()
    }

    /// Taps tick `index` of `count` (TickSlider: 14 pt from each end)
    @MainActor
    private static func tapTick(_ slider: XCUIElement, _ index: Int, of count: Int) {
        let w = max(slider.frame.width, 1)
        let x = count > 1 ? 14 + CGFloat(index) * (w - 28) / CGFloat(count - 1) : w / 2
        tapSlider(slider, at: x / w)
    }

    /// Scrolls until `e` is on screen and clear of the Device tab's
    /// floating bar (a tap on a row under the bar lands on Start, which
    /// isHittable does not tell)
    @MainActor
    private static func reveal(_ app: XCUIApplication, _ e: XCUIElement) {
        let bar = app.buttons.matching(NSPredicate(format: "identifier IN {'device.start', 'device.show'}")).firstMatch
        func clear() -> Bool {
            guard e.exists, e.isHittable else { return false }
            return !bar.exists || e.frame.maxY <= bar.frame.minY - 4
        }
        // the page is long, at accessibility text sizes several screens
        for _ in 0..<30 where !clear() {
            app.swipeUp(velocity: .slow)
        }
        settle(e)
        XCTAssertTrue(clear(), "on screen above the floating bar: \(e)")
    }

    /// Waits (up to 3 s) until `e` stops moving: a swipe's scroll goes on
    /// after it, and a tap on a list still moving only stops it
    @MainActor
    private static func settle(_ e: XCUIElement) {
        var last = e.exists ? e.frame : .null
        let end = Date().addingTimeInterval(3)
        while Date() < end {
            Thread.sleep(forTimeInterval: 0.25)
            let now = e.exists ? e.frame : .null
            if now == last { return }
            last = now
        }
    }

    @MainActor
    private func scrollTo(_ app: XCUIApplication, _ e: XCUIElement) {
        Self.reveal(app, e)
    }

    /// Scrolls back up until `e` (a row near the top) is on screen: the
    /// page is long, longer still at accessibility text sizes
    @MainActor
    private static func revealUp(_ app: XCUIApplication, _ e: XCUIElement) {
        for _ in 0..<30 where !(e.exists && e.isHittable) {
            app.swipeDown()
        }
        settle(e)
        XCTAssertTrue(e.exists && e.isHittable, "on screen again: \(e)")
    }

    /// The first number in a label ("4 vCPUs", "4 个 vCPU")
    private static func number(_ label: String) -> Int? {
        Int(label.split(whereSeparator: { !$0.isNumber }).first ?? "")
    }

    // MARK: Without an image

    @MainActor
    func testWithoutAnImageStartIsDisabled() throws {
        for language in Language.allCases {
            let app = try Self.launch(language, fresh: true)
            XCTAssertTrue(element(app, "device.noImage").waitForExistence(timeout: 20), "no image")
            let open = element(app, "device.openImages")
            XCTAssertTrue(open.exists, "the way to the Images tab")
            XCTAssertEqual(open.label, language.labels.openImages)
            let start = app.buttons["device.start"]
            XCTAssertTrue(start.exists)
            XCTAssertFalse(start.isEnabled, "nothing to start")
            XCTAssertEqual(start.label, language.labels.start)
            XCTAssertFalse(element(app, "device.startReason").exists, "the card says why, not Start again")
            let unavailable = element(app, "device.engineUnavailable")
            if ProcessInfo.processInfo.environment["VAN_UI_EXPECT_GUEST"] == "1" {
                XCTAssertFalse(unavailable.exists, "a build with the guest's frameworks")
            } else {
                XCTAssertTrue(unavailable.exists, "a build without them says so")
            }
            shot("device without an image", language)
            // the Installed tab's empty state is the same card
            app.tabBars.buttons.element(boundBy: 1).tap()
            XCTAssertTrue(element(app, "installed.empty").waitForExistence(timeout: 10), "Installed: empty")
            shot("installed without an image", language)
            element(app, "installed.openImages").tap()
            XCTAssertTrue(app.staticTexts["selectedImage.title"].waitForExistence(timeout: 30), "the Images tab")
            app.terminate()
        }
    }

    // MARK: With the image

    @MainActor
    func testDeviceTab() throws {
        guard hasImage else {
            throw XCTSkip("no image in the app's store (test.sh with VAN_UI_GUEST_IMAGE)")
        }
        // the Device tab at once, while a repository that does not answer
        // still holds the catalog's fetch (its requests time out after
        // 20 s); then what the test changes, as it was: put back after the
        // last step, or after a failed one
        let silent = try SilentListener()
        let app = try Self.launch(.english, fresh: false, repository: silent.url, openWithin: 8)
        let original = try Self.state(app)
        app.terminate()
        addTeardownBlock { @MainActor in
            try Self.restore(original)
        }
        for language in Language.allCases {
            try deviceTab(language)
        }
        try askedAtTheNextStart()
    }

    /// The location permission reset (undecided): the location row says
    /// iOS asks at the next start, in both languages
    @MainActor
    private func askedAtTheNextStart() throws {
        XCUIApplication().resetAuthorizationStatus(for: .location)
        for language in Language.allCases {
            let app = try Self.launch(language, fresh: false)
            let location = app.switches["device.peripheral.location"]
            Self.reveal(app, location)
            XCTAssertEqual(location.value as? String, "1", "the location switch on")
            let state = element(app, "device.peripheral.location.state")
            Self.reveal(app, state)
            let asked = app.staticTexts.matching(NSPredicate(format: "label CONTAINS %@", language.labels.asked))
            XCTAssertTrue(asked.firstMatch.exists, "the location row: \(language.labels.asked)")
            XCTAssertFalse(element(app, "device.peripheral.camera.state").exists, "the Simulator's camera needs none")
            shot("device features location undecided", language)
            app.terminate()
        }
    }

    /// The device's state from the Device tab and its sheets
    @MainActor
    private static func state(_ app: XCUIApplication) throws -> DeviceState {
        let summary = element(app, "device.systemSummary")
        XCTAssertTrue(summary.waitForExistence(timeout: 30), "CPU and memory")
        let resolution = element(app, "device.resolution")
        element(app, "device.editSystem").tap()
        let vcpuValue = element(app, "system.vcpus.value")
        XCTAssertTrue(vcpuValue.waitForExistence(timeout: 10), "the System sheet")
        let vcpus = vcpuValue.label
        let isDefault = !app.buttons["system.vcpus.default"].exists
        app.buttons["system.cancel"].tap()
        XCTAssertTrue(vcpuValue.waitForNonExistence(timeout: 10))
        element(app, "device.changeResolution").tap()
        let selected = app.buttons.matching(NSPredicate(format: "identifier BEGINSWITH 'resolution.' AND isSelected == 1"))
            .firstMatch
        XCTAssertTrue(selected.waitForExistence(timeout: 10), "the Resolution sheet's selected row")
        let row = selected.identifier
        app.buttons["resolution.cancel"].tap()
        XCTAssertTrue(selected.waitForNonExistence(timeout: 10))
        let microphone = app.switches["device.peripheral.microphone"]
        reveal(app, microphone)
        let microphoneOn = microphone.value as? String
        let backup = app.switches["device.backup"]
        reveal(app, backup)
        let state = DeviceState(vcpus: vcpus, vcpusDefault: isDefault, resolutionRow: row,
                                resolution: resolution.label, backup: backup.value as? String,
                                microphone: microphoneOn)
        revealUp(app, element(app, "device.editSystem"))
        return state
    }

    /// Turns a row's switch at its trailing end (a tap on the row's middle
    /// lands on its title)
    @MainActor
    private static func turn(_ toggle: XCUIElement) {
        toggle.coordinate(withNormalizedOffset: CGVector(dx: 0.95, dy: 0.5)).tap()
    }

    /// Puts the device's vCPUs, display and backup switch back as `original`
    /// has them; a relaunch in English first (after a failed step the app
    /// may show anything)
    @MainActor
    private static func restore(_ original: DeviceState) throws {
        XCUIApplication().terminate()
        let app = try launch(.english, fresh: false)
        let now = try state(app)
        if now.vcpus != original.vcpus || now.vcpusDefault != original.vcpusDefault {
            element(app, "device.editSystem").tap()
            let slider = element(app, "system.vcpus")
            XCTAssertTrue(slider.waitForExistence(timeout: 10))
            if original.vcpusDefault {
                app.buttons["system.vcpus.default"].tap()
            } else {
                // the range is 1...the last tick's value
                tapSlider(slider, at: 0.99)
                let count = number(element(app, "system.vcpus.value").label) ?? 1
                let want = try XCTUnwrap(number(original.vcpus))
                tapTick(slider, want - 1, of: count)
            }
            XCTAssertEqual(element(app, "system.vcpus.value").label, original.vcpus, "the vCPUs back")
            if app.buttons["system.save"].isEnabled {
                app.buttons["system.save"].tap()
            } else {
                app.buttons["system.cancel"].tap()
            }
            XCTAssertTrue(slider.waitForNonExistence(timeout: 10))
        }
        if now.resolutionRow != original.resolutionRow {
            element(app, "device.changeResolution").tap()
            let row = app.buttons[original.resolutionRow]
            XCTAssertTrue(row.waitForExistence(timeout: 10), original.resolutionRow)
            row.tap()
            app.buttons["resolution.save"].tap()
            XCTAssertTrue(row.waitForNonExistence(timeout: 10))
        }
        XCTAssertEqual(element(app, "device.resolution").label, original.resolution, "the display back")
        let microphone = app.switches["device.peripheral.microphone"]
        reveal(app, microphone)
        if microphone.value as? String != original.microphone {
            turn(microphone)
        }
        XCTAssertEqual(microphone.value as? String, original.microphone, "the microphone switch back")
        let backup = app.switches["device.backup"]
        reveal(app, backup)
        if backup.value as? String != original.backup {
            turn(backup)
        }
        XCTAssertEqual(backup.value as? String, original.backup, "the backup switch back")
        app.terminate()
    }

    @MainActor
    private func deviceTab(_ language: Language) throws {
        let labels = language.labels
        let app = try Self.launch(language, fresh: false)
        let summary = element(app, "device.systemSummary")
        XCTAssertTrue(summary.waitForExistence(timeout: 30), "CPU and memory")
        for id in ["device.image", "device.guestState", "device.editSystem", "device.resolution",
                   "device.changeResolution", "device.storage", "device.details", "device.backup", "device.erase"] {
            XCTAssertTrue(element(app, id).exists, id)
        }
        let start = app.buttons["device.start"]
        XCTAssertTrue(start.isEnabled, "the image can start")
        XCTAssertEqual(start.label, labels.start)
        XCTAssertTrue(app.staticTexts[labels.virtualMachine].exists, "the Virtual machine header")
        XCTAssertFalse(element(app, "device.startReason").exists)
        let before = summary.label
        shot("device", language)

        // System: Cancel keeps the values
        element(app, "device.editSystem").tap()
        let vcpus = element(app, "system.vcpus")
        XCTAssertTrue(vcpus.waitForExistence(timeout: 10), "the System sheet")
        let vcpuValue = element(app, "system.vcpus.value")
        let memoryValue = element(app, "system.memory.value")
        let values = (vcpuValue.label, memoryValue.label)
        let save = app.buttons["system.save"]
        XCTAssertFalse(save.isEnabled, "nothing changed yet")
        XCTAssertEqual(save.label, labels.save)
        XCTAssertEqual(app.buttons["system.cancel"].label, labels.cancel)
        shot("system sheet", language)
        // the first tick, or the second when the first is the device's own
        let first = Self.number(values.0) == 1 ? 0.3 : 0.02
        Self.tapSlider(vcpus, at: first)
        XCTAssertNotEqual(vcpuValue.label, values.0, "another vCPU count")
        Self.tapSlider(element(app, "system.memory"), at: 0.02)
        XCTAssertNotEqual(memoryValue.label, values.1, "2 GiB")
        XCTAssertTrue(save.isEnabled)
        shot("system sheet changed", language)
        app.buttons["system.cancel"].tap()
        XCTAssertTrue(vcpus.waitForNonExistence(timeout: 10))
        XCTAssertEqual(summary.label, before, "Cancel keeps the device's values")

        // System: Save keeps them (put back at the end)
        element(app, "device.editSystem").tap()
        XCTAssertTrue(vcpus.waitForExistence(timeout: 10))
        Self.tapSlider(vcpus, at: first)
        let chosen = vcpuValue.label
        save.tap()
        XCTAssertTrue(vcpus.waitForNonExistence(timeout: 10))
        XCTAssertNotEqual(summary.label, before, "Save keeps the new vCPUs")
        element(app, "device.editSystem").tap()
        XCTAssertTrue(vcpus.waitForExistence(timeout: 10))
        XCTAssertEqual(vcpuValue.label, chosen, "the saved value")
        XCTAssertTrue(app.buttons["system.vcpus.default"].exists, "a value of its own: Use the default")
        app.buttons["system.cancel"].tap()
        XCTAssertTrue(vcpus.waitForNonExistence(timeout: 10))

        // Resolution: Save chooses another one
        let resolution = element(app, "device.resolution")
        let size = resolution.label
        element(app, "device.changeResolution").tap()
        let rows = app.buttons.matching(NSPredicate(format: "identifier BEGINSWITH 'resolution.' AND identifier != 'resolution.save' AND identifier != 'resolution.cancel'"))
        XCTAssertTrue(rows.firstMatch.waitForExistence(timeout: 10), "the Resolution sheet")
        shot("resolution sheet", language)
        XCTAssertTrue(app.buttons["resolution.fit"].exists, "Fit this screen offered")
        // a fixed display not chosen (its size is the Device tab's row)
        let other = try XCTUnwrap(rows.allElementsBoundByIndex.first { !$0.isSelected && $0.identifier != "resolution.fit" },
                                  "a fixed display not chosen")
        let otherID = other.identifier
        other.tap()
        app.buttons["resolution.save"].tap()
        XCTAssertTrue(app.buttons[otherID].waitForNonExistence(timeout: 10))
        XCTAssertNotEqual(resolution.label, size, "the display chosen")
        let skin = otherID.dropFirst("resolution.".count).split(separator: "x")
        XCTAssertTrue(skin.allSatisfy { resolution.label.contains($0) }, "\(resolution.label): \(otherID)")

        // Device features: the host peripherals' eleven switches (every
        // DeviceFeatures.ID, in the card's order), the features without one
        let camera = app.switches["device.peripheral.camera"]
        scrollTo(app, camera)
        XCTAssertTrue(app.staticTexts[labels.deviceFeatures].exists, "the Device features header")
        let switchRows = ["camera", "microphone", "speaker", "location", "motion", "network", "cellular", "vibration",
                          "autoFingerprint", "bluetooth", "notifications"]
        var above = -CGFloat.infinity
        for name in switchRows {
            let row = app.switches["device.peripheral.\(name)"]
            XCTAssertTrue(row.exists, "the \(name) switch")
            XCTAssertGreaterThan(row.frame.minY, above, "the \(name) switch below the one before it")
            above = row.frame.minY
        }
        shot("device features", language)
        // a switch keeps its value over a relaunch (turned back after it);
        // the other switches keep theirs
        let microphone = app.switches["device.peripheral.microphone"]
        scrollTo(app, microphone)
        let micWas = microphone.value as? String
        let cameraWas = app.switches["device.peripheral.camera"].value as? String
        Self.turn(microphone)
        XCTAssertNotEqual(microphone.value as? String, micWas, "the microphone switch turned")
        let micNow = microphone.value as? String
        app.terminate()
        app.launch()
        XCTAssertTrue(app.tabBars.buttons.element(boundBy: 2).waitForExistence(timeout: 60))
        app.tabBars.buttons.element(boundBy: 2).tap()
        scrollTo(app, microphone)
        XCTAssertEqual(microphone.value as? String, micNow, "kept over a relaunch")
        XCTAssertEqual(app.switches["device.peripheral.camera"].value as? String, cameraWas, "the camera's untouched")
        Self.turn(microphone)
        XCTAssertEqual(microphone.value as? String, micWas, "back")
        XCTAssertTrue(element(app, "device.systemSummary").waitForExistence(timeout: 30))
        // the Keyboard row under the switches: its two choices in this
        // language (read, not tapped: the device's keyboard stays as it is)
        let keyboard = app.segmentedControls["device.keyboard"]
        scrollTo(app, keyboard)
        XCTAssertEqual(keyboard.buttons.element(boundBy: 0).label, labels.iosKeyboard)
        XCTAssertEqual(keyboard.buttons.element(boundBy: 1).label, labels.androidKeyboard)
        shot("device keyboard", language)
        let timezone = element(app, "device.feature.timezone")
        scrollTo(app, timezone)
        for id in ["device.feature.battery", "device.feature.fingerprint", "device.feature.clipboard",
                   "device.feature.timezone"] {
            XCTAssertTrue(element(app, id).exists, id)
        }
        shot("device features without switches", language)

        // Backup: the switch turns (back at the end)
        let backup = app.switches["device.backup"]
        scrollTo(app, backup)
        let wasOn = backup.value as? String
        backup.coordinate(withNormalizedOffset: CGVector(dx: 0.95, dy: 0.5)).tap()
        XCTAssertNotEqual(backup.value as? String, wasOn, "turned")
        shot("device scrolled", language)

        // Erase: asks first; Cancel keeps the data. Erase needs the device's
        // data: prepared first when this is a device's first test
        let erase = app.buttons["device.erase"]
        scrollTo(app, erase)
        if !erase.isEnabled {
            Self.revealUp(app, element(app, "device.details"))
            element(app, "device.details").tap()
            let prepare = app.buttons["device.prepare"]
            XCTAssertTrue(prepare.waitForExistence(timeout: 10), "the boot plan, not prepared")
            prepare.tap()
            XCTAssertTrue(app.buttons["device.prepareAgain"].waitForExistence(timeout: 300), "prepared")
            app.navigationBars.buttons.element(boundBy: 0).tap()
            scrollTo(app, erase)
            let enabled = expectation(for: NSPredicate(format: "isEnabled == 1"), evaluatedWith: erase)
            wait(for: [enabled], timeout: 30)
        }
        let storage = element(app, "device.storage")
        let details = element(app, "device.details")
        let used = storage.label
        let plan = details.label
        erase.tap()
        let confirm = app.buttons["device.erase.confirm"]
        XCTAssertTrue(confirm.waitForExistence(timeout: 10), "the confirmation")
        XCTAssertTrue(app.staticTexts[labels.eraseTitle].exists, "the confirmation's title")
        shot("erase confirmation", language)
        let cancel = app.buttons["device.erase.cancel"]
        if cancel.exists {
            cancel.tap()
        } else {
            // a popover without a Cancel button: a tap outside it
            app.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.08)).tap()
        }
        XCTAssertTrue(confirm.waitForNonExistence(timeout: 10))
        // an erase would prepare (the boot plan Preparing…, then Prepared)
        // and measure the storage again: neither within a few seconds
        Thread.sleep(forTimeInterval: 4)
        XCTAssertEqual(details.label, plan, "no prepare after Cancel")
        XCTAssertEqual(storage.label, used, "the data is kept")

        // the boot plan's details and the About sheet
        Self.revealUp(app, details)
        details.tap()
        let prepareButton = app.buttons.matching(NSPredicate(format: "identifier IN {'device.prepare', 'device.prepareAgain'}"))
        XCTAssertTrue(prepareButton.firstMatch.waitForExistence(timeout: 10), "the boot plan")
        shot("boot plan", language)
        app.navigationBars.buttons.element(boundBy: 0).tap()
        element(app, "device.about").tap()
        XCTAssertTrue(element(app, "about.version").waitForExistence(timeout: 10), "the About sheet")
        shot("about sheet", language)
        app.buttons["about.done"].tap()

        // the other tabs, for the screenshots
        let tabs = app.tabBars.buttons
        tabs.element(boundBy: 0).tap()
        XCTAssertTrue(app.staticTexts["selectedImage.title"].waitForExistence(timeout: 30))
        shot("images", language)
        tabs.element(boundBy: 1).tap()
        shot("installed", language)
        tabs.element(boundBy: 3).tap()
        shot("settings", language)

        app.terminate()

        // dark (the app's -VANAppearance): every tab, the Device tab
        // scrolled, the sheets (System changed: Save enabled)
        let dark = try Self.launch(language, fresh: false, extra: ["-VANAppearance", "dark"])
        let darkSummary = element(dark, "device.systemSummary")
        XCTAssertTrue(darkSummary.waitForExistence(timeout: 30))
        shot("device", language, dark: true)
        element(dark, "device.editSystem").tap()
        let darkVcpus = element(dark, "system.vcpus")
        XCTAssertTrue(darkVcpus.waitForExistence(timeout: 10))
        Self.tapSlider(element(dark, "system.memory"), at: 0.02)
        shot("system sheet changed", language, dark: true)
        dark.buttons["system.cancel"].tap()
        XCTAssertTrue(darkVcpus.waitForNonExistence(timeout: 10))
        element(dark, "device.changeResolution").tap()
        let darkRows = dark.buttons.matching(NSPredicate(format: "identifier BEGINSWITH 'resolution.' AND identifier != 'resolution.save' AND identifier != 'resolution.cancel'"))
        XCTAssertTrue(darkRows.firstMatch.waitForExistence(timeout: 10))
        shot("resolution sheet", language, dark: true)
        dark.buttons["resolution.cancel"].tap()
        XCTAssertTrue(darkRows.firstMatch.waitForNonExistence(timeout: 10))
        scrollTo(dark, element(dark, "device.erase"))
        shot("device scrolled", language, dark: true)
        let darkTabs = dark.tabBars.buttons
        darkTabs.element(boundBy: 0).tap()
        XCTAssertTrue(dark.staticTexts["selectedImage.title"].waitForExistence(timeout: 30))
        shot("images", language, dark: true)
        darkTabs.element(boundBy: 1).tap()
        shot("installed", language, dark: true)
        darkTabs.element(boundBy: 3).tap()
        shot("settings", language, dark: true)
        dark.terminate()

        // an accessibility text size: the Device tab and the System sheet
        let large = try Self.launch(language, fresh: false,
                                    extra: ["-UIPreferredContentSizeCategoryName", "UICTContentSizeCategoryAccessibilityXL"])
        XCTAssertTrue(element(large, "device.systemSummary").waitForExistence(timeout: 30))
        shot("device AX", language)
        scrollTo(large, element(large, "device.erase"))
        shot("device AX scrolled", language)
        Self.revealUp(large, element(large, "device.editSystem"))
        element(large, "device.editSystem").tap()
        XCTAssertTrue(element(large, "system.vcpus").waitForExistence(timeout: 10))
        shot("system sheet AX", language)
        large.buttons["system.cancel"].tap()
        large.terminate()
    }
}

/// A TCP port on 127.0.0.1 (the Simulator's apps share the Mac's loopback)
/// that completes connections and never answers: an https repository whose
/// requests wait until they time out
private final class SilentListener {
    let port: UInt16
    private let fd: Int32

    init() throws {
        let s = socket(AF_INET, SOCK_STREAM, 0)
        guard s >= 0 else { throw POSIXError(.EMFILE) }
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let bound = withUnsafeMutablePointer(to: &addr) { a in
            a.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                bind(s, sa, len) == 0 && listen(s, 16) == 0 && getsockname(s, sa, &len) == 0
            }
        }
        guard bound else {
            close(s)
            throw POSIXError(.EADDRNOTAVAIL)
        }
        fd = s
        port = UInt16(bigEndian: addr.sin_port)
    }

    deinit {
        close(fd)
    }

    var url: String { "https://127.0.0.1:\(port)/" }
}
