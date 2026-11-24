// SPDX-License-Identifier: GPL-2.0-or-later
//
// The application state the screens observe: catalog, selection, filters,
// installed images, storage, settings and the prepared boot plan. Long work
// (fetching, installing, preparing, measuring) runs off the main actor; a
// result that a newer request superseded is dropped.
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
    let profilesError: String?
    let launchOptions: LaunchOptions
    let downloads: DownloadManager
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
         defaultSkin: String = AppSettings.defaultSkin) {
        self.paths = paths
        self.launchOptions = launchOptions
        var profiles: ProfileSet?
        var profilesError: String?
        if let dir = profilesDirectory {
            do {
                profiles = try ProfileSet(directory: dir)
            } catch {
                profilesError = error.localizedDescription
            }
        } else {
            profilesError = "the app bundle has no profiles directory"
        }
        self.profiles = profiles
        self.profilesError = profilesError
        var createError: String?
        do {
            try paths.create()
        } catch {
            createError = "Cannot create the data directory: \(error.localizedDescription)"
        }
        var loaded = AppSettings.load(from: paths.settingsFile, defaultSkin: defaultSkin)
        if launchOptions.forgetKeyboards, !loaded.keyboards.isEmpty {
            // every instance's keyboard never chosen again (-VANForgetKeyboards)
            loaded.keyboards = [:]
            try? loaded.save(to: paths.settingsFile)
        }
        settings = loaded
        catalogService = CatalogService(cacheDir: paths.cache, profiles: profiles)
        downloads = DownloadManager(paths: paths, profiles: profiles)
        alert = createError
        downloads.onInstalled = { [weak self] _ in
            self?.refreshInstalled()
        }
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

    /// First appearance: clean up, restore downloads, list the store, fetch
    /// the catalog.
    func start() async {
        guard !started else { return }
        started = true
        _ = try? ImageStore.cleanPartials(store: paths.store)
        refreshInstalled()
        let installedIDs = Set(installed.map(\.catalogID))
        downloads.restore(isInstalled: { installedIDs.contains($0.id) })
        refreshStorage()
        await refreshCatalog()
    }

    // MARK: Catalog

    /// The repository for this run: the launch override, else the setting.
    var repositoryBase: URL? {
        launchOptions.repositoryOverride ?? settings.repository.baseURL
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
            catalogState = .failed("The custom mirror URL is not valid.")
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
            alert = "Cannot clear the cache: \(error.localizedDescription)"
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
            alert = "The catalog is not loaded."
            return
        }
        let sha = Images.sha1Hex(licenseText)
        do {
            try ImageStore.recordLicense(store: paths.store, licenseID: image.licenseID, textSHA1: sha)
        } catch {
            alert = "Cannot record the licence acceptance: \(error.localizedDescription)"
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
            alert = "Cannot read the image store: \(error.localizedDescription)"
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

    /// Deletes an installed image and the virtual device made from it.
    func delete(_ image: InstalledImage) {
        do {
            try ImageStore.remove(store: paths.store, dir: image.dir)
            try? FileManager.default.removeItem(at: paths.instance(for: image))
        } catch {
            alert = "Cannot delete \(image.storeID): \(error.localizedDescription)"
        }
        if settings.vmImage == image.dir.lastPathComponent {
            settings.vmImage = nil
        }
        settings.peripherals.removeValue(forKey: image.dir.lastPathComponent)
        settings.keyboards.removeValue(forKey: image.dir.lastPathComponent)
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

    /// The host's peripherals the image's instance may offer its guest (the
    /// Device tab's switches; each takes effect at the next start)
    func peripherals(for image: InstalledImage) -> GuestPeripheralSwitches {
        settings.peripherals(for: image.dir.lastPathComponent)
    }

    func setPeripherals(_ switches: GuestPeripheralSwitches, for image: InstalledImage) {
        settings.peripherals[image.dir.lastPathComponent] = switches == GuestPeripheralSwitches() ? nil : switches
    }

    /// The keyboard of an instance's guest (by its installed image's
    /// directory name, GuestConfiguration.image): the Device tab's choice and
    /// the guest screen's settings; nil while none was chosen
    func keyboard(for instance: String) -> GuestKeyboardChoice? {
        settings.keyboard(for: instance)
    }

    /// A choice of the instance's keyboard: kept, and the running guest of
    /// that instance gets it at once
    func setKeyboard(_ choice: GuestKeyboardChoice, for instance: String, session: GuestSession) {
        settings.keyboards[instance] = choice
        if session.configuration?.image == instance { session.setKeyboard(choice) }
    }

    func selectVMImage(_ image: InstalledImage) {
        settings.vmImage = image.dir.lastPathComponent
        if bootPlanImage != image.id {
            bootPlanImage = image.id
            bootPlan = preparing.contains(image.id) ? .preparing(0) : .none
        }
    }

    /// Writes the boot inputs of the image's instance (images `prepare`) and
    /// reads back boot.json. One prepare per instance at a time: a call for
    /// an instance that is being prepared only shows that run's progress.
    func prepareBootPlan(for image: InstalledImage, resetData: Bool = false) async {
        guard let profiles else {
            bootPlan = .failed("No profiles: \(profilesError ?? "unknown error")")
            return
        }
        let id = image.id
        bootPlanImage = id
        if preparing.contains(id) {
            if case .preparing = bootPlan {} else { bootPlan = .preparing(0) }
            return
        }
        preparing.insert(id)
        defer { preparing.remove(id) }
        bootPlan = .preparing(0)
        let instance = paths.instance(for: image)
        let current = self.settings
        let settings = current.prepareSettings(resetData: resetData)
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
        guard bootPlanImage == id else { return }
        switch result {
        case .success(let (plan, json)):
            bootPlan = .ready(plan, bootJSON: json)
        case .failure(let error):
            bootPlan = .failed(LaunchOptionNotes.failure(error.localizedDescription, settings: current,
                                                         apiMajor: image.apiMajor))
        }
        refreshStorage()
    }
}
