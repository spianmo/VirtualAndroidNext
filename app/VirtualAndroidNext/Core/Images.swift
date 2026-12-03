// SPDX-License-Identifier: GPL-2.0-or-later
//
// Swift wrapper over the images component's C API
// (images/include/van/images.h). Every string the library returns is copied
// into a Swift value inside the call that produced it, so no borrowed C
// storage escapes. The C handles are not thread-safe: ImageCatalog serialises
// its calls with a lock; a ProfileSet is only read after loading.
import Foundation
import VanImages

/// A failure reported by the images library.
struct ImagesError: Error, LocalizedError, Equatable {
    var code: Int32
    var message: String

    /// In the user's language, the library's words under it (ImagesErrorKind.swift)
    var errorDescription: String? { text() }
    var isCancelled: Bool { code == Int32(VAN_IMG_ERR_CANCELLED) }
    /// A run holds the disk (Android is running on it)
    var isBusy: Bool { code == Int32(VAN_IMG_ERR_BUSY) }
    /// The volume has too little free space
    var isNoSpace: Bool { code == Int32(VAN_IMG_ERR_NO_SPACE) }
    /// The library refused the arguments (not larger, nothing pending, ...)
    var isRefused: Bool { code == Int32(VAN_IMG_ERR_ARGUMENT) }

    init(code: Int32, message: String) {
        self.code = code
        self.message = message
    }

    init(_ err: van_img_error) {
        code = err.code
        message = withUnsafeBytes(of: err.message) { raw in
            String(decoding: raw.prefix(while: { $0 != 0 }), as: UTF8.self)
        }
        if message.isEmpty {
            // the library's words are English (the title says it in the user's language)
            message = "images library error \(err.code)"  // i18n-verbatim: the library's words
        }
    }
}

/// Progress of a long call: (stage, done, total) -> false cancels.
typealias ImagesProgress = (String, UInt64, UInt64) -> Bool

private func cString(_ p: UnsafePointer<CChar>?) -> String {
    p.map { String(cString: $0) } ?? ""
}

/// The NUL-terminated string in a buffer the library filled.
private func cString(_ buffer: [CChar]) -> String {
    String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
}

/// C strings that live until the pool is released (arguments of one call).
private final class CStringPool {
    private var storage: [UnsafeMutablePointer<CChar>] = []

    func make(_ s: String) -> UnsafePointer<CChar> {
        guard let p = strdup(s) else { fatalError("out of memory") }
        storage.append(p)
        return UnsafePointer(p)
    }

    func make(optional s: String?) -> UnsafePointer<CChar>? {
        s.map { make($0) }
    }

    deinit {
        storage.forEach { free($0) }
    }
}

private final class ProgressBox {
    let fn: ImagesProgress
    init(_ fn: @escaping ImagesProgress) { self.fn = fn }
}

private let progressTrampoline: van_img_progress_fn = { ctx, stage, done, total in
    guard let ctx else { return true }
    let box = Unmanaged<ProgressBox>.fromOpaque(ctx).takeUnretainedValue()
    return box.fn(cString(stage), done, total)
}

/// Calls `body` with a C progress callback and context for `progress`.
private func withProgress<T>(_ progress: ImagesProgress?,
                             _ body: (van_img_progress_fn?, UnsafeMutableRawPointer?) throws -> T) rethrows -> T {
    guard let progress else { return try body(nil, nil) }
    let box = ProgressBox(progress)
    return try withExtendedLifetime(box) {
        try body(progressTrampoline, Unmanaged.passUnretained(box).toOpaque())
    }
}

private func check(_ rc: Int32, _ err: van_img_error) throws {
    if rc != Int32(VAN_IMG_OK) {
        throw ImagesError(err)
    }
}

enum Images {
    static var apiVersion: Int { Int(van_img_api_version()) }
    /// The C header this app was compiled against.
    static var headerAPIVersion: Int { Int(VAN_IMG_API_VERSION) }

