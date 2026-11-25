// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's model (README.md, Guest screen): the "Fit this
// screen" display for several screens and safe areas, the settings that
// choose it (the iPhone's default, an explicit choice kept, the old default
// migrated); the panel's track, the composition's place (at the display's
// top with the Android keyboard, whose keys fill its bottom) and the room
// the panel keeps free for it.
import CoreGraphics
import Foundation
import XCTest

final class GuestScreenTests: XCTestCase {
    /// Settings decoded as the app loads them, with the iPhone's default
    private func decode(_ json: String, defaultSkin: String = AppSettings.fitSkin) throws -> AppSettings {
        let decoder = JSONDecoder()
        decoder.userInfo[AppSettings.defaultSkinKey] = defaultSkin
        return try decoder.decode(AppSettings.self, from: Data(json.utf8))
    }

    func testFitThisScreen() throws {
        struct Case {
            var name: String
            var metrics: ScreenMetrics
            var skin: String
            var density: UInt32
        }
        let cases = [
            // portrait safe areas of the guest screen (the status bar hidden)
            Case(name: "iPhone 17 Pro Max", metrics: ScreenMetrics(pixelWidth: 1320, safeWidth: 440, safeHeight: 860),
                 skin: "1080x2112", density: 400),
            Case(name: "iPhone 17 Pro", metrics: ScreenMetrics(pixelWidth: 1206, safeWidth: 402, safeHeight: 778),
                 skin: "1080x2088", density: 420),
            Case(name: "iPhone 16e", metrics: ScreenMetrics(pixelWidth: 1170, safeWidth: 390, safeHeight: 763),
                 skin: "1080x2112", density: 440),
            // narrower than 1080 pixels: the screen's width, a multiple of 8
            Case(name: "iPhone SE", metrics: ScreenMetrics(pixelWidth: 750, safeWidth: 375, safeHeight: 667),
                 skin: "744x1320", density: 320),
            Case(name: "iPad Pro 13-inch", metrics: ScreenMetrics(pixelWidth: 2064, safeWidth: 1032, safeHeight: 1332),
                 skin: "1080x1392", density: 160),
        ]
        for c in cases {
            let fit = try XCTUnwrap(c.metrics.fit, c.name)
            XCTAssertEqual(fit.skin, c.skin, c.name)
            XCTAssertEqual(fit.density, c.density, c.name)
            XCTAssertEqual(fit.note, AppSettings.fitNote, c.name)
            let wh = fit.skin.split(separator: "x").compactMap { Int($0) }
            XCTAssertEqual(wh.count, 2, c.name)
            XCTAssertEqual(wh[0] % 8, 0, c.name)
            XCTAssertEqual(wh[1] % 8, 0, c.name)
            XCTAssertLessThanOrEqual(wh[0], 1080, c.name)
            // drawn aspect-fit in the safe area it fills it but for the
            // rounding to multiples of 8: at most 4 of its pixels
            let safe = CGSize(width: c.metrics.safeWidth, height: c.metrics.safeHeight)
            let r = GuestDisplayGeometry(guest: CGSize(width: wh[0], height: wh[1]), view: safe).displayRect
            let pixels = CGFloat(wh[0]) / r.width
            XCTAssertLessThanOrEqual((safe.width - r.width) * pixels, 4, c.name)
            XCTAssertLessThanOrEqual((safe.height - r.height) * pixels, 4, c.name)
        }
        XCTAssertNil(ScreenMetrics(pixelWidth: 100, safeWidth: 375, safeHeight: 667).fit, "too few pixels")
        XCTAssertNil(ScreenMetrics(pixelWidth: 1170, safeWidth: 0, safeHeight: 763).fit, "no safe area")
        XCTAssertNil(ScreenMetrics(pixelWidth: 1170, safeWidth: .nan, safeHeight: 763).fit)
        XCTAssertNil(ScreenMetrics(pixelWidth: 1170, safeWidth: 390, safeHeight: .infinity).fit)
    }

