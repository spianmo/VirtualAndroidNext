// SPDX-License-Identifier: GPL-2.0-or-later
//
// Where the app keeps its data, and the user's settings (settings.json in
// the data root, so a different data root starts from defaults).
import Foundation

/// The on-disk layout:
///
///     <root>/                       Application Support/VirtualAndroidNext
///       settings.json               AppSettings
///       images/                     the image store (images/README.md, "Image store"),
///                                   never backed up
///         downloads/                archives being downloaded (*.zip, *.resume)
///       instances/<installed>/      boot inputs of one virtual device (prepare), backed
///                                   up when its device includes it (BackupExclusion)
///     <cache>/                      Caches/VirtualAndroidNext/catalog: index files
///     <logs>/<installed>/           Documents/logs: the guest's logs (console.log,
///                                   logcat.log, runtime.log, kernel.log, session.log),
///                                   never backed up
struct AppPaths: Equatable, Sendable {
    var root: URL
    var cache: URL
    var logs: URL

    var store: URL { root.appendingPathComponent("images", isDirectory: true) }
    var downloads: URL { store.appendingPathComponent("downloads", isDirectory: true) }
    var instances: URL { root.appendingPathComponent("instances", isDirectory: true) }
    var settingsFile: URL { root.appendingPathComponent("settings.json") }

    static func standard() -> AppPaths {
        let fm = FileManager.default
        let support = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        let caches = fm.urls(for: .cachesDirectory, in: .userDomainMask)[0]
        let documents = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        return AppPaths(root: support.appendingPathComponent("VirtualAndroidNext", isDirectory: true),
                        cache: caches.appendingPathComponent("VirtualAndroidNext/catalog", isDirectory: true),
                        logs: documents.appendingPathComponent("logs", isDirectory: true))
    }

    /// Everything below one directory (launch argument -VANDataRoot).
    static func rooted(at root: URL) -> AppPaths {
        AppPaths(root: root, cache: root.appendingPathComponent("cache/catalog", isDirectory: true),
                 logs: root.appendingPathComponent("logs", isDirectory: true))
    }

    /// Creates the directories; the image store and the logs are excluded
    /// from backups, the root is not (an instance its device includes is
    /// backed up: BackupExclusion)
    func create() throws {
        let fm = FileManager.default
        for dir in [root, store, downloads, instances, cache, logs] {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        try BackupExclusion.set(root, excluded: false)
        try BackupExclusion.set(store, excluded: true)
        try BackupExclusion.set(logs, excluded: true)
    }

    /// The instance directory of an installed image.
    func instance(for image: InstalledImage) -> URL {
        instances.appendingPathComponent(image.dir.lastPathComponent, isDirectory: true)
    }

    /// The guest's log directory of an installed image.
    func logs(for image: InstalledImage) -> URL {
        logs.appendingPathComponent(image.dir.lastPathComponent, isDirectory: true)
    }
}

/// The repository the catalog and the archives come from. A mirror has the
/// layout of Google's repository.
enum RepositoryChoice: String, Codable, CaseIterable, Identifiable, Sendable {
    case google
    case tencent
    case custom

    var id: String { rawValue }

    var title: String {
        switch self {
        case .google: return String(localized: "Google (dl.google.com)", comment: "Repository choice")
        case .tencent: return String(localized: "Tencent Cloud mirror", comment: "Repository choice")
        case .custom: return String(localized: "Custom mirror", comment: "Repository choice")
        }
    }
}

struct RepositorySetting: Codable, Equatable, Sendable {
    static let googleBase = "https://dl.google.com/android/repository/"
    static let tencentBase = "https://mirrors.cloud.tencent.com/AndroidSDK/"

    var choice: RepositoryChoice = .google
    var customURL = ""

    /// The base URL with a trailing slash; nil for an unusable custom URL.
    var baseURL: URL? {
        switch choice {
        case .google: return URL(string: Self.googleBase)
        case .tencent: return URL(string: Self.tencentBase)
        case .custom: return Self.normalized(customURL)
        }
    }

