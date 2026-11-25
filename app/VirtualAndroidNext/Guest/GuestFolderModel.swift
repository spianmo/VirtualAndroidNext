// SPDX-License-Identifier: GPL-2.0-or-later
//
// The file browser's state (README.md, Guest screen: the file browser):
// the folder shown, its entries in the chosen order, the storage's free
// space, the selection, and the operations on them through a
// GuestFileService, each on its own task (the main actor only waits):
// listing, a new folder, rename, delete, the import of host files (the
// names taken beside the folder's renamed "name (1).ext"), the export of
// entries to host files for the share sheet (a folder as a zip archive),
// and an APK's install (GuestApkInstaller). Every operation ends with its
// owner: the listings and imports hold the model weakly, so its release
// cancels them, and close() (the browser's disappearance) cancels every
// one in progress, an export too. Foundation only, for the model tests and
// the macOS viewer.
import Foundation

/// A listing's outcome as a value (its error too)
private func guestListing(_ service: any GuestFileService, _ folder: String) async -> Result<[GuestFileEntry], Error> {
    do {
        return .success(try await service.list(folder))
    } catch {
        return .failure(error)
    }
}

/// What the browser tells the user: a title (what failed) and why, with
/// the guest's own words as a detail line
struct GuestNotice: Equatable, Sendable {
    var title: String
    var message: String
    var detail: String?

    init(_ title: String, _ message: String, detail: String? = nil) {
        self.title = title
        self.message = message
        self.detail = detail
    }

    init(_ title: String, _ error: GuestFileError) {
        self.init(title, error.localizedDescription, detail: error.detail)
    }

    /// The message and the detail, for an alert
    var text: String { detail.map { message + "\n" + $0 } ?? message }
}

/// Tasks that end with their owner (deinit, any thread)
final class GuestTaskBag: @unchecked Sendable {
    private let lock = NSLock()
    private var tasks: [UUID: Task<Void, Never>] = [:]

    @discardableResult
    func add(_ task: Task<Void, Never>) -> UUID {
        let id = UUID()
        lock.lock()
        tasks[id] = task
        lock.unlock()
        return id
    }

    func remove(_ id: UUID) {
        lock.lock()
        tasks[id] = nil
        lock.unlock()
    }

    func cancelAll() {
        lock.lock()
        let all = tasks.values
        tasks.removeAll()
        lock.unlock()
        for t in all { t.cancel() }
    }
}

@MainActor
final class GuestFolderModel: ObservableObject {
    enum State: Equatable {
        case loading, loaded, failed(GuestFileError)
    }

    let service: any GuestFileService
    @Published private(set) var folder: String
    /// The folder's entries as listed
    @Published private(set) var listed: [GuestFileEntry] = [] {
        didSet { arrange() }
    }
    /// The entries shown: hidden ones only when asked for, in the order
    /// (sorted once per change: a big folder's views read it often)
    @Published private(set) var entries: [GuestFileEntry] = []
    @Published private(set) var state: State = .loading
    /// The storage's free bytes, once known
    @Published private(set) var available: UInt64?
    @Published var sort: GuestFileSort {
        didSet {
            guard sort != oldValue else { return }
            sort.save(defaults)
            arrange()
        }
    }
    @Published var showHidden: Bool {
        didSet {
            defaults.set(showHidden, forKey: "GuestFilesShowHidden")
            arrange()
        }
    }
    @Published var selecting = false {
        didSet { if !selecting { selection.removeAll() } }
    }
    @Published var selection: Set<String> = []
    /// An import or an export in progress
    @Published private(set) var transfer: GuestTransfer?
    /// What to tell the user (an operation's failure)
    @Published var notice: GuestNotice?

    private let defaults: UserDefaults
    private let bag = GuestTaskBag()
    private var loadID = 0
    private var transferTask: Task<Void, Never>?

    init(service: any GuestFileService, folder: String = GuestPath.storageRoot, defaults: UserDefaults = .standard) {
        self.service = service
        self.folder = folder
        self.defaults = defaults
        sort = GuestFileSort.load(defaults)
        showHidden = defaults.bool(forKey: "GuestFilesShowHidden")
    }

    deinit {
        bag.cancelAll()
    }

    private func arrange() {
        entries = sort.sorted(showHidden ? listed : listed.filter { !$0.isHidden })
    }

    var crumbs: [GuestPath.Crumb] { GuestPath.crumbs(folder) }
    var atRoot: Bool { GuestPath.isRoot(folder) }