    static var googleBaseURL: String { cString(van_img_default_base_url()) }

    /// Site lists to try, newest first ("addons_list-7.xml", ...).
    static var siteListNames: [String] {
        var names: [String] = []
        var i = 0
        while let p = van_img_site_list_name(i) {
            names.append(String(cString: p))
            i += 1
        }
        return names
    }

    static func androidReleaseName(apiMajor: Int) -> String {
        cString(van_img_android_release_name(Int32(apiMajor)))
    }

    static func sha1Hex(_ data: Data) -> String {
        var out = [CChar](repeating: 0, count: 41)
        data.withUnsafeBytes { raw in
            van_img_sha1_hex(raw.baseAddress, raw.count, &out)
        }
        return cString(out)
    }

    static func sha1Hex(_ text: String) -> String {
        sha1Hex(Data(text.utf8))
    }

    /// The warning for licences that restrict where ARM code may run or
    /// forbid devices (arm-dbt, preview); nil when there is none.
    static func licenseWarning(_ licenseID: String) -> String? {
        let n = van_img_license_warning(licenseID, nil, 0)
        guard n > 0 else { return nil }
        var buf = [CChar](repeating: 0, count: n + 1)
        _ = van_img_license_warning(licenseID, &buf, buf.count)
        return cString(buf)
    }

    /// Checks size and SHA-1 of a downloaded archive.
    static func verify(file: URL, sha1: String, size: UInt64, progress: ImagesProgress? = nil) throws {
        var err = van_img_error()
        let rc = withProgress(progress) { fn, ctx in
            van_img_verify_file(file.path, sha1, size, fn, ctx, &err)
        }
        try check(rc, err)
    }

    struct InstallRequest {
        var source: URL
        var store: URL
        var packagePath: String
        var revision: Int
        var licenseSHA1: String?
        var replace = true
    }

    /// Verifies and installs a downloaded archive of a catalog package into
    /// the store; returns the installed directory.
    static func install(_ req: InstallRequest, catalog: ImageCatalog, profiles: ProfileSet?,
                        progress: ImagesProgress? = nil) throws -> URL {
        let pool = CStringPool()
        var args = van_img_install_args()
        args.source = pool.make(req.source.path)
        args.store_dir = pool.make(req.store.path)
        args.package_path = pool.make(req.packagePath)
        args.revision = Int32(req.revision)
        args.license_sha1 = pool.make(optional: req.licenseSHA1)
        args.profiles = profiles?.handle
        args.replace = req.replace
        args.allow_unverified = false
        var out = [CChar](repeating: 0, count: 4096)
        var err = van_img_error()
        let rc: Int32 = catalog.withHandle { cat in
            args.catalog = cat
            return withProgress(progress) { fn, ctx in
                van_img_install(&args, fn, ctx, &out, out.count, &err)
            }
        }
        try withExtendedLifetime(pool) { try check(rc, err) }
        return URL(fileURLWithPath: cString(out), isDirectory: true)
    }

    /// The settings and launch options of one prepare (images/README.md,
    /// "Launch options"); nil and 0 leave the profile's default.
    struct PrepareSettings: Equatable, Sendable {
        var ramMiB: UInt32 = 0
        var userdataMiB: UInt64 = 0
        /// "WxH"
        var skin: String?
        /// dpi
        var lcdDensity: UInt32 = 0
        /// "enforcing" or "permissive"
        var selinux: String?
        var noBootAnimation = false
        /// The profile's host_codecs launch option (host video decoding)
        var hostCodecs = false
        /// The profile's vulkan launch option (GuestVulkan)
        var vulkan = false
        /// > 0: the debug ramdisk with ro.hw_timeout_multiplier
        var hwTimeoutMultiplier: UInt32 = 0
        /// More adb_debug.prop lines (debug ramdisk).
        var debugProps: [String: String] = [:]
        var resetData = false
        /// The guest's time zone (qemu.timezone), an IANA name; nil: the
        /// host's /etc/localtime when the guest boots
        var timezone: String?
        /// androidboot.* overrides (the key with or without the prefix),
        /// applied last; "" removes one
        var props: [String: String] = [:]
    }

