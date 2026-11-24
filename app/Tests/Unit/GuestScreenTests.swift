// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's model (README.md, The guest screen): the "Fit this
// screen" display for several screens and safe areas, the settings that
// choose it (the iPhone's default, an explicit choice kept, the old default
// migrated).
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
}
