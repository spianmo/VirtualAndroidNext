// SPDX-License-Identifier: GPL-2.0-or-later
//
// The download -> verify -> install -> prepare path of the app through the C
// API, on a synthetic image served from a file:// repository: boot.json
// format 2 as the app reads it, and the launch options of Settings.
import Foundation
import XCTest

@MainActor
final class InstallPipelineTests: XCTestCase {
    private struct Setup {
        let root: URL
        let model: AppModel
        let image: CatalogImage
    }

    private func setup(sha1Override: String? = nil) async throws -> Setup {
        let dir = try Fixtures.scratch(self, "pipeline")
        let repo = try Fixtures.syntheticRepository(in: dir, sha1Override: sha1Override)
        let root = dir.appendingPathComponent("data", isDirectory: true)
        let model = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: root, repositoryOverride: repo))
        await model.start()
        XCTAssertEqual(model.catalogState, .loaded)
        let image = try XCTUnwrap(model.selectedImage)
        XCTAssertEqual(image.path, Fixtures.defaultPath)
        return Setup(root: root, model: model, image: image)
    }

    /// Installs the synthetic archive straight from the file (no download)
    /// and returns it as the model lists it.
    private func installDirect(_ s: Setup) throws -> InstalledImage {
        let catalog = try XCTUnwrap(s.model.loadedCatalog?.catalog)
        let request = Images.InstallRequest(source: Fixtures.syntheticArchive, store: s.model.paths.store,
                                            packagePath: s.image.path, revision: s.image.revision, licenseSHA1: nil)
        _ = try Images.install(request, catalog: catalog, profiles: s.model.profiles)
        s.model.refreshInstalled()
        return try XCTUnwrap(s.model.installedImage(for: s.image), "installed image")
    }

    private func readyPlan(_ model: AppModel, file: StaticString = #filePath,
                           line: UInt = #line) throws -> (BootPlan, URL) {
        guard case .ready(let plan, let json) = model.bootPlan else {
            XCTFail("boot plan: \(model.bootPlan)", file: file, line: line)
            throw CancellationError()
        }
        return (plan, json)
    }

    func testDownloadVerifyInstallPrepareAndDelete() async throws {
        let s = try await setup()
        let model = s.model
        let text = try XCTUnwrap(model.licenseText(for: s.image))
        model.acceptLicenseAndDownload(s.image, licenseText: text)
        XCTAssertTrue(ImageStore.licenseAccepted(store: model.paths.store, licenseID: s.image.licenseID,
                                                 textSHA1: Images.sha1Hex(text)))
        XCTAssertNotNil(model.downloads.jobs[s.image.id])
        try await Fixtures.wait(timeout: 60, "the install") {
            model.downloads.jobs[s.image.id] == nil
        }
        let installed = try XCTUnwrap(model.installedImage(for: s.image), "installed image")
        XCTAssertEqual(model.installed.count, 1)
        XCTAssertTrue(installed.verified)
        XCTAssertEqual(installed.sourceKind, "zip")
        XCTAssertEqual(installed.tier, 1)
        XCTAssertEqual(installed.profileID, "api37.0")
        XCTAssertEqual(installed.android, "17")
        XCTAssertEqual(installed.catalogID, s.image.id)
        XCTAssertEqual(installed.licenseSHA1, Images.sha1Hex(text))
        let leftovers = try FileManager.default.contentsOfDirectory(atPath: model.paths.downloads.path)
        XCTAssertEqual(leftovers, [], "the archive and the job record are removed after the install")
        XCTAssertEqual(model.vmImage?.id, installed.id)

        model.settings.userdataMiB = 64
        // A second prepare of the same instance while the first one runs
        // only shows the first one's progress.
        let first = Task { await model.prepareBootPlan(for: installed) }
        for _ in 0..<10_000 {
            if case .preparing = model.bootPlan { break }
            await Task.yield()
        }
        await model.prepareBootPlan(for: installed)
        guard case .preparing = model.bootPlan else {
            return XCTFail("the second prepare did not wait for the first one: \(model.bootPlan)")
        }
        await first.value
        guard case .ready(let plan, let json) = model.bootPlan else {
            return XCTFail("boot plan: \(model.bootPlan)")
        }
        XCTAssertEqual(json.lastPathComponent, "boot.json")
        XCTAssertEqual(json.deletingLastPathComponent().lastPathComponent, installed.dir.lastPathComponent)
        XCTAssertEqual(plan.format, 2)
        XCTAssertEqual(plan.profile, "api37.0")
        XCTAssertEqual(plan.tier, 1)
        XCTAssertEqual(plan.apiLevel, "37.0")
        XCTAssertEqual(plan.android, "17")
        XCTAssertEqual(plan.image.package, Fixtures.defaultPath)
        XCTAssertEqual(plan.image.revision, 6)
        XCTAssertFalse(plan.kernelCmdline.isEmpty)
        XCTAssertLessThan(plan.kernelCmdline.utf8.count, 4096)
        XCTAssertEqual(plan.propsDelivery, "bootconfig")
        XCTAssertEqual(plan.disks.map(\.slot), ["vda", "vdb", "vdc", "vdd", "vde"])
        XCTAssertEqual(plan.disks.map(\.role), ["system", "cache", "userdata", "metadata", "vendor"])
        XCTAssertEqual(plan.disks.map(\.mmio), (0..<5).map { 0xa003600 + UInt64($0) * 0x200 })
        XCTAssertEqual(plan.disks.map(\.readOnly), [true, false, false, false, true])
        for disk in plan.disks {
            XCTAssertTrue(FileManager.default.fileExists(atPath: disk.path), disk.path)
        }
        let initrd = try XCTUnwrap(plan.initrd)
        XCTAssertGreaterThan(initrd.bootconfigSize, 0)
        XCTAssertEqual(initrd.bootconfigOffset + initrd.bootconfigSize, initrd.size)
        XCTAssertEqual(plan.deviceTree.hardware, "ranchu")
        // API 37.0: graphics on the goldfish pipe device, every other service
        // on vsock port 5000, no fallback either way.
        XCTAssertEqual(plan.transport.pipeDevice, "goldfish_pipe_dprctd")
        XCTAssertEqual(plan.transport.graphics, "goldfish_pipe")
        XCTAssertEqual(plan.transport.graphicsServices, ["opengles", "GLProcessPipe", "refcount"])
        XCTAssertEqual(plan.transport.services, "vsock")
        XCTAssertEqual(plan.transport.servicesFallback, "none")
        XCTAssertEqual(plan.transport.adb, "vsock")
        XCTAssertEqual(plan.transport.binder, "binderfs")
        XCTAssertEqual(plan.transport.vsockGuestCID, 77)
        XCTAssertEqual(plan.transport.vsockHostCID, 2)
        XCTAssertEqual(plan.transport.vsockPipePort, 5000)
        XCTAssertEqual(plan.transport.vsockRefusedPort, 5001)
        XCTAssertEqual(plan.transport.adbPort, 5555)
        XCTAssertEqual(plan.display, BootPlan.Display(width: 720, height: 1280, density: 320, vsync: 60))
        XCTAssertEqual(plan.devices.present, ["rng", "net", "battery", "sync", "rtc", "pipe", "address_space",
                                              "vsock", "console", "keyboard"])
        XCTAssertEqual(plan.devices.absent, ["goldfish_events"])
        XCTAssertEqual(plan.devices.touchscreens, 1)
        XCTAssertEqual(plan.devices.consolePorts, [
            BootPlan.ConsolePort(id: 0, name: "", console: true),
            BootPlan.ConsolePort(id: 1, name: "", console: true),
            BootPlan.ConsolePort(id: 2, name: "uwb", console: true),
            BootPlan.ConsolePort(id: 3, name: "bluetooth", console: false),
        ])
        // The default settings: the profile's launch options.
        XCTAssertEqual(plan.selinux, "enforcing")
        XCTAssertTrue(plan.bootAnimation)
        XCTAssertEqual(plan.hwTimeoutMultiplier, 0)
        XCTAssertEqual(plan.debugProps, [:])
        XCTAssertFalse(plan.androidboot.isEmpty)
        XCTAssertNil(plan.androidboot["androidboot.selinux"])
        XCTAssertNil(plan.androidboot["androidboot.verifiedbootstate"])
        XCTAssertEqual(plan.androidboot["androidboot.qemu.skin"], "720x1280")
        let userdata = try XCTUnwrap(plan.disks.first { $0.role == "userdata" })
        let size = try FileManager.default.attributesOfItem(atPath: userdata.path)[.size] as? UInt64
        XCTAssertEqual(size, 64 << 20)

        model.delete(installed)
        XCTAssertTrue(model.installed.isEmpty)
        XCTAssertEqual(model.bootPlan, .none)
        XCTAssertFalse(FileManager.default.fileExists(atPath: installed.dir.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: model.paths.instance(for: installed).path))
    }

    /// The launch options of Settings reach boot.json through prepare, and
    /// are not stored: the next prepare with the defaults drops them.
    func testLaunchOptionsReachTheBootPlan() async throws {
        let s = try await setup()
        let model = s.model
        let installed = try installDirect(s)
        model.settings.userdataMiB = 64
        model.settings.skin = "1080x2340"
        model.settings.bootAnimation = false
        model.settings.selinuxPermissive = true
        model.settings.hwTimeoutMultiplier = 20
        await model.prepareBootPlan(for: installed)
        let (plan, _) = try readyPlan(model)
        XCTAssertEqual(plan.display, BootPlan.Display(width: 1080, height: 2340, density: 440, vsync: 60))
        XCTAssertEqual(plan.androidboot["androidboot.qemu.skin"], "1080x2340")
        XCTAssertEqual(plan.qemudProps["qemu.sf.lcd_density"], "440")
        XCTAssertEqual(plan.qemudProps["qemu.timezone"], TimeZone.current.identifier, "the device's time zone")
        XCTAssertFalse(plan.bootAnimation)
        XCTAssertEqual(plan.androidboot["androidboot.debug.sf.nobootanimation"], "1")
        XCTAssertEqual(plan.selinux, "permissive")
        XCTAssertEqual(plan.androidboot["androidboot.selinux"], "permissive")
        XCTAssertEqual(plan.hwTimeoutMultiplier, 20)
        XCTAssertEqual(plan.debugProps, ["ro.hw_timeout_multiplier": "20"])
        XCTAssertEqual(plan.androidboot["androidboot.verifiedbootstate"], "orange")
        XCTAssertNil(LaunchOptionNotes.conflict(model.settings, apiMajor: installed.apiMajor), "API 37")
        XCTAssertEqual(installed.tag, "default")
        XCTAssertNil(LaunchOptionNotes.selinux(delivered: plan.selinux, imageTag: installed.tag),
                     "a userdebug image honours permissive")
        let withDebug = try XCTUnwrap(plan.initrd)

        model.settings.skin = AppSettings.defaultSkin
        model.settings.bootAnimation = true
        model.settings.selinuxPermissive = false
        model.settings.hwTimeoutMultiplier = 0
        await model.prepareBootPlan(for: installed)
        let (again, _) = try readyPlan(model)
        XCTAssertEqual(again.display, BootPlan.Display(width: 720, height: 1280, density: 320, vsync: 60))
        XCTAssertTrue(again.bootAnimation)
        XCTAssertNil(again.androidboot["androidboot.debug.sf.nobootanimation"])
        XCTAssertEqual(again.selinux, "enforcing")
        XCTAssertNil(again.androidboot["androidboot.selinux"])
        XCTAssertEqual(again.hwTimeoutMultiplier, 0)
        XCTAssertEqual(again.debugProps, [:])
        XCTAssertNil(again.androidboot["androidboot.verifiedbootstate"])
        let initrd = try XCTUnwrap(again.initrd)
        XCTAssertGreaterThan(initrd.overlaySize, 0, "modules.load")
        XCTAssertGreaterThan(withDebug.overlaySize, initrd.overlaySize, "the debug ramdisk files")
        XCTAssertEqual(again.serial, plan.serial, "the instance keeps its serial number")
    }

    /// A device's own settings (the System sheet, the Backup card): its RAM
    /// reaches boot.json, its vCPUs the next start, its backup flag the
    /// instance directory prepare made; its storage is measured; Erase
    /// makes its data anew; deleting the image drops its settings
    func testDeviceSettingsReachThePrepareAndTheStart() async throws {
        let s = try await setup()
        let model = s.model
        let installed = try installDirect(s)
        model.settings.userdataMiB = 64
        XCTAssertEqual(model.vmImage?.id, installed.id)
        XCTAssertEqual(model.profileDefault(installed, "ram_mib"), 4096, "the API 37.0 profile")
        XCTAssertNotNil(model.profileDefault(installed, "userdata_mib"))
        XCTAssertNil(model.profileDefault(installed, "no_such_key"))
        XCTAssertEqual(model.launchOptions.vcpus, 0, "the runtime's default")

        model.setDevice(DeviceSettings(vcpus: 2, ramMiB: 3072, includeInBackup: true), for: installed)
        XCTAssertEqual(model.launchOptions.vcpus, 2)
        await model.prepareBootPlan(for: installed)
        let (plan, _) = try readyPlan(model)
        XCTAssertEqual(plan.ramMiB, 3072)
        let instance = model.paths.instance(for: installed)
        XCTAssertEqual(Fixtures.backupExcluded(instance), false, "the device includes its data")
        model.setDevice(DeviceSettings(vcpus: 2, ramMiB: 3072, includeInBackup: false), for: installed)
        XCTAssertEqual(Fixtures.backupExcluded(instance), true, "applied at once")

        // the host peripherals' switches are the device's too: set through
        // the model (the Device features card), its other settings kept;
        // the guest's start reads them with peripherals(for:)
        var switches = GuestPeripheralSwitches()
        switches.microphone = false
        model.setPeripherals(switches, for: installed)
        XCTAssertEqual(model.peripherals(for: installed), switches)
        XCTAssertEqual(model.device(for: installed), DeviceSettings(vcpus: 2, ramMiB: 3072, peripherals: switches))
        XCTAssertEqual(model.settings.peripherals(for: installed.dir.lastPathComponent), switches)
        XCTAssertEqual(Fixtures.backupExcluded(instance), true, "the backup flag untouched")

        try await Fixtures.wait(timeout: 30, "the instance's usage") {
            model.storage?.perInstance[instance.lastPathComponent]?.userdataSize != nil
        }
        let usage = try XCTUnwrap(model.storage?.perInstance[instance.lastPathComponent])
        XCTAssertEqual(usage.userdataSize, 64 << 20)
        XCTAssertGreaterThan(usage.allocated, 0)

        // Erase: userdata made anew (the serial number kept)
        let userdata = instance.appendingPathComponent("userdata.img")
        let h = try FileHandle(forWritingTo: userdata)
        try h.seek(toOffset: 32 << 20)
        try h.write(contentsOf: Data(repeating: 0x5A, count: 1 << 20))
        try h.close()
        await model.erase(installed)
        let (erased, _) = try readyPlan(model)
        XCTAssertEqual(erased.serial, plan.serial)
        let after = try FileHandle(forReadingFrom: userdata)
        try after.seek(toOffset: 32 << 20)
        XCTAssertNotEqual(try after.read(upToCount: 16), Data(repeating: 0x5A, count: 16), "the data is gone")
        try after.close()

        model.delete(installed)
        XCTAssertNil(model.settings.devices[installed.dir.lastPathComponent], "its settings go with it")
        XCTAssertEqual(model.settings.peripherals(for: installed.dir.lastPathComponent), GuestPeripheralSwitches(),
                       "its switches too")
    }

    /// The store is listed before the catalog's fetch ends: the root view
    /// picks its opening tab (the Device tab once an image is installed)
    /// in `opened`, which a repository that does not answer does not hold
    func testTheOpeningWaitsForNoRepository() async throws {
        let s = try await setup()
        let installed = try installDirect(s)
        let silent = try SilentListener()
        let model = AppModel(paths: s.model.paths, profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: s.root))
        model.settings.repository = RepositorySetting(choice: .custom, customURL: silent.url)
        @MainActor final class Opened {
            var listed = false
            var image: InstalledImage.ID?
            var state: CatalogState?
        }
        let opened = Opened()
        let started = Date()
        let start = Task {
            await model.start(opened: {
                opened.listed = true
                opened.image = model.vmImage?.id
                opened.state = model.catalogState
            })
        }
        try await Fixtures.wait(timeout: 5, "the store listed") { opened.listed }
        XCTAssertEqual(opened.image, installed.id, "the Device tab's image, before the catalog")
        XCTAssertNotEqual(opened.state, .loaded)
        XCTAssertLessThan(Date().timeIntervalSince(started), 5)
        try await Fixtures.wait(timeout: 10, "the fetch") { model.catalogState == .loading }
        // still waiting for the silent repository; a newer refresh ends it
        model.settings.repository = RepositorySetting(choice: .custom, customURL: Fixtures.repository.absoluteString)
        await model.refreshCatalog()
        await start.value
        XCTAssertLessThan(Date().timeIntervalSince(started), 15, "the silent fetch was cancelled, not timed out")
    }

    /// The vCPUs of the next start: the device's own when it has them,
    /// else the launch argument's (-VANVcpus)
    func testDeviceVcpusOverTheLaunchArgument() async throws {
        let s = try await setup()
        let installed = try installDirect(s)
        var options = s.model.arguments
        options.vcpus = 3
        let model = AppModel(paths: s.model.paths, profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: options)
        model.refreshInstalled()
        XCTAssertEqual(model.vmImage?.id, installed.id)
        XCTAssertEqual(model.launchOptions.vcpus, 3, "no vCPUs of the device's own: the argument's")
        model.setDevice(DeviceSettings(vcpus: 2), for: installed)
        XCTAssertEqual(model.launchOptions.vcpus, 2, "the device's own over the argument")
        XCTAssertEqual(model.arguments.vcpus, 3)
        model.setDevice(DeviceSettings(vcpus: 0), for: installed)
        XCTAssertEqual(model.launchOptions.vcpus, 3, "the default again: the argument's")
    }

    /// debug props (not in Settings) pass through the wrapper; invalid
    /// options fail in prepare with the library's message.
    func testPrepareDebugPropsAndInvalidOptions() async throws {
        let s = try await setup()
        let installed = try installDirect(s)
        let profiles = try XCTUnwrap(s.model.profiles)
        let instance = s.model.paths.instance(for: installed)
        var settings = Images.PrepareSettings()
        settings.userdataMiB = 64
        settings.debugProps = ["ro.van.test": "1", "persist.van.b": "two words"]
        let json = try Images.prepare(installed: installed.dir, instance: instance, profiles: profiles,
                                      settings: settings)
        let plan = try BootPlan.load(json)
        XCTAssertEqual(plan.debugProps, ["ro.van.test": "1", "persist.van.b": "two words"])
        XCTAssertEqual(plan.sortedDebugProps.map(\.key), ["persist.van.b", "ro.van.test"])
        XCTAssertEqual(plan.hwTimeoutMultiplier, 0)
        XCTAssertEqual(plan.androidboot["androidboot.verifiedbootstate"], "orange")

        func refused(_ change: (inout Images.PrepareSettings) -> Void, _ text: String,
                     line: UInt = #line) {
            var bad = Images.PrepareSettings()
            bad.userdataMiB = 64
            change(&bad)
            XCTAssertThrowsError(try Images.prepare(installed: installed.dir, instance: instance,
                                                    profiles: profiles, settings: bad), line: line) { error in
                let message = (error as? ImagesError)?.message ?? "\(error)"
                XCTAssertTrue(message.contains(text), message, line: line)
            }
        }
        refused({ $0.hwTimeoutMultiplier = 1001 }, "hw_timeout_multiplier")
        refused({ $0.skin = "large" }, "skin")
        refused({ $0.selinux = "disabled" }, "SELinux")
        refused({ $0.debugProps = ["bad name": "1"] }, "debug property")
        // After refused prepares the instance prepares again ("Try again"
        // once the setting is changed).
        var valid = Images.PrepareSettings()
        valid.userdataMiB = 64
        let again = try BootPlan.load(try Images.prepare(installed: installed.dir, instance: instance,
                                                         profiles: profiles, settings: valid))
        XCTAssertEqual(again.debugProps, [:])
        XCTAssertEqual(again.hwTimeoutMultiplier, 0)
        XCTAssertNil(again.androidboot["androidboot.verifiedbootstate"])
    }

    /// A prepare without profiles: the message the Device tab shows in the
    /// user's language (the kind's title, the library's words on their own
    /// line), the reason in the session log the images library's English
    /// alone (GuestPrepareError.english)
    func testAPrepareWithoutProfilesKeepsTheLibrarysEnglish() async throws {
        let s = try await setup()
        let installed = try installDirect(s)
        let missing = s.root.appendingPathComponent("no-profiles", isDirectory: true)
        let model = AppModel(paths: s.model.paths, profilesDirectory: missing,
                             launchOptions: LaunchOptions(dataRoot: s.root))
        XCTAssertNil(model.profiles)
        let reason = try XCTUnwrap(model.profilesReason)
        XCTAssertTrue(reason.hasPrefix("profile directory ") && reason.hasSuffix(" does not exist"), reason)
        XCTAssertEqual(model.profilesError?.components(separatedBy: "\n"),
                       ["The app's profile for this image is missing or not valid.", reason])
        await model.prepareBootPlan(for: installed)
        guard case .failed = model.bootPlan else { return XCTFail("boot plan: \(model.bootPlan)") }
        XCTAssertEqual(model.bootPlanReason, "no profiles: " + reason)

        let none = AppModel(paths: s.model.paths, profilesDirectory: nil, launchOptions: LaunchOptions(dataRoot: s.root))
        await none.prepareBootPlan(for: installed)
        XCTAssertEqual(none.bootPlanReason, "no profiles: the app bundle has no profiles directory")
    }

    /// A failure's English for the session log: the images library's
    /// words, boot.json's format, another error's domain, code, file and
    /// debug description
    func testTheEnglishReasonsOfAPreparesFailures() throws {
        XCTAssertEqual(AppModel.englishReason(ImagesError(code: 1, message: "skin 'large' is not WxH")),
                       "skin 'large' is not WxH")
        XCTAssertEqual(AppModel.englishReason(BootPlan.FormatError(format: 3)),
                       "boot.json format 3 is not supported (expected \(BootPlan.supportedFormat))")
        XCTAssertEqual(AppModel.englishReason(CocoaError(.fileReadNoSuchFile, userInfo: [NSFilePathErrorKey: "/i/boot.json"])),
                       "NSCocoaErrorDomain error 260 (/i/boot.json)")
        XCTAssertThrowsError(try BootPlan.decode(Data("{".utf8))) { error in
            let words = AppModel.englishReason(error)
            XCTAssertTrue(words.contains(" error ") && words.contains("not valid JSON"), words)
        }
    }

    /// Only format 2 is read; another format fails with FormatError before
    /// its keys are looked at, a missing key with a decoding error.
    func testBootPlanReadsOnlyFormat2() async throws {
        let s = try await setup()
        let installed = try installDirect(s)
        s.model.settings.userdataMiB = 64
        await s.model.prepareBootPlan(for: installed)
        let (plan, json) = try readyPlan(s.model)
        let data = try Data(contentsOf: json)
        XCTAssertEqual(try BootPlan.decode(data), plan)

        func edited(_ change: (inout [String: Any]) -> Void) throws -> Data {
            var object = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
            change(&object)
            return try JSONSerialization.data(withJSONObject: object)
        }
        // Format 1 had transport.pipe and none of the format 2 additions.
        let format1 = try edited { o in
            o["format"] = 1
            for key in ["display", "devices", "boot_animation", "hw_timeout_multiplier", "debug_props"] {
                o.removeValue(forKey: key)
            }
            var t = o["transport"] as? [String: Any] ?? [:]
            for key in ["graphics", "graphics_services", "services", "services_fallback"] {
                t.removeValue(forKey: key)
            }
            t["pipe"] = "vsock"
            o["transport"] = t
        }
        XCTAssertThrowsError(try BootPlan.decode(format1)) { error in
            XCTAssertEqual((error as? BootPlan.FormatError)?.format, 1, "\(error)")
            XCTAssertEqual(error.localizedDescription, "boot.json format 1 is not supported (expected 2)")
        }
        XCTAssertThrowsError(try BootPlan.decode(try edited { $0["format"] = 3 })) { error in
            XCTAssertEqual((error as? BootPlan.FormatError)?.format, 3, "\(error)")
        }
        XCTAssertThrowsError(try BootPlan.decode(try edited { $0.removeValue(forKey: "display") })) { error in
            XCTAssertTrue(error is DecodingError, "\(error)")
        }
        XCTAssertThrowsError(try BootPlan.decode(try edited { $0.removeValue(forKey: "format") })) { error in
            XCTAssertTrue(error is DecodingError, "\(error)")
        }
    }

    /// The Settings launch options, their stored form and what they hand to
    /// prepare.
    /// -VANInstallImage, -VANLicenseSHA1 and -VANDeleteImage: the library's
    /// install only with the licence text's SHA-1, then the Device tab's
    /// image; the deletion with its device; each step in launch-images.log
    func testLaunchImagesInstallAndDelete() async throws {
        let dir = try Fixtures.scratch(self, "launch-images")
        let repo = try Fixtures.syntheticRepository(in: dir, sha1Override: nil)
        let root = dir.appendingPathComponent("data", isDirectory: true)
        func model(_ edit: (inout LaunchOptions) -> Void) async -> AppModel {
            var o = LaunchOptions(dataRoot: root, repositoryOverride: repo)
            edit(&o)
            let m = AppModel(paths: .rooted(at: root), profilesDirectory: Fixtures.profilesDirectory, launchOptions: o)
            await m.start()
            return m
        }
        let log = root.appendingPathComponent("logs/launch-images.log")
        // the licence's text not named: nothing is downloaded
        let refused = await model { $0.installImage = Fixtures.defaultPath; $0.licenseSHA1 = String(repeating: "0", count: 40) }
        let refusedResult = await refused.runLaunchImages()
        XCTAssertFalse(refusedResult)
        XCTAssertTrue(refused.downloads.jobs.isEmpty)
        XCTAssertTrue(refused.installed.isEmpty)
        XCTAssertTrue(try String(contentsOf: log, encoding: .utf8).contains("not accepted by -VANLicenseSHA1"))
        let image = try XCTUnwrap(refused.snapshot?.image(path: Fixtures.defaultPath))
        let sha = Images.sha1Hex(try XCTUnwrap(refused.licenseText(for: image)))
        // with it: installed through the library and the Device tab's image
        let m = await model { $0.installImage = Fixtures.defaultPath; $0.licenseSHA1 = sha.uppercased() }
        let installedResult = await m.runLaunchImages()
        XCTAssertTrue(installedResult)
        let installed = try XCTUnwrap(m.installedImage(for: image))
        XCTAssertEqual(m.vmImage?.id, installed.id)
        XCTAssertTrue(ImageStore.licenseAccepted(store: m.paths.store, licenseID: image.licenseID, textSHA1: sha))
        XCTAssertTrue(try String(contentsOf: log, encoding: .utf8).contains("installed as \(installed.dir.lastPathComponent)"))
        try FileManager.default.createDirectory(at: m.paths.instance(for: installed), withIntermediateDirectories: true)
        // without -VANDataRoot (the user's own data root): refused, nothing
        // deleted, downloaded or chosen
        let unrooted = await model { $0.dataRoot = nil; $0.deleteImage = Fixtures.defaultPath
            $0.installImage = Fixtures.defaultPath; $0.licenseSHA1 = sha }
        let unrootedResult = await unrooted.runLaunchImages()
        XCTAssertFalse(unrootedResult)
        XCTAssertEqual(unrooted.installed.count, 1)
        XCTAssertTrue(FileManager.default.fileExists(atPath: installed.dir.path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: unrooted.paths.instance(for: installed).path))
        XCTAssertTrue(unrooted.downloads.jobs.isEmpty)
        XCTAssertTrue(try String(contentsOf: log, encoding: .utf8).contains("need -VANDataRoot: nothing deleted or installed"))
        // the deletion: the image and its device
        let d = await model { $0.deleteImage = Fixtures.defaultPath }
        XCTAssertEqual(d.installed.count, 1)
        let deletedResult = await d.runLaunchImages()
        XCTAssertFalse(deletedResult, "no install")
        XCTAssertTrue(d.installed.isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: installed.dir.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: d.paths.instance(for: installed).path))
        XCTAssertNil(d.vmImage)
        XCTAssertTrue(try String(contentsOf: log, encoding: .utf8).contains("and its device: gone"))
        // the arguments as Debug builds read them
        let name = "InstallPipelineTests-\(UUID().uuidString)"
        let args = try XCTUnwrap(UserDefaults(suiteName: name))
        defer { args.removePersistentDomain(forName: name) }
        XCTAssertNil(LaunchOptions.fromArguments(args).installImage)
        XCTAssertFalse(LaunchOptions.fromArguments(args).hasLaunchImages)
        args.set(Fixtures.defaultPath, forKey: "VANInstallImage")
        args.set(sha, forKey: "VANLicenseSHA1")
        args.set(" \(Fixtures.defaultPath) ", forKey: "VANDeleteImage")
        let o = LaunchOptions.fromArguments(args)
        XCTAssertEqual(o.installImage, Fixtures.defaultPath)
        XCTAssertEqual(o.licenseSHA1, sha)
        XCTAssertEqual(o.deleteImage, Fixtures.defaultPath)
        XCTAssertTrue(o.hasLaunchImages)
    }

    func testLaunchOptionSettings() throws {
        let defaults = AppSettings()
        XCTAssertEqual(defaults.skin, "720x1280")
        XCTAssertEqual(defaults.display.density, 320)
        XCTAssertEqual(AppSettings.displayChoices.first?.skin, AppSettings.defaultSkin)
        XCTAssertEqual(defaults.display.title, "720 × 1280 · 320 dpi (interpreter default)")
        XCTAssertTrue(defaults.bootAnimation)
        XCTAssertFalse(defaults.selinuxPermissive, "enforcing by default")
        XCTAssertEqual(defaults.hwTimeoutMultiplier, 0)
        var expected = Images.PrepareSettings()
        expected.skin = "720x1280"
        expected.lcdDensity = 320
        expected.timezone = TimeZone.current.identifier
        XCTAssertEqual(defaults.prepareSettings(), expected)

        var s = AppSettings()
        s.ramMiB = 4096
        s.userdataMiB = 2048
        s.skin = "1080x2340"
        s.bootAnimation = false
        s.selinuxPermissive = true
        s.hwTimeoutMultiplier = 20
        var options = Images.PrepareSettings()
        options.ramMiB = 4096
        options.userdataMiB = 2048
        options.skin = "1080x2340"
        options.lcdDensity = 440
        options.noBootAnimation = true
        options.selinux = "permissive"
        options.hwTimeoutMultiplier = 20
        options.resetData = true
        options.timezone = TimeZone.current.identifier
        XCTAssertEqual(s.prepareSettings(resetData: true), options)

        let data = try JSONEncoder().encode(s)
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: data), s)
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: Data("{}".utf8)), AppSettings())
        // Values outside the choices (an edited file) fall back to the defaults.
        let edited = Data(#"{"skin": "100x100", "hwTimeoutMultiplier": 7, "bootAnimation": false}"#.utf8)
        let decoded = try JSONDecoder().decode(AppSettings.self, from: edited)
        XCTAssertEqual(decoded.skin, AppSettings.defaultSkin)
        XCTAssertEqual(decoded.hwTimeoutMultiplier, 0)
        XCTAssertFalse(decoded.bootAnimation)
        // A launch option of the wrong type resets that option alone; the
        // repository, the selection and the filters are kept.
        var kept = AppSettings()
        kept.repository = RepositorySetting(choice: .custom, customURL: "https://mirror.example.org/sdk/")
        kept.selectedPath = Fixtures.defaultPath
        kept.vmImage = "android-37.0_default_arm64-v8a-r6"
        kept.filters.tags = ["default"]
        kept.selinuxPermissive = true
        var object = try XCTUnwrap(JSONSerialization.jsonObject(with: JSONEncoder().encode(kept)) as? [String: Any])
        object["hwTimeoutMultiplier"] = -1
        object["skin"] = 1080
        object["bootAnimation"] = "no"
        object["ramMiB"] = 1.5
        object["userdataMiB"] = "large"
        let file = try Fixtures.scratch(self).appendingPathComponent("settings.json")
        try JSONSerialization.data(withJSONObject: object).write(to: file)
        XCTAssertEqual(AppSettings.load(from: file), kept)
        for (key, value) in [("hwTimeoutMultiplier", -1), ("selinuxPermissive", 2)] as [(String, Any)] {
            var one = try XCTUnwrap(JSONSerialization.jsonObject(with: JSONEncoder().encode(kept)) as? [String: Any])
            one[key] = value
            let loaded = try JSONDecoder().decode(AppSettings.self, from: JSONSerialization.data(withJSONObject: one))
            XCTAssertEqual(loaded.repository, kept.repository, key)
            XCTAssertEqual(loaded.selectedPath, kept.selectedPath, key)
        }
        for choice in AppSettings.displayChoices {
            XCTAssertNotNil(choice.skin.range(of: #"^[0-9]+x[0-9]+$"#, options: .regularExpression), choice.skin)
        }
        XCTAssertTrue(AppSettings.hwTimeoutMultiplierChoices.allSatisfy { $0 <= 1000 })
    }

    /// The Device screen's notes: permissive SELinux delivered to a user
    /// build, and a timeout multiplier that prepare refuses below API 32.
    func testLaunchOptionNotes() {
        XCTAssertNotNil(LaunchOptionNotes.selinux(delivered: "permissive", imageTag: "google_apis_playstore"))
        XCTAssertNil(LaunchOptionNotes.selinux(delivered: "enforcing", imageTag: "google_apis_playstore"))
        for tag in ["default", "google_apis", "aosp_atd", "google_atd"] {
            XCTAssertNil(LaunchOptionNotes.selinux(delivered: "permissive", imageTag: tag), tag)
        }

        var s = AppSettings()
        XCTAssertNil(LaunchOptionNotes.conflict(s, apiMajor: 28), "off")
        s.hwTimeoutMultiplier = 20
        for api in 28...31 {
            let hint = LaunchOptionNotes.conflict(s, apiMajor: api)
            XCTAssertTrue(hint?.contains("Timeout multiplier") == true, "API \(api): \(hint ?? "nil")")
        }
        for api in [32, 33, 36, 37] {
            XCTAssertNil(LaunchOptionNotes.conflict(s, apiMajor: api), "API \(api)")
        }
        let message = "profile api31 has no debug ramdisk (hw_timeout_multiplier, debug props)"
        let failure = LaunchOptionNotes.failure(message, settings: s, apiMajor: 31)
        XCTAssertTrue(failure.hasPrefix(message + "\n"), failure)
        XCTAssertTrue(failure.contains("turn off Timeout multiplier in Settings"), failure)
        XCTAssertEqual(LaunchOptionNotes.failure(message, settings: s, apiMajor: 37), message)
        XCTAssertEqual(LaunchOptionNotes.failure(message, settings: AppSettings(), apiMajor: 31), message)

        // the boot animation Settings turned off that the plan keeps (the
        // profiles of Android 13 and 14): a note; on, or off and gone: none
        var off = AppSettings()
        off.bootAnimation = false
        let kept = LaunchOptionNotes.bootAnimation(settings: off, delivered: true)
        XCTAssertTrue(kept?.contains("Android 13 and 14 keep the boot animation") == true, kept ?? "nil")
        XCTAssertNil(LaunchOptionNotes.bootAnimation(settings: off, delivered: false))
        XCTAssertNil(LaunchOptionNotes.bootAnimation(settings: AppSettings(), delivered: true))
    }

    func testChecksumMismatchDeletesTheDownload() async throws {
        let s = try await setup(sha1Override: String(repeating: "0", count: 40))
        let model = s.model
        model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(model.licenseText(for: s.image)))
        try await Fixtures.wait(timeout: 60, "the verification failure") {
            if case .failed = model.downloads.jobs[s.image.id]?.phase { return true }
            return false
        }
        guard case .failed(let message, let retry) = model.downloads.jobs[s.image.id]?.phase else {
            return XCTFail("no failure")
        }
        // the app's line, the kind's words (ImagesError.kind), the library's own
        let lines = message.components(separatedBy: "\n")
        XCTAssertEqual(lines.first, "Verification failed; the download was deleted.", message)
        XCTAssertEqual(lines.dropFirst().first, "The file is damaged. Download it again.", message)
        XCTAssertTrue(lines.last?.contains("SHA-1") ?? false, message)
        XCTAssertEqual(lines.count, 3, message)
        XCTAssertEqual(retry, .download)
        XCTAssertFalse(FileManager.default.fileExists(atPath: model.downloads.archiveURL(for: s.image).path))
        XCTAssertTrue(model.installed.isEmpty)
        model.downloads.cancel(s.image.id)
        XCTAssertNil(model.downloads.jobs[s.image.id])
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: model.paths.downloads.path), [])
    }

    /// Cancel while the job waits to be verified, then download again at
    /// once: the cancelled run must not touch the new job's files (the
    /// paths are the same). The install queue is held so the cancelled run
    /// is still pending when the new archive arrives.
    func testCancelWhileVerifyingThenRestartKeepsTheNewJob() async throws {
        let s = try await setup()
        let model = s.model
        let downloads = model.downloads
        let id = s.image.id
        let text = try XCTUnwrap(model.licenseText(for: s.image))
        let gate = DispatchSemaphore(value: 0)
        downloads.installQueue.async { _ = gate.wait(timeout: .now() + 120) }
        var released = false
        defer {
            if !released { gate.signal() }
        }

        model.acceptLicenseAndDownload(s.image, licenseText: text)
        try await Fixtures.wait(timeout: 60, "the first job to verify") {
            if case .verifying = downloads.jobs[id]?.phase { return true }
            return false
        }
        downloads.cancel(id)
        XCTAssertNil(downloads.jobs[id])
        XCTAssertEqual(try Fixtures.downloadFiles(model), [], "cancel deletes the job's files at once")

        model.acceptLicenseAndDownload(s.image, licenseText: text)
        try await Fixtures.wait(timeout: 60, "the new job to verify") {
            if case .verifying = downloads.jobs[id]?.phase { return true }
            return false
        }
        let base = "\(s.image.storeID)-r\(s.image.revision)"
        XCTAssertEqual(try Fixtures.downloadFiles(model), [base + ".job.json", base + ".zip"])

        gate.signal()
        released = true
        try await Fixtures.wait(timeout: 60, "the new job's install") {
            downloads.jobs[id] == nil
        }
        XCTAssertEqual(model.installed.map(\.catalogID), [id])
        XCTAssertEqual(try Fixtures.downloadFiles(model), [])
    }

    /// Pause after the transfer finished but before the main actor saw it:
    /// the complete archive is installed, not abandoned.
    func testPauseAfterTheTransferFinishedStillInstalls() async throws {
        let s = try await setup()
        let model = s.model
        let downloads = model.downloads
        let id = s.image.id
        let archive = downloads.archiveURL(for: s.image)
        model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(model.licenseText(for: s.image)))
        // Hold the main actor until the delegate moved the file into place,
        // so the completion cannot be handled before the pause.
        let deadline = Date().addingTimeInterval(60)
        while (try? FileManager.default.attributesOfItem(atPath: archive.path))?[.size] as? UInt64 != s.image.size {
            guard Date() < deadline else { return XCTFail("timed out waiting for the finished archive") }
            usleep(5_000)
        }
        guard case .downloading = downloads.jobs[id]?.phase else {
            return XCTFail("the completion was handled already: \(String(describing: downloads.jobs[id]))")
        }
        downloads.pause(id)
        try await Fixtures.wait(timeout: 60, "the install") {
            downloads.jobs[id] == nil
        }
        XCTAssertEqual(model.installed.map(\.catalogID), [id])
        XCTAssertEqual(try Fixtures.downloadFiles(model), [])
    }

    /// At launch: a job of an image that is installed already (the app
    /// stopped before its clean-up) and files without a job record are
    /// deleted; a paused job is restored with its files.
    func testRestoreDropsFinishedJobsAndOrphans() async throws {
        let s = try await setup()
        let model = s.model
        model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(model.licenseText(for: s.image)))
        try await Fixtures.wait(timeout: 60, "the install") {
            model.downloads.jobs[s.image.id] == nil
        }
        XCTAssertEqual(model.installed.count, 1)

        let dir = model.paths.downloads
        func write(_ name: String, _ data: Data) throws {
            try data.write(to: dir.appendingPathComponent(name))
        }
        let installedBase = "\(s.image.storeID)-r\(s.image.revision)"
        try write(installedBase + ".job.json", JSONEncoder().encode(JobRecord(image: s.image, licenseSHA1: "")))
        try write(installedBase + ".zip", Data(contentsOf: Fixtures.syntheticArchive))
        var paused = s.image
        paused.revision += 1
        let pausedBase = "\(paused.storeID)-r\(paused.revision)"
        try write(pausedBase + ".job.json", JSONEncoder().encode(JobRecord(image: paused, licenseSHA1: "")))
        try write(pausedBase + ".resume", Data("resume".utf8))
        try write("orphan-r1.zip", Data(count: 4096))
        try write("orphan-r2.resume", Data("resume".utf8))

        let relaunched = AppModel(paths: model.paths, profilesDirectory: Fixtures.profilesDirectory,
                                  launchOptions: model.launchOptions)
        await relaunched.start()
        XCTAssertEqual(Array(relaunched.downloads.jobs.keys), [paused.id])
        XCTAssertEqual(relaunched.downloads.jobs[paused.id]?.phase,
                       .paused(received: 0, expected: Int64(paused.size)))
        XCTAssertEqual(try Fixtures.downloadFiles(relaunched), [pausedBase + ".job.json", pausedBase + ".resume"])
    }

    func testMissingArchiveFailsTheDownload() async throws {
        let s = try await setup()
        try FileManager.default.removeItem(at: try XCTUnwrap(URL(string: s.image.url)))
        s.model.acceptLicenseAndDownload(s.image, licenseText: try XCTUnwrap(s.model.licenseText(for: s.image)))
        try await Fixtures.wait(timeout: 60, "the download failure") {
            if case .failed = s.model.downloads.jobs[s.image.id]?.phase { return true }
            return false
        }
        XCTAssertTrue(s.model.installed.isEmpty)
    }

    func testDirectInstallVerifyAndCancel() async throws {
        let s = try await setup()
        let catalog = try XCTUnwrap(s.model.loadedCatalog?.catalog)
        let zip = Fixtures.syntheticArchive
        let size = try XCTUnwrap(FileManager.default.attributesOfItem(atPath: zip.path)[.size] as? UInt64)
        XCTAssertNoThrow(try Images.verify(file: zip, sha1: s.image.sha1, size: size))
        XCTAssertThrowsError(try Images.verify(file: zip, sha1: String(repeating: "f", count: 40), size: size)) {
            XCTAssertEqual(($0 as? ImagesError)?.code, 1)
        }

        let store = s.model.paths.store
        let request = Images.InstallRequest(source: zip, store: store, packagePath: s.image.path,
                                            revision: s.image.revision, licenseSHA1: nil)
        var calls = 0
        XCTAssertThrowsError(try Images.install(request, catalog: catalog, profiles: s.model.profiles) { _, _, _ in
            calls += 1
            return calls < 3
        }) { error in
            XCTAssertTrue((error as? ImagesError)?.isCancelled == true, "\(error)")
        }
        XCTAssertTrue(try ImageStore.list(store: store, profiles: nil).isEmpty)
        let partials = try FileManager.default.contentsOfDirectory(atPath: store.path).filter { $0.hasPrefix(".partial") }
        XCTAssertEqual(partials, [], "a cancelled install leaves nothing behind")

        var stages = Set<String>()
        let dir = try Images.install(request, catalog: catalog, profiles: s.model.profiles) { stage, _, _ in
            stages.insert(stage)
            return true
        }
        XCTAssertTrue(stages.contains("verify"), "\(stages)")
        XCTAssertEqual(dir.lastPathComponent, "\(s.image.storeID)-r\(s.image.revision)")
        let listed = try ImageStore.list(store: store, profiles: s.model.profiles)
        XCTAssertEqual(listed.map(\.dir.standardizedFileURL.path), [dir.standardizedFileURL.path])
        try ImageStore.remove(store: store, dir: dir)
        XCTAssertThrowsError(try ImageStore.remove(store: store, dir: dir))
        XCTAssertTrue(try ImageStore.list(store: store, profiles: nil).isEmpty)
    }
}