    // ---- navigation ----

    func open(_ path: String) {
        guard path != folder else { return }
        folder = path
        selecting = false
        listed = []
        state = .loading
        load()
    }

    /// One folder up; false at the storage's root
    @discardableResult
    func up() -> Bool {
        guard !atRoot, GuestPath.inStorage(folder) else { return false }
        open(GuestPath.parent(folder))
        return true
    }

    /// Lists the folder again (and the free space) in a task of its own
    /// (which holds the model weakly)
    func load() {
        loadID += 1
        let id = loadID
        let folder = folder
        let service = service
        run { [weak self] in
            let listed = await guestListing(service, folder)
            guard let self else { return }
            await self.apply(listed, folder: folder, id: id)
        }
    }

    /// Ends every operation in progress (the browser went)
    func close() {
        bag.cancelAll()
    }

    /// The same, awaited (pull to refresh)
    func reload() async {
        loadID += 1
        await fetch(folder, id: loadID)
    }

    private func fetch(_ folder: String, id: Int) async {
        let listed = await guestListing(service, folder)
        await apply(listed, folder: folder, id: id)
    }

    /// A listing's outcome shown (unless a newer one began), then the
    /// storage's free space
    private func apply(_ result: Result<[GuestFileEntry], Error>, folder: String, id: Int) async {
        guard id == loadID else { return }
        switch result {
        case .success(let entries):
            listed = entries
            state = .loaded
            selection = selection.intersection(entries.map(\.id))
        case .failure(let error):
            let e = error as? GuestFileError ?? GuestFileError(.other, error.localizedDescription)
            if e.kind == .cancelled { return }
            listed = []
            state = .failed(e)
        }
        if let space = try? await service.space(GuestPath.storageRoot), id == loadID {
            available = space.available
        }
    }

    // ---- the operations ----

    /// Why a name cannot be used, nil when it can
    private func nameProblem(_ name: String) -> String? {
        if GuestPath.validName(name) { return nil }
        if !name.isEmpty, GuestPath.hasRefusedCharacters(name) { return GuestPath.refusedNameText }
        return String(localized: "That name cannot be used.")
    }

    /// A new folder in this one; false (with the notice) when it failed
    func makeFolder(named name: String) async -> Bool {
        let name = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let title = String(localized: "The folder was not created")
        if let problem = nameProblem(name) {
            notice = GuestNotice(title, problem)
            return false
        }
        if listed.contains(where: { $0.name.lowercased() == name.lowercased() }) {
            notice = GuestNotice(title, String(localized: "An item named “\(name)” already exists."))
            return false
        }
        let ok = await perform(title) { try await self.service.makeFolder(GuestPath.join(self.folder, name)) }
        await reload()
        return ok
    }

    func rename(_ entry: GuestFileEntry, to newName: String) async -> Bool {
        let name = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard name != entry.name else { return true }
        let title = String(localized: "“\(entry.name)” was not renamed")
        guard entry.exactName else {
            notice = GuestNotice(title, String(localized: "This name has characters the app cannot pass on."))
            return false
        }
        if let problem = nameProblem(name) {
            notice = GuestNotice(title, problem)
            return false
        }
        // another item of that name (a change of case alone is allowed)
        if listed.contains(where: { $0.id != entry.id && $0.name.lowercased() == name.lowercased() }) {
            notice = GuestNotice(title, String(localized: "An item named “\(name)” already exists."))
            return false
        }
        let ok = await perform(title) { try await self.service.rename(entry.path, to: GuestPath.join(entry.folder, name)) }
        await reload()
        return ok
    }

    /// Removes the entries (folders with everything in them)
    func delete(_ entries: [GuestFileEntry]) async {
        for e in entries where e.exactName {
            let title = String(localized: "“\(e.name)” was not deleted")
            if !(await perform(title, { try await self.service.remove(e.path) })) { break }
        }
        selection.subtract(entries.map(\.id))
        if selection.isEmpty { selecting = false }
        await reload()
    }

    /// An operation's failure becomes the notice (under title)
    private func perform(_ title: String, _ body: @escaping () async throws -> Void) async -> Bool {
        do {
            try await body()
            return true
        } catch {
            let e = error as? GuestFileError ?? GuestFileError(.other, error.localizedDescription)
            if e.kind != .cancelled { notice = GuestNotice(title, e) }
            return false
        }
    }

