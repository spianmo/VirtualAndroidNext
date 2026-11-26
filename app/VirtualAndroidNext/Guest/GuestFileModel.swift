// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's files as the file browser and the APK install show them
// (README.md, Guest screen: Apps and the file browser): a folder's
// entries (from the runtime's records, van/vm.h van_vm_file), paths below
// the guest's shared storage and their breadcrumbs, the sort (folders
// first, then by name, date or size, either way), the name an import
// takes beside the names a folder has ("name (1).ext"), the symbols of the
// standard folders and of file types, the installer's codes in plain
// words, and an APK's dex code size (its zip directory). The operations
// themselves are a GuestFileService's. Foundation only, for the model
// tests and the macOS viewer.
import Foundation

/// One entry of a guest folder
struct GuestFileEntry: Identifiable, Hashable, Sendable {
    enum Kind: Sendable, Hashable {
        case folder, file, other
    }

    /// The parent folder's path
    var folder: String
    var name: String
    var kind: Kind
    var size: UInt64
    var modified: Date
    var isLink = false
    /// The name is the guest's bytes exactly (valid UTF-8): only such an
    /// entry can be named in an operation
    var exactName = true

    var id: String { path }
    var path: String { GuestPath.join(folder, name) }
    var isHidden: Bool { name.hasPrefix(".") }
    var isAPK: Bool { kind == .file && name.lowercased().hasSuffix(".apk") }

    init(folder: String, name: String, kind: Kind, size: UInt64 = 0, modified: Date = .distantPast,
         isLink: Bool = false, exactName: Bool = true) {
        self.folder = folder
        self.name = name
        self.kind = kind
        self.size = size
        self.modified = modified
        self.isLink = isLink
        self.exactName = exactName
    }

    /// A record of the runtime's listing (van_vm_file): its name's bytes,
    /// its type (0 other, 1 regular, 2 directory: a link's target's), size,
    /// time (seconds since 1970) and whether it is a link
    init(folder: String, nameBytes: [UInt8], type: UInt32, size: UInt64, mtime: Int64, symlink: Bool) {
        let decoded = String(bytes: nameBytes, encoding: .utf8)
        self.init(folder: folder, name: decoded ?? String(decoding: nameBytes, as: UTF8.self),
                  kind: type == 2 ? .folder : type == 1 ? .file : .other, size: type == 1 ? size : 0,
                  modified: Date(timeIntervalSince1970: TimeInterval(mtime)), isLink: symlink,
                  exactName: decoded != nil && !nameBytes.contains(0))
    }
}

/// Paths of the guest's shared storage
enum GuestPath {
    /// The shared storage of the guest's user 0 (/sdcard)
    static let storageRoot = "/storage/emulated/0"

    static func join(_ folder: String, _ name: String) -> String {
        folder == "/" ? "/" + name : folder + "/" + name
    }

    static func parent(_ path: String) -> String {
        guard let slash = path.lastIndex(of: "/"), slash != path.startIndex else { return "/" }
        return String(path[..<slash])
    }

    static func name(_ path: String) -> String {
        guard let slash = path.lastIndex(of: "/") else { return path }
        return String(path[path.index(after: slash)...])
    }

    static func isRoot(_ path: String) -> Bool { path == storageRoot }

    /// Within the storage (the storage itself when `rootOK`)
    static func inStorage(_ path: String, rootOK: Bool = true) -> Bool {
        path == storageRoot ? rootOK : path.hasPrefix(storageRoot + "/")
    }

    /// A step of a path's breadcrumb: the storage (title nil: the UI's
    /// name of it), then each folder below it
    struct Crumb: Hashable, Sendable {
        var title: String?
        var path: String
    }

    /// The breadcrumb of a folder of the storage, from the storage on
    static func crumbs(_ path: String) -> [Crumb] {
        guard inStorage(path) else { return [Crumb(title: path, path: path)] }
        var out = [Crumb(title: nil, path: storageRoot)]
        var at = storageRoot
        for part in path.dropFirst(storageRoot.count).split(separator: "/") {
            at += "/" + part
            out.append(Crumb(title: String(part), path: at))
        }
        return out
    }