    /// Writes the boot inputs of one instance and returns the path of its
    /// boot.json.
    static func prepare(installed: URL, instance: URL, profiles: ProfileSet,
                        settings: PrepareSettings, progress: ImagesProgress? = nil) throws -> URL {
        let pool = CStringPool()
        var args = van_img_prepare_args()
        args.installed_dir = pool.make(installed.path)
        args.out_dir = pool.make(instance.path)
        args.profiles = profiles.handle
        args.ram_mib = settings.ramMiB
        args.userdata_mib = settings.userdataMiB
        args.skin = pool.make(optional: settings.skin)
        args.lcd_density = settings.lcdDensity
        args.selinux = pool.make(optional: settings.selinux)
        args.no_boot_animation = settings.noBootAnimation
        args.host_codecs = settings.hostCodecs
        args.vulkan = settings.vulkan
        args.hw_timeout_multiplier = settings.hwTimeoutMultiplier
        args.reset_data = settings.resetData
        args.timezone = pool.make(optional: settings.timezone)
        let debugProps = settings.debugProps.sorted { $0.key < $1.key }
        let keys: [UnsafePointer<CChar>?] = debugProps.map { pool.make($0.key) }
        let values: [UnsafePointer<CChar>?] = debugProps.map { pool.make($0.value) }
        let props = settings.props.sorted { $0.key < $1.key }
        let propKeys: [UnsafePointer<CChar>?] = props.map { pool.make($0.key) }
        let propValues: [UnsafePointer<CChar>?] = props.map { pool.make($0.value) }
        var out = [CChar](repeating: 0, count: 4096)
        var err = van_img_error()
        let rc = keys.withUnsafeBufferPointer { k in
            values.withUnsafeBufferPointer { v in
                propKeys.withUnsafeBufferPointer { pk in
                    propValues.withUnsafeBufferPointer { pv in
                        args.debug_prop_keys = k.baseAddress
                        args.debug_prop_values = v.baseAddress
                        args.debug_prop_count = debugProps.count
                        args.prop_keys = pk.baseAddress
                        args.prop_values = pv.baseAddress
                        args.prop_count = props.count
                        return withProgress(progress) { fn, ctx in
                            van_img_prepare(&args, fn, ctx, &out, out.count, &err)
                        }
                    }
                }
            }
        }
        try withExtendedLifetime(pool) { try check(rc, err) }
        return URL(fileURLWithPath: cString(out))
    }

    /// An instance's userdata disk and its pending grow
    /// (`van_img_userdata_get`, images/README.md "Growing the userdata
    /// disk")
    struct UserdataInfo: Equatable, Sendable {
        /// A pending grow: the filesystem grows at the next start
        struct Grow: Equatable, Sendable {
            var from: UInt64
            var to: UInt64
            var attempts: Int
            var maxAttempts: Int
            /// The runtime gave up after its tries
            var failed: Bool
            /// The runtime's last failure (in English); empty without one
            var error: String
            /// The copy of the disk from before the grow exists
            var backup: Bool
            /// The failure's kind (the record's `reason`: "no_su", "no_root",
            /// "no_answer", "unsupported", "interrupted", "resize_failed");
            /// empty without one
            var reason = ""
            /// A resize2fs of the runtime started for this grow
            var resized = false
            /// The disk's size a cancel leaves (what the filesystem can
            /// have used)
            var cancelSize: UInt64 = 0
        }