    /// https or file URLs (App Transport Security refuses plain http); a
    /// trailing slash is added.
    static func normalized(_ text: String) -> URL? {
        var s = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !s.isEmpty else { return nil }
        if !s.hasSuffix("/") {
            s += "/"
        }
        guard let url = URL(string: s), let scheme = url.scheme?.lowercased(),
              ["https", "file"].contains(scheme) else {
            return nil
        }
        if scheme != "file" && (url.host ?? "").isEmpty {
            return nil
        }
        return url
    }
}

/// A display size the guest is told about (skin and density), as the host
/// renderer will report it.
struct DisplayChoice: Equatable, Sendable, Identifiable {
    /// "WxH", the prepare option `skin`.
    var skin: String
    /// dpi, the prepare option `lcd_density`.
    var density: UInt32
    var note: String

    var id: String { skin }

    var title: String {
        let size = skin.replacingOccurrences(of: "x", with: " × ")
        return note.isEmpty ? "\(size) · \(density) dpi" : "\(size) · \(density) dpi (\(note))"
    }
}

struct AppSettings: Codable, Equatable, Sendable {
    var repository = RepositorySetting()
    /// Guest RAM of a device without settings of its own (`devices`): the
    /// RAM setting of settings.json before devices had their own; 0: the
    /// profile's default.
    var ramMiB: UInt32 = 0
    /// userdata size; 0: the profile's default.
    var userdataMiB: UInt64 = 0
    /// Launch option: the display size, one of displayChoices.
    var skin = AppSettings.defaultSkin
    /// Launch option: false sets `no_boot_animation`.
    var bootAnimation = true
    /// Bring-up option: SELinux permissive; false keeps the profile's mode
    /// (enforcing, except the API 28 and 29 profiles).
    var selinuxPermissive = false
    /// Bring-up option: ro.hw_timeout_multiplier through the debug ramdisk
    /// (API 32 and later); 0: off.
    var hwTimeoutMultiplier: UInt32 = 0
    /// The catalog image selected in the library (package path).
    var selectedPath: String?
    /// The installed image the VM screen shows (directory name in the store).
    var vmImage: String?
    var filters = CatalogFilters()
    /// Each device's own settings, by instance directory name (the
    /// installed image's directory name)
    var devices: [String: DeviceSettings] = [:]

    static let ramChoices: [UInt32] = [0, 2048, 3072, 4096, 6144, 8192]
    static let userdataChoices: [UInt64] = [0, 2048, 4096, 6144, 8192, 16384]
    /// 720x1280 keeps frames small for the interpreter; 1080x2340 at 440 dpi
    /// is the stock emulator's.
    static let displayChoices: [DisplayChoice] = [
        DisplayChoice(skin: "720x1280", density: 320, note: String(localized: "interpreter default")),
        DisplayChoice(skin: "1080x1920", density: 420, note: ""),
        DisplayChoice(skin: "1080x2340", density: 440, note: String(localized: "stock emulator")),
    ]
    static let defaultSkin = "720x1280"
    static let hwTimeoutMultiplierChoices: [UInt32] = [0, 2, 5, 10, 20, 50]

    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        repository = try c.decodeIfPresent(RepositorySetting.self, forKey: .repository) ?? RepositorySetting()
        // A launch option of the wrong type, or outside the choices (an
        // edited file), falls back to its default alone; the other settings
        // are kept.
        ramMiB = (try? c.decodeIfPresent(UInt32.self, forKey: .ramMiB)) ?? 0
        userdataMiB = (try? c.decodeIfPresent(UInt64.self, forKey: .userdataMiB)) ?? 0
        let skin = (try? c.decodeIfPresent(String.self, forKey: .skin)) ?? Self.defaultSkin
        self.skin = Self.displayChoices.contains { $0.skin == skin } ? skin : Self.defaultSkin
        bootAnimation = (try? c.decodeIfPresent(Bool.self, forKey: .bootAnimation)) ?? true
        selinuxPermissive = (try? c.decodeIfPresent(Bool.self, forKey: .selinuxPermissive)) ?? false
        let multiplier = (try? c.decodeIfPresent(UInt32.self, forKey: .hwTimeoutMultiplier)) ?? 0
        hwTimeoutMultiplier = Self.hwTimeoutMultiplierChoices.contains(multiplier) ? multiplier : 0
        selectedPath = try c.decodeIfPresent(String.self, forKey: .selectedPath)
        vmImage = try c.decodeIfPresent(String.self, forKey: .vmImage)
        devices = (try? c.decodeIfPresent([String: DeviceSettings].self, forKey: .devices)) ?? [:]
        filters = try c.decodeIfPresent(CatalogFilters.self, forKey: .filters) ?? CatalogFilters()
    }