    // ---- import, export ----

    /// Copies the host's files into this folder, each under a name the
    /// folder does not have yet and the storage takes (its refused
    /// characters as "_"), each listed once it is in; `scoped`:
    /// security-scoped URLs (a document picker's), accessed while each is
    /// copied. The copy holds the model weakly: its release cancels it.
    func importFiles(_ urls: [URL], scoped: Bool) {
        guard transfer == nil, !urls.isEmpty else { return }
        let folder = folder
        let service = service
        let known = Set(listed.map(\.name))
        transfer = GuestTransfer(kind: .importing, name: urls[0].lastPathComponent, index: 1, count: urls.count)
        startTransfer { [weak self] in
            var taken = known
            if let fresh = try? await service.list(folder) { taken = Set(fresh.map(\.name)) }
            for (i, url) in urls.enumerated() {
                if Task.isCancelled { break }
                let name = GuestFileNames.unique(GuestPath.storageName(url.lastPathComponent), taken: taken)
                taken.insert(name)
                guard let progress = self?.begin(GuestTransfer(kind: .importing, name: name, index: i + 1,
                                                               count: urls.count)) else { break }
                let access = scoped && url.startAccessingSecurityScopedResource()
                defer { if access { url.stopAccessingSecurityScopedResource() } }
                let path = GuestPath.join(folder, name)
                do {
                    try await GuestHostFiles.materialize(url)
                    try await service.push(url, to: path, progress: progress)
                } catch {
                    let e = error as? GuestFileError ?? GuestFileError(.other, error.localizedDescription)
                    if e.kind != .cancelled {
                        self?.notice = GuestNotice(String(localized: "“\(name)” was not imported"), e)
                    }
                    break
                }
                // listed now (the rest still to come)
                if let entry = try? await service.stat(path) { self?.arrived(entry, in: folder) }
            }
            guard let self else { return }
            self.transfer = nil
            await self.reload()
        }
    }

    /// An imported file in the listing (its folder still shown)
    private func arrived(_ entry: GuestFileEntry, in folder: String) {
        guard folder == self.folder else { return }
        var entries = listed.filter { $0.id != entry.id }
        entries.append(entry)
        listed = entries
    }

    /// The transfer's next file shown; its progress callback
    private func begin(_ t: GuestTransfer) -> GuestFileProgress {
        transfer = t
        return progress()
    }

    /// The entries as host files (a folder as a zip archive of it) for the
    /// share sheet; nil when it failed (the notice says why) or was cancelled
    func export(_ entries: [GuestFileEntry]) async -> [URL]? {
        guard transfer == nil, !entries.isEmpty else { return nil }
        let dir = GuestHostFiles.exportDirectory()
        let result: [URL]? = await withCheckedContinuation { (c: CheckedContinuation<[URL]?, Never>) in
            startTransfer {
                var failed = ""
                do {
                    var urls: [URL] = []
                    for (i, e) in entries.enumerated() {
                        failed = e.name
                        guard e.exactName else { throw GuestFileError(.other, String(localized: "This name has characters the app cannot pass on.")) }
                        self.transfer = GuestTransfer(kind: .exporting, name: e.name, index: i + 1, count: entries.count)
                        if e.kind == .folder {
                            urls.append(try await self.exportFolder(e, into: dir))
                        } else {
                            guard GuestHostFiles.room(for: e.size) else {
                                throw GuestFileError(.other, String(localized: "This device has not enough free space for a copy of it."))
                            }
                            let out = dir.appendingPathComponent(e.name)
                            try await self.service.pull(e.path, to: out, progress: self.progress())
                            urls.append(out)
                        }
                    }
                    self.transfer = nil
                    c.resume(returning: urls)
                } catch {
                    self.transfer = nil
                    // nothing of a failed or cancelled export stays
                    try? FileManager.default.removeItem(at: dir)
                    let e = error as? GuestFileError ?? GuestFileError(.other, error.localizedDescription)
                    if e.kind != .cancelled {
                        self.notice = GuestNotice(String(localized: "“\(failed)” cannot be shared"), e)
                    }
                    c.resume(returning: nil)
                }
            }
        }
        return result
    }

