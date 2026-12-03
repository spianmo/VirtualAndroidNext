// SPDX-License-Identifier: GPL-2.0-or-later
//
// The application state the screens observe: catalog, selection, filters,
// installed images, storage, settings (each device's own among them), the
// prepared boot plan and the devices' snapshots (DeviceSnapshots, whose
// changes it passes on). Long work
// (fetching, installing, preparing, measuring) runs off the main actor; a
// result that a newer request superseded is dropped.
import Combine
import Foundation

enum CatalogState: Equatable {
    case idle
    case loading
    case loaded
    case failed(String)
}

enum BootPlanState: Equatable {
    case none
    case preparing(Double)
    case ready(BootPlan, bootJSON: URL)
    case failed(String)

    /// The message of a failed prepare; nil in the other states.
    var failureMessage: String? {
        if case .failed(let message) = self { return message }
        return nil
    }
}

@MainActor
final class AppModel: ObservableObject {
    @Published private(set) var catalogState: CatalogState = .idle
    @Published private(set) var snapshot: CatalogSnapshot?
    @Published private(set) var installed: [InstalledImage] = []
    @Published private(set) var storage: StorageUsage?
    @Published private(set) var bootPlan: BootPlanState = .none
    @Published private(set) var bootPlanImage: InstalledImage.ID?
    /// The last failed prepare's words in English (the images library's;
    /// the session log), nil after one that did not fail
    private(set) var bootPlanReason: String?
    @Published var settings: AppSettings {
        didSet {
            if settings != oldValue {
                try? settings.save(to: paths.settingsFile)
            }
        }
    }
    /// A message for the alert of the root view.
    @Published var alert: String?

    let paths: AppPaths
    let profiles: ProfileSet?
    /// Why the profiles were not loaded, in the user's language (the
    /// images library's words on a line of their own); nil when they were
    let profilesError: String?
    /// The same in English (the session log)
    let profilesReason: String?
    /// The launch arguments of this run (Debug builds)
    let arguments: LaunchOptions
    let downloads: DownloadManager
    /// The devices' snapshots (the Device tab's Snapshots row and sheet)
    let snapshots: DeviceSnapshots
    private var snapshotsChanges: AnyCancellable?
    /// Native code's identity and the native code on disk (the Native code
    /// screen: NativeCodeModel)
    let native: NativeCodeModel
    private var nativeChanges: AnyCancellable?
    private let catalogService: CatalogService
    private(set) var loadedCatalog: LoadedCatalog?
    private var started = false
    /// Incremented by every refreshCatalog(); only the newest one may
    /// publish its result.
    private var catalogGeneration = 0
    private var catalogTask: Task<LoadedCatalog, Error>?
    private var storageGeneration = 0
    /// Installed images whose instance prepare() is writing.
    private var preparing: Set<InstalledImage.ID> = []

    /// `defaultSkin`: the display of settings without a chosen one
    /// (AppSettings.fitSkin on an iPhone)
    init(paths: AppPaths, profilesDirectory: URL?, launchOptions: LaunchOptions = LaunchOptions(),
         defaultSkin: String = AppSettings.defaultSkin, nativeKeychain: any NativeKeychain = SystemNativeKeychain(),
         nativeProfile: NativeProvisioningProfile? = NativeProvisioningProfile.embedded()) {
        self.paths = paths
        self.arguments = launchOptions
        var profiles: ProfileSet?
        var profilesError: String?
        var profilesReason: String?
        if let dir = profilesDirectory {
            do {
                profiles = try ProfileSet(directory: dir)
            } catch {
                profilesError = error.localizedDescription
                profilesReason = Self.englishReason(error)
            }
        } else {
            profilesError = String(localized: "the app bundle has no profiles directory",
                                   comment: "Why the profiles are missing")
            profilesReason = "the app bundle has no profiles directory"  // i18n-verbatim: the session log
        }
        self.profiles = profiles
        self.profilesError = profilesError
        self.profilesReason = profilesReason
        var createError: String?
        do {
            try paths.create()
        } catch {
            createError = String(localized: "Cannot create the data directory: \(error.localizedDescription)",
                                 comment: "Alert; the system's reason")
        }
        var loaded = AppSettings.load(from: paths.settingsFile, defaultSkin: defaultSkin)
        if launchOptions.forgetKeyboards, loaded.devices.values.contains(where: { $0.keyboard != nil }) {
            // every device's keyboard never chosen again (-VANForgetKeyboards)
            for name in loaded.devices.keys { loaded.devices[name]?.keyboard = nil }
            try? loaded.save(to: paths.settingsFile)
        }
        settings = loaded
        catalogService = CatalogService(cacheDir: paths.cache, profiles: profiles)
        downloads = DownloadManager(paths: paths, profiles: profiles)
        snapshots = DeviceSnapshots(paths: paths)
        native = NativeCodeModel(paths: paths, keychain: nativeKeychain, profile: nativeProfile)
        alert = createError
        downloads.onInstalled = { [weak self] _ in
            self?.refreshInstalled()
        }
        let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "?"
        let build = Bundle.main.infoDictionary?["CFBundleVersion"] as? String ?? "?"
        snapshots.creator = "VirtualAndroidNext \(version) (\(build))"
        snapshots.onChange = { [weak self] in self?.refreshStorage() }
        snapshotsChanges = snapshots.objectWillChange.sink { [weak self] _ in self?.objectWillChange.send() }
        nativeChanges = native.objectWillChange.sink { [weak self] _ in self?.objectWillChange.send() }
    }