        var exists = false
        var size: UInt64 = 0
        var allocated: UInt64 = 0
        /// The image's encryption fixes the size (API 28)
        var fixed = false
        /// The image has no root access for the runtime's resize2fs (the
        /// Play Store images): it cannot grow either
        var noRoot = false
        var available: UInt64 = 0
        /// The largest size a grow accepts now (the allocated bytes plus
        /// the free space less the margin)
        var maxSize: UInt64 = 0
        /// The free space a grow leaves on the volume once Android wrote
        /// its whole storage
        var margin: UInt64 = 0
        var grow: Grow?
    }

    static func userdataInfo(instance: URL) throws -> UserdataInfo {
        var info = van_img_userdata_info()
        var err = van_img_error()
        try check(van_img_userdata_get(instance.path, &info, &err), err)
        var u = UserdataInfo(exists: info.exists, size: info.size, allocated: info.allocated, fixed: info.fixed,
                             noRoot: info.no_root, available: info.available, maxSize: info.max_size,
                             margin: info.margin)
        if info.grow_pending {
            let error = withUnsafeBytes(of: info.grow_error) { raw in
                String(decoding: raw.prefix(while: { $0 != 0 }), as: UTF8.self)
            }
            let reason = withUnsafeBytes(of: info.grow_reason) { raw in
                String(decoding: raw.prefix(while: { $0 != 0 }), as: UTF8.self)
            }
            u.grow = UserdataInfo.Grow(from: info.grow_from, to: info.grow_to, attempts: Int(info.grow_attempts),
                                       maxAttempts: Int(info.grow_max_attempts), failed: info.grow_failed,
                                       error: error, backup: info.backup, reason: reason,
                                       resized: info.grow_resized, cancelSize: info.grow_cancel_size)
        }
        return u
    }

    /// Grows the instance's userdata disk to `size` (rounded up to a whole
    /// MiB) while Android is stopped; returns the new size. `noBackup` goes
    /// on where the volume cannot clone the disk.
    @discardableResult
    static func growUserdata(instance: URL, to size: UInt64, noBackup: Bool = false) throws -> UInt64 {
        var err = van_img_error()
        var out: UInt64 = 0
        let flags: UInt32 = noBackup ? UInt32(VAN_IMG_GROW_NO_BACKUP) : 0
        try check(van_img_userdata_grow(instance.path, size, flags, &out, &err), err)
        return out
    }

    /// The pending grow is tried again at the next start
    static func retryUserdataGrow(instance: URL) throws {
        var err = van_img_error()
        try check(van_img_userdata_grow_retry(instance.path, &err), err)
    }

    /// Drops the pending grow; `restore` puts the copy from before it back
    static func cancelUserdataGrow(instance: URL, restore: Bool) throws {
        var err = van_img_error()
        try check(van_img_userdata_grow_cancel(instance.path, restore, &err), err)
    }
}

/// The per-API profiles (the app bundles images/profiles). Immutable after
/// loading, so it is shared between threads.
final class ProfileSet: @unchecked Sendable {
    let handle: OpaquePointer

    init(directory: URL) throws {
        var err = van_img_error()
        guard let h = van_img_profiles_load(directory.path, &err) else {
            throw ImagesError(err)
        }
        handle = h
    }

    deinit {
        van_img_profiles_free(handle)
    }

    /// The integer `[defaults]` entry `key` ("ram_mib", "userdata_mib") of
    /// a profile; nil when the profile or the key is missing
    func defaultValue(profile: String, key: String) -> Int64? {
        var v: Int64 = 0
        return van_img_profile_default(handle, profile, key, &v) ? v : nil
    }

    /// Whether the launch option changes the boot inputs of a profile's
    /// images (its `[options]` entry has an effect)
    func hasOption(profile: String, option: String) -> Bool {
        van_img_profile_has_option(handle, profile, option)
    }
}

/// One package of the catalog, copied out of the library.
struct CatalogImage: Identifiable, Hashable, Sendable, Codable {
    /// "<path>@<revision>"
    var id: String { "\(path)@\(revision)" }

