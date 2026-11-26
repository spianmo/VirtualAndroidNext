// SPDX-License-Identifier: GPL-2.0-or-later
//
// The file browser's state (README.md, Guest screen: the file browser):
// the folder shown, its entries in the chosen order, the storage's free
// space, the selection, and the operations on them through a
// GuestFileService. The quick ones (listing, a new folder, rename, a
// file's delete) run on tasks of their own (the main actor only waits);
// the transfers go to the sheet's queue (GuestTransfers.swift), beside
// which the browser stays usable: the import of host files (each under a
// name the folder does not have when its copy begins, "name (1).ext"),
// the export of entries to host files for the share sheet (a folder as a
// zip archive), a folder's delete, and an APK's install
// (GuestApkInstaller). An operation on an item a transfer works on (or on
// a folder it is in) is refused, as are a rename or a new folder onto the
// name an import copies to and anything made in a folder a transfer
// deletes or exports (GuestTransferQueue.busy, covers). The listings hold
// the model weakly, so its release cancels them, as close() (the
// browser's disappearance) does; the transfers outlive the browser and
// end with their queue.
// Foundation only, for the model tests and the macOS viewer.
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
    private var cancels: [UUID: @Sendable () -> Void] = [:]

    @discardableResult
    func add<Success: Sendable, Failure: Error>(_ task: Task<Success, Failure>) -> UUID {
        let id = UUID()
        lock.lock()
        cancels[id] = { task.cancel() }
        lock.unlock()
        return id
    }

    func remove(_ id: UUID) {
        lock.lock()
        cancels[id] = nil
        lock.unlock()
    }

    func cancelAll() {
        lock.lock()
        let all = cancels.values
        cancels.removeAll()
        lock.unlock()
        for cancel in all { cancel() }
    }
}

@MainActor
final class GuestFolderModel: ObservableObject {
    enum State: Equatable {
        case loading, loaded, failed(GuestFileError)
    }

    let service: any GuestFileService
    /// The transfers: the sheet's queue, which the Apps section shares (a
    /// queue of its own without one)
    let transfers: GuestTransferQueue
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
    /// What to tell the user (an operation's failure or refusal)
    @Published var notice: GuestNotice?

    private let defaults: UserDefaults
    private let bag = GuestTaskBag()
    private var loadID = 0