    /// Native code for the starts from now on: the setting, or this
    /// launch's -VANNativeCode (Debug)
    var nativeCodeChoice: GuestNativeCodeChoice {
        var c = settings.nativeCode
        if let on = arguments.nativeCode { c.enabled = on }
        return c
    }

    /// The Native code switch or budget: kept in the settings, and the
    /// running guest gets it at once
    func setNativeCode(_ choice: GuestNativeCodeChoice, session: GuestSession) {
        settings.nativeCode = choice
        session.setNativeCode(nativeCodeChoice)
    }

    /// The app's own model: data in Application Support (or -VANDataRoot in
    /// Debug builds), profiles from the bundle.
    static func live(defaultSkin: String = AppSettings.defaultSkin) -> AppModel {
        let options = LaunchOptions.fromArguments()
        let paths = options.dataRoot.map(AppPaths.rooted(at:)) ?? AppPaths.standard()
        let profiles = Bundle.main.url(forResource: "profiles", withExtension: nil)
        return AppModel(paths: paths, profilesDirectory: profiles, launchOptions: options, defaultSkin: defaultSkin)
    }

    /// The guest screen's portrait metrics as a window measured them (the
    /// "Fit this screen" display's size; kept in the settings)
    func measured(_ screen: ScreenMetrics) {
        if settings.screen != screen { settings.screen = screen }
    }

    /// First appearance: clean up, restore downloads, list the store, then
    /// fetch the catalog. `opened` runs once the store is listed, before
    /// the fetch: what depends on the installed images alone (the root
    /// view's opening tab) does not wait for a slow or silent repository.
    func start(opened: () -> Void = {}) async {
        guard !started else { return }
        started = true
        _ = try? ImageStore.cleanPartials(store: paths.store)
        refreshInstalled()
        let installedIDs = Set(installed.map(\.catalogID))
        downloads.restore(isInstalled: { installedIDs.contains($0.id) })
        BackupExclusion.apply(paths: paths, settings: settings)
        refreshStorage()
        opened()
        await refreshCatalog()
    }

    /// The launch options of the next guest start: the launch arguments,
    /// with the vCPUs of the Device tab's image when its own settings name
    /// them (DeviceSettings.vcpus, the System sheet), else -VANVcpus's
    var launchOptions: LaunchOptions {
        var o = arguments
        if let image = vmImage {
            let vcpus = device(for: image).vcpus
            if vcpus > 0 { o.vcpus = UInt64(vcpus) }
        }
        return o
    }

    // MARK: Catalog

    /// The repository for this run: the launch override, else the setting.
    var repositoryBase: URL? {
        arguments.repositoryOverride ?? settings.repository.baseURL
    }