    var path: String
    var platform: String
    var tag: String
    var tagDisplay: String
    var abi: String
    var apiLevel: String
    var android: String
    var codename: String
    var displayName: String
    var vendor: String
    var licenseID: String
    var channel: String
    var site: String
    var url: String
    var sha1: String
    var storeID: String
    var apiMajor: Int
    var apiMinor: Int
    var extensionLevel: Int
    var revision: Int
    var channelIndex: Int
    var pageSize: UInt32
    var size: UInt64
    var preview: Bool
    var licenseWarning: Bool
    /// 1..3; 0: unsupported (see supportReason).
    var tier: Int
    var profileID: String
    var supportReason: String

    var supported: Bool { tier > 0 }
    /// An SDK-extension image (api-level "36x" or an "-ext" platform).
    var isExtension: Bool { apiLevel.hasSuffix("x") || platform.contains("-ext") }

    init(_ i: van_img_package_info) {
        path = cString(i.path)
        platform = cString(i.platform)
        tag = cString(i.tag)
        tagDisplay = cString(i.tag_display)
        abi = cString(i.abi)
        apiLevel = cString(i.api_level)
        android = cString(i.android)
        codename = cString(i.codename)
        displayName = cString(i.display_name)
        vendor = cString(i.vendor)
        licenseID = cString(i.license_id)
        channel = cString(i.channel)
        site = cString(i.site)
        url = cString(i.url)
        sha1 = cString(i.sha1)
        storeID = cString(i.store_id)
        apiMajor = Int(i.api_major)
        apiMinor = Int(i.api_minor)
        extensionLevel = Int(i.extension_level)
        revision = Int(i.revision)
        channelIndex = Int(i.channel_index)
        pageSize = i.page_size
        size = i.size
        preview = i.preview
        licenseWarning = i.license_warning
        tier = Int(i.tier)
        profileID = cString(i.profile_id)
        supportReason = cString(i.support_reason)
    }
}

/// The selection the library runs (van_img_filter).
struct CatalogQuery: Equatable {
    var abi: String? = "arm64-v8a"
    /// 4096 or 16384; 0: any.
    var pageSize: UInt32 = 0
    var includePreviews = true
    /// 0 stable .. 3 canary.
    var maxChannel = 3
    var tag: String?
    /// "37.0" exact, "37" any minor.
    var api: String?
    var latestOnly = true
    var supportedOnly = false
}

/// A catalog handle: site lists and indexes go in as bytes, packages come out
/// as Swift values. Calls are serialised.
final class ImageCatalog: @unchecked Sendable {
    private let handle: OpaquePointer
    private let lock = NSLock()
    /// Kept alive here: the library borrows it.
    let profiles: ProfileSet?

    init(profiles: ProfileSet?) {
        guard let h = van_img_catalog_new() else { fatalError("out of memory") }
        handle = h
        self.profiles = profiles
        if let profiles {
            van_img_catalog_set_profiles(h, profiles.handle)
        }
    }

    deinit {
        van_img_catalog_free(handle)
    }

    func withHandle<T>(_ body: (OpaquePointer) throws -> T) rethrows -> T {
        lock.lock()
        defer { lock.unlock() }
        return try body(handle)
    }

    /// Parses a site list fetched from `url`; returns every system-image
    /// index URL known so far.
    @discardableResult
    func addSiteList(url: String, data: Data) throws -> [String] {
        try withHandle { h in
            var err = van_img_error()
            let rc = data.withUnsafeBytes { raw in
                van_img_catalog_add_site_list(h, url, raw.baseAddress, raw.count, &err)
            }
            try check(rc, err)
            return (0..<van_img_catalog_site_count(h)).map { cString(van_img_catalog_site_url(h, $0)) }
        }
    }

    /// Adds a sys-img2-N.xml fetched from `url` (relative archive URLs
    /// resolve against it).
    func addIndex(url: String, data: Data) throws {
        try withHandle { h in
            var err = van_img_error()
            let rc = data.withUnsafeBytes { raw in
                van_img_catalog_add_index(h, url, raw.baseAddress, raw.count, &err)
            }
            try check(rc, err)
        }
    }