    init(service: any GuestFileService, transfers: GuestTransferQueue? = nil, folder: String = GuestPath.storageRoot,
         defaults: UserDefaults = .standard) {
        self.service = service
        self.transfers = transfers ?? GuestTransferQueue()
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

    /// Whether a transfer works on the entry (or on something in it): a
    /// second operation on it is refused until that ends
    func busy(_ entry: GuestFileEntry) -> Bool { transfers.busy(entry.path) }

    /// The refusal's words
    static var busyText: String { String(localized: "A transfer is using this item. Try again once it ends.") }
    /// The same for something made in a folder a transfer deletes or
    /// exports
    static var folderBusyText: String {
        String(localized: "A transfer is deleting or sharing this folder. Try again once it ends.")
    }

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

    /// Ends the listings in progress (the browser went; the transfers go on)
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

    /// A transfer changed `folder`: listed again when it is the one shown
    private func changed(_ folder: String) {
        if folder == self.folder { load() }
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
        // not in a folder a transfer deletes or exports, nor the name an
        // import copies to
        let path = GuestPath.join(folder, name)
        if transfers.covers(folder) || transfers.busy(path) {
            notice = GuestNotice(title, transfers.covers(folder) ? Self.folderBusyText : Self.busyText)
            return false
        }
        let ok = await perform(title) {
            try await self.transfers.creating(path) { try await self.service.makeFolder(path) }
        }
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
        if busy(entry) {
            notice = GuestNotice(title, Self.busyText)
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
        // not the name a running import copies to (its final rename would
        // replace what is there)
        let to = GuestPath.join(entry.folder, name)
        if transfers.busy(to) {
            notice = GuestNotice(title, Self.busyText)
            return false
        }
        let ok = await perform(title) {
            try await self.transfers.creating(to) { try await self.service.rename(entry.path, to: to) }
        }
        await reload()
        return ok
    }

    /// Removes the entries: a file (or a link) at once, a folder with
    /// everything in it as a transfer in the queue; one a transfer works on
    /// is refused (and the ones after it stay)
    func delete(_ entries: [GuestFileEntry]) async {
        for e in entries where e.exactName {
            let title = String(localized: "“\(e.name)” was not deleted")
            if busy(e) {
                notice = GuestNotice(title, Self.busyText)
                break
            }
            if e.kind == .folder && !e.isLink {
                deleteFolder(e)
            } else if !(await perform(title, { try await self.service.remove(e.path) })) {
                break
            }
        }
        selection.subtract(entries.map(\.id))
        if selection.isEmpty { selecting = false }
        await reload()
    }

    private func deleteFolder(_ e: GuestFileEntry) {
        let service = service, path = e.path, folder = e.folder
        transfers.add(.deleting, name: e.name, paths: [path], cancellableRunning: false, work: { _ in
            try await service.remove(path)
        }, observer: { [weak self] item in
            guard item.ended, let self else { return }
            if case .failed(let error) = item.state {
                self.notice = GuestNotice(String(localized: "“\(item.progress.name)” was not deleted"), error)
            }
            self.changed(folder)
        })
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

    /// Copies the host's files into this folder, each a transfer at the
    /// queue's end (more of them join behind the ones queued), each under
    /// a name the folder does not have when its copy begins (its listing
    /// then: one that fails fails the import) and the storage takes (its
    /// refused characters as "_"), listed once it is in; refused in a
    /// folder a transfer deletes or exports; `scoped`: security-scoped
    /// URLs (a document picker's), accessed while each is copied
    func importFiles(_ urls: [URL], scoped: Bool) {
        guard !urls.isEmpty else { return }
        if transfers.covers(folder) {
            notice = GuestNotice(String(localized: "Nothing was imported"), Self.folderBusyText)
            return
        }
        let folder = folder
        let service = service
        for (i, url) in urls.enumerated() {
            let source = GuestPath.storageName(url.lastPathComponent)
            // until its copy begins, the folder it copies into ("folder/":
            // not its files, as its name is chosen then)
            transfers.add(.importing, name: source, index: i + 1, count: urls.count,
                          paths: [GuestPath.join(folder, "")], work: { [weak self] context in
                // a name neither the folder has now nor a rename or a new
                // folder in it creates meanwhile
                let path = try await context.choose(source, in: folder, index: i + 1, count: urls.count) {
                    try await service.list(folder)
                }
                let access = scoped && url.startAccessingSecurityScopedResource()
                defer { if access { url.stopAccessingSecurityScopedResource() } }
                try await GuestHostFiles.materialize(url)
                try await service.push(url, to: path, progress: context.progress())
                // listed now (the rest still to come)
                if let entry = try? await service.stat(path) { self?.arrived(entry, in: folder) }
            }, observer: { [weak self] item in
                guard item.ended, let self else { return }
                if case .failed(let error) = item.state {
                    self.notice = GuestNotice(String(localized: "“\(item.progress.name)” was not imported"), error)
                }
                // listed again once the last import into it ended
                let more = self.transfers.unfinished.contains {
                    $0.progress.kind == .importing && $0.paths.contains { $0.hasPrefix(GuestPath.join(folder, "")) }
                }
                if !more { self.changed(folder) }
            })
        }
    }

    /// An imported file in the listing (its folder still shown)
    private func arrived(_ entry: GuestFileEntry, in folder: String) {
        guard folder == self.folder else { return }
        var entries = listed.filter { $0.id != entry.id }
        entries.append(entry)
        listed = entries
    }

    /// The entries as host files (a folder as a zip archive of it) for the
    /// share sheet, a transfer at the queue's end: `share` gets them and
    /// their folder (its copies, to remove once the share sheet closed);
    /// a failure is the notice, a cancel leaves nothing
    func export(_ entries: [GuestFileEntry], share: @escaping @MainActor (_ files: [URL], _ folder: URL) -> Void) {
        guard !entries.isEmpty else { return }
        if let e = entries.first(where: busy) {
            notice = GuestNotice(String(localized: "“\(e.name)” cannot be shared"), Self.busyText)
            return
        }
        let service = service
        let name = entries.count == 1 ? entries[0].name : String(localized: "\(entries.count) items")
        transfers.add(.exporting, name: name, count: entries.count, paths: entries.map(\.path), work: { context in
            let dir = GuestHostFiles.exportDirectory()
            do {
                var urls: [URL] = []
                for (i, e) in entries.enumerated() {
                    context.show(e.name, index: i + 1, count: entries.count)
                    guard e.exactName else {
                        throw GuestFileError(.other, String(localized: "This name has characters the app cannot pass on."))
                    }
                    if e.kind == .folder {
                        urls.append(try await Self.exportFolder(service, e, into: dir, context))
                    } else {
                        guard GuestHostFiles.room(for: e.size) else {
                            throw GuestFileError(.other, String(localized: "This device has not enough free space for a copy of it."))
                        }
                        let out = dir.appendingPathComponent(e.name)
                        try await service.pull(e.path, to: out, progress: context.progress())
                        urls.append(out)
                    }
                }
                share(urls, dir)
            } catch {
                // nothing of a failed or cancelled export stays
                GuestHostFiles.removeExport(dir)
                throw error
            }
        }, observer: { [weak self] item in
            guard let self, case .failed(let error) = item.state else { return }
            self.notice = GuestNotice(String(localized: "“\(item.progress.name)” cannot be shared"), error)
        })
    }

    /// A folder's files pulled below `dir`, then zipped (the pulled tree
    /// removed either way)
    private static func exportFolder(_ service: any GuestFileService, _ entry: GuestFileEntry, into dir: URL,
                                     _ context: GuestTransferContext) async throws -> URL {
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
            try await service.pull(f.guest, to: f.host, progress: context.progress(offset: base, total: bytes))
            done += f.size
        }
        let zip = dir.appendingPathComponent(entry.name + ".zip")
        try await GuestHostFiles.zip(root, to: zip)
        return zip
    }

    /// A task of the model's, cancelled with it
    private func run(_ body: @escaping @MainActor () async -> Void) {
        bag.add(Task { @MainActor in await body() })
    }
}

/// The installs of APKs (the sheet's Apps and the browser's .apk files),
/// each a transfer in the queue (behind the transfers before it): its
/// state follows the queue's item; the installer's release leaves the
/// install to the queue
@MainActor
final class GuestApkInstaller: ObservableObject {
    enum State: Equatable {
        case idle
        /// waiting for its turn behind the transfers before it
        case queued(GuestTransfer)
        case working(GuestTransfer)
        case done(GuestInstallResult)
        case failed(GuestFileError)
    }

    let service: any GuestFileService
    let transfers: GuestTransferQueue
    @Published private(set) var state: State = .idle
    private var itemID: UUID?
    /// An iPhone's or iPad's (ApkArchive.installVerified)
    private let device: Bool

    init(service: any GuestFileService, transfers: GuestTransferQueue? = nil, device: Bool = GuestApkInstaller.onDevice) {
        self.service = service
        self.transfers = transfers ?? GuestTransferQueue()
        self.device = device
    }

    nonisolated static var onDevice: Bool {
#if os(iOS) && !targetEnvironment(simulator)
        true
#else
        false
#endif
    }

    /// Queued or running
    var working: Bool {
        switch state {
        case .queued, .working: true
        default: false
        }
    }

    /// The host's APK (a document picker's: security-scoped when `scoped`)
    func install(host url: URL, scoped: Bool) {
        let service = service, device = device
        start(name: url.lastPathComponent, paths: []) { progress in
            let access = scoped && url.startAccessingSecurityScopedResource()
            defer { if access { url.stopAccessingSecurityScopedResource() } }
            try await GuestHostFiles.materialize(url)
            let size = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize).map { UInt64($0) } ?? 0
            // the APK's directory read off the main actor
            let contents = await Task.detached(priority: .userInitiated) { ApkArchive.contents(url) }.value
            let verify = ApkArchive.installVerified(dexBytes: contents?.dexBytes, apkBytes: size,
                                                    baselineProfile: contents?.baselineProfile ?? false, device: device)
            return try await service.install(host: url, guest: nil, verify: verify, progress: progress)
        }
    }

    /// An APK in the guest's storage
    func install(guest entry: GuestFileEntry) {
        let service = service, device = device
        start(name: entry.name, paths: [entry.path]) { progress in
            let verify = ApkArchive.installVerified(dexBytes: nil, apkBytes: entry.size, device: device)
            return try await service.install(host: nil, guest: entry.path, verify: verify, progress: progress)
        }
    }

    func cancel() {
        if let itemID { transfers.cancel(itemID) }
    }

    /// Back to idle (the result read)
    func clear() {
        if !working { state = .idle }
    }

    private func start(name: String, paths: [String],
                       _ body: @escaping @MainActor (@escaping GuestFileProgress) async throws -> GuestInstallResult) {
        guard !working else { return }
        itemID = transfers.add(.installing, name: name, paths: paths, work: { context in
            context.installed(try await body(context.progress()))
        }, observer: { [weak self] item in self?.follow(item) })
    }

    /// The state of its item in the queue
    private func follow(_ item: GuestTransferQueue.Item) {
        switch item.state {
        case .queued:
            state = .queued(item.progress)
        case .running:
            state = .working(item.progress)
        case .done:
            state = .done(item.install ?? GuestInstallResult(installed: true))
            itemID = nil
        case .failed(let e):
            state = .failed(e)
            itemID = nil
        case .cancelled:
            state = .idle
            itemID = nil
        }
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

    /// An export's copies removed (its share sheet closed, or it failed)
    static func removeExport(_ dir: URL) {
        try? FileManager.default.removeItem(at: dir)
    }

    /// A fresh folder for an export (another export's share sheet may
    /// still show its own)
    static func exportDirectory() -> URL {
        let dir = exportBase.appendingPathComponent(UUID().uuidString, isDirectory: true)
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
