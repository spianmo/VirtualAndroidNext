// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host bridges in the guest (README.md, Host bridges; The guest on the
// Simulator): skipped unless the test runner's environment has
// VAN_UI_GUEST=1, as GuestUITests. The app boots the guest with the
// instance's default switches (scripts/test.sh granted the location and
// the microphone in the Simulator; GuestStart allows a prompt), then the
// guest's own tools, through its adb forward (GuestAdb), show:
//  - the time zone: persist.sys.timezone is this device's;
//  - the camera: vendor.qemu.sf.fake_camera is none, the ranchu camera
//    provider lists 1 camera and Google's emulated one 0, and Camera2's
//    preview shows the synthetic camera's colour bars (screencap: each bar
//    on at least 10000 pixels within 3 per channel; attached);
//  - the location: with Camera2's location request on, the gps provider's
//    last location in dumpsys location is VAN_UI_LATITUDE, VAN_UI_LONGITUDE
//    within 1e-5 (scripts/test.sh sets the Simulator's location there;
//    without them any gps location);
//  - the sensors: the device turned to landscape left, the accelerometer's
//    recent events in dumpsys sensorservice read the gravity along +x
//    (Camera2's orientation listener keeps it on), not the guest's
//    upright rest value; the guest screen stays portrait meanwhile
//    (attached); upright again, along +y;
//  - the battery: dumpsys battery's level and AC power are what UIDevice
//    says here (unknown: 100 % on AC);
//  - vibration: the runtime set the guest's vibrate_input_devices to 1
//    (its one guest setting, through the guest's adbd after the boot), and
//    a guest vibration (cmd vibrator_manager synced oneshot), which
//    dumpsys vibrator_manager shows forwarded to the input devices,
//    reaches the app's haptics (the guest settings' Statistics:
//    Vibrations at least 1);
//  - the microphone: 4 s recorded as root on the guest's sound card
//    (tinycap, card 0 device 0, the device its audio HAL uses: the board's
//    virtio-snd) are the app's microphone, the Simulator's synthetic
//    300 Hz tone (after its first half second: RMS of at least 1000, and
//    at least half of its 20 ms windows have at least half their power at
//    300 Hz; short windows, as the build server's checks, so a host that
//    drops or repeats a little of the tone still passes);
//  - the speaker: 2 s of a quiet constant level played as root on that
//    card (tinyplay; a level, not a tone: nothing to hear) reach the app's
//    speaker (AudioBridge's pull: the guest settings' Statistics: Sound
//    played up by at least 1.5 s; the sheet closed again);
//  - WebView: the licences screen (android.settings.LICENSE) opens in the
//    HTML viewer, which keeps the focus for 15 s with no ANR of it or of
//    WebView (attached).
// A crash or ANR dialog (media.c2's codec HAL's SIGSYS, the one known
// failure, when a native-stack dump asks it for a backtrace) is closed on
// the way (its Close app or Wait).
// Each wait is bounded.
import CoreGraphics
import ImageIO
import UIKit
import XCTest

final class GuestBridgesUITests: XCTestCase {
    private var port: UInt16 = 15555
    private var fix: (latitude: Double, longitude: Double)?

    override func setUpWithError() throws {
        continueAfterFailure = false
        let env = ProcessInfo.processInfo.environment
        guard env["VAN_UI_GUEST"] == "1" else {
            throw XCTSkip("set TEST_RUNNER_VAN_UI_GUEST=1 to boot the guest (a build with its frameworks)")
        }
        if let p = env["VAN_UI_ADB_PORT"].flatMap(UInt16.init) { port = p }
        if let lat = env["VAN_UI_LATITUDE"].flatMap(Double.init), let lon = env["VAN_UI_LONGITUDE"].flatMap(Double.init) {
            fix = (lat, lon)
        }
    }

    override func tearDown() {
        MainActor.assumeIsolated { XCUIDevice.shared.orientation = .portrait }
        super.tearDown()
    }

