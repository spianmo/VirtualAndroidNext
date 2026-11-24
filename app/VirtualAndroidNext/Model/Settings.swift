// SPDX-License-Identifier: GPL-2.0-or-later
//
// Where the app keeps its data, and the user's settings (settings.json in
// the data root, so a different data root starts from defaults).
import Foundation

/// The on-disk layout:
///
///     <root>/                       Application Support/VirtualAndroidNext (not backed up)
///       settings.json               AppSettings
///       images/                     the image store (images/README.md, "Image store")
///         downloads/                archives being downloaded (*.zip, *.resume)
///       instances/<installed>/      boot inputs of one virtual device (prepare)
///     <cache>/                      Caches/VirtualAndroidNext/catalog: index files
///     <logs>/<installed>/           Documents/logs: the guest's logs (console.log,
///                                   logcat.log, runtime.log, kernel.log, session.log)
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

    func create() throws {
        let fm = FileManager.default
        for dir in [root, store, downloads, instances, cache, logs] {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        var values = URLResourceValues()
        values.isExcludedFromBackup = true
        var r = root
        try r.setResourceValues(values)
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
        case .google: return "Google (dl.google.com)"
        case .tencent: return "Tencent Cloud mirror"
        case .custom: return "Custom mirror"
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

    /// "W × H · D dpi"
    var size: String {
        "\(skin.replacingOccurrences(of: "x", with: " × ")) · \(density) dpi"
    }

    var title: String {
        note.isEmpty ? size : "\(size) (\(note))"
    }
}

/// The screen a "Fit this screen" display is made for: the device's width
/// in pixels and the guest screen's safe area (the status bar hidden), both
/// in portrait, the guest screen's only orientation (UI/GuestOrientation.swift)
struct ScreenMetrics: Codable, Equatable, Sendable {
    /// The screen's portrait width in pixels
    var pixelWidth: Int
    /// The portrait safe area in points
    var safeWidth: Double
    var safeHeight: Double

    /// Android's standard densities (DisplayMetrics' DENSITY_*), the ones a
    /// fitted display picks from
    static let densities: [UInt32] = [120, 160, 213, 240, 280, 320, 360, 400, 420, 440, 480, 560, 640]
    /// The widest fitted display: frames at most as wide as the stock
    /// emulator's
    static let maxWidth = 1080

    /// The display that fills the safe area: as wide as the screen in pixels
    /// (at most 1080, rounded down to a multiple of 8), as high as the safe
    /// area's aspect makes it (rounded to a multiple of 8); its density the
    /// standard one nearest to the density that gives Android as many dp
    /// across as the safe area has points (the guest's controls as large as
    /// iOS's). nil for an unusable size.
    var fit: DisplayChoice? {
        guard pixelWidth >= 320, safeWidth.isFinite, safeHeight.isFinite, safeWidth >= 100, safeHeight >= 100
        else { return nil }
        let width = min(pixelWidth, Self.maxWidth) / 8 * 8
        let height = Int((Double(width) * safeHeight / safeWidth / 8).rounded()) * 8
        let ideal = Double(width) * 160 / safeWidth
        let density = Self.densities.min { abs(Double($0) - ideal) < abs(Double($1) - ideal) } ?? 320
        return DisplayChoice(skin: "\(width)x\(height)", density: density, note: AppSettings.fitNote)
    }

    /// The metrics of a portrait window: its size and safe-area insets in
    /// points, the screen's portrait width in pixels. Where the screen has
    /// no sensor housing, a window that shows the status bar has a top
    /// inset of the status bar alone (at most 24 points), which the guest
    /// screen, the status bar hidden, does not have. nil for a landscape
    /// window.
    static func portrait(width: Double, height: Double, insets: (top: Double, left: Double, bottom: Double, right: Double),
                         pixelWidth: Int, statusBarShown: Bool) -> ScreenMetrics? {
        guard height >= width, width > 0 else { return nil }
        let top = statusBarShown && insets.top <= 24 ? 0 : insets.top
        return ScreenMetrics(pixelWidth: pixelWidth, safeWidth: width - insets.left - insets.right,
                             safeHeight: height - top - insets.bottom)
    }
}

struct AppSettings: Codable, Equatable, Sendable {
    var repository = RepositorySetting()
    /// Guest RAM; 0: the profile's default.
    var ramMiB: UInt32 = 0
    /// userdata size; 0: the profile's default.
    var userdataMiB: UInt64 = 0
    /// Launch option: the display size, a skin of displayChoices or fitSkin.
    var skin = AppSettings.defaultSkin
    /// The user chose the display (`chosenSkin`): the stored skin is kept as
    /// it is. Settings without it whose skin is the old default (720x1280)
    /// get the platform's default (`load(from:defaultSkin:)`) instead.
    var displayChosen = false
    /// The guest screen's portrait metrics as the app measured them, which
    /// fitSkin is resolved with
    var screen: ScreenMetrics?
    /// The guest screen's control panel: its centre in the height it may
    /// take, 0 at the top, 1 at the bottom
    var panelPosition = 0.5
    /// The guest screen's statistics overlay is shown
    var statsOverlay = false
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
    /// The host's peripherals each instance may offer its guest (by the
    /// installed image's directory name; missing: all on)
    var peripherals: [String: GuestPeripheralSwitches] = [:]
    /// The keyboard each instance's guest gets (by the installed image's
    /// directory name; missing: never chosen, the iOS keyboard with the
    /// guest's setting left as it is)
    var keyboards: [String: GuestKeyboardChoice] = [:]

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
    /// The display that fills the guest screen (ScreenMetrics.fit); the
    /// default on an iPhone
    static let fitSkin = "fit"
    static let fitNote = String(localized: "fit this screen")
    /// Every display the settings offer: the fitted one, then the fixed ones
    static let displaySkins = [fitSkin] + displayChoices.map(\.skin)
    /// The decoder's display for settings without a chosen one (a String
    /// in JSONDecoder.userInfo; load(from:defaultSkin:))
    static let defaultSkinKey = CodingUserInfoKey(rawValue: "VANDefaultSkin")!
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
        // an explicit display is kept; the old default unless chosen, and
        // one outside the choices, get the platform's default
        let fallback = decoder.userInfo[Self.defaultSkinKey] as? String ?? Self.defaultSkin
        displayChosen = (try? c.decodeIfPresent(Bool.self, forKey: .displayChosen)) ?? false
        if let skin = try? c.decodeIfPresent(String.self, forKey: .skin), Self.displaySkins.contains(skin),
           displayChosen || skin != Self.defaultSkin {
            self.skin = skin
        } else {
            skin = Self.displaySkins.contains(fallback) ? fallback : Self.defaultSkin
        }
        screen = try? c.decodeIfPresent(ScreenMetrics.self, forKey: .screen)
        let position = (try? c.decodeIfPresent(Double.self, forKey: .panelPosition)) ?? 0.5
        panelPosition = position.isFinite ? min(max(position, 0), 1) : 0.5
        statsOverlay = (try? c.decodeIfPresent(Bool.self, forKey: .statsOverlay)) ?? false
        bootAnimation = (try? c.decodeIfPresent(Bool.self, forKey: .bootAnimation)) ?? true
        selinuxPermissive = (try? c.decodeIfPresent(Bool.self, forKey: .selinuxPermissive)) ?? false
        let multiplier = (try? c.decodeIfPresent(UInt32.self, forKey: .hwTimeoutMultiplier)) ?? 0
        hwTimeoutMultiplier = Self.hwTimeoutMultiplierChoices.contains(multiplier) ? multiplier : 0
        selectedPath = try c.decodeIfPresent(String.self, forKey: .selectedPath)
        vmImage = try c.decodeIfPresent(String.self, forKey: .vmImage)
        filters = try c.decodeIfPresent(CatalogFilters.self, forKey: .filters) ?? CatalogFilters()
        peripherals = (try? c.decodeIfPresent([String: GuestPeripheralSwitches].self, forKey: .peripherals)) ?? [:]
        // an unknown keyboard (an edited file) drops that entry alone
        let keyboards = (try? c.decodeIfPresent([String: String].self, forKey: .keyboards)) ?? [:]
        self.keyboards = keyboards.compactMapValues(GuestKeyboardChoice.init(rawValue:))
    }

    /// The switches of an instance (by its installed image's directory name)
    func peripherals(for instance: String) -> GuestPeripheralSwitches {
        peripherals[instance] ?? GuestPeripheralSwitches()
    }

    /// The keyboard chosen for an instance (by its installed image's
    /// directory name); nil when none was
    func keyboard(for instance: String) -> GuestKeyboardChoice? {
        keyboards[instance]
    }

    /// The display choice of `skin`, fitSkin resolved with `screen`.
    var display: DisplayChoice { choice(for: skin) }

    /// The display of a skin of displaySkins: fitSkin the one that fills
    /// `screen` (720 x 1280 at 320 dpi until the screen was measured)
    func choice(for skin: String) -> DisplayChoice {
        if skin == Self.fitSkin {
            return screen?.fit ?? DisplayChoice(skin: Self.defaultSkin, density: 320, note: Self.fitNote)
        }
        return Self.displayChoices.first { $0.skin == skin } ?? Self.displayChoices[0]
    }

    /// The display the user picks (the settings' pickers): kept from then on
    var chosenSkin: String {
        get { skin }
        set {
            skin = newValue
            displayChosen = true
        }
    }

    /// The options of the next `prepare` (images/README.md, "Launch options"),
    /// with the device's time zone as the guest's
    func prepareSettings(resetData: Bool = false, timeZone: TimeZone = .current) -> Images.PrepareSettings {
        var p = Images.PrepareSettings()
        p.timezone = timeZone.identifier
        p.ramMiB = ramMiB
        p.userdataMiB = userdataMiB
        p.skin = display.skin
        p.lcdDensity = display.density
        p.noBootAnimation = !bootAnimation
        p.selinux = selinuxPermissive ? "permissive" : nil
        p.hwTimeoutMultiplier = hwTimeoutMultiplier
        p.resetData = resetData
        return p
    }

    /// Defaults when the file is missing or unreadable; `defaultSkin` is the
    /// display of settings without a chosen one (fitSkin on an iPhone).
    static func load(from url: URL, defaultSkin: String = AppSettings.defaultSkin) -> AppSettings {
        let decoder = JSONDecoder()
        decoder.userInfo[defaultSkinKey] = defaultSkin
        guard let data = try? Data(contentsOf: url), let s = try? decoder.decode(AppSettings.self, from: data) else {
            var s = AppSettings()
            if displaySkins.contains(defaultSkin) { s.skin = defaultSkin }
            return s
        }
        return s
    }

    func save(to url: URL) throws {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try enc.encode(self).write(to: url, options: .atomic)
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
        return "Delivered, not honoured: a Play Store image is a user build, whose init ignores "
            + "androidboot.selinux and enforces."
    }

    /// Why prepare refuses these settings for an image of API `apiMajor`,
    /// naming the setting to change; nil when nothing the app knows of
    /// stands in the way.
    static func conflict(_ settings: AppSettings, apiMajor: Int) -> String? {
        guard settings.hwTimeoutMultiplier > 0, apiMajor < debugRamdiskAPI else { return nil }
        return "The timeout multiplier needs API \(debugRamdiskAPI) or later: turn off Timeout multiplier "
            + "in Settings (Bring-up options) to prepare this image."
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
///   -VANPanelIdleSeconds S     the guest screen's panel collapses after S s without a
///                              touch on it (0: never by itself; default 4)
///   -VANForgetKeyboards YES    every instance's keyboard choice dropped at launch
///                              (never chosen again; settings.json saved)
struct LaunchOptions: Equatable, Sendable {
    var dataRoot: URL?
    var repositoryOverride: URL?
    var autoStart = false
    var vcpus: UInt64 = 0
    var adbPort: UInt32 = 0
    var readbackPeriod: Double = 0
    var resetData = false
    /// nil: the panel's default
    var panelIdleSeconds: Double?
    var forgetKeyboards = false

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
        if defaults.object(forKey: "VANPanelIdleSeconds") != nil {
            o.panelIdleSeconds = min(max(defaults.double(forKey: "VANPanelIdleSeconds"), 0), 3600)
        }
        o.resetData = defaults.bool(forKey: "VANResetData")
        o.forgetKeyboards = defaults.bool(forKey: "VANForgetKeyboards")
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

enum ByteFormat {
    static func string(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes), countStyle: .file)
    }

    static func mib(_ mib: UInt64) -> String {
        mib % 1024 == 0 ? "\(mib / 1024) GB" : "\(mib) MB"
    }
}