    /// What the shared storage's FUSE daemon refuses in a name (Android's
    /// MediaProvider: these and the control characters)
    static let refusedCharacters: Set<Character> = ["\"", "*", ":", "<", ">", "?", "\\", "|"]

    /// Why such a name is refused, in the user's words
    static var refusedNameText: String {
        String(localized: "Android's storage does not take these characters in a name: \" * : < > ? \\ | or a line break.")
    }

    /// A character the storage refuses in a name
    static func refused(_ c: Character) -> Bool {
        refusedCharacters.contains(c) || c.unicodeScalars.contains { $0.value < 0x20 || $0.value == 0x7f }
    }

    /// A name a folder or a file may take: not empty, no "/" or NUL or a
    /// character the storage refuses, not "." or "..", at most 255 bytes
    /// (ext4's and FUSE's limit)
    static func validName(_ name: String) -> Bool {
        !name.isEmpty && name != "." && name != ".." && !name.contains("/") && !name.contains(where: refused)
            && name.utf8.count <= 255
    }

    /// Whether a name fails only for the storage's refused characters
    static func hasRefusedCharacters(_ name: String) -> Bool {
        name.contains(where: refused)
    }

    /// A host file's name as the storage takes it: each refused character
    /// as "_", at most 255 bytes (cut before its extension), never empty,
    /// "." or ".."
    static func storageName(_ name: String) -> String {
        var out = String(name.map { refused($0) || $0 == "/" ? "_" : $0 })
        if out.isEmpty || out == "." || out == ".." { out = "_" + out }
        guard out.utf8.count > 255 else { return out }
        var ext = ""
        if let dot = out.lastIndex(of: "."), dot != out.startIndex, out[dot...].utf8.count <= 32 {
            ext = String(out[dot...])
            out = String(out[..<dot])
        }
        while out.utf8.count + ext.utf8.count > 255 { out.removeLast() }
        return out + ext
    }
}

/// The browser's order: folders first, then the entries by the field,
/// ties by name
struct GuestFileSort: Equatable, Sendable {
    enum Field: String, CaseIterable, Sendable {
        case name, modified, size
    }

    var field: Field = .name
    var ascending = true

    func sorted(_ entries: [GuestFileEntry]) -> [GuestFileEntry] {
        entries.sorted(by: before)
    }

    func before(_ a: GuestFileEntry, _ b: GuestFileEntry) -> Bool {
        let fa = a.kind == .folder, fb = b.kind == .folder
        if fa != fb { return fa }
        let byName = a.name.localizedStandardCompare(b.name)
        let primary: ComparisonResult
        switch field {
        case .name:
            primary = byName
        case .modified:
            primary = a.modified == b.modified ? .orderedSame : a.modified < b.modified ? .orderedAscending : .orderedDescending
        case .size:
            // folders have no size: by name among them
            primary = fa || a.size == b.size ? .orderedSame : a.size < b.size ? .orderedAscending : .orderedDescending
        }
        if primary != .orderedSame { return ascending ? primary == .orderedAscending : primary == .orderedDescending }
        // ties: by name, A to Z (by name itself: the direction's)
        if field == .name { return false }
        return byName == .orderedAscending
    }

    /// Kept in the user defaults (the browser's choice, for every folder)
    static func load(_ defaults: UserDefaults = .standard) -> GuestFileSort {
        var s = GuestFileSort()
        if let f = defaults.string(forKey: "GuestFilesSortField").flatMap(Field.init(rawValue:)) { s.field = f }
        if defaults.object(forKey: "GuestFilesSortAscending") != nil {
            s.ascending = defaults.bool(forKey: "GuestFilesSortAscending")
        }
        return s
    }

    func save(_ defaults: UserDefaults = .standard) {
        defaults.set(field.rawValue, forKey: "GuestFilesSortField")
        defaults.set(ascending, forKey: "GuestFilesSortAscending")
    }
}