    /// Loads the catalog of `repositoryBase`. A refresh started later
    /// cancels this one and owns the state: an older fetch that ends late
    /// (or falls back to the cache) never replaces a newer catalog.
    func refreshCatalog() async {
        catalogGeneration += 1
        let generation = catalogGeneration
        catalogTask?.cancel()
        catalogTask = nil
        guard let base = repositoryBase else {
            // Archive URLs of the previous repository must not be used.
            loadedCatalog = nil
            snapshot = nil
            catalogState = .failed(String(localized: "The custom mirror URL is not valid.", comment: "Catalog error"))
            return
        }
        if let shown = snapshot, shown.source.base != base.absoluteString {
            loadedCatalog = nil
            snapshot = nil
        }
        catalogState = .loading
        let service = catalogService
        let task = Task { try await service.load(base: base) }
        catalogTask = task
        let result = await task.result
        guard generation == catalogGeneration else { return }
        catalogTask = nil
        switch result {
        case .success(let loaded):
            loadedCatalog = loaded
            snapshot = loaded.snapshot
            catalogState = .loaded
        case .failure(let error):
            catalogState = .failed(error.localizedDescription)
        }
    }

    func clearCatalogCache() async {
        do {
            try await catalogService.clearCache()
        } catch {
            alert = String(localized: "Cannot clear the cache: \(error.localizedDescription)",
                           comment: "Alert; the system's reason")
        }
        refreshStorage()
    }

    /// The selected catalog image: the user's pick, else the default
    /// (Android 17, API 37.0, default tag).
    var selectedImage: CatalogImage? {
        guard let snapshot else { return nil }
        if let path = settings.selectedPath, let image = snapshot.image(path: path) {
            return image
        }
        return snapshot.defaultImage
    }

    var isDefaultSelected: Bool {
        guard let s = selectedImage, let d = snapshot?.defaultImage else { return false }
        return s.id == d.id
    }

    func select(_ image: CatalogImage) {
        settings.selectedPath = image.path == snapshot?.defaultImage?.path ? nil : image.path
    }

    var sections: [CatalogSection] {
        snapshot?.sections(settings.filters) ?? []
    }

    func licenseText(for image: CatalogImage) -> String? {
        snapshot?.licenseText(for: image)
    }

    // MARK: Downloads

    /// After the user accepted `licenseText`: record the acceptance and
    /// start the download.
    func acceptLicenseAndDownload(_ image: CatalogImage, licenseText: String) {
        guard let catalog = loadedCatalog?.catalog else {
            alert = String(localized: "The catalog is not loaded.", comment: "Alert")
            return
        }
        let sha = Images.sha1Hex(licenseText)
        do {
            try ImageStore.recordLicense(store: paths.store, licenseID: image.licenseID, textSHA1: sha)
        } catch {
            alert = String(localized: "Cannot record the licence acceptance: \(error.localizedDescription)",
                           comment: "Alert; the system's reason")
            return
        }
        downloads.start(image, catalog: catalog, licenseSHA1: sha)
    }

    func resumeDownload(_ id: CatalogImage.ID) {
        downloads.resume(id, catalog: loadedCatalog?.catalog)
    }

    func installedImage(for image: CatalogImage) -> InstalledImage? {
        installed.first { $0.packagePath == image.path && $0.revision == image.revision }
    }

    // MARK: Store

    func refreshInstalled() {
        do {
            installed = try ImageStore.list(store: paths.store, profiles: profiles)
        } catch {
            installed = []
            alert = String(localized: "Cannot read the image store: \(error.localizedDescription)",
                           comment: "Alert; the system's reason")
        }
        if case .ready = bootPlan, let id = bootPlanImage, !installed.contains(where: { $0.id == id }) {
            bootPlan = .none
            bootPlanImage = nil
        }
        refreshStorage()
    }

    /// Measures in the background; only the newest measurement is shown.
    func refreshStorage() {
        storageGeneration += 1
        let generation = storageGeneration
        let paths = self.paths
        let installed = self.installed
        Task.detached(priority: .utility) { [weak self] in
            let usage = StorageUsage.measure(paths: paths, installed: installed)
            await self?.storageMeasured(usage, generation: generation)
        }
    }

    private func storageMeasured(_ usage: StorageUsage, generation: Int) {
        if generation == storageGeneration {
            storage = usage
        }
    }

