// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's model: the vCPU and memory choices of the System sheet
// and their marks under several host memory limits, the Device features
// card's switches, state lines and keyboard, the per-device settings in
// settings.json (and a settings.json from before them; the keys this build
// does not know kept, also beside the device's keyboard; each key written
// once, from its field), the Video and Web views cards' switches (the
// latter's option line, session log line and words), the backup exclusion
// of the app's data, and a device's storage usage.
import Foundation
import XCTest

@MainActor
final class DeviceSettingsTests: XCTestCase {
    // MARK: vCPUs and memory

    func testVcpuChoicesFollowTheHostsCores() {
        let phone = DeviceResources(cores: 6, availableMiB: nil)
        XCTAssertEqual(phone.vcpuRange, 1...6)
        XCTAssertEqual(phone.defaultVcpus, 4, "the runtime's default: 4 from 4 cores on")
        XCTAssertEqual(phone.vcpus(0), 4)
        XCTAssertEqual(phone.vcpus(2), 2)
        XCTAssertEqual(DeviceResources(cores: 12, availableMiB: nil).vcpuRange, 1...8, "at most 8")
        XCTAssertEqual(DeviceResources(cores: 4, availableMiB: nil).defaultVcpus, 4)
        let small = DeviceResources(cores: 2, availableMiB: nil)
        XCTAssertEqual(small.vcpuRange, 1...2)
        XCTAssertEqual(small.defaultVcpus, 1)
        XCTAssertEqual(DeviceResources(cores: 0, availableMiB: nil).vcpuRange, 1...1)
    }

    /// The runtime's rule on the memory the process may use at a start
    /// (runtime/src/instance.h fit_guest_ram(), whose own cases these are:
    /// runtime/tests/test_config.cpp), and the marks of the System sheet's
    /// sizes under it
    func testMemoryFollowsTheRuntimesRule() {
        func fit(_ mib: UInt64, _ available: UInt64) -> UInt64 {
            DeviceResources(cores: 6, availableMiB: available).fittedRam(mib)
        }
        // an iPhone with increased-memory-limit (6136 MiB available at launch)
        XCTAssertEqual(fit(4096, 6136), 4096)
        XCTAssertEqual(fit(6144, 6136), 4352)
        // without it (3369 MiB)
        XCTAssertEqual(fit(4096, 3369), 1792)
        XCTAssertEqual(fit(1500, 3369), 1500)
        // the margin and the minimum
        XCTAssertEqual(fit(4096, 1536 + 1024), 1024)
        XCTAssertEqual(fit(4096, 1536 + 1023), 0)
        XCTAssertEqual(fit(4096, 0), 0)
        // a size that fits is kept as it is (not rounded)
        XCTAssertEqual(fit(4600, 6136), 4600)

        XCTAssertNil(DeviceResources(cores: 6, availableMiB: nil).mostMiB)
        XCTAssertEqual(DeviceResources(cores: 6, availableMiB: 6136).mostMiB, 4600)
        XCTAssertEqual(DeviceResources(cores: 6, availableMiB: 2559).mostMiB, 0)
        XCTAssertEqual(fit(8192, 1_000_000), 8192)
        XCTAssertEqual(DeviceResources(cores: 6, availableMiB: nil).fittedRam(8192), 8192, "no limit")
    }

    func testMemoryMarksOfTheSlidersSizes() {
        func marks(_ available: UInt64?, _ sizes: [UInt64] = [2048, 3072, 4096, 6144, 8192])
            -> [DeviceResources.MemoryLevel] {
            let r = DeviceResources(cores: 6, availableMiB: available)
            return sizes.map { r.memoryLevel($0) }
        }
        XCTAssertEqual(DeviceResources.ramSteps.first, 2048)
        XCTAssertEqual(DeviceResources.ramSteps.last, 8192)
        XCTAssertEqual(DeviceResources.ramSteps.count, 13, "512 MiB steps")
        // no limit (the Simulator, macOS): every size fits
        XCTAssertEqual(marks(nil), [.normal, .normal, .normal, .normal, .normal])
        // 6136 MiB available: 4600 MiB fit; 4096 within 512 MiB of it
        XCTAssertEqual(marks(6136), [.normal, .normal, .warning, .danger, .danger])
        XCTAssertEqual(marks(6136, [4088, 4089]), [.normal, .warning], "512 MiB beside it, or less")
        // 3369 MiB: 1833 MiB fit, every size of the slider is lowered
        XCTAssertEqual(marks(3369), [.danger, .danger, .danger, .danger, .danger])
        // 5000 MiB: 3464 MiB fit; 3072 close below it, 4096 above it
        XCTAssertEqual(marks(5000), [.normal, .warning, .danger, .danger, .danger])
        // 12 GiB (an iPad): every size fits with room
        XCTAssertEqual(marks(12288), [.normal, .normal, .normal, .normal, .normal])
        // too little for any guest: every size refused (0)
        XCTAssertEqual(marks(2400), [.danger, .danger, .danger, .danger, .danger])
        XCTAssertEqual(DeviceResources(cores: 6, availableMiB: 2400).fittedRam(2048), 0)
    }

    /// The System sheet's notes give sizes in GiB, rounded down to a tenth,
    /// beside the slider's GiB: never more than there is
    func testMemoryNotesInGiB() {
        XCTAssertEqual(ByteFormat.tenthsOfGiB(4608), 45, "4.5 GiB, the slider's tick")
        XCTAssertEqual(ByteFormat.tenthsOfGiB(4600), 44, "below the 4.5 GiB tick: 4.4")
        XCTAssertEqual(ByteFormat.tenthsOfGiB(1536), 15)
        XCTAssertEqual(ByteFormat.tenthsOfGiB(4352), 42)
        XCTAssertEqual(ByteFormat.tenthsOfGiB(6136), 59)
        XCTAssertEqual(ByteFormat.tenthsOfGiB(6144), 60)
        XCTAssertEqual(ByteFormat.tenthsOfGiB(1023), 9)
        XCTAssertEqual(ByteFormat.tenthsOfGiB(0), 0)
    }