/// Names an import takes
enum GuestFileNames {
    /// `name`, or the first of "name (1).ext", "name (2).ext", ... that no
    /// name of `taken` has (compared without case: the guest's storage may
    /// fold it); a name that ends in " (n)" already counts on from n
    static func unique(_ name: String, taken: Set<String>) -> String {
        let lower = Set(taken.map { $0.lowercased() })
        guard lower.contains(name.lowercased()) else { return name }
        var stem = name, ext = ""
        if let dot = name.lastIndex(of: "."), dot != name.startIndex {
            stem = String(name[..<dot])
            ext = String(name[dot...])
        }
        var n = 1
        if stem.hasSuffix(")"), let open = stem.lastIndex(of: "("), open > stem.startIndex,
           stem[stem.index(before: open)] == " ",
           let k = Int(stem[stem.index(after: open)..<stem.index(before: stem.endIndex)]), k >= 1 {
            stem = String(stem[..<stem.index(before: open)])
            n = k + 1
        }
        while true {
            let candidate = "\(stem) (\(n))\(ext)"
            if !lower.contains(candidate.lowercased()) { return candidate }
            n += 1
        }
    }
}

/// Sizes in the browser, in binary units throughout (the free space's
/// GiB, the files' sizes): "30 bytes", "1.5 KiB", "512 MiB", "7.5 GiB"
enum GuestFileSize {
    static func text(_ bytes: UInt64, locale: Locale = .autoupdatingCurrent) -> String {
        if bytes < 1024 {
            return ByteCountFormatter.string(fromByteCount: Int64(bytes), countStyle: .binary)
        }
        let b = Double(bytes)
        let (value, unit): (Double, UnitInformationStorage) =
            b < 1_048_576 ? (b / 1024, .kibibytes) : b < 1_073_741_824 ? (b / 1_048_576, .mebibytes)
                : (b / 1_073_741_824, .gibibytes)
        return Measurement(value: value, unit: unit).formatted(
            .measurement(width: .abbreviated, usage: .asProvided,
                         numberFormatStyle: .number.grouping(.never).precision(.fractionLength(0...1))).locale(locale))
    }
}

/// The browser's symbols
enum GuestFileSymbols {
    /// The symbol of a standard folder of the storage's top level (Android's
    /// Environment directories), else nil
    static func standardFolder(_ name: String) -> String? {
        switch name {
        case "Alarms": "alarm"
        case "Android": "gearshape"
        case "Audiobooks": "book"
        case "DCIM": "camera"
        case "Documents": "doc.text"
        case "Download": "arrow.down"
        case "Movies": "film"
        case "Music": "music.note"
        case "Notifications": "bell"
        case "Pictures": "photo"
        case "Podcasts": "mic"
        case "Recordings": "waveform"
        case "Ringtones": "speaker.wave.2"
        default: nil
        }
    }

    /// A file's symbol by its extension
    static func file(_ name: String) -> String {
        let ext = name.split(separator: ".").count > 1 ? String(name.split(separator: ".").last ?? "").lowercased() : ""
        switch ext {
        case "apk", "apks", "xapk": return "shippingbox"
        case "jpg", "jpeg", "png", "gif", "webp", "heic", "heif", "bmp", "avif": return "photo"
        case "mp4", "mkv", "webm", "mov", "3gp", "avi", "m4v": return "film"
        case "mp3", "m4a", "aac", "ogg", "opus", "flac", "wav", "mid", "amr": return "music.note"
        case "pdf": return "doc.richtext"
        case "txt", "md", "log", "csv", "json", "xml", "html", "htm": return "doc.text"
        case "zip", "gz", "tgz", "xz", "7z", "rar", "tar", "bz2", "zst": return "doc.zipper"
        default: return "doc"
        }
    }
}