    /// Deletes an installed image and the virtual device made from it (its
    /// snapshots with it).
    func delete(_ image: InstalledImage) {
        do {
            try ImageStore.remove(store: paths.store, dir: image.dir)
            try? FileManager.default.removeItem(at: paths.instance(for: image))
            snapshots.forget(image)
        } catch {
            alert = String(localized: "Cannot delete \(image.storeID): \(error.localizedDescription)",
                           comment: "Alert; the image and the system's reason")
        }
        let name = image.dir.lastPathComponent
        if settings.vmImage == name {
            settings.vmImage = nil
        }
        settings.devices[name] = nil
        refreshInstalled()
    }

    // MARK: Virtual device

    /// The installed image the VM screen shows: the user's pick, else the
    /// installed revision of the selected catalog image, else the newest.
    var vmImage: InstalledImage? {
        if let name = settings.vmImage, let image = installed.first(where: { $0.dir.lastPathComponent == name }) {
            return image
        }
        if let selected = selectedImage, let image = installed.first(where: { $0.packagePath == selected.path }) {
            return image
        }
        return installed.first
    }

    /// The device settings of an installed image's instance
    func device(for image: InstalledImage) -> DeviceSettings {
        settings.device(image.dir.lastPathComponent)
    }

    /// Stores a device's own settings; a change of its backup flag is
    /// applied to its instance directory at once (when it exists)
    func setDevice(_ device: DeviceSettings, for image: InstalledImage) {
        let name = image.dir.lastPathComponent
        let before = settings.device(name)
        settings.devices[name] = device
        if before.includeInBackup != device.includeInBackup {
            let dir = paths.instance(for: image)
            if FileManager.default.fileExists(atPath: dir.path) {
                do {
                    try BackupExclusion.set(dir, excluded: !device.includeInBackup)
                } catch {
                    alert = String(localized: "Cannot change the backup setting: \(error.localizedDescription)",
                                   comment: "Alert; the system's reason")
                }
            }
        }
    }

    /// An integer `[defaults]` entry of the image's profile ("ram_mib",
    /// "userdata_mib"): what a setting of 0 gives
    func profileDefault(_ image: InstalledImage, _ key: String) -> Int64? {
        guard !image.profileID.isEmpty else { return nil }
        return profiles?.defaultValue(profile: image.profileID, key: key)
    }

    /// The Device tab offers host video decoding for the image: this device
    /// decodes in hardware and the image's profile has the launch option
    func offersHostVideoDecoding(_ image: InstalledImage) -> Bool {
        guard HostVideoDecoding.hardware, !image.profileID.isEmpty else { return false }
        return profiles?.hasOption(profile: image.profileID, option: HostVideoDecoding.option) ?? false
    }

    /// The Device tab offers Vulkan for the image: this build embeds MoltenVK
    /// and the image's profile has the launch option
    func offersVulkan(_ image: InstalledImage) -> Bool {
        guard GuestVulkan.bundled, !image.profileID.isEmpty else { return false }
        return profiles?.hasOption(profile: image.profileID, option: GuestVulkan.option) ?? false
    }

    /// The Device tab offers the Web views switch for the image: its
    /// WebView reads the command-line file
    /// (LaunchOptionNotes.webViewReadsCommandLine)
    func offersWebViewsSwitch(_ image: InstalledImage) -> Bool {
        LaunchOptionNotes.webViewReadsCommandLine(imageTag: image.tag)
    }

    /// WebGPU in the image's guest's web views at a start
    /// (GuestConfiguration.webGPUOffInWebViews; DeviceSettings.webViews)
    func webGPUOffInWebViews(for image: InstalledImage) -> Bool? {
        device(for: image).webViews(imageTag: image.tag)
    }

    /// The device made anew: its userdata, cache and metadata (prepare with
    /// reset_data; the serial number and the device's snapshots stay)
    func erase(_ image: InstalledImage) async {
        await prepareBootPlan(for: image, resetData: true)
    }