    /// The labels of a stepped slider at accessibility text sizes: the
    /// first, the last and the selected one, no two others side by side
    func testSliderLabelsAtLargeText() {
        // vCPUs 1...8, 4 selected
        XCTAssertEqual(SliderLabels.shown(Array(0...7), selected: 3), [0, 3, 5, 7])
        // the first selected
        XCTAssertEqual(SliderLabels.shown(Array(0...7), selected: 0), [0, 2, 4, 7])
        // the last selected
        XCTAssertEqual(SliderLabels.shown(Array(0...7), selected: 7), [0, 2, 4, 7])
        // next to the first
        XCTAssertEqual(SliderLabels.shown(Array(0...7), selected: 1), [0, 1, 3, 5, 7])
        // memory 2...8 GiB by 512 MiB, whole GiB labelled; 4.5 GiB (no label) selected
        let gib = [0, 2, 4, 6, 8, 10, 12]
        XCTAssertEqual(SliderLabels.shown(gib, selected: 5), [0, 4, 8, 12])
        XCTAssertEqual(SliderLabels.shown(gib, selected: 6), [0, 6, 12], "5 GiB: its neighbours 4 and 6 GiB left out")
        XCTAssertEqual(SliderLabels.shown([], selected: 0), [])
        XCTAssertEqual(SliderLabels.shown([3], selected: 3), [3])
        for n in 2...13 {
            let labelled = Array(0..<n)
            for selected in labelled {
                let shown = SliderLabels.shown(labelled, selected: selected)
                XCTAssertTrue(shown.isSuperset(of: [0, n - 1, selected]), "\(n) \(selected)")
                for i in shown where i != selected && i + 1 < n && shown.contains(i + 1) && i + 1 != selected {
                    XCTFail("\(i) and \(i + 1) side by side (\(n), \(selected) selected)")
                }
            }
        }
    }

    // MARK: Device features

