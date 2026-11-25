// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest in the app (README.md, Guest screen; The guest on the
// iPhone; The guest on the Simulator): skipped unless the test runner's
// environment has VAN_UI_GUEST=1 (xcodebuild TEST_RUNNER_VAN_UI_GUEST=1:
// scripts/test.sh --simulator-only with a guest image,
// scripts/device-ui-test.sh), which needs a build with the guest's
// frameworks for its SDK and the image in the app's store; on an iPhone
// its current keyboard one of Apple's (XCUITest types nothing on a
// keyboard extension: the field keeps its hint where "android" is typed).
// Elements are found by their identifiers, never by a title (the app is
// localized; VAN_UI_LANGUAGE, TEST_RUNNER_VAN_UI_LANGUAGE for xcodebuild,
// runs the app in another language, such as zh-Hans).
//
// As a user starts it (every instance's keyboard never chosen first:
// -VANForgetKeyboards; then the Device features card's Keyboard set to the
// iOS keyboard, whose test this is, over the app's default, the Android
// keyboard; at the end, passed or not, a launch with -VANForgetKeyboards
// YES leaves it never chosen again): the Device tab, then Start (GuestStart, which
// allows the permission prompts); Android boots in the app (SELinux
// enforcing, 4 vCPUs) and its launcher has the focus (a screenshot). The
// guest screen is full screen: the default display, Fit this screen,
// fills the whole window edge to edge (within a point), the guest's
// display cutout and status bar reach below the sensor housing and its
// status bar clock and navigation keys are on the screen, the clock beside
// the housing and inside the rounded corner (uiautomator; a screenshot);
// the panel's room is the window's safe area (the guest screen's value
// with -VANSafeAreaValue). The control panel collapses into its handles
// after the launch argument's idle time and at a touch on the display,
// opens from its handles, moves with a vertical drag, closes at a swipe
// towards the edge and opens at one from it; the guest screen closed
// (Close, in the power menu) and opened again (Show Android) shows the
// launcher's last frame at once, though the idle launcher posts none, and
// the panel where it was moved to (screenshots). A real tap on the
// launcher's Phone icon goes through UIKit's touches to the guest and the
// dialer takes the focus (a screenshot; the tap at the icon's guest pixel,
// in the guest's size as `wm size` reports it). Touches on the panel, its
// handles and its gear's sheet reach the guest not at all (the input
// dispatcher's recent motion events). A tap on the dialer's search field
// (where uiautomator has it) focuses a text field; the panel's keyboard
// button shows the iOS keyboard (the display shrinks above it, and the
// panel stays above it: a screenshot), and text typed on it reaches the
// field: "android" as keys, then CJK text (世界) through the guest's
// clipboard and paste (a screenshot); with VAN_UI_PINYIN=1
// (TEST_RUNNER_VAN_UI_PINYIN=1: scripts/test.sh sets it once it set the
// Simulator's keyboard to Pinyin; device-ui-test.sh --pinyin, with Apple's
// Pinyin the iPhone's current keyboard) a composition typed on the Pinyin
// keyboard's keys is shown over the display, clear of the panel, nothing
// reaches the guest until its candidate is chosen (every read for 3 s),
// and then the candidate (你好, not the text the guest's clipboard still
// holds) does (screenshots); without it the test says it did not check
// that. Back leaves the dialer for the launcher, Home held sends Recents
// once (also with the finger moving a little) and a Home tapped right
// after it goes too, Home held opens Recents (the launcher's overview),
// Home closes it; one tap through UIKit's touches on the middle of
// Android's own navigation bar's Home key (over the home indicator, where
// the window holds back the end of a touch from the view) leaves the
// dialer for the launcher, and so does its Back key (a screenshot); the
// volume keys raise and lower the guest's music volume (screenshots). The
// settings sheet shows
// the app's CPU share, memory and the guest's frame rate, sampled while it
// is open, and its toggle shows them over the display, clear of the panel
// (screenshots), and hides them again. With the device turned to
// landscape the display stays as it is (the screen stays in portrait) and
// the panel's icons turn (a screenshot). Then the app goes to the
// background for 60 s (the home button) and comes back: the same guest
// runs on, answers adb and draws again (a screenshot; XCUITest's app is
// not suspended in the background, so this is not iOS's suspension).
// Last, Restart boots the guest again (a new boot id) and Stop, confirmed,
// stops it. The guest's state is read through its adb forward on
// 127.0.0.1:VAN_UI_ADB_PORT (default 15555; GuestAdb), its window
// hierarchy from a uiautomator dump written anew for every read. Each wait
// is bounded.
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
    /// The panel's idle time for this run (-VANPanelIdleSeconds): long
    /// enough for the test's own steps on a loaded Mac
    private static let panelIdle: TimeInterval = 10

    private var port: UInt16 = 15555
    private var pinyin = false
    /// The app's language for this run (VAN_UI_LANGUAGE, e.g. zh-Hans; the
    /// system's when unset)
    private var language: String?
    /// The guest display's pixels, as the guest reports them once it booted
    /// (Settings' Display), in which uiautomator's bounds and the touches are
    private var guestSize = CGSize.zero

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        pinyin = env["VAN_UI_PINYIN"] == "1"
        language = env["VAN_UI_LANGUAGE"].flatMap { $0.isEmpty ? nil : $0 }
        // the device upright again whatever the test left (the next tests' layout)
        addTeardownBlock {
            await MainActor.run { XCUIDevice.shared.orientation = .portrait }
        }
        // every instance's keyboard never chosen again (the app's default,
        // the Android keyboard), for the tests and runs after this one
        // (Debug builds), passed or not
        addTeardownBlock {
            await MainActor.run {
                let app = XCUIApplication()
                app.launchArguments = ["-VANForgetKeyboards", "YES"]
                app.launch()
                _ = app.tabBars.firstMatch.waitForExistence(timeout: 60)
                app.terminate()
            }
        }
    }

    @MainActor
    func testBootShowsTheLauncherAndATapOpensPhone() throws {
        let app = XCUIApplication()
        // (Debug builds only; Release ignores them)
        // every instance's keyboard never chosen, then this one's the iOS
        // keyboard (README.md, Keyboard): Android's own input method stays
        // hidden, as the iOS keyboard's steps expect
        app.launchArguments = ["-VANReadbackPeriod", "10", "-VANAdbPort", String(port),
                               "-VANPanelIdleSeconds", String(Int(Self.panelIdle)), "-VANSafeAreaValue", "YES",
                               "-VANForgetKeyboards", "YES"]
        if let language { app.launchArguments += ["-AppleLanguages", "(\(language))"] }
        app.launch()
        XCUIDevice.shared.orientation = .portrait
        let keyboardRow = GuestStart.keyboardRow(app)
        XCTAssertTrue(GuestStart.choose(keyboardRow, GuestStart.iosKeyboard), "the Keyboard set to the iOS keyboard")
        // the Device tab's Start, the permission prompts allowed
        let screen = GuestStart.start(app)
        XCTAssertTrue(running(app, timeout: 900), "the guest runs: \(state(app))")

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

        let display = element(app, "guest.display")
        XCTAssertTrue(display.exists, "the display")
        try fullScreen(app, display: display, screen: screen)
        try panel(app, display: display)

        // the guest screen closed and opened again while the launcher posts
        // nothing: the last frame on the display at once, the panel where
        // it was
        let before = Self.lit(display)
        XCTAssertGreaterThan(before, 0.2, "the launcher on the display (lit share \(before))")
        let placed = openPanel(app).frame
        tapPower(app, "guest.close")
        // the Device tab's button is in the hierarchy under the guest
        // screen: tapped once the screen's dismissal left it hittable
        let show = app.buttons["device.show"]
        let hittable = XCTNSPredicateExpectation(predicate: NSPredicate(format: "exists == true && isHittable == true"),
                                                 object: show)
        XCTAssertEqual(XCTWaiter.wait(for: [hittable], timeout: 20), .completed, "Show Android, hittable")
        show.tap()
        XCTAssertTrue(display.waitForExistence(timeout: 20), "the display again")
        Thread.sleep(forTimeInterval: 2)
        let after = Self.lit(display)
        attach(XCUIScreen.main.screenshot(), "opened again")
        XCTAssertGreaterThan(after, 0.2, "the last frame on the display opened again (lit share \(after), "
                             + "\(before) before it closed)")
        XCTAssertEqual(openPanel(app).frame.midY, placed.midY, accuracy: 2, "the panel where it was moved to")
        XCTAssertTrue(running(app, timeout: 30), "still running: \(state(app))")

        tap(display, at: icon)
        let dialer = focused(contains: "com.android.dialer/", timeout: 120)
        XCTAssertTrue(dialer.ok, "the dialer has the focus after the tap on Phone at \(icon): \(dialer.last); "
                      + "the guest's last touches: \(touches())")
        Thread.sleep(forTimeInterval: 5)
        attach(XCUIScreen.main.screenshot(), "after the tap on Phone")
        try panelTouchesStayInTheApp(app)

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
        let fullRoom = screen.frame
        tapPanel(app, "guest.keyboard")
        XCTAssertTrue(Self.wait(timeout: 20) { display.frame.height < fullHeight * 0.8 },
                      "the iOS keyboard: the display above it (\(display.frame.height) of \(fullHeight) points high)")
        // the panel moved up with the room above the keyboard
        let room = screen.frame
        XCTAssertLessThan(room.maxY, fullRoom.maxY - 100, "the guest screen's room above the keyboard")
        let raised = openPanel(app).frame
        XCTAssertLessThanOrEqual(raised.maxY, room.maxY + 1, "the panel above the keyboard: \(raised) in \(room)")
        // (the glass's response to the tap settled)
        Thread.sleep(forTimeInterval: 1.5)
        attach(XCUIScreen.main.screenshot(), "keyboard up")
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
        tapPanel(app, "guest.keyboard")
        XCTAssertTrue(Self.wait(timeout: 20) { display.frame.height >= fullHeight - 1 },
                      "the keyboard hidden: the display as high again (\(display.frame.height) of \(fullHeight) points)")
        XCTAssertTrue(running(app, timeout: 30), "still running: \(state(app))")

        try navigationKeys(app)
        try navigationBar(app, display: display, phone: icon)
        try volumeKeys(app)
        try statistics(app, display: display)
        try landscape(app, display: display)
        try background(app, display: display)
        try restartAndStop(app)
    }

    // ---- full screen ----

    /// Edge to edge: the guest screen's room is the whole window and the
    /// default display, Fit this screen, fills it within a point; the
    /// panel's room is the window's safe area. The guest knows of the
    /// sensor housing (an iPhone with Face ID): its display cutout and its
    /// status bar reach at least as far down as the window's top inset, and
    /// the status bar's clock and the navigation bar's keys are on the
    /// screen, the clock beside the housing and inside the screen's rounded
    /// corner
    @MainActor
    private func fullScreen(_ app: XCUIApplication, display: XCUIElement, screen: XCUIElement) throws {
        let window = app.windows.firstMatch.frame
        let room = screen.frame
        let safe = try XCTUnwrap(Self.safeArea(screen),
                                 "the guest screen's safe area: \(String(describing: screen.value))")
        let shown = display.frame
        let note = "the display \(shown) for \(guestSize) in the room \(room) of the window \(window), "
            + "safe area \(safe)"
        let edges: [(String, KeyPath<CGRect, CGFloat>)] = [("left", \.minX), ("top", \.minY), ("right", \.maxX),
                                                           ("bottom", \.maxY)]
        for (edge, at) in edges {
            XCTAssertEqual(shown[keyPath: at], window[keyPath: at], accuracy: 1,
                           "the display's \(edge) edge on the window's: \(note)")
            XCTAssertEqual(room[keyPath: at], window[keyPath: at], accuracy: 0.5, "the room's \(edge) edge: \(note)")
        }
        XCTAssertTrue(window.contains(safe), note)
        let top = safe.minY - window.minY
        XCTAssertGreaterThan(top, 0, "a sensor housing (an iPhone with Face ID): \(note)")
        // display pixels per point, down
        let scale = guestSize.height / shown.height
        // the guest's cutout and its status bar
        let displays = try sh("dumpsys window displays | grep -m1 -o 'mDisplayCutout=DisplayCutout{insets=Rect([^)]*)'")
        let cutout = try XCTUnwrap(displays.firstMatch(of: /Rect\(-?\d+, (\d+) - -?\d+, -?\d+\)/).flatMap { Double($0.1) },
                                   "the guest's display cutout: \(displays)")
        let windows = try sh("dumpsys window | grep -m1 -o 'type=statusBars frame=\\[[0-9,]*\\]\\[[0-9,]*\\]'")
        let bar = try XCTUnwrap(windows.firstMatch(of: /frame=\[\d+,(\d+)\]\[\d+,(\d+)\]/)
            .flatMap { m in Double(m.2).flatMap { b in Double(m.1).map { b - $0 } } }, "the status bar: \(windows)")
        XCTAssertGreaterThanOrEqual(cutout / scale, top - 1, "the cutout (\(cutout) px) below the housing (\(top) pt)")
        XCTAssertGreaterThanOrEqual(bar / scale, top - 1, "the status bar (\(bar) px) below the housing (\(top) pt)")
        // the status bar's clock and the navigation bar's Back and Home keys
        // (SystemUI's, or the launcher's taskbar's) where uiautomator lays
        // out every window
        let keys = [":id/back", ":id/home"]
        let laidOut = GuestAdb.poll(port: port, Self.windowsDump, timeout: 120, interval: 3) { xml in
            Self.node(xml, "com.android.systemui:id/clock") != nil && keys.allSatisfy { Self.navigationKey(xml, $0) != nil }
        }
        XCTAssertTrue(laidOut.ok, "the status bar's clock and the navigation keys: \(laidOut.last)")
        let housing = CGRect(x: window.minX + window.width * 0.3, y: window.minY, width: window.width * 0.4,
                             height: top)
        func onScreen(_ px: CGRect) -> CGRect {
            CGRect(x: shown.minX + px.minX / scale, y: shown.minY + px.minY / scale, width: px.width / scale,
                   height: px.height / scale)
        }
        let clock = onScreen(try XCTUnwrap(Self.node(laidOut.last, "com.android.systemui:id/clock"), "the clock"))
        XCTAssertTrue(window.contains(clock), "the clock at \(clock) on the screen \(window)")
        XCTAssertFalse(clock.intersects(housing), "the clock at \(clock) beside the housing \(housing)")
        // clear of the screen's rounded corner: the clock view's top
        // leading corner inside a corner of 62 points, give or take 3 (the
        // view's box has the text's padding, and the screen's continuous
        // corner is outside a circle of its radius towards its middle;
        // 62.0 on an iPhone 17 Pro, 59.5 on a Pro Max; without SystemUI's
        // padding the clock is 4 dp from the edge, over 70 points away)
        let radius: CGFloat = 62, give: CGFloat = 3
        let corner = CGPoint(x: window.minX + radius, y: window.minY + radius)
        let topLeft = CGPoint(x: clock.minX - corner.x, y: clock.minY - corner.y)
        let distance = (topLeft.x * topLeft.x + topLeft.y * topLeft.y).squareRoot()
        XCTAssertTrue(topLeft.x >= 0 || topLeft.y >= 0 || distance <= radius + give,
                      "the clock at \(clock) inside the screen's rounded corner (\(distance) points from its centre)")
        for key in keys {
            let rect = onScreen(try XCTUnwrap(Self.navigationKey(laidOut.last, key), key))
            XCTAssertTrue(window.contains(rect), "\(key) at \(rect) on the screen \(window)")
        }
        attach(XCUIScreen.main.screenshot(), "full screen")
    }

    // ---- the panel ----

    /// The panel collapses into its handles after its idle time and at a
    /// touch on the display, opens from the handles, and moves with a
    /// vertical drag
    @MainActor
    private func panel(_ app: XCUIApplication, display: XCUIElement) throws {
        let panel = element(app, "guest.panel")
        let handle = element(app, "guest.panel.handle")
        _ = openPanel(app)
        for id in ["guest.settings", "guest.power", "guest.key.back", "guest.key.home", "guest.volume.up",
                   "guest.volume.down", "guest.keyboard"] {
            XCTAssertTrue(element(app, id).exists, "the panel's \(id)")
        }
        let window = app.windows.firstMatch.frame
        let open = panel.frame
        XCTAssertEqual(open.maxX, window.maxX - 8, accuracy: 2, "at the trailing edge: \(open)")
        XCTAssertGreaterThanOrEqual(element(app, "guest.key.back").frame.height, 44, "a key 44 points high at least")
        attach(XCUIScreen.main.screenshot(), "panel open")
        // idle: collapsed into the handles at the edge
        XCTAssertTrue(handle.waitForExistence(timeout: Self.panelIdle + 20), "collapsed after its idle time")
        XCTAssertFalse(panel.exists)
        XCTAssertGreaterThan(handle.frame.maxX, window.maxX - 2, "the handles at the edge: \(handle.frame)")
        XCTAssertGreaterThanOrEqual(handle.frame.width, 44, "the handles' touch area")
        attach(XCUIScreen.main.screenshot(), "panel collapsed")
        // a tap on the handles opens it; a touch on the display (its empty
        // top, the launcher's wallpaper) collapses it at once
        handle.tap()
        XCTAssertTrue(panel.waitForExistence(timeout: 5), "open again from the handles")
        let opened = Date()
        tap(display, at: CGPoint(x: guestSize.width * 0.3, y: guestSize.height * 0.2))
        XCTAssertTrue(handle.waitForExistence(timeout: 5), "collapsed by the touch on the display")
        XCTAssertLessThan(Date().timeIntervalSince(opened), Self.panelIdle, "before the idle time")
        // a vertical drag moves it (from its middle: a gap between the
        // pills), 120 points towards the end of the room it is further from
        // (its place is kept from earlier runs) in its room, the safe area
        let from = openPanel(app).frame
        let room = try XCTUnwrap(Self.safeArea(element(app, "guest.screen")), "the guest screen's safe area")
        let up = from.minY - room.minY > room.maxY - from.maxY
        let by: CGFloat = up ? -120 : 120
        let middle = panel.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.5))
        middle.press(forDuration: 0.2, thenDragTo: middle.withOffset(CGVector(dx: 0, dy: by)))
        XCTAssertTrue(panel.waitForExistence(timeout: 5), "open after the drag")
        let moved = panel.frame
        XCTAssertEqual(moved.midY, from.midY + by, accuracy: 20, "moved by the drag: \(from) to \(moved) in \(room)")
        XCTAssertGreaterThanOrEqual(moved.minY, room.minY, "inside the room")
        XCTAssertLessThanOrEqual(moved.maxY, room.maxY, "inside the room")
        // a swipe towards the edge (from the gap) closes it, for good; one
        // from the edge on the handles opens it again
        let swiped = Date()
        let gap = panel.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.5))
        gap.press(forDuration: 0.1, thenDragTo: gap.withOffset(CGVector(dx: 48, dy: 0)))
        XCTAssertTrue(handle.waitForExistence(timeout: 3), "closed by a swipe towards the edge")
        Thread.sleep(forTimeInterval: 1)
        XCTAssertFalse(panel.exists, "still closed a second after the swipe")
        XCTAssertTrue(handle.exists)
        XCTAssertLessThan(Date().timeIntervalSince(swiped), Self.panelIdle, "before the idle time")
        let edge = handle.coordinate(withNormalizedOffset: CGVector(dx: 0.8, dy: 0.5))
        edge.press(forDuration: 0.1, thenDragTo: edge.withOffset(CGVector(dx: -60, dy: 0)))
        XCTAssertTrue(panel.waitForExistence(timeout: 5), "opened by a swipe from the edge")
    }

    /// Touches on the handles, the panel's gaps and the gear's sheet do not
    /// reach the guest: the input dispatcher has no motion event since
    @MainActor
    private func panelTouchesStayInTheApp(_ app: XCUIApplication) throws {
        Thread.sleep(forTimeInterval: 5)
        let t0 = Date()
        let panel = openPanel(app)
        panel.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.5)).tap()
        tapPanel(app, "guest.settings")
        let done = app.buttons["guest.settings.done"]
        XCTAssertTrue(done.waitForExistence(timeout: 10), "the settings sheet")
        attach(XCUIScreen.main.screenshot(), "settings")
        done.tap()
        XCTAssertTrue(done.waitForNonExistence(timeout: 10), "the sheet closed")
        let queue = try sh("dumpsys input | grep -A12 RecentQueue")
        let since = Date().timeIntervalSince(t0) * 1000
        let ages = Self.motionAges(queue)
        XCTAssertTrue(ages.allSatisfy { $0 > since }, "no motion event in the guest in the last \(Int(since)) ms "
                      + "(touches on the panel only): \(ages) ms ago")
    }

    /// Back leaves the dialer for the launcher; Home held sends Recents
    /// once and a Home tapped right after it goes too (the guest's key
    /// events); Home held with a finger that moves a little, as a real one
    /// does, opens Recents (the launcher's overview), sent once and no Home
    /// at the release; Home closes it
    @MainActor
    private func navigationKeys(_ app: XCUIApplication) throws {
        var back = (ok: false, last: "")
        for _ in 0..<4 {
            tapPanel(app, "guest.key.back")
            back = focused(contains: "com.android.launcher3/", timeout: 10)
            if back.ok { break }
        }
        XCTAssertTrue(back.ok, "the launcher has the focus after Back: \(back.last)")
        let home = element(app, "guest.key.home")
        _ = openPanel(app)
        var t0 = Date()
        home.press(forDuration: 1)
        home.tap()
        var keys = try keysDown(since: t0)
        XCTAssertEqual(keys[Self.appSwitch], 1, "one Recents for Home held: \(keys)")
        XCTAssertEqual(keys[Self.homeKey], 1, "the Home tapped right after it: \(keys)")
        let left = focused(contains: "com.android.launcher3/", timeout: 30)
        XCTAssertTrue(left.ok, "the launcher has the focus after Recents and Home: \(left.last)")
        _ = GuestAdb.poll(port: port, Self.dump, timeout: 30, interval: 3) {
            !$0.isEmpty && !$0.contains(Self.overview)
        }
        _ = openPanel(app)
        t0 = Date()
        let held = home.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.5))
        held.press(forDuration: 0.7, thenDragTo: held.withOffset(CGVector(dx: 4, dy: 0)), withVelocity: .slow,
                   thenHoldForDuration: 1.3)
        keys = try keysDown(since: t0)
        XCTAssertEqual(keys[Self.appSwitch], 1, "one Recents for Home held with the finger moving: \(keys)")
        XCTAssertNil(keys[Self.homeKey], "no Home at the release: \(keys)")
        let recents = GuestAdb.poll(port: port, Self.dump, timeout: 30, interval: 3) { $0.contains(Self.overview) }
        XCTAssertTrue(recents.ok, "Recents after Home held: \(recents.last.suffix(300))")
        attach(XCUIScreen.main.screenshot(), "recents")
        tapPanel(app, "guest.key.home")
        let closed = GuestAdb.poll(port: port, Self.dump, timeout: 30, interval: 3) {
            !$0.isEmpty && !$0.contains(Self.overview)
        }
        XCTAssertTrue(closed.ok, "Recents closed after Home")
        let launcher = focused(contains: "com.android.launcher3/", timeout: 30)
        XCTAssertTrue(launcher.ok, "the launcher has the focus after Home: \(launcher.last)")
    }

    /// Android's own navigation bar, drawn edge to edge over the home
    /// indicator, through UIKit's touches (not the panel's keys): one tap
    /// on its Home key's middle (where the window holds back the end of a
    /// touch from the view about 0.4 s, longer than Android's long press)
    /// leaves the dialer for the launcher, a tap and not a long press; then
    /// its Back key leaves the dialer (up to three taps: the dialer may
    /// show its search first)
    @MainActor
    private func navigationBar(_ app: XCUIApplication, display: XCUIElement, phone: CGPoint) throws {
        for (key, taps) in [(":id/home", 1), (":id/back", 3)] {
            tap(display, at: phone)
            let dialer = focused(contains: "com.android.dialer/", timeout: 60)
            XCTAssertTrue(dialer.ok, "the dialer has the focus after the tap on Phone: \(dialer.last)")
            let laidOut = GuestAdb.poll(port: port, Self.windowsDump, timeout: 60, interval: 3) {
                Self.navigationKey($0, key) != nil
            }
            let rect = try XCTUnwrap(Self.navigationKey(laidOut.last, key), "the navigation bar's \(key)")
            let middle = CGPoint(x: rect.midX, y: rect.midY)
            // (the dialer settled)
            Thread.sleep(forTimeInterval: 2)
            var launcher = (ok: false, last: "")
            for _ in 0..<taps {
                tap(display, at: middle)
                launcher = focused(contains: "com.android.launcher3/", timeout: 15)
                if launcher.ok { break }
            }
            XCTAssertTrue(launcher.ok, "the launcher has the focus after a tap on the navigation bar's \(key) at "
                          + "\(middle) (\(Self.onScreen(middle, guestSize, display.frame)) points): \(launcher.last); "
                          + "the guest's last touches: \(touches())")
        }
        attach(XCUIScreen.main.screenshot(), "navigation bar")
    }

    /// The volume keys raise and lower the guest's music volume (the first
    /// press shows Android's volume panel, the next ones change it)
    @MainActor
    private func volumeKeys(_ app: XCUIApplication) throws {
        let before = try musicVolume()
        for _ in 0..<3 { tapPanel(app, "guest.volume.up") }
        let raised = GuestAdb.poll(port: port, Self.volume, timeout: 20, interval: 1) {
            (Self.volumeIndex($0) ?? before) > before
        }
        XCTAssertTrue(raised.ok, "the music volume raised from \(before): \(raised.last)")
        attach(XCUIScreen.main.screenshot(), "volume")
        let up = Self.volumeIndex(raised.last) ?? before
        for _ in 0..<3 { tapPanel(app, "guest.volume.down") }
        let lowered = GuestAdb.poll(port: port, Self.volume, timeout: 20, interval: 1) {
            (Self.volumeIndex($0) ?? up) < up
        }
        XCTAssertTrue(lowered.ok, "the music volume lowered from \(up): \(lowered.last)")
    }

    /// The settings sheet's statistics, sampled while it is open (the CPU
    /// share needs two samples a second apart), and the overlay on the
    /// display that its toggle shows (kept in the settings; turned off
    /// again at the end)
    @MainActor
    private func statistics(_ app: XCUIApplication, display: XCUIElement) throws {
        tapPanel(app, "guest.settings")
        let cpu = app.staticTexts["guest.settings.cpu"]
        reveal(app, cpu)
        XCTAssertTrue(cpu.waitForExistence(timeout: 10), "the sheet's CPU row")
        XCTAssertTrue(Self.wait(timeout: 15) { cpu.label.contains("%") }, "a CPU share sampled: \(cpu.label)")
        let memory = app.staticTexts["guest.settings.memory"]
        XCTAssertTrue(memory.label.contains("MB") || memory.label.contains("GB"), "the footprint: \(memory.label)")
        let fps = app.staticTexts["guest.settings.fps"]
        XCTAssertTrue(Self.wait(timeout: 15) { fps.label.contains(where: \.isNumber) }, "the frame rate: \(fps.label)")
        let overlay = app.switches["guest.settings.overlay"]
        reveal(app, overlay)
        XCTAssertTrue(overlay.waitForExistence(timeout: 10), "Show on screen")
        XCTAssertTrue(Self.turn(overlay, on: true), "Show on screen on")
        attach(XCUIScreen.main.screenshot(), "statistics")
        app.buttons["guest.settings.done"].tap()
        let stats = element(app, "guest.stats")
        XCTAssertTrue(stats.waitForExistence(timeout: 10), "the statistics over the display")
        XCTAssertTrue(display.frame.contains(stats.frame), "on the display: \(stats.frame) in \(display.frame)")
        XCTAssertTrue(Self.wait(timeout: 15) { stats.label.contains("%") }, "sampled while shown: \(stats.label)")
        _ = openPanel(app)
        XCTAssertFalse(stats.frame.intersects(element(app, "guest.panel").frame), "clear of the panel")
        attach(XCUIScreen.main.screenshot(), "stats overlay")
        tapPanel(app, "guest.settings")
        reveal(app, overlay)
        XCTAssertTrue(overlay.waitForExistence(timeout: 10))
        XCTAssertTrue(Self.turn(overlay, on: false), "Show on screen off")
        app.buttons["guest.settings.done"].tap()
        XCTAssertTrue(stats.waitForNonExistence(timeout: 10), "no statistics over the display")
    }

    /// A row of the settings sheet scrolled into view (a list lays out the
    /// rows it shows): up to five swipes up on the sheet
    @MainActor
    private func reveal(_ app: XCUIApplication, _ row: XCUIElement) {
        let sheet = app.collectionViews.firstMatch
        for _ in 0..<5 where !(row.waitForExistence(timeout: 2) && row.isHittable) {
            guard sheet.exists else { return }
            sheet.swipeUp(velocity: .slow)
        }
    }

    /// A switch row of the settings sheet turned on or off: a tap on its
    /// own control (its trailing end: the row's middle may be its title),
    /// again while a tap did not turn it (a tap right after the sheet's
    /// scroll may not), up to three; whether it is so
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

    /// The device turned to landscape: the display stays as it was (the
    /// screen stays in portrait), the panel's icons turn upright; back in
    /// portrait, the panel collapsed by its idle time
    @MainActor
    private func landscape(_ app: XCUIApplication, display: XCUIElement) throws {
        let frame = display.frame
        let portraitShot = openPanelAndShoot(app)
        let portraitIcon = Self.gray(portraitShot)
        XCUIDevice.shared.orientation = .landscapeLeft
        Thread.sleep(forTimeInterval: 3)
        let turnedShot = openPanelAndShoot(app)
        let turned = Self.gray(turnedShot)
        attach(XCUIScreen.main.screenshot(), "landscape")
        attach(portraitShot, "power button, portrait")
        attach(turnedShot, "power button, landscape")
        let same = Self.distance(turned, portraitIcon)
        let quarter = min(Self.distance(turned, Self.rotated(portraitIcon)),
                          Self.distance(turned, Self.rotated(Self.rotated(Self.rotated(portraitIcon)))))
        XCTContext.runActivity(named: "power icon: \(same) as before, \(quarter) turned a quarter") { _ in }
        XCTAssertLessThan(quarter, same, "the power button's icon turned a quarter (difference \(quarter) turned, "
                          + "\(same) as it was)")
        let now = display.frame
        XCTAssertEqual(now.width, frame.width, accuracy: 1, "the display did not turn: \(frame) then \(now)")
        XCTAssertEqual(now.height, frame.height, accuracy: 1, "the display did not turn: \(frame) then \(now)")
        XCUIDevice.shared.orientation = .portrait
        Thread.sleep(forTimeInterval: 2)
        // the step touched the panel last when the settings sheet closed:
        // collapsed by its idle time before the next step opens it (a tap
        // on a key as it collapses finds no key)
        XCTAssertTrue(element(app, "guest.panel.handle").waitForExistence(timeout: Self.panelIdle + 20),
                      "collapsed after its idle time")
    }

    /// The power button as the screen shows it: cut from a screenshot of
    /// the screen, which is in the app's orientation (an element's own
    /// screenshot is in the device's, which would turn the icon back)
    @MainActor
    private func openPanelAndShoot(_ app: XCUIApplication) -> UIImage {
        _ = openPanel(app)
        let frame = element(app, "guest.power").frame
        let window = app.windows.firstMatch.frame
        let screen = XCUIScreen.main.screenshot().image
        guard let cg = screen.cgImage, window.width > 0 else { return screen }
        let scale = CGFloat(cg.width) / window.width
        let r = CGRect(x: frame.minX * scale, y: frame.minY * scale, width: frame.width * scale,
                       height: frame.height * scale)
        return cg.cropping(to: r).map { UIImage(cgImage: $0) } ?? screen
    }

    /// The app in the background for `backgroundSeconds` (the home button;
    /// an app XCUITest launched was not suspended there on an iPhone: the
    /// guest ran on and posted frames, which the display did not present)
    /// and back: the same process and guest (running, the guest's boot id
    /// as before), the guest answers adb with its boot completed, and its
    /// display draws again (the guest's Home key: the launcher has the
    /// focus, newer frames shown, the display lit; a screenshot)
    @MainActor
    private func background(_ app: XCUIApplication, display: XCUIElement) throws {
        let boot = try sh("cat /proc/sys/kernel/random/boot_id")
        let before = framesShown(app)
        XCUIDevice.shared.press(.home)
        // (the application's state reaches the test on the main run loop)
        let left = expectation(for: NSPredicate(format: "state != %d", XCUIApplication.State.runningForeground.rawValue),
                               evaluatedWith: app)
        wait(for: [left], timeout: 30)
        Thread.sleep(forTimeInterval: Self.backgroundSeconds)
        app.activate()
        XCTAssertTrue(app.wait(for: .runningForeground, timeout: 60), "the app on the screen again")
        XCTAssertTrue(display.waitForExistence(timeout: 30), "the guest screen as it was left")
        XCTAssertTrue(running(app, timeout: 30), "the same guest, still running: \(state(app))")
        XCTAssertEqual(try sh("getprop sys.boot_completed"), "1")
        XCTAssertEqual(try sh("cat /proc/sys/kernel/random/boot_id"), boot, "the guest did not boot again")
        tapPanel(app, "guest.key.home")
        let launcher = focused(contains: "com.android.launcher3/", timeout: 60)
        XCTAssertTrue(launcher.ok, "the launcher has the focus after Home: \(launcher.last)")
        XCTAssertTrue(Self.wait(timeout: 30) { Self.lit(display) > 0.2 }, "the display lit (\(Self.lit(display)))")
        let after = framesShown(app)
        XCTAssertGreaterThan(after, before, "frames shown after the return (\(before) before the background)")
        attach(XCUIScreen.main.screenshot(), "back from the background")
    }

    /// Restart (the power menu) boots the guest again; Stop, confirmed, stops it
    @MainActor
    private func restartAndStop(_ app: XCUIApplication) throws {
        let boot = try sh("cat /proc/sys/kernel/random/boot_id")
        tapPower(app, "guest.restart")
        XCTAssertTrue(Self.wait(timeout: 120) { !self.backEnabled(app) }, "the guest stopped for the restart")
        XCTAssertTrue(running(app, timeout: 900), "running again after the restart: \(state(app))")
        let again = GuestAdb.poll(port: port, "cat /proc/sys/kernel/random/boot_id", timeout: 120, interval: 3) {
            !$0.isEmpty && $0.trimmingCharacters(in: .whitespacesAndNewlines) != boot
        }
        XCTAssertTrue(again.ok, "a new boot after the restart: \(again.last)")
        tapPower(app, "guest.stop")
        let confirm = app.buttons["guest.stop.confirm"]
        XCTAssertTrue(confirm.waitForExistence(timeout: 10), "Stop asks first")
        confirm.tap()
        XCTAssertTrue(Self.wait(timeout: 120) { !self.backEnabled(app) }, "the guest stopped: \(state(app))")
        // (a shell that fails: nothing listens on the forward any more)
        var answer = ""
        let gone = Self.wait(timeout: 60, interval: 3) {
            do {
                answer = try GuestAdb.shell(port: self.port, "echo up", timeout: 10)
                return false
            } catch {
                return true
            }
        }
        XCTAssertTrue(gone, "adb no longer answers after Stop: \(answer)")
    }

    // ---- the panel's helpers ----

    /// An element by its identifier, of any type
    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any)[id]
    }

    /// The panel open (a tap on its handles when it is collapsed)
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

    /// A tap on a key of the panel, opened first
    @MainActor
    private func tapPanel(_ app: XCUIApplication, _ id: String) {
        openPanel(app)
        let key = element(app, id)
        XCTAssertTrue(key.waitForExistence(timeout: 5), "the panel's \(id)")
        key.tap()
    }

    /// An item of the power menu
    @MainActor
    private func tapPower(_ app: XCUIApplication, _ id: String) {
        tapPanel(app, "guest.power")
        let item = app.buttons[id]
        XCTAssertTrue(item.waitForExistence(timeout: 5), "the power menu's \(id)")
        item.tap()
    }

    /// The panel's Back key is enabled: the guest runs
    @MainActor
    private func backEnabled(_ app: XCUIApplication) -> Bool {
        GuestStart.runs(app)
    }

    /// Waits until the guest runs (the panel's keys enabled)
    @MainActor
    private func running(_ app: XCUIApplication, timeout: TimeInterval) -> Bool {
        Self.wait(timeout: timeout, interval: 3) { self.backEnabled(app) }
    }

    /// The guest's state as the power button says it (for messages)
    @MainActor
    private func state(_ app: XCUIApplication) -> String {
        let power = element(app, "guest.power")
        return power.exists ? String(describing: power.value ?? "") : ""
    }

    /// The frames the guest posted (the settings sheet's Frames)
    @MainActor
    private func framesShown(_ app: XCUIApplication) -> Int {
        tapPanel(app, "guest.settings")
        let frames = app.staticTexts["guest.settings.frames"]
        let n = frames.waitForExistence(timeout: 10) ? Int(frames.label.filter(\.isNumber)) ?? 0 : 0
        let done = app.buttons["guest.settings.done"]
        if done.exists { done.tap() }
        _ = done.waitForNonExistence(timeout: 10)
        return n
    }

    /// An input method's composition, with VAN_UI_PINYIN=1: the current
    /// keyboard is Pinyin, whose keys n, i, h, a, o compose "ni hao"
    /// (marked text: shown over the display, clear of the panel, nothing
    /// sent), and whose candidate 你好 commits it (pasted). Without it the
    /// test notes that it did not run this.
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
        let clear = openPanel(app).frame
        XCTAssertFalse(clear.intersects(overlay.frame), "the panel \(clear) clear of the composition \(overlay.frame)")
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

    /// Polls `done` every `interval` seconds until it holds, up to `timeout` s
    @MainActor
    private static func wait(timeout: TimeInterval, interval: TimeInterval = 0.5, _ done: () -> Bool) -> Bool {
        let end = Date().addingTimeInterval(timeout)
        while !done() {
            if Date() >= end { return false }
            RunLoop.current.run(until: Date().addingTimeInterval(interval))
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
        let out = (try? sh("dumpsys input | grep -A12 RecentQueue | grep -oE 'eventTime=[0-9]+|action=[A-Z_]+|pointers=\\[[^]]*\\]'"))
        return out?.replacingOccurrences(of: "\n", with: " ") ?? "(none read)"
    }

    /// The music stream's volume index (`cmd media_session volume`)
    private func musicVolume() throws -> Int {
        let out = try sh(Self.volume)
        return try XCTUnwrap(Self.volumeIndex(out), "the music volume: \(out)")
    }

    private static let volume = "cmd media_session volume --stream 3 --get"

    /// "volume is 5 in range [0..15]"
    static func volumeIndex(_ out: String) -> Int? {
        out.firstMatch(of: /volume is (\d+)/).flatMap { Int($0.1) }
    }

    /// The ages (ms) of the motion events in the input dispatcher's recent queue
    static func motionAges(_ queue: String) -> [Double] {
        queue.split(separator: "\n").filter { $0.contains("MotionEvent") }.compactMap { line in
            line.firstMatch(of: /age=(\d+(?:\.\d+)?)ms/).flatMap { Double($0.1) }
        }
    }

    /// The key codes the navigation keys' checks count
    private static let appSwitch = 187, homeKey = 3

    /// The guest's key presses (DOWN) since `t0` in the input
    /// dispatcher's recent queue, by Android key code
    private func keysDown(since t0: Date) throws -> [Int: Int] {
        // (the events reach the dispatcher's recent queue once dispatched)
        Thread.sleep(forTimeInterval: 1)
        let queue = try sh("dumpsys input | grep -A12 RecentQueue")
        return Self.keysDown(queue, youngerThan: Date().timeIntervalSince(t0) * 1000)
    }

    /// The DOWN key events in the input dispatcher's recent queue younger
    /// than `ms`, counted by key code ("KeyEvent(..., action=DOWN, ...,
    /// keyCode=KEYCODE_HOME(3), ...), ..., age=12ms")
    static func keysDown(_ queue: String, youngerThan ms: Double) -> [Int: Int] {
        var out: [Int: Int] = [:]
        for line in queue.split(separator: "\n") where line.contains("KeyEvent") && line.contains("action=DOWN") {
            guard let code = line.firstMatch(of: /keyCode=[A-Za-z0-9_]*\((\d+)\)/).flatMap({ Int($0.1) }),
                  let age = line.firstMatch(of: /age=(\d+(?:\.\d+)?)ms/).flatMap({ Double($0.1) }), age < ms
            else { continue }
            out[code, default: 0] += 1
        }
        return out
    }

    /// The launcher's overview (Recents)
    private static let overview = "com.android.launcher3:id/overview_panel"

    /// The window hierarchy (uiautomator), from a dump written anew: empty
    /// when the dump wrote nothing (uiautomator reports success all the
    /// same, and an earlier dump's file would be read)
    private static let dump = "f=/data/local/tmp/van-ui.xml; rm -f $f; uiautomator dump $f >/dev/null 2>&1; "
        + "[ -s $f ] && cat $f"
    /// Every window's hierarchy (the status bar's and the navigation bar's too)
    private static let windowsDump = "f=/data/local/tmp/van-ui-windows.xml; rm -f $f; "
        + "uiautomator dump --windows $f >/dev/null 2>&1; [ -s $f ] && cat $f"

    /// The guest screen's safe area on the screen: its accessibility value
    /// ("safe area x y width height", points in the guest screen;
    /// GuestScreenRoom.safeAreaValue) moved to the element's origin
    @MainActor
    static func safeArea(_ screen: XCUIElement) -> CGRect? {
        guard let text = screen.value as? String, text.hasPrefix("safe area ") else { return nil }
        let v = text.dropFirst(10).split(separator: " ").compactMap { Double($0) }
        guard v.count == 4 else { return nil }
        let origin = screen.frame.origin
        return CGRect(x: origin.x + v[0], y: origin.y + v[1], width: v[2], height: v[3])
    }

    /// The bounds of the node with a resource id
    static func node(_ xml: String, _ id: String) -> CGRect? {
        nodes(xml).first { $0["resource-id"] == id }.flatMap(bounds)
    }

    /// The navigation bar's key whose resource id ends in `suffix`
    /// (SystemUI's navigation bar, or the launcher's taskbar's buttons)
    static func navigationKey(_ xml: String, _ suffix: String) -> CGRect? {
        nodes(xml).first {
            ["com.android.systemui", "com.android.launcher3"].contains($0["package"] ?? "")
                && ($0["resource-id"] ?? "").hasSuffix(suffix) && bounds($0) != nil
        }.flatMap(bounds)
    }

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

    /// A node's bounds ("[x1,y1][x2,y2]", display pixels); nil when empty
    static func bounds(_ node: [String: String]) -> CGRect? {
        let v = (node["bounds"] ?? "").split(whereSeparator: { "[],".contains($0) }).compactMap { Double($0) }
        guard v.count == 4, v[2] > v[0], v[3] > v[1] else { return nil }
        return CGRect(x: v[0], y: v[1], width: v[2] - v[0], height: v[3] - v[1])
    }

    /// The centre of a node's bounds (display pixels)
    static func center(_ node: [String: String]) -> CGPoint? {
        bounds(node).map { CGPoint(x: $0.midX, y: $0.midY) }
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

    private static let side = 24

    /// The centred square of an image, grey, `side` pixels a side
    static func gray(_ image: UIImage) -> [Double] {
        guard let cg = image.cgImage else { return [] }
        let s = min(cg.width, cg.height)
        guard let square = cg.cropping(to: CGRect(x: (cg.width - s) / 2, y: (cg.height - s) / 2, width: s, height: s))
        else { return [] }
        var pixels = [UInt8](repeating: 0, count: side * side)
        let drawn = pixels.withUnsafeMutableBytes { buffer -> Bool in
            guard let context = CGContext(data: buffer.baseAddress, width: side, height: side, bitsPerComponent: 8,
                                          bytesPerRow: side, space: CGColorSpaceCreateDeviceGray(),
                                          bitmapInfo: CGImageAlphaInfo.none.rawValue) else { return false }
            context.draw(square, in: CGRect(x: 0, y: 0, width: side, height: side))
            return true
        }
        return drawn ? pixels.map { Double($0) / 255 } : []
    }

    /// A grey square turned a quarter clockwise
    static func rotated(_ g: [Double]) -> [Double] {
        guard g.count == side * side else { return g }
        var out = g
        for y in 0..<side {
            for x in 0..<side { out[x * side + (side - 1 - y)] = g[y * side + x] }
        }
        return out
    }

    /// The mean difference of two grey squares
    static func distance(_ a: [Double], _ b: [Double]) -> Double {
        guard a.count == b.count, !a.isEmpty else { return .infinity }
        return zip(a, b).map { abs($0 - $1) }.reduce(0, +) / Double(a.count)
    }

    /// A guest pixel's point on the screen, the display drawn at `frame`
    static func onScreen(_ p: CGPoint, _ size: CGSize, _ frame: CGRect) -> CGPoint {
        guard size.width > 0, size.height > 0 else { return .zero }
        return CGPoint(x: frame.minX + p.x * frame.width / size.width, y: frame.minY + p.y * frame.height / size.height)
    }

    /// A tap at a guest pixel of the display (the element is where it is drawn)
    @MainActor
    private func tap(_ display: XCUIElement, at p: CGPoint) {
        // the element's frame is where the display is drawn (aspect-fit,
        // or filling the screen within a point of its aspect)
        let frame = display.frame
        let x = p.x * frame.width / guestSize.width
        let y = p.y * frame.height / guestSize.height
        display.coordinate(withNormalizedOffset: .zero).withOffset(CGVector(dx: x, dy: y)).tap()
    }

    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }

    private func attach(_ image: UIImage, _ name: String) {
        let a = XCTAttachment(image: image)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}
