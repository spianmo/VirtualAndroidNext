// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's model: the vCPU and memory choices of the System sheet
// and their marks under several host memory limits, the per-device
// settings in settings.json (and a settings.json from before them), the
// backup exclusion of the app's data, and a device's storage usage.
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
}
