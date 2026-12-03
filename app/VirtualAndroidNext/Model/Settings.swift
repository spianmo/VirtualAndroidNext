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

    /// "W × H · D dpi"
    var size: String {
        "\(skin.replacingOccurrences(of: "x", with: " × ")) · \(density) dpi"
    }

    var title: String {
        note.isEmpty ? size : "\(size) (\(note))"
    }
}

/// The screen a "Fit this screen" display is made for, in portrait (the
/// guest screen's only orientation, UI/GuestOrientation.swift): the screen's
/// width in pixels, the window's size and its safe-area insets in points
/// (the sensor housing at the top, the home indicator at the bottom) as the
/// guest screen, the status bar hidden, has them
struct ScreenMetrics: Codable, Equatable, Sendable {
    /// The screen's portrait width in pixels
    var pixelWidth: Int
    /// The portrait window in points (an iPhone's whole screen)
    var width: Double
    var height: Double
    /// The window's safe-area insets in points
    var top: Double = 0
    var left: Double = 0
    var bottom: Double = 0
    var right: Double = 0

    init(pixelWidth: Int, width: Double, height: Double, top: Double = 0, left: Double = 0, bottom: Double = 0,
         right: Double = 0) {
        self.pixelWidth = pixelWidth
        self.width = width
        self.height = height
        self.top = top
        self.left = left
        self.bottom = bottom
        self.right = right
    }

    private enum CodingKeys: String, CodingKey {
        case pixelWidth, width, height, top, left, bottom, right
        /// the safe area alone, which settings stored before the window
        case safeWidth, safeHeight
    }