/// The installer's result in the user's words
enum GuestInstallText {
    /// What a failure code of pm install means, or nil for one without
    /// words of its own (pm's text is shown then)
    static func failure(code: String) -> String? {
        switch code {
        case "INSTALL_FAILED_VERSION_DOWNGRADE":
            String(localized: "A newer version of this app is installed in Android.")
        case "INSTALL_FAILED_UPDATE_INCOMPATIBLE", "INSTALL_FAILED_SHARED_USER_INCOMPATIBLE":
            String(localized: "An app of the same name with another signature is installed in Android: uninstall it first.")
        case "INSTALL_FAILED_INSUFFICIENT_STORAGE":
            String(localized: "Android has not enough free space for this app.")
        case "INSTALL_FAILED_NO_MATCHING_ABIS":
            String(localized: "The app has no code for this Android's processor (arm64).")
        case "INSTALL_FAILED_OLDER_SDK":
            String(localized: "The app needs a newer version of Android.")
        case "INSTALL_FAILED_DEPRECATED_SDK_VERSION":
            String(localized: "The app was made for a version of Android too old for this one.")
        case "INSTALL_FAILED_INVALID_APK", "INSTALL_PARSE_FAILED_NOT_APK", "INSTALL_PARSE_FAILED_BAD_MANIFEST",
             "INSTALL_PARSE_FAILED_UNEXPECTED_EXCEPTION", "INSTALL_PARSE_FAILED_MANIFEST_MALFORMED":
            String(localized: "The file is not a valid Android app (APK).")
        case "INSTALL_PARSE_FAILED_NO_CERTIFICATES", "INSTALL_PARSE_FAILED_INCONSISTENT_CERTIFICATES":
            String(localized: "The app is not signed, or its signature is broken.")
        case "INSTALL_FAILED_MISSING_SPLIT":
            String(localized: "The app is split into several APKs; this one alone cannot be installed.")
        case "INSTALL_FAILED_USER_RESTRICTED", "INSTALL_FAILED_VERIFICATION_FAILURE":
            String(localized: "Android refused to install the app.")
        default: nil
        }
    }

    /// pm's text when it has no code: a parser's exception is "not a valid
    /// APK", anything else in general words (pm's own text is the detail)
    static func failure(message: String) -> String {
        let lower = message.lowercased()
        if lower.contains("failed to parse") || lower.contains("parse") && lower.contains("apk") {
            return String(localized: "The file is not a valid Android app (APK).")
        }
        let kind = GuestFileError.kind(of: message)
        if kind != .guest, kind != .other { return GuestFileError(kind, message).localizedDescription }
        return String(localized: "Android did not install the app.")
    }
}

/// An APK's zip archive, read as far as the install needs it
enum ApkArchive {
    /// What its zip directory says for the install
    struct Contents: Equatable, Sendable {
        /// The uncompressed bytes of its dex code (the classes*.dex
        /// entries; UInt64.max when their sizes add up past it)
        var dexBytes: UInt64
        /// It has the Android Gradle plugin's baseline profile
        /// (assets/dexopt/baseline.prof), of which the runtime makes the
        /// install's .dm (runtime/README.md, The guest's files)
        var baselineProfile: Bool
    }

    /// The uncompressed bytes of its dex code (Contents.dexBytes), nil
    /// when the file is no zip archive or its records point outside it.
    /// It reads the file: call it off the main actor.
    static func dexBytes(_ url: URL) -> UInt64? { contents(url)?.dexBytes }