    /// Grows the device's storage (its userdata disk) to `size`, rounded up
    /// to a whole MiB, while Android is stopped (the Storage sheet): the
    /// disk grows now, Android's filesystem at the next start. A volume
    /// that cannot clone the disk (not APFS) goes on without the copy from
    /// before the grow. Throws the images library's error (ImagesError:
    /// busy while a run holds the disk, no space, not larger).
    @discardableResult
    func growStorage(_ image: InstalledImage, to size: UInt64) async throws -> UInt64 {
        let instance = paths.instance(for: image)
        let clones = (try? instance.resourceValues(forKeys: [.volumeSupportsFileCloningKey]))?
            .volumeSupportsFileCloning ?? false
        let grown: UInt64 = try await Task.detached(priority: .userInitiated) {
            try Images.growUserdata(instance: instance, to: size, noBackup: !clones)
        }.value
        refreshStorage()
        return grown
    }

    /// The device's pending grow is tried again at the next start (after
    /// the runtime gave up); throws the images library's error (busy
    /// while a run holds the disk, nothing pending)
    func retryStorageGrow(_ image: InstalledImage) async throws {
        let instance = paths.instance(for: image)
        defer { refreshStorage() }
        try await Task.detached(priority: .userInitiated) {
            try Images.retryUserdataGrow(instance: instance)
        }.value
    }

    /// The device's pending grow dropped: the disk shrinks back to what
    /// Android's filesystem can have used (its size before the grow while
    /// no resize ran) and the copy from before the grow is deleted; throws
    /// the images library's error (busy while a run holds the disk)
    func cancelStorageGrow(_ image: InstalledImage) async throws {
        let instance = paths.instance(for: image)
        defer { refreshStorage() }
        try await Task.detached(priority: .userInitiated) {
            try Images.cancelUserdataGrow(instance: instance, restore: false)
        }.value
    }

    /// While a started guest grows its filesystem (runtime/README.md,
    /// Growing the userdata filesystem): the storage measured every 5 s
    /// while the device's grow is pending or retried
    /// (StorageResize.keepsWatching), until it applied, the runtime gave
    /// up or 3 minutes passed
    func watchStorageGrow(_ image: InstalledImage) async {
        let name = image.dir.lastPathComponent
        let deadline = Date().addingTimeInterval(180)
        while Date() < deadline, !Task.isCancelled {
            try? await Task.sleep(nanoseconds: 5_000_000_000)
            refreshStorage()
            guard StorageResize.keepsWatching(StorageResize.state(storage?.perInstance[name]?.userdata)) else {
                return
            }
        }
    }

    /// The host's peripherals the image's instance may offer its guest (the
    /// Device tab's Device features card; each takes effect at the next
    /// start): its device's (DeviceSettings.peripherals)
    func peripherals(for image: InstalledImage) -> GuestPeripheralSwitches {
        device(for: image).peripherals
    }

    func setPeripherals(_ switches: GuestPeripheralSwitches, for image: InstalledImage) {
        var d = device(for: image)
        d.peripherals = switches
        setDevice(d, for: image)
    }

    /// The keyboard of an instance's guest (by its installed image's
    /// directory name, GuestConfiguration.image): the device's setting, which
    /// the Device features card and the guest screen's settings choose; the
    /// app's default (GuestKeyboardChoice.appDefault, the Android keyboard)
    /// while none was chosen, settings.json keeping none
    func keyboard(for instance: String) -> GuestKeyboardChoice {
        settings.keyboard(for: instance) ?? .appDefault
    }

    /// The Device features card's Notifications switch: kept in the
    /// device's switches and applied at once to the device's running
    /// Android (GuestSession.setNotifications); `authorized` is iOS's answer
    /// (the caller asks it when the switch is turned on)
    func setNotifications(_ on: Bool, authorized: Bool, for image: InstalledImage, session: GuestSession) {
        var s = peripherals(for: image)
        s.notifications = on
        setPeripherals(s, for: image)
        if session.configuration?.image == image.dir.lastPathComponent {
            session.setNotifications(on, authorized: authorized)
        }
    }

    /// A choice of the instance's keyboard: kept in its device's settings,
    /// and the running guest of that instance gets it at once
    func setKeyboard(_ choice: GuestKeyboardChoice, for instance: String, session: GuestSession) {
        var d = settings.device(instance)
        d.keyboard = choice
        settings.devices[instance] = d
        if session.configuration?.image == instance { session.setKeyboard(choice) }
    }

    /// Where an instance's guest's outgoing calls go (by its installed
    /// image's directory name): the device's choice (the Device features
    /// card's Calls row and the guest screen's settings), simulated while
    /// none was made
    func outgoingCalls(for instance: String) -> GuestOutgoingCalls {
        settings.device(instance).outgoingCalls ?? .appDefault
    }