    /// Settings that stored the safe area alone (`safeWidth`, `safeHeight`)
    /// read as a window of the safe area's size without insets, the display
    /// they fitted, until the app measures its window again (at launch)
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        pixelWidth = try c.decode(Int.self, forKey: .pixelWidth)
        if let w = try c.decodeIfPresent(Double.self, forKey: .width) {
            width = w
            height = try c.decode(Double.self, forKey: .height)
            top = try c.decodeIfPresent(Double.self, forKey: .top) ?? 0
            left = try c.decodeIfPresent(Double.self, forKey: .left) ?? 0
            bottom = try c.decodeIfPresent(Double.self, forKey: .bottom) ?? 0
            right = try c.decodeIfPresent(Double.self, forKey: .right) ?? 0
        } else {
            width = try c.decode(Double.self, forKey: .safeWidth)
            height = try c.decode(Double.self, forKey: .safeHeight)
        }
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(pixelWidth, forKey: .pixelWidth)
        try c.encode(width, forKey: .width)
        try c.encode(height, forKey: .height)
        try c.encode(top, forKey: .top)
        try c.encode(left, forKey: .left)
        try c.encode(bottom, forKey: .bottom)
        try c.encode(right, forKey: .right)
    }

    /// Android's standard densities (DisplayMetrics' DENSITY_*), the ones a
    /// fitted display picks from
    static let densities: [UInt32] = [120, 160, 213, 240, 280, 320, 360, 400, 420, 440, 480, 560, 640]
    /// The widest fitted display: frames at most as wide as the stock
    /// emulator's
    static let maxWidth = 1080
    /// Points the fitted display, drawn aspect-fit, may fall short of the
    /// window in each direction (less than)
    static let fitSlack = 1.0
    /// The top inset of a screen without a sensor housing: the status bar's
    /// alone, at most this many points (an iPad's, an iPhone with a home
    /// button)
    static let statusBarInset = 24.0

    /// The display that fills the whole window, edge to edge: the widest
    /// width of at most the screen's pixels and 1080, a multiple of 8, whose
    /// height (the multiple of 8 nearest the window's aspect, else the
    /// other neighbour) draws it aspect-fit less than a point short of the
    /// window both ways (where no width does, the one that falls the least
    /// short, the widest of those: aspect-fit, a bar of that much); its
    /// density the standard one nearest to the density that gives Android
    /// as many dp across as the window has points (the guest's controls as
    /// large as iOS's). nil for an unusable size.
    var fit: DisplayChoice? {
        guard pixelWidth >= 320, width.isFinite, height.isFinite, width >= 100, height >= 100 else { return nil }
        var w = min(pixelWidth, Self.maxWidth) / 8 * 8
        var closest: (w: Int, h: Int, slack: Double)?
        while w >= 320 {
            let exact = Double(w) * height / width
            let below = Int(exact / 8) * 8
            let heights = [below, below + 8].filter { $0 > 0 }
                .sorted { abs(Double($0) - exact) < abs(Double($1) - exact) }
            for h in heights {
                let short = slack(width: w, height: h)
                if short < Self.fitSlack { return choice(width: w, height: h) }
                if short < closest?.slack ?? .infinity { closest = (w, h, short) }
            }
            w -= 8
        }
        return closest.map { choice(width: $0.w, height: $0.h) }
    }

    private func choice(width w: Int, height h: Int) -> DisplayChoice {
        let ideal = Double(w) * 160 / width
        let density = Self.densities.min { abs(Double($0) - ideal) < abs(Double($1) - ideal) } ?? 320
        return DisplayChoice(skin: "\(w)x\(h)", density: density, note: AppSettings.fitNote)
    }

    /// Points a display of w x h pixels drawn aspect-fit in the window falls
    /// short of it, the larger of the two directions
    func slack(width w: Int, height h: Int) -> Double {
        guard w > 0, h > 0 else { return .infinity }
        let scale = min(width / Double(w), height / Double(h))
        return max(width - Double(w) * scale, height - Double(h) * scale)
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
        let top = statusBarShown && insets.top <= statusBarInset ? 0 : insets.top
        return ScreenMetrics(pixelWidth: pixelWidth, width: width, height: height, top: top, left: insets.left,
                             bottom: insets.bottom, right: insets.right)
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
    /// Each device's own settings (vCPUs, RAM, backup, host peripherals,
    /// keyboard), by instance directory name (the installed image's
    /// directory name)
    var devices: [String: DeviceSettings] = [:]
    /// Native code (README.md, Native code): on or off and the disk budget,
    /// every device's; off by default
    var nativeCode = GuestNativeCodeChoice()
    /// The keys of settings.json this build does not know, written back as
    /// they were read (SettingsPassthrough.swift)
    var unknown = UnknownKeys()

    /// The keys settings.json has, each a field above (`unknown` holds the
    /// others); encode(to:) writes every one
    enum CodingKeys: String, CodingKey, CaseIterable {
        case repository, ramMiB, userdataMiB, skin, displayChosen, screen, panelPosition, statsOverlay
        case bootAnimation, selinuxPermissive, hwTimeoutMultiplier, selectedPath, vmImage, filters, devices
        case nativeCode
    }

    /// The keys these settings read: their own and the legacy ones they
    /// migrate (which are not written back)
    static let knownKeys = Set(CodingKeys.allCases.map(\.rawValue) + LegacyKeys.allCases.map(\.rawValue))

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
        // entry by entry: an unreadable entry (not an object) is left out
        // alone, that device gets what device(_:) gives one without settings
        devices = (try? c.decodeIfPresent([String: Lenient<DeviceSettings>].self, forKey: .devices))?
            .compactMapValues(\.value) ?? [:]
        filters = try c.decodeIfPresent(CatalogFilters.self, forKey: .filters) ?? CatalogFilters()
        // unreadable: off (its fields fall back alone: GuestNativeCodeChoice)
        nativeCode = (try? c.decodeIfPresent(GuestNativeCodeChoice.self, forKey: .nativeCode)) ?? GuestNativeCodeChoice()
        // The host peripherals' switches of a settings.json from before they
        // joined the device's settings (`peripherals`, by instance): they
        // become the device's, unless its entry has switches of its own; a
        // device without an entry gets one with the shared RAM, as
        // device(_:) gives it.
        let legacy = (try? decoder.container(keyedBy: LegacyKeys.self))
            .flatMap { try? $0.decodeIfPresent([String: Lenient<GuestPeripheralSwitches>].self, forKey: .peripherals) }
            .map { $0.compactMapValues(\.value) } ?? [:]
        if !legacy.isEmpty {
            let named = (try? c.decodeIfPresent([String: SwitchesNamed].self, forKey: .devices)) ?? [:]
            for (name, switches) in legacy where named[name]?.named != true {
                var d = devices[name] ?? DeviceSettings(ramMiB: ramMiB)
                d.peripherals = switches
                devices[name] = d
            }
        }
        // The keyboards of a settings.json from builds whose keyboard was
        // not yet a device setting (`keyboards`, by instance): each becomes
        // the device's, unless its entry has a keyboard of its own; an
        // unknown value is dropped alone.
        let keyboards = (try? decoder.container(keyedBy: LegacyKeys.self))
            .flatMap { try? $0.decodeIfPresent([String: Lenient<GuestKeyboardChoice>].self, forKey: .keyboards) }
            .map { $0.compactMapValues(\.value) } ?? [:]
        for (name, keyboard) in keyboards where devices[name]?.keyboard == nil {
            var d = devices[name] ?? DeviceSettings(ramMiB: ramMiB)
            d.keyboard = keyboard
            devices[name] = d
        }
        unknown = UnknownKeys(from: decoder, known: Self.knownKeys)
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(repository, forKey: .repository)
        try c.encode(ramMiB, forKey: .ramMiB)
        try c.encode(userdataMiB, forKey: .userdataMiB)
        try c.encode(skin, forKey: .skin)
        try c.encode(displayChosen, forKey: .displayChosen)
        try c.encodeIfPresent(screen, forKey: .screen)
        try c.encode(panelPosition, forKey: .panelPosition)
        try c.encode(statsOverlay, forKey: .statsOverlay)
        try c.encode(bootAnimation, forKey: .bootAnimation)
        try c.encode(selinuxPermissive, forKey: .selinuxPermissive)
        try c.encode(hwTimeoutMultiplier, forKey: .hwTimeoutMultiplier)
        try c.encodeIfPresent(selectedPath, forKey: .selectedPath)
        try c.encodeIfPresent(vmImage, forKey: .vmImage)
        try c.encode(filters, forKey: .filters)
        try c.encode(devices, forKey: .devices)
        try c.encode(nativeCode, forKey: .nativeCode)
        try unknown.encode(to: encoder)
    }

    /// Keys settings.json had before; read, never written
    private enum LegacyKeys: String, CodingKey, CaseIterable {
        /// [instance: GuestPeripheralSwitches], now DeviceSettings.peripherals
        case peripherals
        /// [instance: GuestKeyboardChoice], now DeviceSettings.keyboard
        case keyboards
    }

    /// A dictionary entry that may be broken (nil), leaving the others
    private struct Lenient<T: Decodable>: Decodable {
        var value: T?

        init(from decoder: Decoder) throws {
            value = try? T(from: decoder)
        }
    }

    /// Whether a device entry names its peripheral switches
    private struct SwitchesNamed: Decodable {
        var named: Bool

        private enum Keys: String, CodingKey { case peripherals }

        init(from decoder: Decoder) throws {
            named = (try? decoder.container(keyedBy: Keys.self))?.contains(.peripherals) ?? false
        }
    }

    /// The host peripherals' switches of an instance (by its installed
    /// image's directory name)
    func peripherals(for instance: String) -> GuestPeripheralSwitches {
        device(instance).peripherals
    }

    /// The keyboard chosen for an instance (by its installed image's
    /// directory name); nil when none was (AppModel.keyboard(for:) gives
    /// the app's default then)
    func keyboard(for instance: String) -> GuestKeyboardChoice? {
        device(instance).keyboard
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
    /// with the device's time zone as the guest's and the display's cutout
    /// on this screen (GuestCutout). The RAM is `device`'s (else `ramMiB`);
    /// host video decoding is `device`'s switch where `hostDecodes` (this
    /// device decodes in hardware; off without a device), Vulkan `device`'s
    /// switch where `vulkanBundled` (this build embeds MoltenVK).
    func prepareSettings(resetData: Bool = false, device: DeviceSettings? = nil,
                         timeZone: TimeZone = .current,
                         hostDecodes: Bool = HostVideoDecoding.hardware,
                         vulkanBundled: Bool = GuestVulkan.bundled) -> Images.PrepareSettings {
        var p = Images.PrepareSettings()
        p.timezone = timeZone.identifier
        p.ramMiB = device?.ramMiB ?? ramMiB
        p.userdataMiB = userdataMiB
        p.skin = display.skin
        p.lcdDensity = display.density
        p.noBootAnimation = !bootAnimation
        p.selinux = selinuxPermissive ? "permissive" : nil
        p.hwTimeoutMultiplier = hwTimeoutMultiplier
        p.hostCodecs = (device?.hostVideoDecoding ?? false) && hostDecodes
        p.vulkan = (device?.vulkan ?? false) && vulkanBundled
        p.resetData = resetData
        p.props = GuestCutout.props(display, screen: screen)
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

    /// The settings of the device of an instance directory name: its own,
    /// else the defaults with the RAM of `ramMiB`
    func device(_ name: String) -> DeviceSettings {
        devices[name] ?? DeviceSettings(ramMiB: ramMiB)
    }
}

/// One virtual device's own settings (the Device tab: the System sheet,
/// the Device features and Backup cards), kept per instance in
/// `AppSettings.devices`; a value missing from settings.json, or of the
/// wrong type, is its default. Each applies at the device's next start,
/// but the keyboard, which applies at once.
struct DeviceSettings: Codable, Equatable, Sendable {
    /// vCPUs offered to the kernel; 0: the runtime's default
    /// (DeviceResources.defaultVcpus)
    var vcpus: UInt32 = 0
    /// Guest RAM; 0: the profile's default
    var ramMiB: UInt32 = 0
    /// The instance directory is in the iCloud and computer backups of the
    /// host device (BackupExclusion); the image store never is
    var includeInBackup = false
    /// The host's peripherals the device may offer its guest (all on by
    /// default; GuestPeripheralSwitches)
    var peripherals = GuestPeripheralSwitches()
    /// ADB over the network (off by default) and the computers allowed
    /// always (AdbNetworkSettings; the guest screen's settings sheet)
    var adbNetwork = AdbNetworkSettings()
    /// The keyboard the device's guest gets (GuestKeyboardChoice; the
    /// Device features card's Keyboard row and the guest screen's
    /// settings); nil: never chosen, the app's default (the Android
    /// keyboard: GuestKeyboardChoice.appDefault). Written only once chosen.
    var keyboard: GuestKeyboardChoice?
    /// Where the device's guest's outgoing calls go (GuestOutgoingCalls; the
    /// Device features card's Calls row and the guest screen's settings);
    /// nil: never chosen, simulated. Written only once chosen.
    var outgoingCalls: GuestOutgoingCalls?
    /// The guest's video decoders on this device's hardware where it has
    /// it (HostVideoDecoding; the Device tab's Video card); on by default
    var hostVideoDecoding = true
    /// WebGPU turned off in the guest's web views (GuestWebViews; the
    /// Device tab's Web views card): the runtime writes WebView's
    /// command-line file where WebView 143 to 145 reads it, and removes its
    /// own once off; on by default
    var webGPUOffInWebViews = true
    /// Vulkan and OpenGL ES 3.1 for the guest's apps (GuestVulkan; the
    /// Device tab's Graphics card); off by default
    var vulkan = false
    /// The keys of the device's entry this build does not know, written
    /// back as they were read (SettingsPassthrough.swift)
    var unknown = UnknownKeys()

    /// The entry's keys, each a field above (`unknown` holds the others);
    /// encode(to:) writes every one
    enum CodingKeys: String, CodingKey, CaseIterable {
        case vcpus, ramMiB, includeInBackup, peripherals, adbNetwork, keyboard, outgoingCalls, hostVideoDecoding
        case webGPUOffInWebViews, vulkan
    }

    static let knownKeys = Set(CodingKeys.allCases.map(\.rawValue))

    init(vcpus: UInt32 = 0, ramMiB: UInt32 = 0, includeInBackup: Bool = false,
         peripherals: GuestPeripheralSwitches = GuestPeripheralSwitches(), keyboard: GuestKeyboardChoice? = nil) {
        self.vcpus = vcpus
        self.ramMiB = ramMiB
        self.includeInBackup = includeInBackup
        self.peripherals = peripherals
        self.keyboard = keyboard
    }

    /// WebGPU in the guest's web views at a start for an image of that
    /// tag (GuestConfiguration.webGPUOffInWebViews): the switch where the
    /// image's WebView reads its command-line file, else nil (not chosen:
    /// the runtime leaves the file as it is)
    func webViews(imageTag: String) -> Bool? {
        LaunchOptionNotes.webViewReadsCommandLine(imageTag: imageTag) ? webGPUOffInWebViews : nil
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        vcpus = (try? c.decodeIfPresent(UInt32.self, forKey: .vcpus)) ?? 0
        ramMiB = (try? c.decodeIfPresent(UInt32.self, forKey: .ramMiB)) ?? 0
        includeInBackup = (try? c.decodeIfPresent(Bool.self, forKey: .includeInBackup)) ?? false
        peripherals = (try? c.decodeIfPresent(GuestPeripheralSwitches.self, forKey: .peripherals))
            ?? GuestPeripheralSwitches()
        adbNetwork = (try? c.decodeIfPresent(AdbNetworkSettings.self, forKey: .adbNetwork)) ?? AdbNetworkSettings()
        // an unknown keyboard (an edited file): never chosen; the entry's
        // other keys are kept
        keyboard = try? c.decodeIfPresent(GuestKeyboardChoice.self, forKey: .keyboard)
        // an unknown choice (an edited file, a later build's): never chosen
        outgoingCalls = try? c.decodeIfPresent(GuestOutgoingCalls.self, forKey: .outgoingCalls)
        hostVideoDecoding = (try? c.decodeIfPresent(Bool.self, forKey: .hostVideoDecoding)) ?? true
        webGPUOffInWebViews = (try? c.decodeIfPresent(Bool.self, forKey: .webGPUOffInWebViews)) ?? true
        vulkan = (try? c.decodeIfPresent(Bool.self, forKey: .vulkan)) ?? false
        unknown = UnknownKeys(from: decoder, known: Self.knownKeys)
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(vcpus, forKey: .vcpus)
        try c.encode(ramMiB, forKey: .ramMiB)
        try c.encode(includeInBackup, forKey: .includeInBackup)
        try c.encode(peripherals, forKey: .peripherals)
        try c.encode(adbNetwork, forKey: .adbNetwork)
        try c.encodeIfPresent(keyboard, forKey: .keyboard)
        try c.encodeIfPresent(outgoingCalls, forKey: .outgoingCalls)
        try c.encode(hostVideoDecoding, forKey: .hostVideoDecoding)
        try c.encode(webGPUOffInWebViews, forKey: .webGPUOffInWebViews)
        try c.encode(vulkan, forKey: .vulkan)
        try unknown.encode(to: encoder)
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

    /// The guest's WebView reads its command-line file (runtime/README.md,
    /// Guest settings): on every supported image but a user build (WebView
    /// reads it only on debuggable builds)
    static func webViewReadsCommandLine(imageTag: String) -> Bool {
        !userBuildTags.contains(imageTag)
    }

    /// A note to boot.json's `selinux` (the mode as delivered) when the
    /// image runs in another mode; nil when it runs in the delivered one.
    static func selinux(delivered: String, imageTag: String) -> String? {
        guard delivered == "permissive", userBuildTags.contains(imageTag) else { return nil }
        return String(localized: """
            Delivered, not honoured: a Play Store image is a user build, whose init ignores \
            androidboot.selinux and enforces.
            """, comment: "Boot plan note")
    }

    /// A note to the boot plan's Boot animation when Settings turned the
    /// animation off and the plan keeps it: the profiles of Android 13 and
    /// 14 (images/profiles, `no_boot_animation = none`) keep it, as their
    /// composer HAL crashes at the first frame without it; nil otherwise.
    static func bootAnimation(settings: AppSettings, delivered: Bool) -> String? {
        guard !settings.bootAnimation, delivered else { return nil }
        return String(localized: """
            Kept: Android 13 and 14 keep the boot animation, as their display composer crashes without it.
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
///   -VANStorageSize MiB        the auto start grows the device's storage to MiB first
///   -VANPanelIdleSeconds S     the guest screen's panel collapses after S s without a
///                              touch on it (0: never by itself; default 4)
///   -VANAdbThisHost YES        ADB over the network also takes computers at this
///                              host's own addresses (the Simulator's Mac)
///   -VANSafeAreaValue YES      the guest screen's accessibility value is its safe area
///                              (GuestScreenRoom.safeAreaValue, which the UI tests read)
///   -VANForgetKeyboards YES    every instance's keyboard choice dropped at launch
///                              (never chosen again; settings.json saved)
///   -VANIncomingCall <number>  a simulated incoming call from <number> ("unknown":
///                              no number) once Android of a start runs, after
///                              -VANIncomingCallDelay S seconds (default 60)
///   -VANInstallImage <path>    the catalog's image of that package path installed
///                              through the library, its licence accepted only when
///                              -VANLicenseSHA1 <sha1> names its text's SHA-1, then
///                              the Device tab's image (-VANAutoStart boots it then)
///   -VANDeleteImage <path>     every installed image of that package path deleted
///                              with its device at launch (LaunchImages.swift)
struct LaunchOptions: Equatable, Sendable {
    var dataRoot: URL?
    var repositoryOverride: URL?
    var autoStart = false
    var vcpus: UInt64 = 0
    var adbPort: UInt32 = 0
    var readbackPeriod: Double = 0
    var resetData = false
    /// The auto start grows the device's storage to this many MiB first (0: no)
    var storageMiB: UInt64 = 0
    /// nil: the panel's default
    var panelIdleSeconds: Double?
    var adbThisHost = false
    var safeAreaValue = false
    var forgetKeyboards = false
    /// -VANSnapshotTake, -VANSnapshotRestore, -VANSnapshotDelete <name>:
    /// snapshot actions at launch, before -VANAutoStart's start
    /// (DeviceSnapshots.runLaunchActions)
    var snapshotTake: String?
    var snapshotRestore: String?
    var snapshotDelete: String?
    /// -VANSnapshotWhileRunning YES: the snapshot actions once Android runs
    /// after -VANAutoStart's start instead (take and restore stop it, as the
    /// Snapshots sheet's do)
    var snapshotsWhileRunning = false

    var hasSnapshotActions: Bool { snapshotTake != nil || snapshotRestore != nil || snapshotDelete != nil }
    /// A simulated incoming call's number once Android runs ("" no number);
    /// nil: none
    var incomingCall: String?
    var incomingCallDelay: Double = 60
    /// -VANOpenURL <file>: a file opened as another app's open-in hands it
    /// over (relative: below Documents); -VANOpenURLInstall YES: Install
    /// answered at once (ApkInbox)
    var openURL: URL?
    var openURLInstall = false
    /// -VANInstallImage <package path>: installed through the library at
    /// launch, then the Device tab's image (LaunchImages.swift); nil: none
    var installImage: String?
    /// -VANLicenseSHA1: the SHA-1 of the licence text -VANInstallImage may accept
    var licenseSHA1: String?
    /// -VANDeleteImage <package path>: its installed images deleted with
    /// their devices at launch; nil: none
    var deleteImage: String?
    /// -VANNativeCode YES|NO: native code on or off for this launch's
    /// starts, whatever the setting (Native code); nil: the setting
    var nativeCode: Bool?
    /// -VANNativeGenerateAfter <s>: once Android runs, native code is
    /// generated after that many seconds (Generate now); nil: never
    var nativeGenerateAfter: Double?

    var hasLaunchImages: Bool { installImage != nil || deleteImage != nil }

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
        o.storageMiB = UInt64(min(max(defaults.integer(forKey: "VANStorageSize"), 0), 1 << 20))
        o.adbThisHost = defaults.bool(forKey: "VANAdbThisHost")
        o.safeAreaValue = defaults.bool(forKey: "VANSafeAreaValue")
        o.forgetKeyboards = defaults.bool(forKey: "VANForgetKeyboards")
        let named = { (key: String) -> String? in
            guard let v = defaults.string(forKey: key)?.trimmingCharacters(in: .whitespacesAndNewlines),
                  !v.isEmpty else { return nil }
            return v
        }
        o.snapshotTake = named("VANSnapshotTake")
        o.snapshotRestore = named("VANSnapshotRestore")
        o.snapshotDelete = named("VANSnapshotDelete")
        o.snapshotsWhileRunning = defaults.bool(forKey: "VANSnapshotWhileRunning")
        if let n = defaults.string(forKey: "VANIncomingCall") {
            o.incomingCall = n == "unknown" ? "" : n
        }
        if defaults.object(forKey: "VANIncomingCallDelay") != nil {
            o.incomingCallDelay = min(max(defaults.double(forKey: "VANIncomingCallDelay"), 0), 3600)
        }
        if let path = named("VANOpenURL") {
            o.openURL = openURL(path)
        }
        o.openURLInstall = defaults.bool(forKey: "VANOpenURLInstall")
        o.installImage = named("VANInstallImage")
        o.licenseSHA1 = named("VANLicenseSHA1")
        o.deleteImage = named("VANDeleteImage")
        if defaults.object(forKey: "VANNativeCode") != nil {
            o.nativeCode = defaults.bool(forKey: "VANNativeCode")
        }
        if defaults.object(forKey: "VANNativeGenerateAfter") != nil {
            o.nativeGenerateAfter = min(max(defaults.double(forKey: "VANNativeGenerateAfter"), 0), 3600)
        }
        return o
#else
        return LaunchOptions()
#endif
    }

    /// -VANOpenURL's value: an absolute path, or one below Documents
    static func openURL(_ value: String,
                        documents: URL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]) -> URL {
        value.hasPrefix("/") ? URL(fileURLWithPath: value) : documents.appendingPathComponent(value)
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

    /// A memory size in GiB rounded down to a tenth (tenthsOfGiB), as the
    /// System sheet's notes give it beside its slider's GiB: "4.5 GiB"
    /// (4608 MiB), "4.4 GiB" (4600 MiB), "1.5 GiB", "6 GiB"
    static func gibibytes(mib: UInt64) -> String {
        binary(Double(tenthsOfGiB(mib)) / 10, .gibibytes)
    }

    /// Tenths of a GiB in `mib`, rounded down (never more than there is)
    static func tenthsOfGiB(_ mib: UInt64) -> UInt64 {
        mib * 10 / 1024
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