    @MainActor
    func testBridgesReachTheGuest() throws {
        XCUIDevice.shared.orientation = .portrait
        let app = XCUIApplication()
        app.launchArguments = ["-VANAdbPort", String(port)]
        app.launch()
        _ = GuestStart.start(app)
        XCTAssertTrue(GuestStart.running(app, timeout: 900), "the guest runs")
        // the launcher in front (a crash or ANR dialog of the known
        // failures, as Bluetooth's without a controller, closed)
        let launcher = settle(timeout: 240)
        XCTAssertTrue(launcher.ok, "the launcher has the focus: \(launcher.last)")

        // the time zone
        let zone = TimeZone.current.identifier
        let tz = GuestAdb.poll(port: port, "getprop persist.sys.timezone", timeout: 60, interval: 3) {
            $0.trimmingCharacters(in: .whitespacesAndNewlines) == zone
        }
        XCTAssertTrue(tz.ok, "persist.sys.timezone is \(zone): \(tz.last)")

        // the camera: the host's, not the guest's test scene
        XCTAssertEqual(try sh("getprop vendor.qemu.sf.fake_camera"), "none")
        let ranchu = try XCTUnwrap(Self.fqname(try sh("cat /vendor/etc/vintf/manifest/*camera.provider.ranchu*.xml")),
                                   "the ranchu camera provider's VINTF instance")
        let google = try XCTUnwrap(Self.fqname(try sh("cat /vendor/etc/vintf/manifest/*camera.provider*google*.xml")),
                                   "Google's camera provider's VINTF instance")
        let providers = Self.cameraProviders(try sh("dumpsys media.camera"))
        XCTAssertEqual(providers[ranchu], 1, "the ranchu provider lists the host camera: \(providers)")
        XCTAssertEqual(providers[google], 0, "Google's emulated camera lists none: \(providers)")
        try startCamera2()
        var counts: [String: Int] = [:]
        var preview: [UInt8] = []
        for _ in 0..<6 {
            Thread.sleep(forTimeInterval: 5)
            if dismiss(try dump()) { continue }
            preview = try GuestAdb.shellData(port: port, "screencap -p", timeout: 60)
            counts = Self.barCounts(png: preview, tolerance: 3)
            if counts.count == CameraBridgeColors.bars.count, counts.values.allSatisfy({ $0 >= 10000 }) { break }
        }
        attach(png: preview, "camera preview (guest)")
        attach(XCUIScreen.main.screenshot(), "camera preview")
        XCTAssertEqual(counts.count, CameraBridgeColors.bars.count, "the bars in the preview: \(counts)")
        XCTAssertTrue(counts.values.allSatisfy { $0 >= 10000 }, "each bar on 10000 pixels: \(counts)")

        // the location: Camera2's request runs the GNSS HAL
        let location = GuestAdb.poll(port: port, "dumpsys location", timeout: 180, interval: 5) { text in
            guard let l = Self.gpsLastLocation(text) else { return false }
            guard let fix = self.fix else { return true }
            return abs(l.latitude - fix.latitude) <= 1e-5 && abs(l.longitude - fix.longitude) <= 1e-5
        }
        XCTAssertTrue(location.ok, "the gps provider's last location is \(fix.map { "\($0)" } ?? "a fix"): "
                      + "\(Self.gpsLastLocation(location.last).map { "\($0)" } ?? "none")")

        // the sensors: the device's gravity, and the guest screen stays portrait
        let g = 9.80665
        XCUIDevice.shared.orientation = .landscapeLeft
        let turned = GuestAdb.poll(port: port, "dumpsys sensorservice", timeout: 60, interval: 3) {
            guard let v = Self.lastAccelerometer($0) else { return false }
            return abs(v[0] - g) < 0.1 && abs(v[1]) < 0.1 && abs(v[2]) < 0.1
        }
        if !turned.ok {
            // what the guest's sensor service had, and the device's orientation then
            let a = XCTAttachment(string: "UIDevice orientation \(XCUIDevice.shared.orientation.rawValue)\n" + turned.last)
            a.name = "sensorservice (accelerometer not turned)"
            a.lifetime = .keepAlways
            add(a)
        }
        XCTAssertTrue(turned.ok, "the accelerometer reads +x g with the device's right edge up: "
                      + "\(Self.lastAccelerometer(turned.last).map { "\($0)" } ?? "no events")")
        let display = app.descendants(matching: .any)["guest.display"]
        XCTAssertTrue(display.exists, "the display")
        XCTAssertGreaterThan(display.frame.height, display.frame.width, "the guest screen stays portrait: \(display.frame)")
        attach(XCUIScreen.main.screenshot(), "landscape")
        XCUIDevice.shared.orientation = .portrait
        let upright = GuestAdb.poll(port: port, "dumpsys sensorservice", timeout: 60, interval: 3) {
            guard let v = Self.lastAccelerometer($0) else { return false }
            return abs(v[0]) < 0.1 && abs(v[1] - g) < 0.1
        }
        XCTAssertTrue(upright.ok, "upright again: \(Self.lastAccelerometer(upright.last).map { "\($0)" } ?? "none")")

        // the battery: as UIDevice says (unknown: 100 % on AC)
        UIDevice.current.isBatteryMonitoringEnabled = true
        let level = UIDevice.current.batteryLevel, batteryState = UIDevice.current.batteryState
        let unknown = level < 0 || batteryState == .unknown
        let want = (level: unknown ? 100 : Int((level * 100).rounded()),
                    ac: unknown || batteryState == .charging || batteryState == .full)
        let battery = GuestAdb.poll(port: port, "dumpsys battery", timeout: 60, interval: 3) {
            Self.battery($0).map { $0.level == want.level && $0.ac == want.ac } ?? false
        }
        XCTAssertTrue(battery.ok, "dumpsys battery has level \(want.level), AC powered \(want.ac) "
                      + "(UIDevice: \(level), \(batteryState.rawValue)): \(battery.last)")

        // vibration: the runtime's one guest setting, then a guest
        // vibration to the app's haptics
        let setting = GuestAdb.poll(port: port, "settings get system vibrate_input_devices", timeout: 240,
                                    interval: 5) { $0.trimmingCharacters(in: .whitespacesAndNewlines) == "1" }
        XCTAssertTrue(setting.ok, "the runtime set vibrate_input_devices to 1: \(setting.last)")
        _ = try sh("cmd vibrator_manager synced -f -d van-ui-test oneshot -a 300 200")
        let vibrations = settingsValue(app, "guest.settings.vibrations")
        let vibrated = expectation(for: NSPredicate(format: "label != '0'"), evaluatedWith: vibrations)
        wait(for: [vibrated], timeout: 30)
        let record = try sh("dumpsys vibrator_manager | grep van-ui-test")
        XCTAssertTrue(record.contains("forwarded_to_input_devices"), "forwarded to the input devices: \(record)")

        // the microphone: the app's tone on the guest's sound card
        _ = try sh("input keyevent KEYCODE_HOME")
        // (the image's tinycap records until it is interrupted: its SIGINT ends the file)
        let wav = try GuestAdb.shellData(port: port, "su 0 timeout -s INT 4 tinycap \(Self.micFile) -D 0 -d 0 -c 1 "
                                         + "-r 48000 -b 16 >/dev/null 2>&1; su 0 cat \(Self.micFile)", timeout: 90)
        let mic = Self.tone(wav: wav, rate: 48000, hz: 300, skipSeconds: 0.5)
        XCTAssertGreaterThanOrEqual(mic.seconds, 2, "4 s recorded: \(wav.count) bytes")
        XCTAssertGreaterThanOrEqual(mic.rms, 1000, "the app's microphone tone, not silence: rms \(mic.rms)")
        XCTAssertGreaterThanOrEqual(mic.tonal * 2, max(mic.windows, 100),
                                    "20 ms windows at 300 Hz: \(mic.tonal) of \(mic.windows) (rms \(mic.rms))")
        // the speaker: 2 s of the guest's frames pulled by the app's engine
        let sound = settingsValue(app, "guest.settings.sound")
        let before = Self.soundSeconds(sound.label)
        _ = try GuestAdb.shell(port: port, "\(Self.levelWav(seconds: 2)); su 0 timeout 30 tinyplay \(Self.speakerFile) "
                               + "-D 0 -d 0 >/dev/null 2>&1; echo done", timeout: 90)
        var after = Self.soundSeconds(sound.label)
        let heard = Date().addingTimeInterval(20)
        while after - before < 1.5, Date() < heard {
            Thread.sleep(forTimeInterval: 1)
            after = Self.soundSeconds(sound.label)
        }
        XCTAssertGreaterThanOrEqual(after - before, 1.5, "the speaker played the guest's 2 s: \(sound.label)")
        closeSettings(app)

        // WebView: the licences in the HTML viewer, no ANR
        let anrsBefore = try webViewANRs()
        _ = try sh("am start -a android.settings.LICENSE")
        let viewer = focused(contains: "com.android.htmlviewer", timeout: 120)
        XCTAssertTrue(viewer.ok, "the HTML viewer has the focus: \(viewer.last)")
        // 15 s: no ANR dialog of the viewer (another known failure's dialog closed)
        let watched = Date().addingTimeInterval(15)
        var f = viewer.last
        while Date() < watched {
            Thread.sleep(forTimeInterval: 3)
            f = try sh("dumpsys window | grep -E 'mCurrentFocus'")
            let lower = f.lowercased()
            XCTAssertFalse(lower.contains("not responding") && (lower.contains("htmlviewer") || lower.contains("webview")),
                           "no ANR dialog of the HTML viewer: \(f)")
            if f.contains("Application Error") || f.contains("Application Not Responding") { _ = dismiss(try dump()) }
        }
        let still = focused(contains: "com.android.htmlviewer", timeout: 30)
        XCTAssertTrue(still.ok, "the HTML viewer keeps the focus: \(still.last)")
        attach(XCUIScreen.main.screenshot(), "licences")
        XCTAssertEqual(try webViewANRs(), anrsBefore, "no ANR of the HTML viewer or WebView")
        XCTAssertTrue(GuestStart.runs(app), "the guest still runs")
    }