    /// A choice of the instance's outgoing calls: kept in its device's
    /// settings, and the running guest of that instance gets it at once
    func setOutgoingCalls(_ choice: GuestOutgoingCalls, for instance: String, session: GuestSession) {
        var d = settings.device(instance)
        d.outgoingCalls = choice
        settings.devices[instance] = d
        if session.configuration?.image == instance { session.setOutgoingCalls(choice) }
    }

    func selectVMImage(_ image: InstalledImage) {
        settings.vmImage = image.dir.lastPathComponent
        if bootPlanImage != image.id {
            bootPlanImage = image.id
            bootPlan = preparing.contains(image.id) ? .preparing(0) : .none
            bootPlanReason = nil
        }
    }

    /// A failure's words in English, for the session log: the images
    /// library's own, boot.json's format, else the error's domain, code,
    /// file and debug description (its localizedDescription is in the
    /// user's language)
    nonisolated static func englishReason(_ error: Error) -> String {
        if let e = error as? ImagesError { return e.message }
        if let e = error as? BootPlan.FormatError {
            return "boot.json format \(e.format) is not supported (expected \(BootPlan.supportedFormat))"  // i18n-verbatim: the session log
        }
        let e = error as NSError
        var words = "\(e.domain) error \(e.code)"  // i18n-verbatim: the session log
        if let path = e.userInfo[NSFilePathErrorKey] as? String { words += " (\(path))" }
        if let debug = e.userInfo[NSDebugDescriptionErrorKey] as? String, !debug.isEmpty { words += ": " + debug }
        return words
    }

    /// Writes the boot inputs of the image's instance (images `prepare`) and
    /// reads back boot.json. One prepare per instance at a time: a call for
    /// an instance that is being prepared only shows that run's progress.
    func prepareBootPlan(for image: InstalledImage, resetData: Bool = false) async {
        guard let profiles else {
            let reason = profilesError ?? String(localized: "unknown error", comment: "An error without a reason")
            bootPlan = .failed(String(localized: "No profiles: \(reason)",
                                      comment: "Prepare error; the reason"))
            bootPlanReason = "no profiles: \(profilesReason ?? "unknown error")"  // i18n-verbatim: the session log
            return
        }
        let id = image.id
        bootPlanImage = id
        if preparing.contains(id) {
            // that run's words once it ends, none of an earlier one's
            bootPlanReason = nil
            if case .preparing = bootPlan {} else { bootPlan = .preparing(0) }
            return
        }
        preparing.insert(id)
        defer { preparing.remove(id) }
        bootPlan = .preparing(0)
        bootPlanReason = nil
        let instance = paths.instance(for: image)
        let current = self.settings
        let device = current.device(image.dir.lastPathComponent)
        let settings = current.prepareSettings(resetData: resetData, device: device)
        let result: Result<(BootPlan, URL), Error> = await Task.detached(priority: .userInitiated) {
            do {
                let json = try Images.prepare(installed: image.dir, instance: instance, profiles: profiles,
                                              settings: settings) { _, done, total in
                    let f = total > 0 ? Double(done) / Double(total) : 0
                    Task { @MainActor [weak self] in
                        guard let self, self.bootPlanImage == id, case .preparing = self.bootPlan else { return }
                        self.bootPlan = .preparing(f)
                    }
                    return true
                }
                return .success((try BootPlan.load(json), json))
            } catch {
                return .failure(error)
            }
        }.value
        // a new instance directory gets its device's backup flag
        if FileManager.default.fileExists(atPath: instance.path) {
            try? BackupExclusion.set(instance, excluded: !self.settings.device(instance.lastPathComponent).includeInBackup)
        }
        guard bootPlanImage == id else {
            refreshStorage()
            return
        }
        switch result {
        case .success(let (plan, json)):
            bootPlan = .ready(plan, bootJSON: json)
        case .failure(let error):
            bootPlanReason = Self.englishReason(error)
            bootPlan = .failed(LaunchOptionNotes.failure(error.localizedDescription, settings: current,
                                                         apiMajor: image.apiMajor))
        }
        refreshStorage()
    }
}