    /// Rewrites archive URLs from Google's base to a mirror.
    func substituteBase(_ mirrorBase: String) {
        withHandle { van_img_catalog_substitute_base($0, mirrorBase) }
    }

    /// Packages the library skipped, as "<path> r<rev> (<index>): <reason>".
    var skipped: [String] {
        withHandle { h in
            (0..<van_img_catalog_skipped_count(h)).map { cString(van_img_catalog_skipped(h, $0)) }
        }
    }

    func select(_ q: CatalogQuery) -> [CatalogImage] {
        withHandle { h in
            var f = van_img_filter()
            van_img_filter_init(&f)
            let pool = CStringPool()
            f.abi = pool.make(optional: q.abi)
            f.page_size = q.pageSize
            f.include_previews = q.includePreviews
            f.max_channel = Int32(q.maxChannel)
            f.tag = pool.make(optional: q.tag)
            f.api = pool.make(optional: q.api)
            f.latest_only = q.latestOnly
            f.supported_only = q.supportedOnly
            let n = withExtendedLifetime(pool) { van_img_catalog_select(h, &f) }
            var out: [CatalogImage] = []
            out.reserveCapacity(n)
            for i in 0..<n {
                var info = van_img_package_info()
                if van_img_catalog_result(h, i, &info) {
                    out.append(CatalogImage(info))
                }
            }
            return out
        }
    }

    /// Android 17 (API 37.0, default tag) or the documented fallback.
    func defaultImage() -> CatalogImage? {
        withHandle { h in
            var info = van_img_package_info()
            return van_img_catalog_default(h, &info) ? CatalogImage(info) : nil
        }
    }

    /// revision 0: newest.
    func find(path: String, revision: Int = 0) -> CatalogImage? {
        withHandle { h in
            var info = van_img_package_info()
            return van_img_catalog_find(h, path, Int32(revision), &info) ? CatalogImage(info) : nil
        }
    }

    func licenseText(_ licenseID: String) -> String? {
        withHandle { h in
            van_img_catalog_license_text(h, licenseID).map { String(cString: $0) }
        }
    }
}

/// An image in the store, copied out of a store snapshot.
struct InstalledImage: Identifiable, Hashable, Sendable {
    var id: String { dir.path }

    var dir: URL
    var packagePath: String
    var storeID: String
    var apiLevel: String
    var android: String
    var tag: String
    var abi: String
    var licenseID: String
    var licenseSHA1: String
    var sourceKind: String
    var sourceSHA1: String
    var profileID: String
    var supportReason: String
    var revision: Int
    var apiMajor: Int
    var apiMinor: Int
    var pageSize: UInt32
    var tier: Int
    var preview: Bool
    var verified: Bool
    var sourceSize: UInt64

    /// "<path>@<revision>", the CatalogImage id of the same package.
    var catalogID: String { "\(packagePath)@\(revision)" }

    init(_ i: van_img_installed_info) {
        dir = URL(fileURLWithPath: cString(i.dir), isDirectory: true)
        packagePath = cString(i.package_path)
        storeID = cString(i.store_id)
        apiLevel = cString(i.api_level)
        android = cString(i.android)
        tag = cString(i.tag)
        abi = cString(i.abi)
        licenseID = cString(i.license_id)
        licenseSHA1 = cString(i.license_sha1)
        sourceKind = cString(i.source_kind)
        sourceSHA1 = cString(i.source_sha1)
        profileID = cString(i.profile_id)
        supportReason = cString(i.support_reason)
        revision = Int(i.revision)
        apiMajor = Int(i.api_major)
        apiMinor = Int(i.api_minor)
        pageSize = i.page_size
        tier = Int(i.tier)
        preview = i.preview
        verified = i.verified
        sourceSize = i.source_size
    }
}