    // ---- the guest settings sheet ----

    /// A value of the guest settings' Statistics section, the sheet opened
    /// from the panel (its gear) and scrolled to it
    @MainActor
    private func settingsValue(_ app: XCUIApplication, _ id: String) -> XCUIElement {
        // the button (its toolbar item's container carries the identifier too)
        let done = app.buttons["guest.settings.done"]
        if !done.exists {
            XCTAssertTrue(GuestStart.runs(app), "the panel, the guest running")
            GuestStart.element(app, "guest.settings").tap()
            XCTAssertTrue(done.waitForExistence(timeout: 10), "the guest settings")
        }
        let value = GuestStart.element(app, id)
        for _ in 0..<8 where !value.exists {
            app.swipeUp()
        }
        XCTAssertTrue(value.waitForExistence(timeout: 5), "the guest settings' \(id)")
        return value
    }

    /// The guest settings sheet closed (Done), when it is up
    @MainActor
    private func closeSettings(_ app: XCUIApplication) {
        let done = app.buttons["guest.settings.done"]
        guard done.exists else { return }
        done.tap()
        let gone = XCTNSPredicateExpectation(predicate: NSPredicate(format: "exists == false"), object: done)
        XCTAssertEqual(XCTWaiter.wait(for: [gone], timeout: 10), .completed, "the guest settings closed")
    }