    /// A folder's files pulled below `dir`, then zipped (the pulled tree
    /// removed either way)
    private func exportFolder(_ entry: GuestFileEntry, into dir: URL) async throws -> URL {
        let tree = dir.appendingPathComponent("tree", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: tree) }
        let root = tree.appendingPathComponent(entry.name, isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        var pending: [(guest: String, host: URL)] = [(entry.path, root)]
        var files: [(guest: String, host: URL, size: UInt64)] = []
        var bytes: UInt64 = 0
        while let (guest, host) = pending.popLast() {
            for e in try await service.list(guest) where e.exactName {
                let h = host.appendingPathComponent(e.name)
                switch e.kind {
                case .folder where !e.isLink:
                    try FileManager.default.createDirectory(at: h, withIntermediateDirectories: true)
                    pending.append((e.path, h))
                case .file:
                    files.append((e.path, h, e.size))
                    bytes += e.size
                default:
                    break
                }
                if files.count > GuestHostFiles.archiveMaxFiles || bytes > GuestHostFiles.archiveMaxBytes
                    || !GuestHostFiles.room(for: bytes * 2) {
                    throw GuestFileError(.other, String(localized: "The folder is too large to share (at most \(GuestHostFiles.archiveMaxFiles) files and \(GuestHostFiles.archiveMaxText)). Share its files instead."))
                }
            }
        }
        var done: UInt64 = 0
        for f in files {
            if Task.isCancelled { throw GuestFileError(.cancelled) }
            let base = done
            try await service.pull(f.guest, to: f.host, progress: progress(offset: base, total: bytes))
            done += f.size
        }
        let zip = dir.appendingPathComponent(entry.name + ".zip")
        try await GuestHostFiles.zip(root, to: zip)
        return zip
    }

    /// Ends the import or export in progress
    func cancelTransfer() {
        transferTask?.cancel()
    }

    private func startTransfer(_ body: @escaping @MainActor () async -> Void) {
        let task = Task { @MainActor in await body() }
        transferTask = task
        bag.add(task)
    }

    /// A task of the model's, cancelled with it
    private func run(_ body: @escaping @MainActor () async -> Void) {
        bag.add(Task { @MainActor in await body() })
    }

    /// The transfer's progress callback (offset: bytes of the files before
    /// this one, of total) for its file now (a late report of the one
    /// before is dropped)
    private func progress(offset: UInt64 = 0, total: UInt64 = 0) -> GuestFileProgress {
        let index = transfer?.index
        let relay = GuestProgressRelay { [weak self] phase, done, t in
            guard let self, var tr = self.transfer, tr.index == index else { return }
            tr.phase = phase
            tr.done = offset + done
            tr.total = total > 0 ? total : t
            self.transfer = tr
        }
        return relay.callback
    }
}

/// The installs of APKs (the sheet's Apps and the browser's .apk files);
/// an install holds the installer weakly: its release (the sheet's or the
/// browser's end) cancels it
@MainActor
final class GuestApkInstaller: ObservableObject {
    enum State: Equatable {
        case idle
        case working(GuestTransfer)
        case done(GuestInstallResult)
        case failed(GuestFileError)
    }

    let service: any GuestFileService
    @Published private(set) var state: State = .idle
    private let bag = GuestTaskBag()
    private var task: Task<Void, Never>?
    /// An iPhone's or iPad's (ApkArchive.installVerified)
    private let device: Bool

    init(service: any GuestFileService, device: Bool = GuestApkInstaller.onDevice) {
        self.service = service
        self.device = device
    }

    deinit {
        bag.cancelAll()
    }

    nonisolated static var onDevice: Bool {
#if os(iOS) && !targetEnvironment(simulator)
        true
#else
        false
#endif
    }

    var working: Bool {
        if case .working = state { return true }
        return false
    }