/// The image store on disk (<store>/<id>-r<rev>/, licenses.json).
enum ImageStore {
    /// Installed images, newest API first, support classified with `profiles`.
    static func list(store: URL, profiles: ProfileSet?) throws -> [InstalledImage] {
        var err = van_img_error()
        guard let st = van_img_store_open(store.path, profiles?.handle, &err) else {
            throw ImagesError(err)
        }
        defer { van_img_store_free(st) }
        var out: [InstalledImage] = []
        for i in 0..<van_img_store_count(st) {
            var info = van_img_installed_info()
            if van_img_store_image(st, i, &info) {
                out.append(InstalledImage(info))
            }
        }
        return out
    }

    /// Deletes the installed image in `dir`.
    static func remove(store: URL, dir: URL) throws {
        var err = van_img_error()
        guard let st = van_img_store_open(store.path, nil, &err) else {
            throw ImagesError(err)
        }
        defer { van_img_store_free(st) }
        let target = dir.standardizedFileURL.path
        for i in 0..<van_img_store_count(st) {
            var info = van_img_installed_info()
            if van_img_store_image(st, i, &info),
               URL(fileURLWithPath: cString(info.dir)).standardizedFileURL.path == target {
                try check(van_img_store_remove(st, i, &err), err)
                return
            }
        }
        // in the library's words (ImagesError.kind: .missing)
        throw ImagesError(code: Int32(VAN_IMG_ERR_ARGUMENT),
                          message: "\(dir.path) is not an installed image")  // i18n-verbatim: the library's words
    }

    /// Removes the staging directories of installs that did not finish; call
    /// while no install runs.
    @discardableResult
    static func cleanPartials(store: URL) throws -> Int {
        var err = van_img_error()
        var removed = 0
        try check(van_img_store_clean_partials(store.path, &removed, &err), err)
        return removed
    }

    static func recordLicense(store: URL, licenseID: String, textSHA1: String) throws {
        var err = van_img_error()
        try check(van_img_license_record(store.path, licenseID, textSHA1, &err), err)
    }

    static func licenseAccepted(store: URL, licenseID: String, textSHA1: String) -> Bool {
        van_img_license_accepted(store.path, licenseID, textSHA1)
    }
}

/// A snapshot of a virtual device's storage (images/README.md, Snapshots):
/// its disks and serial number as its guest left them at a stop
struct DeviceSnapshot: Identifiable, Hashable, Sendable {
    /// "20261126-093012-345-1a2b", its directory's name
    var id: String
    var name: String
    var created: Date
    var storeID: String
    var revision: Int
    var creator: String
    /// Every file a clone: it shares its blocks with the device's files
    /// until either is written
    var cloned: Bool
    /// The files' lengths
    var size: UInt64
    /// The files' allocated bytes when it was taken
    var allocated: UInt64
    var files: [String]

    init(id: String, name: String, created: Date, storeID: String = "", revision: Int = 0, creator: String = "",
         cloned: Bool = true, size: UInt64 = 0, allocated: UInt64 = 0, files: [String] = []) {
        self.id = id
        self.name = name
        self.created = created
        self.storeID = storeID
        self.revision = revision
        self.creator = creator
        self.cloned = cloned
        self.size = size
        self.allocated = allocated
        self.files = files
    }

    init(_ i: van_img_snapshot_info, files: [String]) {
        id = cString(i.id)
        name = cString(i.name)
        created = Date(timeIntervalSince1970: TimeInterval(i.created))
        storeID = cString(i.store_id)
        revision = Int(i.revision)
        creator = cString(i.creator)
        cloned = i.cloned
        size = i.size
        allocated = i.allocated
        self.files = files
    }
}

/// The space a snapshot takes now
struct SnapshotUsage: Equatable, Sendable {
    var allocated: UInt64
    /// Bytes only the snapshot holds (what deleting it frees); nil where the
    /// system cannot tell
    var own: UInt64?
}