    /// The display choice of `skin`.
    var display: DisplayChoice {
        Self.displayChoices.first { $0.skin == skin } ?? Self.displayChoices[0]
    }

    /// The options of the next `prepare` (images/README.md, "Launch options").
    /// The RAM is `device`'s (else `ramMiB`).
    func prepareSettings(resetData: Bool = false, device: DeviceSettings? = nil) -> Images.PrepareSettings {
        var p = Images.PrepareSettings()
        p.ramMiB = device?.ramMiB ?? ramMiB
        p.userdataMiB = userdataMiB
        p.skin = display.skin
        p.lcdDensity = display.density
        p.noBootAnimation = !bootAnimation
        p.selinux = selinuxPermissive ? "permissive" : nil
        p.hwTimeoutMultiplier = hwTimeoutMultiplier
        p.resetData = resetData
        return p
    }

    /// Defaults when the file is missing or unreadable.
    static func load(from url: URL) -> AppSettings {
        guard let data = try? Data(contentsOf: url),
              let s = try? JSONDecoder().decode(AppSettings.self, from: data) else {
            return AppSettings()
        }
        return s
    }

    func save(to url: URL) throws {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try enc.encode(self).write(to: url, options: .atomic)
    }

    /// The settings of the device of an instance directory name: its own,
    /// else the defaults with the RAM of `ramMiB`
    func device(_ name: String) -> DeviceSettings {
        devices[name] ?? DeviceSettings(ramMiB: ramMiB)
    }
}

/// One virtual device's own settings (the System sheet and the Backup card
/// of the Device tab), kept per instance in `AppSettings.devices`; a value
/// missing from settings.json, or of the wrong type, is its default.
struct DeviceSettings: Codable, Equatable, Sendable {
    /// vCPUs offered to the kernel; 0: the runtime's default
    /// (DeviceResources.defaultVcpus)
    var vcpus: UInt32 = 0
    /// Guest RAM; 0: the profile's default
    var ramMiB: UInt32 = 0
    /// The instance directory is in the iCloud and computer backups of the
    /// host device (BackupExclusion); the image store never is
    var includeInBackup = false

    init(vcpus: UInt32 = 0, ramMiB: UInt32 = 0, includeInBackup: Bool = false) {
        self.vcpus = vcpus
        self.ramMiB = ramMiB
        self.includeInBackup = includeInBackup
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        vcpus = (try? c.decodeIfPresent(UInt32.self, forKey: .vcpus)) ?? 0
        ramMiB = (try? c.decodeIfPresent(UInt32.self, forKey: .ramMiB)) ?? 0
        includeInBackup = (try? c.decodeIfPresent(Bool.self, forKey: .includeInBackup)) ?? false
    }
}

/// What the Device screen adds to the launch options for one image: an
/// option the image does not honour, or one prepare refuses.
enum LaunchOptionNotes {
    /// Primary tags of the user builds among the supported images (the Play
    /// Store images): their init enforces SELinux whatever
    /// androidboot.selinux says; only userdebug images honour `permissive`.
    static let userBuildTags: Set<String> = ["google_apis_playstore"]
    /// The first API level whose profile has a debug ramdisk (images/README.md,
    /// "Per API level"); prepare refuses `hw_timeout_multiplier` below it.
    static let debugRamdiskAPI = 32

    /// A note to boot.json's `selinux` (the mode as delivered) when the
    /// image runs in another mode; nil when it runs in the delivered one.
    static func selinux(delivered: String, imageTag: String) -> String? {
        guard delivered == "permissive", userBuildTags.contains(imageTag) else { return nil }
        return String(localized: """
            Delivered, not honoured: a Play Store image is a user build, whose init ignores \
            androidboot.selinux and enforces.
            """, comment: "Boot plan note")
    }

    /// Why prepare refuses these settings for an image of API `apiMajor`,
    /// naming the setting to change; nil when nothing the app knows of
    /// stands in the way.
    static func conflict(_ settings: AppSettings, apiMajor: Int) -> String? {
        guard settings.hwTimeoutMultiplier > 0, apiMajor < debugRamdiskAPI else { return nil }
        return String(localized: """
            The timeout multiplier needs API \(debugRamdiskAPI) or later: turn off Timeout multiplier \
            in Settings (Bring-up options) to prepare this image.
            """, comment: "Launch option conflict; the API level")
    }