    /// The host's APK (a document picker's: security-scoped when `scoped`)
    func install(host url: URL, scoped: Bool) {
        let service = service, device = device
        start(name: url.lastPathComponent) { progress in
            let access = scoped && url.startAccessingSecurityScopedResource()
            defer { if access { url.stopAccessingSecurityScopedResource() } }
            try await GuestHostFiles.materialize(url)
            let size = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize).map { UInt64($0) } ?? 0
            // the APK's directory read off the main actor
            let dex = await Task.detached(priority: .userInitiated) { ApkArchive.dexBytes(url) }.value
            let verify = ApkArchive.installVerified(dexBytes: dex, apkBytes: size, device: device)
            return try await service.install(host: url, guest: nil, verify: verify, progress: progress)
        }
    }

    /// An APK in the guest's storage
    func install(guest entry: GuestFileEntry) {
        let service = service, device = device
        start(name: entry.name) { progress in
            let verify = ApkArchive.installVerified(dexBytes: nil, apkBytes: entry.size, device: device)
            return try await service.install(host: nil, guest: entry.path, verify: verify, progress: progress)
        }
    }

    func cancel() {
        task?.cancel()
    }

    /// Back to idle (the result read)
    func clear() {
        if !working { state = .idle }
    }

    private func start(name: String,
                       _ body: @escaping @MainActor (@escaping GuestFileProgress) async throws -> GuestInstallResult) {
        guard !working else { return }
        state = .working(GuestTransfer(kind: .installing, name: name))
        let progress = self.progress()
        let t = Task { @MainActor [weak self] in
            do {
                let r = try await body(progress)
                self?.state = .done(r)
            } catch {
                let e = error as? GuestFileError ?? GuestFileError(.other, error.localizedDescription)
                self?.state = e.kind == .cancelled ? .idle : .failed(e)
            }
        }
        task = t
        bag.add(t)
    }

    private func progress() -> GuestFileProgress {
        let relay = GuestProgressRelay { [weak self] phase, done, total in
            guard let self, case .working(var tr) = self.state else { return }
            tr.phase = phase
            tr.done = done
            tr.total = total
            self.state = .working(tr)
        }
        return relay.callback
    }
}

/// Host files of the browser: a picked file made local, the export's
/// folder, zip archives
enum GuestHostFiles {
    static let archiveMaxFiles = 5000
    static let archiveMaxBytes: UInt64 = 2 << 30
    /// "2 GiB" (the browser's binary units)
    static var archiveMaxText: String { GuestFileSize.text(archiveMaxBytes) }

    /// Whether this device's temporary volume has room for `bytes` (and
    /// 256 MiB to spare); true when it cannot tell
    static func room(for bytes: UInt64) -> Bool {
        let values = try? FileManager.default.temporaryDirectory
            .resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey])
        guard let free = values?.volumeAvailableCapacityForImportantUsage, free > 0 else { return true }
        return UInt64(free) >= bytes &+ (256 << 20)
    }

    /// A picked file's bytes on this device (a cloud file downloaded): a
    /// coordinated read of it, off the main actor
    static func materialize(_ url: URL) async throws {
        let box = URLBox(url)
        try await withCheckedThrowingContinuation { (c: CheckedContinuation<Void, Error>) in
            DispatchQueue.global(qos: .userInitiated).async {
                var coordError: NSError?
                var readError: Error?
                NSFileCoordinator().coordinate(readingItemAt: box.url, options: .withoutChanges, error: &coordError) { u in
                    if !FileManager.default.isReadableFile(atPath: u.path) {
                        readError = GuestFileError(.other, String(localized: "The file cannot be read."))
                    }
                }
                if let e = coordError ?? readError { c.resume(throwing: e) } else { c.resume() }
            }
        }
    }

    /// Where the exports are (the app's temporary directory)
    static var exportBase: URL {
        FileManager.default.temporaryDirectory.appendingPathComponent("GuestFiles", isDirectory: true)
    }

    /// The exports' copies removed (the share sheet closed)
    static func removeExports() {
        try? FileManager.default.removeItem(at: exportBase)
    }

    /// A fresh folder for an export (the earlier exports' removed)
    static func exportDirectory() -> URL {
        let base = exportBase
        try? FileManager.default.removeItem(at: base)
        let dir = base.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    /// A zip archive of a folder (the coordinated read "for uploading")
    static func zip(_ folder: URL, to out: URL) async throws {
        let box = URLBox(folder), outBox = URLBox(out)
        try await withCheckedThrowingContinuation { (c: CheckedContinuation<Void, Error>) in
            DispatchQueue.global(qos: .userInitiated).async {
                var coordError: NSError?
                var copyError: Error?
                NSFileCoordinator().coordinate(readingItemAt: box.url, options: .forUploading, error: &coordError) { zip in
                    do {
                        // the coordinator's archive moved (it is removed after the block)
                        try? FileManager.default.removeItem(at: outBox.url)
                        try FileManager.default.moveItem(at: zip, to: outBox.url)
                    } catch {
                        copyError = error
                    }
                }
                if let e = coordError ?? copyError { c.resume(throwing: e) } else { c.resume() }
            }
        }
    }
}

private struct URLBox: @unchecked Sendable {
    let url: URL
    init(_ url: URL) { self.url = url }
}