/// Why a snapshot operation failed, as the app tells it
enum SnapshotFailure: Equatable, Sendable {
    /// The device's guest runs (the instance's lock is held)
    case inUse
    /// The snapshot is of another image or revision
    case otherImage
    /// The volume is full
    case diskFull
    case cancelled
    /// A grow of the device's storage has not applied (the library's
    /// refusal: VAN_IMG_ERR_ARGUMENT, "a storage resize is pending")
    case growPending
    /// Anything else: the library's message
    case other(String)

    init(_ e: Error) {
        guard let e = e as? ImagesError else {
            self = .other(e.localizedDescription)
            return
        }
        switch e.code {
        case Int32(VAN_IMG_ERR_BUSY): self = .inUse
        case Int32(VAN_IMG_ERR_OTHER_IMAGE): self = .otherImage
        case Int32(VAN_IMG_ERR_NO_SPACE): self = .diskFull
        case Int32(VAN_IMG_ERR_CANCELLED): self = .cancelled
        case Int32(VAN_IMG_ERR_ARGUMENT) where e.message.contains("a storage resize is pending"):
            self = .growPending
        default: self = .other(e.message)
        }
    }
}

/// The snapshots of an instance directory (van_img_snapshot*). Every call
/// may take long (a copy where the volume cannot clone): call them off the
/// main actor.
enum Snapshots {
    /// Newest first; none for an instance without any (or not made yet)
    static func list(instance: URL) throws -> [DeviceSnapshot] {
        var err = van_img_error()
        guard let l = van_img_snapshots_open(instance.path, &err) else { throw ImagesError(err) }
        defer { van_img_snapshots_free(l) }
        var out: [DeviceSnapshot] = []
        for i in 0..<van_img_snapshots_count(l) {
            var info = van_img_snapshot_info()
            guard van_img_snapshots_get(l, i, &info) else { continue }
            var files: [String] = []
            for j in 0..<info.file_count {
                var name: UnsafePointer<CChar>?
                if van_img_snapshots_file(l, i, j, &name, nil) { files.append(cString(name)) }
            }
            out.append(DeviceSnapshot(info, files: files))
        }
        return out
    }

    /// Takes a snapshot of the stopped instance; returns its id
    static func create(instance: URL, name: String, creator: String,
                       progress: ImagesProgress? = nil) throws -> String {
        var err = van_img_error()
        var id = [CChar](repeating: 0, count: Int(VAN_IMG_SNAPSHOT_ID_SIZE))
        let rc = withProgress(progress) { fn, ctx in
            van_img_snapshot_create(instance.path, name, creator, fn, ctx, &id, id.count, &err)
        }
        try check(rc, err)
        return cString(id)
    }

    static func restore(instance: URL, id: String, progress: ImagesProgress? = nil) throws {
        var err = van_img_error()
        let rc = withProgress(progress) { fn, ctx in
            van_img_snapshot_restore(instance.path, id, fn, ctx, &err)
        }
        try check(rc, err)
    }

    /// The restore's checks that need no lock (the snapshot there, of the
    /// instance's image and revision, not damaged), for a caller to make
    /// before it stops the guest
    static func checkRestore(instance: URL, id: String) throws {
        var err = van_img_error()
        try check(van_img_snapshot_check(instance.path, id, &err), err)
    }

    static func rename(instance: URL, id: String, to name: String) throws {
        var err = van_img_error()
        try check(van_img_snapshot_rename(instance.path, id, name, &err), err)
    }

    static func delete(instance: URL, id: String) throws {
        var err = van_img_error()
        try check(van_img_snapshot_delete(instance.path, id, &err), err)
    }

    static func usage(instance: URL, id: String) throws -> SnapshotUsage {
        var err = van_img_error()
        var allocated: UInt64 = 0
        var own: Int64 = -1
        try check(van_img_snapshot_usage(instance.path, id, &allocated, &own, &err), err)
        return SnapshotUsage(allocated: allocated, own: own >= 0 ? UInt64(own) : nil)
    }
}