    // ---- the guest, through its adb forward ----

    private func sh(_ command: String) throws -> String {
        try GuestAdb.shell(port: port, command, timeout: 60).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func focused(contains name: String, timeout: TimeInterval) -> (ok: Bool, last: String) {
        GuestAdb.poll(port: port, "dumpsys window | grep -E 'mCurrentFocus'", timeout: timeout, interval: 3) {
            $0.contains(name)
        }
    }

    /// Waits until the launcher has the focus, closing the crash and ANR
    /// dialogs of the known failures meanwhile
    private func settle(timeout: TimeInterval) -> (ok: Bool, last: String) {
        let end = Date().addingTimeInterval(timeout)
        var last = ""
        while Date() < end {
            last = (try? sh("dumpsys window | grep -E 'mCurrentFocus'")) ?? ""
            if last.contains("com.android.launcher3/") { return (true, last) }
            if last.contains("Application Error") || last.contains("Application Not Responding"),
               let xml = try? dump() {
                _ = dismiss(xml)
            }
            Thread.sleep(forTimeInterval: 3)
        }
        return (false, last)
    }

    /// The window hierarchy (uiautomator), from a dump written anew
    private func dump() throws -> String {
        try sh("f=/data/local/tmp/van-bridges-ui.xml; rm -f $f; uiautomator dump $f >/dev/null 2>&1; [ -s $f ] && cat $f")
    }

    /// Taps the node with this resource id (above the navigation bar);
    /// false when there is none
    @discardableResult
    private func tap(_ xml: String, _ id: String) throws -> Bool {
        guard let p = Self.point(xml, id) else { return false }
        _ = try sh("input tap \(Int(p.x)) \(Int(p.y))")
        return true
    }

    /// An ANR or crash dialog (the known failures of items still open)
    /// out of the way: Wait, or Close app; true when it tapped
    private func dismiss(_ xml: String) -> Bool {
        (try? tap(xml, "android:id/aerr_wait")) == true || (try? tap(xml, "android:id/aerr_close")) == true
    }

    /// Camera2 in front with its preview: its permissions granted, its
    /// first-run prompt answered with photo locations on
    private func startCamera2() throws {
        for p in ["CAMERA", "RECORD_AUDIO", "ACCESS_FINE_LOCATION", "ACCESS_COARSE_LOCATION"] {
            _ = try sh("pm grant com.android.camera2 android.permission.\(p)")
        }
        _ = try sh("am start -n com.android.camera2/com.android.camera.CameraLauncher")
        let end = Date().addingTimeInterval(240)
        while Date() < end {
            Thread.sleep(forTimeInterval: 3)
            let xml = try dump()
            if dismiss(xml) { continue }
            let nodes = GuestUITests.nodes(xml)
            if nodes.contains(where: { $0["resource-id"] == "com.android.camera2:id/confirm_button" }) {
                if nodes.contains(where: { $0["resource-id"] == "com.android.camera2:id/check_box" && $0["checked"] == "false" }) {
                    try tap(xml, "com.android.camera2:id/check_box")
                } else {
                    try tap(xml, "com.android.camera2:id/confirm_button")
                }
                continue
            }
            if nodes.contains(where: { $0["resource-id"] == "com.android.camera2:id/shutter_button" }) { return }
            if !(try sh("dumpsys window | grep -E 'mCurrentFocus'")).contains("com.android.camera2") {
                _ = try sh("am start -n com.android.camera2/com.android.camera.CameraLauncher")
            }
        }
        XCTFail("no Camera2 preview in 240 s")
    }

    /// The events log's ANRs of the HTML viewer or WebView
    private func webViewANRs() throws -> [String] {
        try sh("logcat -b events -d | grep am_anr").split(separator: "\n").map(String.init)
            .filter { $0.lowercased().contains("htmlviewer") || $0.lowercased().contains("webview") }
    }

    // ---- what the guest's tools print ----

    /// The centre of the node with this resource id, of its part above the
    /// navigation bar (a tap below its top is the bar's)
    static func point(_ xml: String, _ id: String) -> CGPoint? {
        let nodes = GuestUITests.nodes(xml)
        func bounds(_ n: [String: String]) -> [Double]? {
            let v = (n["bounds"] ?? "").split(whereSeparator: { "[],".contains($0) }).compactMap { Double($0) }
            return v.count == 4 ? v : nil
        }
        let navTop = nodes.first { $0["resource-id"] == "android:id/navigationBarBackground" }.flatMap(bounds)?[1]
        for n in nodes where n["resource-id"] == id {
            guard var b = bounds(n) else { continue }
            if let navTop { b[3] = min(b[3], navTop) }
            if b[2] > b[0], b[3] > b[1] { return CGPoint(x: (b[0] + b[2]) / 2, y: (b[1] + b[3]) / 2) }
        }
        return nil
    }

    /// A VINTF manifest's ICameraProvider instance
    static func fqname(_ xml: String) -> String? {
        guard let r = xml.range(of: #"<fqname>ICameraProvider/([^<]*)</fqname>"#, options: .regularExpression) else {
            return nil
        }
        return String(xml[r]).replacingOccurrences(of: "<fqname>ICameraProvider/", with: "")
            .replacingOccurrences(of: "</fqname>", with: "")
    }

    /// dumpsys media.camera: the cameras of each provider instance
    static func cameraProviders(_ text: String) -> [String: Int] {
        guard let re = try? NSRegularExpression(
            pattern: #"== Camera Provider HAL \S*?ICameraProvider/(\S+?)-\d+ \(.*?\) static info: (\d+) devices"#)
        else { return [:] }
        var out: [String: Int] = [:]
        for m in re.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
            guard let a = Range(m.range(at: 1), in: text), let b = Range(m.range(at: 2), in: text) else { continue }
            out[String(text[a])] = Int(text[b])
        }
        return out
    }

    /// dumpsys location: the gps provider's last location
    static func gpsLastLocation(_ text: String) -> (latitude: Double, longitude: Double)? {
        guard let at = text.range(of: "gps provider:\n"),
              let r = text[at.upperBound...].range(of: #"last location=Location\[gps -?[\d.]+,-?[\d.]+"#,
                                                    options: .regularExpression) else { return nil }
        let v = text[r].replacingOccurrences(of: "last location=Location[gps ", with: "").split(separator: ",")
        guard v.count == 2, let lat = Double(v[0]), let lon = Double(v[1]) else { return nil }
        return (lat, lon)
    }

    /// dumpsys sensorservice: the accelerometer's last recent event
    static func lastAccelerometer(_ text: String) -> [Double]? {
        guard let section = text.components(separatedBy: "Recent Sensor events:").dropFirst().first else { return nil }
        var inAccelerometer = false
        var last: [Double]?
        for line in section.split(separator: "\n", omittingEmptySubsequences: false) {
            // a sensor's line, then its events indented (a tab)
            let indented = line.first?.isWhitespace ?? true
            if !indented, line.contains(": last ") {
                inAccelerometer = line.hasPrefix("Goldfish 3-axis Accelerometer:")
                continue
            }
            if !indented { break }
            guard inAccelerometer, let close = line.firstIndex(of: ")"), line.contains("(ts=") else { continue }
            let values = line[line.index(after: close)...].split(separator: ",")
                .compactMap { Double($0.trimmingCharacters(in: .whitespaces)) }
            if values.count >= 3 { last = values }
        }
        return last
    }

    /// The guest's files of the audio checks
    static let micFile = "/data/local/tmp/van-ui-mic.wav"
    static let speakerFile = "/data/local/tmp/van-ui-level.wav"

    /// The shell command that writes `seconds` of 48 kHz stereo S16 at a
    /// constant 257 (the bytes 0x01) as a WAV file (speakerFile)
    static func levelWav(seconds: Int) -> String {
        let bytes = 48000 * 4 * seconds
        func le(_ v: Int, _ n: Int) -> [UInt8] { (0..<n).map { UInt8((v >> (8 * $0)) & 0xff) } }
        let header = Array("RIFF".utf8) + le(36 + bytes, 4) + Array("WAVEfmt ".utf8) + le(16, 4) + le(1, 2) + le(2, 2)
            + le(48000, 4) + le(48000 * 4, 4) + le(4, 2) + le(16, 2) + Array("data".utf8) + le(bytes, 4)
        let escaped = header.map { String(format: "\\%03o", $0) }.joined()
        return "printf '\(escaped)' > \(speakerFile); head -c \(bytes) /dev/zero | tr '\\000' '\\001' >> \(speakerFile)"
    }

    /// A WAV's 16-bit mono samples after `skipSeconds`: their length in
    /// seconds, RMS, and of their 20 ms windows how many have at least half
    /// their power at `hz` (Goertzel; a pure tone 1)
    static func tone(wav: [UInt8], rate: Int, hz: Double, skipSeconds: Double)
        -> (seconds: Double, rms: Double, tonal: Int, windows: Int) {
        var at = 12
        var data: ArraySlice<UInt8> = []
        while at + 8 <= wav.count {
            let id = String(decoding: wav[at..<at + 4], as: UTF8.self)
            let size = Int(wav[at + 4]) | Int(wav[at + 5]) << 8 | Int(wav[at + 6]) << 16 | Int(wav[at + 7]) << 24
            if id == "data" {
                data = wav[(at + 8)..<min(wav.count, at + 8 + max(0, size))]
                break
            }
            at += 8 + size + (size & 1)
        }
        guard wav.count >= 12, String(decoding: wav[0..<4], as: UTF8.self) == "RIFF" else { return (0, 0, 0, 0) }
        if data.isEmpty, wav.count > 44 { data = wav[44...] }  // a header tinycap did not finish
        let samples = stride(from: data.startIndex, to: data.endIndex - 1, by: 2).map {
            Double(Int16(bitPattern: UInt16(data[$0]) | UInt16(data[$0 + 1]) << 8))
        }
        let x = Array(samples.dropFirst(Int(skipSeconds * Double(rate))))
        let seconds = Double(samples.count) / Double(rate)
        guard !x.isEmpty else { return (seconds, 0, 0, 0) }
        let energy = x.reduce(0) { $0 + $1 * $1 }
        let w = 2 * Double.pi * hz / Double(rate), c = 2 * cos(w)
        let size = rate / 50
        var tonal = 0, windows = 0
        for start in stride(from: 0, to: x.count - size + 1, by: size) {
            var s1 = 0.0, s2 = 0.0, e = 0.0
            for v in x[start..<start + size] {
                let s0 = v + c * s1 - s2
                s2 = s1
                s1 = s0
                e += v * v
            }
            let power = s1 * s1 + s2 * s2 - c * s1 * s2
            windows += 1
            if e > 0, 2 * power / (Double(size) * e) >= 0.5 { tonal += 1 }
        }
        return (seconds, (energy / Double(x.count)).squareRoot(), tonal, windows)
    }

    /// The guest settings' Sound played ("<n.n> s", "<n.n> 秒"; 0 without
    /// a number)
    static func soundSeconds(_ label: String) -> Double {
        guard let r = label.range(of: #"[0-9]+([.,][0-9])?"#, options: .regularExpression) else { return 0 }
        return Double(label[r].replacingOccurrences(of: ",", with: ".")) ?? 0
    }

    /// dumpsys battery: the level and whether AC powers it
    static func battery(_ text: String) -> (level: Int, ac: Bool)? {
        var level: Int?, ac: Bool?
        for line in text.split(separator: "\n") {
            let t = line.trimmingCharacters(in: .whitespaces)
            if t.hasPrefix("level: ") { level = Int(t.dropFirst(7)) }
            if t.hasPrefix("AC powered: ") { ac = t.hasSuffix("true") }
        }
        guard let level, let ac else { return nil }
        return (level, ac)
    }

    /// The pixels of each colour bar in a PNG (within `tolerance` per channel)
    static func barCounts(png: [UInt8], tolerance: Int) -> [String: Int] {
        guard let source = CGImageSourceCreateWithData(Data(png) as CFData, nil),
              let image = CGImageSourceCreateImageAtIndex(source, 0, nil) else { return [:] }
        let w = image.width, h = image.height
        var pixels = [UInt8](repeating: 0, count: w * h * 4)
        let drawn = pixels.withUnsafeMutableBytes { buffer -> Bool in
            guard let space = CGColorSpace(name: CGColorSpace.sRGB),
                  let context = CGContext(data: buffer.baseAddress, width: w, height: h, bitsPerComponent: 8,
                                          bytesPerRow: w * 4, space: space,
                                          bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return false }
            context.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
            return true
        }
        guard drawn else { return [:] }
        var counts: [String: Int] = [:]
        for i in stride(from: 0, to: pixels.count, by: 4) {
            for bar in CameraBridgeColors.bars {
                if abs(Int(pixels[i]) - bar.r) <= tolerance && abs(Int(pixels[i + 1]) - bar.g) <= tolerance
                    && abs(Int(pixels[i + 2]) - bar.b) <= tolerance {
                    counts[bar.name, default: 0] += 1
                    break
                }
            }
        }
        return counts
    }

    // ---- attachments ----

    private func attach(_ shot: XCUIScreenshot, _ name: String) {
        let a = XCTAttachment(screenshot: shot)
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }

    private func attach(png: [UInt8], _ name: String) {
        let a = XCTAttachment(data: Data(png), uniformTypeIdentifier: "public.png")
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }
}

/// The synthetic camera's bars as a full-range decode shows them
/// (VirtualAndroidNext/Bridges/CameraBridge.swift, barColors)
enum CameraBridgeColors {
    static let bars: [(name: String, r: Int, g: Int, b: Int)] = [
        ("white", 255, 255, 255), ("yellow", 255, 255, 0), ("cyan", 0, 255, 255), ("green", 0, 255, 0),
        ("magenta", 255, 0, 255), ("red", 255, 0, 0), ("blue", 0, 0, 255),
    ]
}