    func testPortraitWindowMetrics() throws {
        // a Dynamic Island: its inset with the status bar shown or not
        let island = try XCTUnwrap(ScreenMetrics.portrait(width: 440, height: 956, insets: (62, 0, 34, 0),
                                                          pixelWidth: 1320, statusBarShown: true))
        XCTAssertEqual(island, ScreenMetrics(pixelWidth: 1320, safeWidth: 440, safeHeight: 860))
        // a home button: the status bar's inset alone, which the guest
        // screen does not have
        let se = try XCTUnwrap(ScreenMetrics.portrait(width: 375, height: 667, insets: (20, 0, 0, 0),
                                                      pixelWidth: 750, statusBarShown: true))
        XCTAssertEqual(se.safeHeight, 667)
        let hidden = try XCTUnwrap(ScreenMetrics.portrait(width: 375, height: 667, insets: (20, 0, 0, 0),
                                                          pixelWidth: 750, statusBarShown: false))
        XCTAssertEqual(hidden.safeHeight, 647)
        XCTAssertNil(ScreenMetrics.portrait(width: 956, height: 440, insets: (0, 62, 21, 62), pixelWidth: 1320,
                                            statusBarShown: false), "a landscape window")
    }

    func testDisplayChoiceSettings() throws {
        var s = AppSettings()
        XCTAssertEqual(AppSettings.displaySkins, ["fit", "720x1280", "1080x1920", "1080x2340"])
        // not measured yet: the fitted display is the interpreter's default size
        s.skin = AppSettings.fitSkin
        XCTAssertEqual(s.display.skin, "720x1280")
        XCTAssertEqual(s.display.density, 320)
        XCTAssertEqual(s.display.note, AppSettings.fitNote)
        s.screen = ScreenMetrics(pixelWidth: 1320, safeWidth: 440, safeHeight: 860)
        XCTAssertEqual(s.display.title, "1080 × 2112 · 400 dpi (fit this screen)")
        var expected = Images.PrepareSettings()
        expected.skin = "1080x2112"
        expected.lcdDensity = 400
        expected.timezone = TimeZone.current.identifier
        XCTAssertEqual(s.prepareSettings(), expected, "prepare gets the fitted size")
        XCTAssertEqual(s.choice(for: "1080x2340").density, 440)
        XCTAssertFalse(s.displayChosen)
        s.chosenSkin = "1080x1920"
        XCTAssertTrue(s.displayChosen, "a pick is kept")
        XCTAssertEqual(s.skin, "1080x1920")

        // stored settings with the iPhone's default
        XCTAssertEqual(try decode("{}").skin, AppSettings.fitSkin, "new settings fill the screen")
        XCTAssertEqual(try decode(#"{"skin": "720x1280"}"#).skin, AppSettings.fitSkin,
                       "the old default, not chosen, becomes the new one")
        XCTAssertEqual(try decode(#"{"skin": "720x1280", "displayChosen": true}"#).skin, "720x1280",
                       "a chosen 720 x 1280 is kept")
        XCTAssertEqual(try decode(#"{"skin": "1080x1920"}"#).skin, "1080x1920", "another stored display is kept")
        XCTAssertEqual(try decode(#"{"skin": "100x100"}"#).skin, AppSettings.fitSkin, "outside the choices")
        XCTAssertEqual(try decode(#"{"skin": 7}"#).skin, AppSettings.fitSkin, "of the wrong type")
        // elsewhere (an iPad, the model tests' default) 720 x 1280 stays the default
        XCTAssertEqual(try decode("{}", defaultSkin: AppSettings.defaultSkin).skin, "720x1280")
        XCTAssertEqual(try decode(#"{"skin": "fit"}"#, defaultSkin: AppSettings.defaultSkin).skin, "fit")

        // the file: a fit display and its screen survive a round trip
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let file = dir.appendingPathComponent("settings.json")
        XCTAssertEqual(AppSettings.load(from: file, defaultSkin: AppSettings.fitSkin).skin, AppSettings.fitSkin,
                       "no file")
        XCTAssertEqual(AppSettings.load(from: file).skin, AppSettings.defaultSkin)
        var stored = AppSettings()
        stored.skin = AppSettings.fitSkin
        stored.screen = ScreenMetrics(pixelWidth: 1206, safeWidth: 402, safeHeight: 778)
        try stored.save(to: file)
        XCTAssertEqual(AppSettings.load(from: file), stored)
        XCTAssertEqual(AppSettings.load(from: file).display.skin, "1080x2088")
    }

    /// The panel collapses after its idle time and at a touch on the
    /// display, opens at a touch on it, never collapses by itself under
    /// VoiceOver and not by the timer while something holds it, and stays
    /// collapsed when a hold that closed it ends
    func testPanelCollapse() {
        var p = GuestPanelState(now: 100)
        XCTAssertTrue(p.expanded)
        XCTAssertEqual(p.idle, GuestPanelState.defaultIdle)
        XCTAssertEqual(p.deadline, 104)
        p.tick(at: 103.9)
        XCTAssertTrue(p.expanded, "before the idle time")
        p.interact(at: 103)
        XCTAssertEqual(p.deadline, 107, "an interaction starts the time anew")
        p.tick(at: 106)
        XCTAssertTrue(p.expanded)
        p.tick(at: 107)
        XCTAssertFalse(p.expanded, "idle")
        XCTAssertNil(p.deadline, "nothing to time while collapsed")
        p.interact(at: 200)
        XCTAssertTrue(p.expanded, "a tap on the handles")
        p.displayTouched()
        XCTAssertFalse(p.expanded, "a touch on the display")

        // held (its menu, a drag, the settings sheet): not by the timer, but
        // by a touch on the display; let go, the timer starts anew
        p.interact(at: 300)
        p.hold(true, at: 300)
        XCTAssertNil(p.deadline)
        p.tick(at: 1000)
        XCTAssertTrue(p.expanded)
        p.hold(false, at: 1000)
        XCTAssertTrue(p.expanded)
        XCTAssertEqual(p.deadline, 1004, "the time anew from the release")
        p.hold(true, at: 1001)
        p.displayTouched()
        XCTAssertFalse(p.expanded)
        // a swipe towards the edge (a drag holds the panel, then closes it):
        // the release leaves it collapsed
        p.interact(at: 2000)
        p.hold(true, at: 2000)
        p.displayTouched()
        p.hold(false, at: 2000.5)
        XCTAssertFalse(p.expanded, "closed by the swipe, not opened by its release")
        XCTAssertNil(p.deadline)

        // VoiceOver: never by itself
        var v = GuestPanelState(now: 0)
        v.voiceOver = true
        XCTAssertNil(v.deadline)
        v.tick(at: 1e6)
        v.displayTouched()
        XCTAssertTrue(v.expanded, "every action stays reachable")

        // no timer at all (-VANPanelIdleSeconds 0), a negative time is none
        var never = GuestPanelState(now: 0, idle: 0)
        XCTAssertNil(never.deadline)
        never.tick(at: 1e6)
        XCTAssertTrue(never.expanded)
        XCTAssertEqual(GuestPanelState(now: 0, idle: -3).idle, 0)
    }

    /// The panel's centre on its track: clamped to the room above the
    /// keyboard and the composition, kept as a position from 0 to 1
    func testPanelTrack() {
        // an iPhone 17 Pro's room (778 points), the open panel (258)
        let t = GuestPanelTrack(containerHeight: 778, height: 258)
        XCTAssertEqual(t.top, 8)
        XCTAssertEqual(t.bottom, 770)
        XCTAssertEqual(t.travel, 504)
        XCTAssertEqual(t.center(for: 0.5), 389, "centred")
        XCTAssertEqual(t.center(for: 0), 137, "at the top margin")
        XCTAssertEqual(t.center(for: 1), 641, "at the bottom margin")
        XCTAssertEqual(t.center(for: -2), 137)
        XCTAssertEqual(t.center(for: 7), 641)
        XCTAssertEqual(t.center(for: .nan), 389)
        XCTAssertEqual(t.position(forCenter: 389), 0.5, accuracy: 1e-9)
        XCTAssertEqual(t.position(forCenter: 0), 0, "dragged past the top")
        XCTAssertEqual(t.position(forCenter: 5000), 1, "dragged past the bottom")
        for p in [0.0, 0.25, 0.8, 1.0] {
            XCTAssertEqual(t.position(forCenter: t.center(for: p)), p, accuracy: 1e-9, "round trip \(p)")
        }
        // the keyboard up: the same position, higher, inside the room left
        let up = GuestPanelTrack(containerHeight: 440, height: 258)
        XCTAssertEqual(up.center(for: 1), 303)
        XCTAssertLessThanOrEqual(up.center(for: 1) + 129, 440 - 8)
        // the composition shown: its room kept free at the bottom
        let composing = GuestPanelTrack(containerHeight: 440, height: 258, reserved: 64)
        XCTAssertEqual(composing.bottom, 368)
        XCTAssertEqual(composing.center(for: 1), 239)
        // the composition shown at the top (the Android keyboard): its room
        // kept free there
        let top = GuestPanelTrack(containerHeight: 778, height: 258, reservedTop: 64)
        XCTAssertEqual(top.top, 72)
        XCTAssertEqual(top.bottom, 770)
        XCTAssertEqual(top.center(for: 0), 201)
        XCTAssertEqual(top.center(for: 1), 641)
        // a room lower than the panel: centred in it
        let small = GuestPanelTrack(containerHeight: 200, height: 258)
        XCTAssertEqual(small.travel, 0)
        XCTAssertEqual(small.center(for: 0), 100)
        XCTAssertEqual(small.center(for: 1), 100)
        XCTAssertEqual(small.position(forCenter: 30), 0.5)

        // kept in the settings, clamped when read
        var s = AppSettings()
        XCTAssertEqual(s.panelPosition, 0.5)
        s.panelPosition = 0.2
        s.statsOverlay = true
        let data = (try? JSONEncoder().encode(s)) ?? Data()
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: data), s)
        XCTAssertEqual(try decode(#"{"panelPosition": 3}"#).panelPosition, 1)
        XCTAssertEqual(try decode(#"{"panelPosition": -1}"#).panelPosition, 0)
        XCTAssertEqual(try decode(#"{"panelPosition": "top"}"#).panelPosition, 0.5)
        XCTAssertFalse(try decode("{}").statsOverlay)
    }

    /// The composition at the display's bottom, or at its top with the
    /// Android keyboard (its keys fill the bottom: the two never overlap);
    /// the panel keeps its room free only while it composes
    func testCompositionPlace() {
        let ios = GuestCompositionPlace(keyboard: .ios)
        XCTAssertFalse(ios.atTop)
        XCTAssertFalse(GuestCompositionPlace(keyboard: nil).atTop, "none chosen: the iOS keyboard")
        XCTAssertEqual(ios.reserved(composing: true, displayTop: 30).top, 0)
        XCTAssertEqual(ios.reserved(composing: true, displayTop: 30).bottom, GuestCompositionPlace.room)
        XCTAssertEqual(ios.reserved(composing: false, displayTop: 30).bottom, 0)
        let android = GuestCompositionPlace(keyboard: .android)
        XCTAssertTrue(android.atTop)
        XCTAssertEqual(android.reserved(composing: true, displayTop: 30).top, 30 + GuestCompositionPlace.room)
        XCTAssertEqual(android.reserved(composing: true, displayTop: 30).bottom, 0)
        XCTAssertEqual(android.reserved(composing: true, displayTop: -4).top, GuestCompositionPlace.room)
        XCTAssertEqual(android.reserved(composing: false, displayTop: 30).top, 0)
        XCTAssertEqual(android.clearTop, 0, "no statistics shown")
        // the statistics' card at the display's top: the composition below it
        let below = GuestCompositionPlace(keyboard: .android, statsHeight: 72)
        XCTAssertEqual(below.clearTop, 72)
        XCTAssertEqual(below.reserved(composing: true, displayTop: 30).top, 30 + 72 + GuestCompositionPlace.room)
        XCTAssertEqual(below.reserved(composing: false, displayTop: 30).top, 0)
        XCTAssertEqual(GuestCompositionPlace(keyboard: .android, statsHeight: -3).clearTop, 0)
        XCTAssertEqual(GuestCompositionPlace(keyboard: .android, statsHeight: .nan).clearTop, 0)
        // at the bottom the card is not in the way
        let iosStats = GuestCompositionPlace(keyboard: .ios, statsHeight: 72)
        XCTAssertEqual(iosStats.clearTop, 0)
        XCTAssertEqual(iosStats.reserved(composing: true, displayTop: 30).top, 0)
        XCTAssertEqual(GuestCompositionPlace(keyboard: nil, statsHeight: 72).clearTop, 0)
    }

    /// The panel's icons upright for the way the device is held
    func testIconAngle() {
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(1, previous: 90), 0, "portrait")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(3, previous: 0), 90, "landscape left: the top points left")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(4, previous: 0), -90, "landscape right")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(2, previous: 0), 180, "upside down")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(5, previous: 90), 90, "face up keeps the angle")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(6, previous: -90), -90, "face down keeps it")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(0, previous: 180), 180, "unknown keeps it")
        XCTAssertEqual(GuestDeviceOrientation.iconAngle(42, previous: 90), 90)
    }

    /// -VANPanelIdleSeconds (Debug builds)
    func testPanelIdleLaunchArgument() throws {
        let name = "GuestScreenTests-\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: name))
        defer { defaults.removePersistentDomain(forName: name) }
        XCTAssertNil(LaunchOptions.fromArguments(defaults).panelIdleSeconds, "the panel's default")
        defaults.set(10, forKey: "VANPanelIdleSeconds")
        XCTAssertEqual(LaunchOptions.fromArguments(defaults).panelIdleSeconds, 10)
        defaults.set(-5, forKey: "VANPanelIdleSeconds")
        XCTAssertEqual(LaunchOptions.fromArguments(defaults).panelIdleSeconds, 0)
    }

    /// The statistics: the CPU share of all cores between samples, its
    /// history, the memory against the limit, the frames per second and
    /// their texts in a locale's numbers
    func testStatistics() throws {
        let mib: UInt64 = 1 << 20
        var s = GuestStats(cores: 4)
        XCTAssertNil(s.cpu)
        XCTAssertNil(s.framesPerSecond)
        XCTAssertEqual(s.cpuText(), "–", "nothing sampled")
        s.add(ProcessSample(time: 10, cpu: 5, footprint: 900 * mib, available: 3100 * mib, frames: 100))
        XCTAssertNil(s.cpu, "one sample: no share yet")
        XCTAssertEqual(try XCTUnwrap(s.memoryShare), 0.225, accuracy: 1e-9)
        s.add(ProcessSample(time: 11, cpu: 7, footprint: 1000 * mib, available: 3000 * mib, frames: 160))
        XCTAssertEqual(try XCTUnwrap(s.cpu), 0.5, accuracy: 1e-9, "2 s of CPU in 1 s on 4 cores")
        XCTAssertEqual(s.framesPerSecond, 60)
        XCTAssertEqual(try XCTUnwrap(s.memoryShare), 0.25, accuracy: 1e-9)
        s.add(ProcessSample(time: 12, cpu: 20, footprint: 1000 * mib, available: 3000 * mib, frames: 160))
        XCTAssertEqual(s.cpu, 1, "at most all cores")
        XCTAssertEqual(s.framesPerSecond, 0, "no frame")
        s.add(ProcessSample(time: 13, cpu: 19, footprint: 1000 * mib, available: 3000 * mib, frames: 3))
        XCTAssertEqual(s.cpu, 0, "never below 0")
        XCTAssertNil(s.framesPerSecond, "a new boot numbers its frames anew")
        s.add(ProcessSample(time: 13, cpu: 30, footprint: 1000 * mib, available: 3000 * mib, frames: 3))
        XCTAssertEqual(s.cpuHistory.count, 3, "a sample at the same time adds no share")
        for i in 0..<40 {
            s.add(ProcessSample(time: 14 + Double(i), cpu: 30, footprint: 1000 * mib, available: 0, frames: 3))
        }
        XCTAssertEqual(s.cpuHistory.count, GuestStats.historyLength, "the sparkline's samples")
        XCTAssertNil(s.memoryShare, "no limit known (the Simulator, macOS)")

        let en = Locale(identifier: "en_US"), de = Locale(identifier: "de_DE")
        XCTAssertEqual(GuestStats.percent(0.5, locale: en), "50%")
        XCTAssertEqual(GuestStats.percent(0.004, locale: en), "0%")
        XCTAssertEqual(GuestStats.bytes(900 * mib, locale: en), "900 MB")
        XCTAssertEqual(GuestStats.bytes(4000 * mib, locale: en), "3.9 GB")
        XCTAssertEqual(GuestStats.bytes(4000 * mib, locale: de), "3,9 GB", "the locale's numbers")
        XCTAssertEqual(s.memoryText(locale: en), "1000 MB", "the footprint alone without a limit")
        var limited = GuestStats(cores: 1)
        limited.add(ProcessSample(time: 0, cpu: 0, footprint: 878 * mib, available: 3218 * mib, frames: 0))
        XCTAssertEqual(limited.memoryText(locale: en), "878 MB / 4.0 GB")
        XCTAssertEqual(limited.cpuText(locale: en), "–")

        // this process, sampled
        let now = try XCTUnwrap(ProcessSample.current(frames: 7))
        XCTAssertGreaterThan(now.footprint, 0)
        XCTAssertGreaterThan(now.cpu, 0)
        XCTAssertEqual(now.frames, 7)
        let later = try XCTUnwrap(ProcessSample.current(frames: 7))
        XCTAssertGreaterThanOrEqual(later.cpu, now.cpu)
        XCTAssertGreaterThanOrEqual(later.time, now.time)
    }
}