    /// Each row of the Device features card has a switch, the one of its
    /// own name, and every switch of the settings has its row; each is on
    /// by default but Notifications, off until the user turns it on
    func testDeviceFeatureSwitchesAreTheirRowsOwn() throws {
        let all = try JSONSerialization.jsonObject(with: JSONEncoder().encode(GuestPeripheralSwitches())) as? [String: Bool]
        XCTAssertEqual(Set(try XCTUnwrap(all).keys), Set(DeviceFeatures.ID.allCases.map(\.rawValue)),
                       "a switch for every row, a row for every switch")
        XCTAssertEqual(Set(DeviceFeatures.switches.keys), Set(DeviceFeatures.ID.allCases), "every row has its switch")
        let defaults = try XCTUnwrap(all)
        for (id, key) in DeviceFeatures.switches {
            var s = GuestPeripheralSwitches()
            let byDefault = id != .notifications
            XCTAssertEqual(s[keyPath: key], byDefault, "\(id) \(byDefault ? "on" : "off") by default")
            s[keyPath: key] = !byDefault
            let json = try XCTUnwrap(try JSONSerialization.jsonObject(with: JSONEncoder().encode(s)) as? [String: Bool])
            XCTAssertEqual(json.filter { defaults[$0.key] != $0.value }.map(\.key), [id.rawValue],
                           "\(id) writes its own switch")
            XCTAssertEqual(try JSONDecoder().decode(GuestPeripheralSwitches.self, from: JSONEncoder().encode(s)), s,
                           "\(id) changed read back")
        }
        // a device saved before the switch: off; a value of the wrong type: off
        let old = try JSONDecoder().decode(GuestPeripheralSwitches.self, from: Data(#"{"camera": true}"#.utf8))
        XCTAssertFalse(old.notifications)
        let odd = try JSONDecoder().decode(GuestPeripheralSwitches.self, from: Data(#"{"notifications": "yes"}"#.utf8))
        XCTAssertFalse(odd.notifications)
    }

    /// A device's switches saved before the Speaker, Motion and Vibration
    /// switches (no value for them, or one of the wrong type) read them as
    /// on, the others as saved
    func testSwitchesFromBeforeSpeakerMotionAndVibration() throws {
        let old = try JSONDecoder().decode(DeviceSettings.self, from: Data(#"""
            {"vcpus": 2, "peripherals": {"camera": false, "microphone": true, "location": false, "network": true}}
            """#.utf8))
        var want = GuestPeripheralSwitches()
        want.camera = false
        want.location = false
        XCTAssertEqual(old, DeviceSettings(vcpus: 2, peripherals: want))
        XCTAssertTrue(old.peripherals.speaker && old.peripherals.motion && old.peripherals.vibration)
        let odd = try JSONDecoder().decode(GuestPeripheralSwitches.self, from: Data(#"""
            {"speaker": "no", "motion": 0, "vibration": null, "network": false}
            """#.utf8))
        XCTAssertTrue(odd.speaker && odd.motion && odd.vibration, "a value of the wrong type: on")
        XCTAssertFalse(odd.network)
        // saved with them: kept
        var off = GuestPeripheralSwitches()
        off.speaker = false
        off.motion = false
        off.vibration = false
        let saved = try JSONEncoder().encode(DeviceSettings(peripherals: off))
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: saved).peripherals, off)
    }

    /// The Keyboard row: the device's keyboard, the app's default (the
    /// Android keyboard) while none was chosen, which is also the keyboard
    /// a start gives the guest, settings.json keeping none; a choice is
    /// kept in the device's settings beside the others (a device without
    /// its own gets the shared RAM, as device(_:) gives it) and reaches the
    /// running guest of that device at once, never another device's
    func testDeviceFeatureKeyboard() async throws {
        XCTAssertEqual(GuestKeyboardChoice.appDefault, .android)
        XCTAssertEqual(DeviceFeatures.keyboard(DeviceSettings()), .android, "none chosen: the Android keyboard")
        XCTAssertEqual(DeviceFeatures.keyboard(DeviceSettings(keyboard: .android)), .android)
        XCTAssertEqual(DeviceFeatures.keyboard(DeviceSettings(keyboard: .ios)), .ios)

        let root = try Fixtures.scratch(self, "keyboard")
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: nil)
        model.settings.ramMiB = 3072
        model.settings.devices["a-r1"] = DeviceSettings(vcpus: 2, includeInBackup: true)
        XCTAssertEqual(model.keyboard(for: "a-r1"), .android, "never chosen: the app's default")
        XCTAssertEqual(model.keyboard(for: "c-r1"), .android, "a device without settings too")
        XCTAssertNil(model.settings.keyboard(for: "a-r1"), "none stored")
        XCTAssertNil(model.settings.devices["c-r1"], "no entry made")
        let session = GuestSession()
        model.setKeyboard(.android, for: "a-r1", session: session)
        XCTAssertEqual(model.settings.device("a-r1"), DeviceSettings(vcpus: 2, includeInBackup: true, keyboard: .android))
        model.setKeyboard(.android, for: "b-r1", session: session)
        XCTAssertEqual(model.settings.device("b-r1"), DeviceSettings(ramMiB: 3072, keyboard: .android))
        XCTAssertNil(session.keyboard, "no guest of either device: nothing reached the session")
        XCTAssertEqual(AppSettings.load(from: model.paths.settingsFile).keyboard(for: "a-r1"), .android, "saved")

        // the session runs a-r1 (this build has no guest: its start fails,
        // its configuration stays the one started)
        let dir = root.appendingPathComponent("session", isDirectory: true)
        var config = GuestConfiguration(
            kernel: dir.appendingPathComponent("kernel"), gfx: dir.appendingPathComponent("gfx"),
            instance: dir.appendingPathComponent("instance", isDirectory: true),
            logs: dir.appendingPathComponent("logs", isDirectory: true), image: "a-r1")
        config.keyboard = model.keyboard(for: "a-r1")
        session.start(config) {}
        XCTAssertEqual(session.keyboard, .android, "the start's")
        model.setKeyboard(.ios, for: "b-r1", session: session)
        XCTAssertEqual(session.keyboard, .android, "another device's choice")
        model.setKeyboard(.ios, for: "a-r1", session: session)
        XCTAssertEqual(session.keyboard, .ios, "its own device's: at once")
        XCTAssertEqual(model.keyboard(for: "a-r1"), .ios, "the iOS keyboard chosen")
        let deadline = Date().addingTimeInterval(10)
        while session.isActive, Date() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
    }

    /// The state line of a switch row: iOS's refusal first, then the
    /// running Android's use, then iOS's question at the next start
    func testDeviceFeatureStates() {
        typealias S = DeviceFeatures.State
        func state(_ on: Bool, _ permission: GuestPermission?, _ inUse: Bool?) -> S {
            DeviceFeatures.state(on: on, permission: permission, inUse: inUse)
        }
        // refused by iOS: off in Settings while on, running or not
        XCTAssertEqual(state(true, .denied, nil), .offInSettings)
        XCTAssertEqual(state(true, .denied, false), .offInSettings)
        XCTAssertEqual(state(true, .denied, true), .offInSettings)
        XCTAssertEqual(state(false, .denied, nil), .none, "off: nothing to say")
        // Android runs
        XCTAssertEqual(state(true, .granted, true), .inUse)
        XCTAssertEqual(state(true, nil, true), .inUse, "no permission needed")
        XCTAssertEqual(state(false, .granted, true), .inUseUntilStop, "turned off since the start")
        XCTAssertEqual(state(true, .granted, false), .notInThisRun, "turned on since the start")
        XCTAssertEqual(state(true, .undecided, false), .notInThisRun)
        XCTAssertEqual(state(false, .granted, false), .none)
        // Android stopped
        XCTAssertEqual(state(true, .undecided, nil), .askedAtNextStart)
        XCTAssertEqual(state(false, .undecided, nil), .none)
        XCTAssertEqual(state(true, .granted, nil), .none)
        XCTAssertEqual(state(true, nil, nil), .none)
    }

    /// The process's own host: the Mac running the tests has no limit
    func testCurrentHost() {
        let r = DeviceResources.current()
        XCTAssertGreaterThan(r.cores, 0)
        XCTAssertNil(r.availableMiB, "macOS sets no memory limit")
    }

    // MARK: settings.json

    /// Each device has its own settings; a device without them gets the
    /// defaults with the old shared RAM setting, and the device's RAM goes
    /// into its prepare
    func testDeviceSettingsAreKeptPerInstance() throws {
        var s = AppSettings()
        XCTAssertEqual(s.device("a"), DeviceSettings())
        s.devices["a"] = DeviceSettings(vcpus: 2, ramMiB: 3072, includeInBackup: true)
        s.ramMiB = 6144
        XCTAssertEqual(s.device("a").vcpus, 2)
        XCTAssertEqual(s.device("b"), DeviceSettings(ramMiB: 6144), "no own settings: the shared RAM")
        XCTAssertEqual(s.prepareSettings(device: s.device("a")).ramMiB, 3072)
        XCTAssertEqual(s.prepareSettings(device: s.device("b")).ramMiB, 6144)
        XCTAssertEqual(s.prepareSettings().ramMiB, 6144)
        let data = try JSONEncoder().encode(s)
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: data), s)

        // a device entry with missing keys or values of the wrong type:
        // those take their defaults, the rest is kept
        let edited = Data(#"""
            {"devices": {"a": {"vcpus": 3}, "b": {"ramMiB": "big", "includeInBackup": true}, "c": {}},
             "skin": "1080x2340"}
            """#.utf8)
        let decoded = try JSONDecoder().decode(AppSettings.self, from: edited)
        XCTAssertEqual(decoded.device("a"), DeviceSettings(vcpus: 3))
        XCTAssertEqual(decoded.device("b"), DeviceSettings(includeInBackup: true))
        XCTAssertEqual(decoded.device("c"), DeviceSettings())
        XCTAssertEqual(decoded.skin, "1080x2340")
        // one unreadable entry (not an object): that device alone falls
        // back to the settings of a device without its own
        let broken = try JSONDecoder().decode(AppSettings.self, from: Data(#"""
            {"devices": {"a": {"vcpus": 3, "includeInBackup": true}, "b": 7, "c": null}, "ramMiB": 2048}
            """#.utf8))
        XCTAssertEqual(broken.device("a"), DeviceSettings(vcpus: 3, includeInBackup: true), "the readable entry kept")
        XCTAssertEqual(broken.device("b"), DeviceSettings(ramMiB: 2048))
        XCTAssertEqual(broken.device("c"), DeviceSettings(ramMiB: 2048))
        XCTAssertEqual(Set(broken.devices.keys), ["a"])
        // devices of the wrong type: none, the rest kept
        let wrong = try JSONDecoder().decode(AppSettings.self, from: Data(#"{"devices": [1], "ramMiB": 2048}"#.utf8))
        XCTAssertEqual(wrong.devices, [:])
        XCTAssertEqual(wrong.ramMiB, 2048)
    }

    /// Host video decoding: each device's switch, on by default (also in
    /// a device entry from before it), off where written so; prepare gets
    /// the profile's host_codecs option where the switch is on and this
    /// device decodes in hardware, never without a device
    func testHostVideoDecodingSwitch() throws {
        XCTAssertTrue(DeviceSettings().hostVideoDecoding)
        let before = try JSONDecoder().decode(DeviceSettings.self, from: Data(#"{"vcpus": 2}"#.utf8))
        XCTAssertTrue(before.hostVideoDecoding, "an entry from before the switch: on")
        let wrongType = try JSONDecoder().decode(DeviceSettings.self, from: Data(#"{"hostVideoDecoding": "no"}"#.utf8))
        XCTAssertTrue(wrongType.hostVideoDecoding, "a value of the wrong type: the default")
        var off = DeviceSettings()
        off.hostVideoDecoding = false
        let data = try JSONEncoder().encode(off)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        XCTAssertEqual(json["hostVideoDecoding"] as? Bool, false)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data), off)

        let s = AppSettings()
        XCTAssertTrue(s.prepareSettings(device: DeviceSettings(), hostDecodes: true).hostCodecs)
        XCTAssertFalse(s.prepareSettings(device: off, hostDecodes: true).hostCodecs, "the switch off")
        XCTAssertFalse(s.prepareSettings(device: DeviceSettings(), hostDecodes: false).hostCodecs,
                       "no hardware decoding on this device")
        XCTAssertFalse(s.prepareSettings(hostDecodes: true).hostCodecs, "no device")
    }

    /// WebGPU in web views: each device's switch, on by default (also in a
    /// device entry from before it, and for a value of the wrong type), off
    /// where written so; a start of an image whose WebView reads its
    /// command-line file gets the switch as the runtime's option line, a
    /// Play Store image (a user build) none; the session log's line
    func testWebViewsSwitch() throws {
        XCTAssertTrue(DeviceSettings().webGPUOffInWebViews)
        let before = try JSONDecoder().decode(DeviceSettings.self, from: Data(#"{"vcpus": 2}"#.utf8))
        XCTAssertTrue(before.webGPUOffInWebViews, "an entry from before the switch: on")
        let wrongType = try JSONDecoder().decode(DeviceSettings.self,
                                                 from: Data(#"{"webGPUOffInWebViews": "no"}"#.utf8))
        XCTAssertTrue(wrongType.webGPUOffInWebViews, "a value of the wrong type: the default")
        var off = DeviceSettings()
        off.webGPUOffInWebViews = false
        let data = try JSONEncoder().encode(off)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        XCTAssertEqual(json["webGPUOffInWebViews"] as? Bool, false)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data), off)
        // beside a key this build does not know
        let future = try JSONDecoder().decode(DeviceSettings.self,
                                              from: Data(#"{"webGPUOffInWebViews": false, "futureKey": 3}"#.utf8))
        XCTAssertFalse(future.webGPUOffInWebViews)
        XCTAssertNotNil(future.unknown.values["futureKey"])
        XCTAssertNil(future.unknown.values["webGPUOffInWebViews"], "a known key")

        XCTAssertEqual(DeviceSettings().webViews(imageTag: "default"), true)
        XCTAssertEqual(DeviceSettings().webViews(imageTag: "google_apis"), true)
        XCTAssertEqual(off.webViews(imageTag: "default"), false)
        XCTAssertNil(DeviceSettings().webViews(imageTag: "google_apis_playstore"), "a user build: not chosen")
        XCTAssertNil(off.webViews(imageTag: "google_apis_playstore"))
        XCTAssertTrue(LaunchOptionNotes.webViewReadsCommandLine(imageTag: "default"))
        XCTAssertFalse(LaunchOptionNotes.webViewReadsCommandLine(imageTag: "google_apis_playstore"))

        XCTAssertEqual(GuestWebViews.optionLines(webGPUOff: true), ["ext.android.webview_webgpu=off"])
        XCTAssertEqual(GuestWebViews.optionLines(webGPUOff: false), ["ext.android.webview_webgpu=on"])
        XCTAssertEqual(GuestWebViews.optionLines(webGPUOff: nil), [])
        XCTAssertEqual(GuestWebViews.logLine(webGPUOff: true),
                       "web views: WebGPU off (ext.android.webview_webgpu=off: WebView's command-line file where WebView 143 to 145 reads it)")
        XCTAssertTrue(GuestWebViews.logLine(webGPUOff: false).hasPrefix("web views: WebGPU as WebView has it ("))
        XCTAssertTrue(GuestWebViews.logLine(webGPUOff: nil).hasPrefix("web views: not chosen"))
        // a guest is made anew for another choice (its option line)
        let dir = URL(fileURLWithPath: "/tmp/van-webviews", isDirectory: true)
        var a = GuestConfiguration(kernel: dir, gfx: dir, instance: dir, logs: dir, image: "img")
        var b = a
        a.webGPUOffInWebViews = true
        b.webGPUOffInWebViews = false
        XCTAssertNotEqual(a, b)
    }

    /// The Web views card's words in English and Simplified Chinese
    func testWebViewsStrings() throws {
        func lproj(_ language: String) throws -> Bundle {
            let url = try XCTUnwrap(Bundle(for: Self.self).url(forResource: language, withExtension: "lproj"))
            return try XCTUnwrap(Bundle(url: url))
        }
        let en = try lproj("en"), zh = try lproj("zh-Hans")
        let enL = Locale(identifier: "en_US"), zhL = Locale(identifier: "zh_Hans_CN")
        XCTAssertEqual(GuestWebViews.section(bundle: en, locale: enL), "Web views")
        XCTAssertEqual(GuestWebViews.section(bundle: zh, locale: zhL), "网页视图")
        XCTAssertEqual(GuestWebViews.title(bundle: en, locale: enL), "Turn off WebGPU in web views")
        XCTAssertEqual(GuestWebViews.title(bundle: zh, locale: zhL), "在网页视图中关闭 WebGPU")
        XCTAssertEqual(GuestWebViews.footnote(host: "iPhone", bundle: en, locale: enL), """
            Android's WebView 143 to 145 closes apps that open a web page with WebGPU on this iPhone's \
            graphics (OpenGL ES 3.0). On: where Android's WebView is one of them, its command-line file turns \
            WebGPU off. Off: the file is removed at the next start.
            """)
        XCTAssertEqual(GuestWebViews.footnote(host: "iPhone", bundle: zh, locale: zhL), """
            在此 iPhone 的图形（OpenGL ES 3.0）上，应用打开使用 WebGPU 的网页时，Android 的 WebView 143 至 145 会关闭该应用。\
            开启：Android 的 WebView 为其中之一时，用其命令行文件关闭 WebGPU。关闭：下次启动时移除该文件。
            """)
    }

    /// Vulkan: each device's switch, off by default (also in a device entry
    /// from before it), on where written so; prepare gets the profile's
    /// vulkan option where the switch is on and this build embeds MoltenVK,
    /// never without a device
    func testVulkanSwitch() throws {
        XCTAssertFalse(DeviceSettings().vulkan)
        let before = try JSONDecoder().decode(DeviceSettings.self, from: Data(#"{"vcpus": 2}"#.utf8))
        XCTAssertFalse(before.vulkan, "an entry from before the switch: off")
        let wrongType = try JSONDecoder().decode(DeviceSettings.self, from: Data(#"{"vulkan": "yes"}"#.utf8))
        XCTAssertFalse(wrongType.vulkan, "a value of the wrong type: the default")
        var on = DeviceSettings()
        on.vulkan = true
        let data = try JSONEncoder().encode(on)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        XCTAssertEqual(json["vulkan"] as? Bool, true)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data), on)

        let s = AppSettings()
        XCTAssertTrue(s.prepareSettings(device: on, vulkanBundled: true).vulkan)
        XCTAssertFalse(s.prepareSettings(device: DeviceSettings(), vulkanBundled: true).vulkan, "the switch off")
        XCTAssertFalse(s.prepareSettings(device: on, vulkanBundled: false).vulkan, "no MoltenVK in this build")
        XCTAssertFalse(s.prepareSettings(vulkanBundled: true).vulkan, "no device")
    }

    /// The image profiles offer Vulkan where the image's driver and ANGLE
    /// were checked: API 37.0
    func testVulkanProfiles() throws {
        let profiles = try Fixtures.profiles()
        XCTAssertTrue(profiles.hasOption(profile: "api37.0", option: GuestVulkan.option))
        XCTAssertFalse(profiles.hasOption(profile: "api33", option: GuestVulkan.option))
        XCTAssertFalse(profiles.hasOption(profile: "no-such-profile", option: GuestVulkan.option))
    }

    /// The image profiles offer the option where the image's decoders were
    /// checked: API 37.0
    func testHostVideoDecodingProfiles() throws {
        let profiles = try Fixtures.profiles()
        XCTAssertTrue(profiles.hasOption(profile: "api37.0", option: HostVideoDecoding.option))
        XCTAssertFalse(profiles.hasOption(profile: "api33", option: HostVideoDecoding.option))
        XCTAssertFalse(profiles.hasOption(profile: "no-such-profile", option: HostVideoDecoding.option))
    }

    /// A settings.json of the app before per-device settings keeps every
    /// value: its RAM becomes the RAM of every device without own settings
    func testSettingsFromBeforeDevicesHadTheirOwn() throws {
        let old = Data(#"""
            {
              "bootAnimation" : false,
              "filters" : {"showPreviews" : true, "showUnsupported" : false, "tags" : ["default"]},
              "hwTimeoutMultiplier" : 20,
              "ramMiB" : 3072,
              "repository" : {"choice" : "tencent", "customURL" : ""},
              "selectedPath" : "system-images;android-36;google_apis;arm64-v8a",
              "selinuxPermissive" : true,
              "skin" : "1080x1920",
              "userdataMiB" : 8192,
              "vmImage" : "android-37.0_default_arm64-v8a-r6"
            }
            """#.utf8)
        let dir = try Fixtures.scratch(self)
        let file = dir.appendingPathComponent("settings.json")
        try old.write(to: file)
        let s = AppSettings.load(from: file)
        XCTAssertFalse(s.bootAnimation)
        XCTAssertTrue(s.filters.showPreviews)
        XCTAssertFalse(s.filters.showUnsupported)
        XCTAssertEqual(s.filters.tags, ["default"])
        XCTAssertEqual(s.hwTimeoutMultiplier, 20)
        XCTAssertEqual(s.repository.choice, .tencent)
        XCTAssertEqual(s.selectedPath, "system-images;android-36;google_apis;arm64-v8a")
        XCTAssertTrue(s.selinuxPermissive)
        XCTAssertEqual(s.skin, "1080x1920")
        XCTAssertEqual(s.userdataMiB, 8192)
        XCTAssertEqual(s.vmImage, "android-37.0_default_arm64-v8a-r6")
        XCTAssertEqual(s.devices, [:])
        XCTAssertEqual(s.device("android-37.0_default_arm64-v8a-r6"), DeviceSettings(vcpus: 0, ramMiB: 3072),
                       "the old RAM, the default vCPUs, not backed up")
        XCTAssertEqual(s.peripherals(for: "android-37.0_default_arm64-v8a-r6"), GuestPeripheralSwitches(),
                       "every host peripheral on")
        // saved and loaded again: the same, the old RAM still the shared one
        try s.save(to: file)
        XCTAssertEqual(AppSettings.load(from: file), s)
    }

    /// A settings.json of the app with the host peripherals' switches by
    /// instance (`peripherals`, before they joined the device's settings):
    /// they become the devices' (a device without an entry gets one with
    /// the shared RAM), a device entry's own switches win, and the file is
    /// saved in the one form
    func testPeripheralSwitchesFromBeforeTheyJoinedTheDevice() throws {
        let old = Data(#"""
            {
              "ramMiB" : 3072,
              "skin" : "fit",
              "displayChosen" : true,
              "peripherals" : {
                "a-r1" : {"camera" : false, "network" : false},
                "b-r1" : {"microphone" : false},
                "c-r1" : {"location" : false},
                "d-r1" : 7
              },
              "devices" : {
                "b-r1" : {"vcpus" : 2, "includeInBackup" : true},
                "c-r1" : {"ramMiB" : 4096, "peripherals" : {"camera" : false}}
              }
            }
            """#.utf8)
        let dir = try Fixtures.scratch(self)
        let file = dir.appendingPathComponent("settings.json")
        try old.write(to: file)
        let s = AppSettings.load(from: file)
        var a = GuestPeripheralSwitches()
        a.camera = false
        a.network = false
        XCTAssertEqual(s.device("a-r1"), DeviceSettings(ramMiB: 3072, peripherals: a),
                       "no entry: one with the shared RAM and the old switches")
        var b = GuestPeripheralSwitches()
        b.microphone = false
        XCTAssertEqual(s.device("b-r1"), DeviceSettings(vcpus: 2, includeInBackup: true, peripherals: b),
                       "an entry without switches: the old ones")
        var c = GuestPeripheralSwitches()
        c.camera = false
        XCTAssertEqual(s.device("c-r1"), DeviceSettings(ramMiB: 4096, peripherals: c), "its own switches win")
        XCTAssertEqual(s.peripherals(for: "a-r1"), a)
        for name in ["a-r1", "b-r1", "c-r1"] {
            let p = s.peripherals(for: name)
            XCTAssertTrue(p.speaker && p.motion && p.vibration, "\(name): the switches it had no value for are on")
        }
        XCTAssertEqual(s.peripherals(for: "e-r1"), GuestPeripheralSwitches(), "none: every one on")
        XCTAssertEqual(s.skin, "fit", "the rest kept")
        XCTAssertEqual(s.ramMiB, 3072)
        // a broken old entry ("d-r1": 7): the old switches are left out, the
        // rest kept
        XCTAssertNil(s.devices["d-r1"])

        // saved: one form, no `peripherals` beside `devices`; loaded again
        // the same
        try s.save(to: file)
        let saved = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(contentsOf: file)) as? [String: Any])
        XCTAssertNil(saved["peripherals"], "the old key is not written")
        let devices = try XCTUnwrap(saved["devices"] as? [String: Any])
        XCTAssertNotNil((devices["a-r1"] as? [String: Any])?["peripherals"])
        XCTAssertEqual(AppSettings.load(from: file), s)
    }

    /// The vCPUs of the next start without an installed image: the launch
    /// argument's (-VANVcpus); with one, InstallPipelineTests
    /// testDeviceVcpusOverTheLaunchArgument
    func testLaunchVcpusWithoutAnImage() async throws {
        let dir = try Fixtures.scratch(self, "launch")
        let root = dir.appendingPathComponent("data", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        var options = LaunchOptions(dataRoot: root, repositoryOverride: Fixtures.repository)
        options.vcpus = 3
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: options)
        XCTAssertNil(model.vmImage)
        XCTAssertEqual(model.launchOptions.vcpus, 3, "no image: the launch argument")
        XCTAssertEqual(model.arguments.vcpus, 3)
    }

    // MARK: Backup

    /// The image store and the logs are never backed up, the root is; an
    /// instance is backed up only when its device includes it, applied at
    /// once and again for every instance at launch
    func testBackupExclusion() throws {
        let dir = try Fixtures.scratch(self, "backup")
        let paths = AppPaths.rooted(at: dir.appendingPathComponent("data", isDirectory: true))
        try FileManager.default.createDirectory(at: paths.root, withIntermediateDirectories: true)
        try BackupExclusion.set(paths.root, excluded: true)  // as the app before this left it
        try paths.create()
        XCTAssertEqual(Fixtures.backupExcluded(paths.root), false)
        XCTAssertEqual(Fixtures.backupExcluded(paths.store), true)
        XCTAssertEqual(Fixtures.backupExcluded(paths.logs), true)
        XCTAssertEqual(Fixtures.backupExcluded(paths.instances), false)

        let a = paths.instances.appendingPathComponent("a", isDirectory: true)
        let b = paths.instances.appendingPathComponent("b", isDirectory: true)
        for d in [a, b] { try FileManager.default.createDirectory(at: d, withIntermediateDirectories: true) }
        var s = AppSettings()
        s.devices["a"] = DeviceSettings(includeInBackup: true)
        BackupExclusion.apply(paths: paths, settings: s)
        XCTAssertEqual(Fixtures.backupExcluded(a), false, "included")
        XCTAssertEqual(Fixtures.backupExcluded(b), true, "excluded by default")
        s.devices["a"]?.includeInBackup = false
        s.devices["b"] = DeviceSettings(includeInBackup: true)
        BackupExclusion.apply(paths: paths, settings: s)
        XCTAssertEqual(Fixtures.backupExcluded(a), true)
        XCTAssertEqual(Fixtures.backupExcluded(b), false)
        XCTAssertNil(Fixtures.backupExcluded(paths.instances.appendingPathComponent("missing")))
    }

    // MARK: Storage

    /// A device's data: the instance directory's allocated bytes, and the
    /// sparse userdata disk's size and the part of it written
    func testInstanceUsage() throws {
        let dir = try Fixtures.scratch(self, "usage")
        let instance = dir.appendingPathComponent("instance", isDirectory: true)
        try FileManager.default.createDirectory(at: instance, withIntermediateDirectories: true)
        XCTAssertNil(InstanceUsage.measure(instance).userdataSize, "no userdata before the first prepare")
        XCTAssertNil(InstanceUsage.measure(instance).userdataFraction)

        let userdata = instance.appendingPathComponent("userdata.img")
        FileManager.default.createFile(atPath: userdata.path, contents: nil)
        let h = try FileHandle(forWritingTo: userdata)
        try h.truncate(atOffset: 64 << 20)
        try h.seek(toOffset: 8 << 20)
        try h.write(contentsOf: Data(repeating: 0xA5, count: 4 << 20))
        try h.close()
        try Data(repeating: 1, count: 1 << 20).write(to: instance.appendingPathComponent("cache.img"))

        let u = InstanceUsage.measure(instance)
        XCTAssertEqual(u.userdataSize, 64 << 20, "the disk's size")
        let used = try XCTUnwrap(u.userdataAllocated)
        XCTAssertGreaterThanOrEqual(used, 4 << 20, "what was written")
        XCTAssertLessThan(used, 16 << 20, "sparse: not the whole disk")
        XCTAssertGreaterThanOrEqual(u.allocated, used + (1 << 20), "with the other files")
        let f = try XCTUnwrap(u.userdataFraction)
        XCTAssertEqual(f, Double(used) / Double(64 << 20), accuracy: 1e-9)
        XCTAssertGreaterThan(f, 0.06)
        XCTAssertLessThan(f, 0.25)
    }

    // MARK: Formatting

    func testSizesInBinaryUnits() {
        XCTAssertEqual(ByteFormat.mib(4096), "4 GiB")
        XCTAssertEqual(ByteFormat.mib(1536), "1536 MiB", "no grouping")
        XCTAssertEqual(ByteFormat.binaryBytes(357 << 20), "357 MiB")
        XCTAssertEqual(ByteFormat.binaryBytes(6 << 30), "6 GiB")
        // one decimal, in the locale's separator
        let decimal = ByteFormat.binaryBytes(UInt64(5.8 * 1_073_741_824))
        XCTAssertTrue(decimal.hasPrefix("5") && decimal.hasSuffix("8 GiB") && decimal.count == 7, decimal)
    }

    // MARK: keys of another build

    /// settings.json keys this build does not know, at the top and in a
    /// device's entry, survive a read and a write unchanged (a build of
    /// another branch, or an older one, never erases a newer setting)
    func testUnknownKeysSurviveARoundTrip() throws {
        let json = """
        {"skin":"720x1280","futureTop":{"a":[1,2.5,"x",true,null]},
         "devices":{"img":{"vcpus":2,"futureChoice":"guest","adbNetwork":{"enabled":true,"computers":[]},
                           "futureDevice":{"n":18446744073709551615}}}}
        """
        let settings = try JSONDecoder().decode(AppSettings.self, from: Data(json.utf8))
        XCTAssertEqual(settings.devices["img"]?.vcpus, 2)
        XCTAssertNotNil(settings.unknown.values["futureTop"])
        XCTAssertNotNil(settings.devices["img"]?.unknown.values["futureChoice"])
        let written = try JSONEncoder().encode(settings)
        let object = try XCTUnwrap(try JSONSerialization.jsonObject(with: written) as? [String: Any])
        let futureTop = try XCTUnwrap(object["futureTop"] as? [String: Any])
        XCTAssertEqual((futureTop["a"] as? [Any])?.count, 5)
        let device = try XCTUnwrap((object["devices"] as? [String: Any])?["img"] as? [String: Any])
        XCTAssertEqual(device["futureChoice"] as? String, "guest")
        XCTAssertEqual(((device["futureDevice"] as? [String: Any])?["n"] as? NSNumber)?.uint64Value, UInt64.max)
        XCTAssertEqual(device["vcpus"] as? Int, 2)
        let again = try JSONDecoder().decode(AppSettings.self, from: written)
        XCTAssertEqual(again, settings, "a second round trip changes nothing")
        XCTAssertNil(object["peripherals"], "a migrated legacy key is not written back")
    }

    /// The device's keyboard is one of its known keys beside those this
    /// build does not know: a settings.json with unknown keys at the top and
    /// in the devices' entries, a device's keyboard, one of an unknown value
    /// and the top-level `keyboards` of earlier builds is written back with
    /// every unknown key equal as JSON, the device's keyboard kept, the
    /// unknown one read as never chosen (that entry's other keys kept) and
    /// `keyboards` migrated into the devices that name none, once: it is
    /// neither written back nor kept as an unknown key
    func testUnknownKeysBesideTheKeyboard() throws {
        let json = #"""
        {"skin":"720x1280","ramMiB":3072,"futureTop":{"a":[1,2.5,"x",true,null],"b":{"c":"d"}},"futureFlag":false,
         "keyboards":{"a-r1":"ios","b-r2":"ios","d-r4":"android"},
         "devices":{"a-r1":{"vcpus":2,"futureDevice":{"n":18446744073709551615},"futureList":["z",-1]},
                    "b-r2":{"keyboard":"android","futureDevice":"kept"},
                    "c-r3":{"keyboard":"swype","includeInBackup":true,"futureDevice":[1,{"e":0.25}]}}}
        """#
        let data = Data(json.utf8)
        let source = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        let settings = try JSONDecoder().decode(AppSettings.self, from: data)
        XCTAssertEqual(settings.keyboard(for: "a-r1"), .ios, "the legacy map's, the device naming none")
        XCTAssertEqual(settings.keyboard(for: "b-r2"), .android, "the device's own over the legacy map's")
        XCTAssertNil(settings.keyboard(for: "c-r3"), "an unknown keyboard: never chosen")
        XCTAssertTrue(settings.device("c-r3").includeInBackup, "the entry's other keys kept")
        XCTAssertEqual(settings.device("d-r4"), DeviceSettings(ramMiB: 3072, keyboard: .android),
                       "a device only the legacy map names")
        XCTAssertEqual(Set(settings.unknown.values.keys), ["futureTop", "futureFlag"], "keyboards is known")
        XCTAssertNil(settings.devices["b-r2"]?.unknown.values["keyboard"], "keyboard is known")
        XCTAssertNil(settings.devices["c-r3"]?.unknown.values["keyboard"], "an unknown value is not kept")

        let encoder = JSONEncoder()
        encoder.outputFormatting = .sortedKeys
        let written = try encoder.encode(settings)
        let object = try XCTUnwrap(JSONSerialization.jsonObject(with: written) as? [String: Any])
        XCTAssertNil(object["keyboards"], "the legacy map is not written back")
        for key in ["futureTop", "futureFlag"] {
            XCTAssertEqual(try Self.json(object[key]), try Self.json(source[key]), key)
        }
        let devices = try XCTUnwrap(object["devices"] as? [String: [String: Any]])
        let sourceDevices = try XCTUnwrap(source["devices"] as? [String: [String: Any]])
        for (name, entry) in sourceDevices {
            for key in entry.keys where key.hasPrefix("future") {
                XCTAssertEqual(try Self.json(devices[name]?[key]), try Self.json(entry[key]), "\(name) \(key)")
            }
        }
        XCTAssertEqual(devices["a-r1"]?["keyboard"] as? String, "ios")
        XCTAssertEqual(devices["b-r2"]?["keyboard"] as? String, "android")
        XCTAssertNil(devices["c-r3"]?["keyboard"], "never chosen: not written")
        XCTAssertEqual(devices["c-r3"]?["includeInBackup"] as? Bool, true)
        XCTAssertEqual(devices["d-r4"]?["keyboard"] as? String, "android")

        let again = try JSONDecoder().decode(AppSettings.self, from: written)
        XCTAssertEqual(again, settings, "a second read changes nothing")
        XCTAssertEqual(try encoder.encode(again), written, "and writes the same")
    }

    /// A JSON value (or nil) as JSON text with sorted keys, for comparing
    private static func json(_ value: Any?) throws -> Data {
        try JSONSerialization.data(withJSONObject: value ?? NSNull(), options: [.sortedKeys, .fragmentsAllowed])
    }

    func testRoundTripWritesEachKeyOnce() throws {
        // every field away from its default, the optional ones set
        var settings = AppSettings()
        settings.ramMiB = 4096
        settings.userdataMiB = 8192
        settings.skin = AppSettings.fitSkin
        settings.displayChosen = true
        settings.screen = ScreenMetrics(pixelWidth: 1206, width: 402, height: 874, top: 62, bottom: 34)
        settings.panelPosition = 0.25
        settings.statsOverlay = true
        settings.bootAnimation = false
        settings.selinuxPermissive = true
        settings.hwTimeoutMultiplier = 5
        settings.selectedPath = "system-images;android-37.0;default;arm64-v8a"
        settings.vmImage = "img"
        var device = DeviceSettings(vcpus: 2, ramMiB: 3072, includeInBackup: true)
        device.peripherals.camera = false
        device.peripherals.microphone = false
        device.peripherals.speaker = false
        device.peripherals.location = false
        device.peripherals.motion = false
        device.peripherals.network = false
        device.peripherals.vibration = false
        device.peripherals.autoFingerprint = false
        device.peripherals.cellular = false
        device.peripherals.notifications = true
        device.adbNetwork = AdbNetworkSettings(enabled: true)
        device.keyboard = .ios
        device.outgoingCalls = .iPhone
        device.hostVideoDecoding = false
        device.webGPUOffInWebViews = false
        device.vulkan = true
        settings.devices["img"] = device
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let written = try encoder.encode(settings)
        // each object's keys once, as written (JSONSerialization keeps one
        // of a repeated key)
        for keys in objectKeys(written) {
            XCTAssertEqual(keys.count, Set(keys).count, "a key written twice: \(keys)")
        }
        // each level's keys are its CodingKeys, every one written
        let object = try XCTUnwrap(try JSONSerialization.jsonObject(with: written) as? [String: Any])
        XCTAssertEqual(Set(object.keys), Set(AppSettings.CodingKeys.allCases.map(\.rawValue)))
        let entry = try XCTUnwrap((object["devices"] as? [String: Any])?["img"] as? [String: Any])
        XCTAssertEqual(Set(entry.keys), DeviceSettings.knownKeys)
        let switches = try XCTUnwrap(entry["peripherals"] as? [String: Any])
        XCTAssertEqual(Set(switches.keys), GuestPeripheralSwitches.knownKeys)
        XCTAssertEqual(switches.count, 11)
        // read back: no key of their own taken for an unknown one
        let read = try JSONDecoder().decode(AppSettings.self, from: written)
        XCTAssertEqual(read, settings)
        XCTAssertTrue(read.unknown.values.isEmpty)
        let readDevice = try XCTUnwrap(read.devices["img"])
        XCTAssertTrue(readDevice.unknown.values.isEmpty)
        XCTAssertTrue(readDevice.peripherals.unknown.values.isEmpty)
        // a change of each switch after the read is what is written (not
        // the value as read), and a switch this build does not know stays
        let withNew = Data(String(decoding: written, as: UTF8.self)
            .replacingOccurrences(of: "\"autoFingerprint\" : false", with: "\"autoFingerprint\" : false, \"keyboardNext\" : true")
            .utf8)
        var changed = try JSONDecoder().decode(AppSettings.self, from: withNew)
        XCTAssertEqual(changed.devices["img"]?.peripherals.unknown.values["keyboardNext"], .bool(true))
        changed.devices["img"]?.peripherals.camera = true
        changed.devices["img"]?.peripherals.speaker = true
        changed.devices["img"]?.peripherals.motion = true
        changed.devices["img"]?.peripherals.vibration = true
        changed.devices["img"]?.peripherals.autoFingerprint = true
        changed.devices["img"]?.vcpus = 4
        changed.devices["img"]?.adbNetwork.enabled = false
        changed.devices["img"]?.keyboard = .android
        changed.devices["img"]?.outgoingCalls = .simulated
        changed.statsOverlay = false
        let rewritten = try encoder.encode(changed)
        for keys in objectKeys(rewritten) {
            XCTAssertEqual(keys.count, Set(keys).count, "a key written twice: \(keys)")
        }
        let again = try JSONDecoder().decode(AppSettings.self, from: rewritten)
        XCTAssertEqual(again, changed)
        let switchesAgain = try XCTUnwrap(again.devices["img"]?.peripherals)
        XCTAssertTrue(switchesAgain.camera && switchesAgain.speaker && switchesAgain.motion && switchesAgain.vibration
            && switchesAgain.autoFingerprint && switchesAgain.notifications)
        XCTAssertFalse(switchesAgain.microphone || switchesAgain.location || switchesAgain.network
            || switchesAgain.cellular)
        XCTAssertEqual(switchesAgain.unknown.values["keyboardNext"], .bool(true))
        XCTAssertEqual(again.devices["img"]?.keyboard, .android)
        XCTAssertEqual(again.devices["img"]?.outgoingCalls, .simulated)
    }

    /// The keys of each object of a JSON text, in the order written
    private func objectKeys(_ data: Data) -> [[String]] {
        let text = Array(String(decoding: data, as: UTF8.self).unicodeScalars)
        var objects: [[String]] = []
        // the open objects (their index) and arrays (nil)
        var open: [Int?] = []
        var key = false
        var i = 0
        while i < text.count {
            switch text[i] {
            case "{":
                objects.append([])
                open.append(objects.count - 1)
                key = true
            case "[":
                open.append(nil)
                key = false
            case "}", "]":
                open.removeLast()
                key = false
            case ",":
                key = (open.last ?? nil) != nil
            case "\"":
                var s = String.UnicodeScalarView()
                i += 1
                while i < text.count, text[i] != "\"" {
                    if text[i] == "\\" { i += 1 }
                    if i < text.count { s.append(text[i]) }
                    i += 1
                }
                if key, let at = open.last ?? nil {
                    objects[at].append(String(s))
                    key = false
                }
            default:
                break
            }
            i += 1
        }
        return objects
    }

    /// The Virtual SIM (and the Calls row) on the levels without the
    /// modem's radio HAL (API 33 to 35): unavailable, in the app's words
    func testCellularUnavailableBeforeAndroid16() {
        for api in [33, 34, 35] {
            let reason = DeviceFeatures.unavailableReason(.cellular, apiMajor: api, android: "15")
            XCTAssertNotNil(reason, "API \(api)")
        }
        XCTAssertEqual(String(localized: DeviceFeatures.unavailableReason(.cellular, apiMajor: 35, android: "15")!),
                       "Not available on Android 15: its phone service needs the modem the app gives Android 16 "
                       + "and later, so Android has no SIM and makes no calls.")
        for api in [36, 37] {
            XCTAssertNil(DeviceFeatures.unavailableReason(.cellular, apiMajor: api, android: "16"), "API \(api)")
        }
        for id in DeviceFeatures.ID.allCases where id != .cellular && id != .autoFingerprint {
            XCTAssertNil(DeviceFeatures.unavailableReason(id, apiMajor: 33, android: "13"), "\(id)")
        }
    }

    /// Face ID automatically on Android 13, whose HIDL fingerprint HAL logs
    /// no sessions: unavailable, in the app's words; from API 34 on there
    func testAutoFingerprintUnavailableOnAndroid13() {
        XCTAssertEqual(String(localized: DeviceFeatures.unavailableReason(.autoFingerprint, apiMajor: 33,
                                                                            android: "13")!),
                       "Not available on Android 13: its fingerprint service does not tell the app when it asks "
                       + "for a fingerprint.")
        for api in [34, 35, 36, 37] {
            XCTAssertNil(DeviceFeatures.unavailableReason(.autoFingerprint, apiMajor: api, android: "14"), "API \(api)")
        }
    }
}
