// SPDX-License-Identifier: GPL-2.0-or-later
//
// Android paused in the background on the iPhone (README.md, The guest on
// the iPhone, Background; scripts/device-pause-test.sh, which runs this
// test and then reads the session log): skipped unless VAN_UI_PAUSE=1.
// The app launched with -VANAutoStart YES boots the Device tab's image
// (its data kept) with its adb forward on VAN_UI_ADB_PORT (default
// 15573), which the test reaches on the phone's loopback. Once Android
// runs: its boot id and boot clock (/proc/uptime); the home button; in the
// background the guest's adb does not answer within 10 s, 20 s on (the
// guest paused; its adbd parked); after VAN_UI_PAUSE_SECONDS (default 60)
// the app activated again: the guest screen as it was, the same boot id
// (no reboot), adb answering within 30 s, the guest's boot clock on by the
// time away within 5 s, and the guest's monotonic clock (/proc/timer_list,
// through su: a userdebug image) on by at most 10 s of it, when su is
// there; then the guest's Home key (the panel's) and new frames shown
// within 30 s (the settings sheet's frame count, read before the
// background too). Lines "PAUSE <what> ..." on standard output give the
// times to the script.
import XCTest

final class GuestPauseDeviceUITests: XCTestCase {
    private var port: UInt16 = 15573
    private var seconds: TimeInterval = 60

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_PAUSE"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_PAUSE=1 (scripts/device-pause-test.sh)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        if let s = env["VAN_UI_PAUSE_SECONDS"].flatMap(TimeInterval.init), s >= 10 { seconds = s }
    }

    private func mark(_ line: String) {
        print("PAUSE \(line)")
    }

    /// The guest's boot clock (/proc/uptime) and, when su runs, its
    /// monotonic clock (/proc/timer_list's "now at"), in s
    private func clocks() throws -> (boot: Double, mono: Double?) {
        let out = try GuestAdb.shell(port: port,
                                     "cat /proc/uptime; su 0 grep -m1 'now at' /proc/timer_list 2>/dev/null", timeout: 30)
        let boot = Double(out.split(separator: " ").first ?? "") ?? -1
        var mono: Double?
        if let r = out.range(of: "now at ") {
            let digits = out[r.upperBound...].prefix { $0.isNumber }
            mono = Double(digits).map { $0 / 1e9 }
        }
        return (boot, mono)
    }

    @MainActor
    func testAndroidPausesInTheBackground() throws {
        let app = XCUIApplication()
        app.launchArguments = ["-VANAutoStart", "YES", "-VANAdbPort", String(port)]
        app.launch()
        let screen = element(app, "guest.screen")
        XCTAssertTrue(screen.waitForExistence(timeout: 120), "the guest screen")
        GuestStart.allowPrompts(app, timeout: 300)
        let booted = GuestAdb.poll(port: port, "getprop sys.boot_completed", timeout: 600, interval: 3) {
            $0.trimmingCharacters(in: .whitespacesAndNewlines) == "1"
        }
        XCTAssertTrue(booted.ok, "Android's boot completed: \(booted.last)")
        // a little of the guest's own work after the boot
        Thread.sleep(forTimeInterval: 15)
        let boot = try GuestAdb.shell(port: port, "cat /proc/sys/kernel/random/boot_id")
        let framesBefore = framesShown(app)
        let before = try clocks()
        let t0 = Date()
        mark("before boot \(before.boot) mono \(before.mono.map { String($0) } ?? "none") frames \(framesBefore)")
        attach(XCUIScreen.main.screenshot(), "running")

        XCUIDevice.shared.press(.home)
        let left = expectation(for: NSPredicate(format: "state != %d", XCUIApplication.State.runningForeground.rawValue),
                               evaluatedWith: app)
        wait(for: [left], timeout: 30)
        mark("background \(Date().timeIntervalSince(t0))")
        // paused 2 s on: the guest's adbd does not answer
        Thread.sleep(forTimeInterval: 20)
        let probe = Date()
        let answered = (try? GuestAdb.shell(port: port, "echo alive", timeout: 10)) ?? ""
        mark("probe in the background: \(answered.isEmpty ? "no answer" : "answered") after "
             + String(format: "%.1f s", Date().timeIntervalSince(probe)))
        XCTAssertFalse(answered.contains("alive"), "the guest answered in the background (not paused)")
        Thread.sleep(forTimeInterval: max(0, seconds - Date().timeIntervalSince(t0)))

        app.activate()
        XCTAssertTrue(app.wait(for: .runningForeground, timeout: 60), "the app on the screen again")
        let back = Date()
        mark("active \(back.timeIntervalSince(t0))")
        XCTAssertTrue(screen.waitForExistence(timeout: 30), "the guest screen as it was left")
        let again = GuestAdb.poll(port: port, "cat /proc/sys/kernel/random/boot_id", timeout: 30, interval: 1) {
            !$0.isEmpty
        }
        XCTAssertTrue(again.ok, "adb answers after the return: \(again.last)")
        mark(String(format: "adb answered %.1f s after the return", Date().timeIntervalSince(back)))
        XCTAssertEqual(again.last.trimmingCharacters(in: .whitespacesAndNewlines),
                       boot.trimmingCharacters(in: .whitespacesAndNewlines), "the same boot (no reboot)")
        let after = try clocks()
        let host = Date().timeIntervalSince(t0)
        mark("after boot \(after.boot) mono \(after.mono.map { String($0) } ?? "none") host \(host)")
        XCTAssertLessThan(abs((after.boot - before.boot) - host), 5,
                          "the boot clock gained the time away (\(after.boot - before.boot) s of \(host) s)")
        if let m0 = before.mono, let m1 = after.mono {
            XCTAssertLessThan(m1 - m0, host - seconds + 10,
                              "the monotonic clock left the pause out (\(m1 - m0) s of \(host) s)")
        }
        // the guest draws again: new frames after its Home key
        tapPanel(app, "guest.key.home")
        var framesAfter = framesShown(app)
        let drawing = Date()
        while framesAfter <= framesBefore, Date().timeIntervalSince(drawing) < 30 {
            Thread.sleep(forTimeInterval: 3)
            framesAfter = framesShown(app)
        }
        mark("frames \(framesBefore) before the background, \(framesAfter) after the return")
        XCTAssertGreaterThan(framesAfter, framesBefore, "new frames shown after the return")
        Thread.sleep(forTimeInterval: 3)
        attach(XCUIScreen.main.screenshot(), "back from the background")
    }

    /// The control panel, opened when it is not
    @MainActor
    private func openPanel(_ app: XCUIApplication) {
        let panel = element(app, "guest.panel")
        if !panel.exists {
            let handle = element(app, "guest.panel.handle")
            if handle.waitForExistence(timeout: 5) { handle.tap() }
            _ = panel.waitForExistence(timeout: 5)
        }
    }

    /// A tap on a key of the panel, opened first
    @MainActor
    private func tapPanel(_ app: XCUIApplication, _ id: String) {
        openPanel(app)
        let key = element(app, id)
        XCTAssertTrue(key.waitForExistence(timeout: 5), "the panel's \(id)")
        key.tap()
    }

    /// The frames shown so far (the settings sheet's count; 0 when it
    /// cannot be read)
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

    @MainActor
    private func element(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        app.descendants(matching: .any).matching(identifier: id).firstMatch
    }

    @MainActor
    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}