    /// Its dex code's size and whether it has a baseline profile, nil when
    /// the file is no zip archive or its records point outside it. It reads
    /// the file: call it off the main actor.
    static func contents(_ url: URL) -> Contents? {
        guard let h = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? h.close() }
        guard let size = try? h.seekToEnd(), size >= 22 else { return nil }
        // the end of central directory record: within the last 64 KiB + 22
        let tail = min(size, 65_557)
        guard (try? h.seek(toOffset: size - tail)) != nil, let end = try? h.read(upToCount: Int(tail)) else { return nil }
        let bytes = [UInt8](end)
        guard let eocd = stride(from: bytes.count - 22, through: 0, by: -1).first(where: {
            bytes[$0] == 0x50 && bytes[$0 + 1] == 0x4b && bytes[$0 + 2] == 0x05 && bytes[$0 + 3] == 0x06
        }) else { return nil }
        var count = UInt64(le16(bytes, eocd + 10))
        var dirSize = UInt64(le32(bytes, eocd + 12))
        var dirOffset = UInt64(le32(bytes, eocd + 16))
        // ZIP64: the locator before it names the 64-bit record
        if (count == 0xffff || dirSize == 0xffff_ffff || dirOffset == 0xffff_ffff), eocd >= 20,
           le32(bytes, eocd - 20) == 0x0706_4b50 {
            let at = le64(bytes, eocd - 12)
            guard size >= 56, at <= size - 56, (try? h.seek(toOffset: at)) != nil, let rec = try? h.read(upToCount: 56), rec.count == 56 else { return nil }
            let r = [UInt8](rec)
            guard le32(r, 0) == 0x0606_4b50 else { return nil }
            count = le64(r, 32)
            dirSize = le64(r, 40)
            dirOffset = le64(r, 48)
        }
        guard dirOffset <= size, dirSize <= size - dirOffset, dirSize < 64 << 20,
              (try? h.seek(toOffset: dirOffset)) != nil, let dirData = try? h.read(upToCount: Int(dirSize)),
              dirData.count == Int(dirSize) else { return nil }
        let dir = [UInt8](dirData)
        var at = 0, total: UInt64 = 0, profile = false
        for _ in 0..<count {
            guard at + 46 <= dir.count, le32(dir, at) == 0x0201_4b50 else { return nil }
            var usize = UInt64(le32(dir, at + 24))
            let nameLen = Int(le16(dir, at + 28)), extraLen = Int(le16(dir, at + 30)), commentLen = Int(le16(dir, at + 32))
            guard at + 46 + nameLen + extraLen + commentLen <= dir.count else { return nil }
            let name = String(decoding: dir[(at + 46)..<(at + 46 + nameLen)], as: UTF8.self)
            if usize == 0xffff_ffff {
                // the ZIP64 extra field's first value
                var e = at + 46 + nameLen
                let eEnd = e + extraLen
                while e + 4 <= eEnd {
                    let tag = le16(dir, e), len = Int(le16(dir, e + 2))
                    if tag == 1, len >= 8, e + 12 <= eEnd { usize = le64(dir, e + 4); break }
                    e += 4 + len
                }
            }
            if name.hasPrefix("classes"), name.hasSuffix(".dex"), !name.contains("/") {
                let (sum, over) = total.addingReportingOverflow(usize)
                total = over ? .max : sum
            }
            if name == "assets/dexopt/baseline.prof" { profile = true }
            at += 46 + nameLen + extraLen + commentLen
        }
        return Contents(dexBytes: total, baselineProfile: profile)
    }

    /// Whether an install takes the verify compiler filter (van/vm.h
    /// VAN_VM_INSTALL_VERIFY): an iPhone's or iPad's install of an APK with
    /// at least 16 MiB of dex code (a guest file's, whose code is not read:
    /// at least 64 MiB in all), whose compile could run past installd's
    /// time limit on the emulated CPU, and of any host APK with a baseline
    /// profile, whose .dm would make the install's dexopt a speed-profile
    /// compile that was never measured on an iPhone (it stays verify, as
    /// without a profile, and the .dm waits for the guest's background
    /// dexopt; before API 35 such an install goes without the .dm:
    /// runtime/README.md, The guest's files); never in the Simulator or on
    /// a Mac. Before API 35 the install itself keeps the guest's own filter,
    /// so an install that compiles may still take up to installd's limit
    /// there (runtime/README.md, big APKs)
    static func installVerified(dexBytes: UInt64?, apkBytes: UInt64, baselineProfile: Bool = false,
                                device: Bool) -> Bool {
        guard device else { return false }
        if baselineProfile { return true }
        if let dexBytes { return dexBytes >= 16 << 20 }
        return apkBytes >= 64 << 20
    }

    private static func le16(_ b: [UInt8], _ i: Int) -> UInt16 { UInt16(b[i]) | UInt16(b[i + 1]) << 8 }
    private static func le32(_ b: [UInt8], _ i: Int) -> UInt32 {
        UInt32(b[i]) | UInt32(b[i + 1]) << 8 | UInt32(b[i + 2]) << 16 | UInt32(b[i + 3]) << 24
    }
    private static func le64(_ b: [UInt8], _ i: Int) -> UInt64 { UInt64(le32(b, i)) | UInt64(le32(b, i + 4)) << 32 }
}