    /// The text of a failed prepare: the library's message, then the
    /// setting to change when the settings conflict with the image.
    static func failure(_ message: String, settings: AppSettings, apiMajor: Int) -> String {
        guard let hint = conflict(settings, apiMajor: apiMajor) else { return message }
        return message + "\n" + hint
    }
}

/// Launch arguments of Debug builds (the argument domain of UserDefaults),
/// for the UI tests and unattended runs; Release builds ignore them:
///   -VANDataRoot <path>        keep all data below <path>, a fresh state; a
///                              relative path is below the app's temporary
///                              directory
///   -VANRepositoryURL <url>    repository base for this run (https or file;
///                              a relative path is a directory below the
///                              app's temporary directory)
///   -VANAutoStart YES          boot the Device tab's image at launch
///   -VANVcpus N                vCPUs offered to the kernel (0: the runtime's default)
///   -VANAdbPort N              the guest's adb forward on 127.0.0.1:N (0: a free port)
///   -VANReadbackPeriod S       the screen read back into <logs>/screen.png every S s
///   -VANResetData YES          the auto start resets userdata, cache and metadata first
struct LaunchOptions: Equatable, Sendable {
    var dataRoot: URL?
    var repositoryOverride: URL?
    var autoStart = false
    var vcpus: UInt64 = 0
    var adbPort: UInt32 = 0
    var readbackPeriod: Double = 0
    var resetData = false

    init(dataRoot: URL? = nil, repositoryOverride: URL? = nil) {
        self.dataRoot = dataRoot
        self.repositoryOverride = repositoryOverride
    }

    static func fromArguments(_ defaults: UserDefaults = .standard) -> LaunchOptions {
#if DEBUG
        var o = LaunchOptions()
        if let root = defaults.string(forKey: "VANDataRoot"), !root.isEmpty {
            o.dataRoot = root.hasPrefix("/")
                ? URL(fileURLWithPath: root, isDirectory: true)
                : FileManager.default.temporaryDirectory.appendingPathComponent(root, isDirectory: true)
        }
        if let repo = defaults.string(forKey: "VANRepositoryURL") {
            o.repositoryOverride = repositoryOverride(repo)
        }
        o.autoStart = defaults.bool(forKey: "VANAutoStart")
        o.vcpus = UInt64(min(max(defaults.integer(forKey: "VANVcpus"), 0), 64))
        o.adbPort = UInt32(min(max(defaults.integer(forKey: "VANAdbPort"), 0), 65535))
        o.readbackPeriod = max(defaults.double(forKey: "VANReadbackPeriod"), 0)
        o.resetData = defaults.bool(forKey: "VANResetData")
        return o
#else
        return LaunchOptions()
#endif
    }

    /// -VANRepositoryURL's value: a URL (https or file), or a relative path,
    /// a directory below the app's temporary directory (a repository a
    /// script put into the app's container: on an iPhone the app cannot
    /// read the UI-test runner's bundle)
    static func repositoryOverride(_ value: String,
                                   temporary: URL = FileManager.default.temporaryDirectory) -> URL? {
        let v = value.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !v.isEmpty, !v.contains("://"), !v.hasPrefix("/") else { return RepositorySetting.normalized(v) }
        return temporary.appendingPathComponent(v, isDirectory: true)
    }
}

/// Sizes as the user's locale writes them
enum ByteFormat {
    /// A file size (decimal units, as Files and Settings show them)
    static func string(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes), countStyle: .file)
    }

    /// Guest RAM and disk sizes in binary units: "4 GiB", "1536 MiB"
    static func mib(_ mib: UInt64) -> String {
        mib % 1024 == 0 ? binary(Double(mib / 1024), .gibibytes) : binary(Double(mib), .mebibytes)
    }

    /// Bytes in binary units, MiB below 1 GiB, else GiB with at most one
    /// decimal: "357 MiB", "5.8 GiB"
    static func binaryBytes(_ bytes: UInt64) -> String {
        let mib = Double(bytes) / 1_048_576
        return mib < 1024 ? binary(mib.rounded(), .mebibytes) : binary(mib / 1024, .gibibytes)
    }

    private static func binary(_ value: Double, _ unit: UnitInformationStorage) -> String {
        Measurement(value: value, unit: unit).formatted(
            .measurement(width: .abbreviated, usage: .asProvided,
                         numberFormatStyle: .number.grouping(.never).precision(.fractionLength(0...1))))
    }
}
