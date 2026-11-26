// SPDX-License-Identifier: GPL-2.0-or-later
//
// The transfers of the guest's files (README.md, Guest screen: Apps and
// the file browser): the browser's imports, exports (its shares) and
// folder deletes and the installs of APKs, run one at a time in the order
// they were asked for (as the runtime's lane of the guest's transfers
// runs them: van/vm.h, The guest's files), each listed with its state
// (queued, running with its progress, done, failed, cancelled) until it
// is cleared. A queued one's cancel takes it out; a running one's cancels
// its copy (a folder's delete has no cancel once it runs). The paths they
// work on are busy until they end: the browser refuses a second
// operation on them, on what is in them and on the folders they are in,
// a rename or a new folder that would create one of them, and anything
// made in a folder a transfer deletes or exports; an import chooses its
// name as no rename or new folder creates it meanwhile (creating).
// The settings sheet holds the queue (GuestSheetPresenter): its release
// cancels every transfer. The browser's listings and its other operations
// never wait for it. Foundation only, for the model tests and the macOS
// viewer.
import Foundation

/// What a transfer reaches as it runs: its progress callbacks and what it
/// shows
@MainActor
final class GuestTransferContext {
    fileprivate weak var queue: GuestTransferQueue?
    let id: UUID
    /// The file now (a late report of the one before is dropped)
    private var file = 0

    fileprivate init(queue: GuestTransferQueue, id: UUID) {
        self.queue = queue
        self.id = id
    }

    /// The file it copies now, its number of how many, and the guest path
    /// it works on from now on (nil: the paths stay)
    func show(_ name: String, index: Int = 1, count: Int = 1, path: String? = nil) {
        file += 1
        queue?.update(id) {
            $0.progress.name = name
            $0.progress.index = index
            $0.progress.count = count
            $0.progress.phase = .copy
            $0.progress.done = 0
            $0.progress.total = 0
            if let path { $0.paths = [path] }
        }
    }

    /// The progress callback of the copy now (offset: the bytes of the
    /// files before it, of total)
    func progress(offset: UInt64 = 0, total: UInt64 = 0) -> GuestFileProgress {
        let generation = file
        let relay = GuestProgressRelay { [weak self] phase, done, t in
            guard let self, self.file == generation else { return }
            self.queue?.update(self.id) { item in
                guard item.state == .running else { return }
                item.progress.phase = phase
                item.progress.done = offset + done
                item.progress.total = total > 0 ? total : t
            }
        }
        return relay.callback
    }

    /// An install's outcome
    func installed(_ result: GuestInstallResult) {
        queue?.update(id) { $0.install = result }
    }

    /// The path in `folder` a file named `name` is copied to, shown as the
    /// file it copies now: a name that neither the folder's listing (`list`,
    /// whose failure is the transfer's) nor a rename or new folder in it
    /// meanwhile (GuestTransferQueue.creating) has; from then on the path
    /// is this transfer's (busy)
    func choose(_ name: String, in folder: String, index: Int = 1, count: Int = 1,
                list: () async throws -> [GuestFileEntry]) async throws -> String {
        let mark = queue?.beginChoice() ?? 0
        defer { queue?.endChoice(mark) }
        var taken = Set(try await list().map(\.name))
        taken.formUnion(queue?.names(in: folder, since: mark) ?? [])
        let chosen = GuestFileNames.unique(name, taken: taken)
        let path = GuestPath.join(folder, chosen)
        show(chosen, index: index, count: count, path: path)
        return path
    }
}

@MainActor
final class GuestTransferQueue: ObservableObject {
    struct Item: Identifiable, Equatable {
        enum State: Equatable {
            case queued, running, done, failed(GuestFileError), cancelled
        }

        let id: UUID
        var state: State = .queued
        /// Its kind, the file now and its progress
        var progress: GuestTransfer
        /// The guest paths it works on (busy until it ended)
        var paths: [String]
        /// Whether it can be cancelled while it runs (a folder's delete
        /// cannot)
        var cancellableRunning: Bool
        /// An install's outcome
        var install: GuestInstallResult?

        var ended: Bool {
            switch state {
            case .queued, .running: false
            case .done, .failed, .cancelled: true
            }
        }

        var cancellable: Bool { state == .queued || (state == .running && cancellableRunning) }
    }

    /// The transfer's work (it throws GuestFileError(.cancelled) when it
    /// ended by its task's cancel)
    typealias Work = @MainActor (GuestTransferContext) async throws -> Void
    /// Called after each change of an item, its end too
    typealias Observer = @MainActor (Item) -> Void

    /// The ended ones the list keeps (the oldest go first)
    static let keptEnded = 30

    /// In the order they were asked for
    @Published private(set) var items: [Item] = []

    private var works: [UUID: Work] = [:]
    private var observers: [UUID: Observer] = [:]
    private var current: (id: UUID, task: Task<Void, Error>)?
    private var pumping = false
    private let bag = GuestTaskBag()
    /// The guest paths (lowercased) a rename or a new folder creates now:
    /// how many of them
    private var making: [String: Int] = [:]
    /// The ones created while an import chose its name, numbered
    private var made: [(number: Int, path: String)] = []
    private var makes = 0
    /// The choices of a name that run: the number of creations when each
    /// began
    private var choices: [Int] = []

    deinit {
        bag.cancelAll()
    }

    /// The ones not ended yet, in their order
    var unfinished: [Item] { items.filter { !$0.ended } }
    var active: Bool { items.contains { !$0.ended } }
    /// The one that runs
    var running: Item? { items.first { $0.state == .running } }

    func item(_ id: UUID) -> Item? { items.first { $0.id == id } }

    /// A transfer at the queue's end; it starts once the ones before it
    /// ended. name: what it shows until it runs; paths: the guest paths it
    /// works on
    @discardableResult
    func add(_ kind: GuestTransfer.Kind, name: String, index: Int = 1, count: Int = 1, paths: [String],
             cancellableRunning: Bool = true, work: @escaping Work, observer: Observer? = nil) -> UUID {
        let id = UUID()
        items.append(Item(id: id, progress: GuestTransfer(kind: kind, name: name, index: index, count: count),
                          paths: paths, cancellableRunning: cancellableRunning))
        works[id] = work
        if let observer { observers[id] = observer }
        observer?(items[items.count - 1])
        pump()
        return id
    }

    /// A queued one leaves the queue; a running one's copy is cancelled
    func cancel(_ id: UUID) {
        guard let item = item(id), item.cancellable else { return }
        if item.state == .queued {
            finish(id, .cancelled)
        } else if current?.id == id {
            current?.task.cancel()
        }
    }

    func cancelAll() {
        for item in items.reversed() where item.cancellable { cancel(item.id) }
    }

    /// The ended ones out of the list
    func clearEnded() {
        items.removeAll { $0.ended }
    }

    /// Whether an operation on path is refused: a transfer that has not
    /// ended works on it, on something in it, or on a folder it is in
    /// (without case, as the guest's storage folds it): a rename or a new
    /// folder that would create it too (the name a running import copies
    /// to, which its final rename would replace)
    func busy(_ path: String) -> Bool {
        let path = path.lowercased()
        return items.contains { item in
            !item.ended && item.paths.contains { p in
                let p = p.lowercased()
                return p == path || p.hasPrefix(path + "/") || path.hasPrefix(p + "/")
            }
        }
    }

    /// Whether a transfer that has not ended works on the folder itself or
    /// on a folder it is in (a folder's delete, its export): nothing is
    /// made in it
    func covers(_ folder: String) -> Bool {
        let folder = folder.lowercased()
        return items.contains { item in
            !item.ended && item.paths.contains { p in
                let p = p.lowercased()
                return p == folder || folder.hasPrefix(p + "/")
            }
        }
    }

    // ---- the names quick operations create (an import's choice) ----

    /// body, a quick operation that creates path (a rename's new name, a
    /// new folder): an import that chooses its name while it runs, or
    /// before the folder's listing showed it, does not choose it
    func creating(_ path: String, _ body: @MainActor () async throws -> Void) async throws {
        let key = path.lowercased()
        making[key, default: 0] += 1
        defer {
            making[key, default: 1] -= 1
            if making[key] == 0 { making[key] = nil }
            if !choices.isEmpty {
                makes += 1
                made.append((makes, key))
            }
        }
        try await body()
    }

    /// An import's choice of a name begins: its mark for names(in:since:)
    fileprivate func beginChoice() -> Int {
        choices.append(makes)
        return makes
    }

    fileprivate func endChoice(_ mark: Int) {
        if let i = choices.firstIndex(of: mark) { choices.remove(at: i) }
        let oldest = choices.min() ?? makes
        made.removeAll { $0.number <= oldest }
    }

    /// The names (lowercased) in folder that a rename or a new folder
    /// creates now or created since mark
    fileprivate func names(in folder: String, since mark: Int) -> Set<String> {
        let prefix = GuestPath.join(folder, "").lowercased()
        let paths = Array(making.keys) + made.filter { $0.number > mark }.map(\.path)
        return Set(paths.compactMap { p in
            guard p.hasPrefix(prefix) else { return nil }
            let name = p.dropFirst(prefix.count)
            return name.isEmpty || name.contains("/") ? nil : String(name)
        })
    }

    // ---- running them ----

    /// The runner, while there are queued ones (it holds the queue weakly
    /// between them: the queue's release cancels it)
    private func pump() {
        guard !pumping else { return }
        pumping = true
        bag.add(Task { @MainActor [weak self] in
            while let task = self?.startNext() {
                let result = await task.result
                self?.ended(result)
            }
            self?.pumping = false
        })
    }

    private func startNext() -> Task<Void, Error>? {
        guard let next = items.first(where: { $0.state == .queued }), let work = works[next.id] else { return nil }
        update(next.id) { $0.state = .running }
        let context = GuestTransferContext(queue: self, id: next.id)
        let task = Task { @MainActor in try await work(context) }
        bag.add(task)
        current = (next.id, task)
        return task
    }

    private func ended(_ result: Result<Void, Error>) {
        guard let id = current?.id else { return }
        current = nil
        switch result {
        case .success:
            finish(id, .done)
        case .failure(let error):
            let e = error as? GuestFileError ?? GuestFileError(.other, error.localizedDescription)
            finish(id, e.kind == .cancelled ? .cancelled : .failed(e))
        }
    }

    private func finish(_ id: UUID, _ state: Item.State) {
        works[id] = nil
        let observer = observers.removeValue(forKey: id)
        guard let i = items.firstIndex(where: { $0.id == id }) else { return }
        items[i].state = state
        let item = items[i]
        trim()
        observer?(item)
    }

    private func trim() {
        let ended = items.filter(\.ended)
        guard ended.count > Self.keptEnded else { return }
        let drop = Set(ended.prefix(ended.count - Self.keptEnded).map(\.id))
        items.removeAll { drop.contains($0.id) }
    }

    fileprivate func update(_ id: UUID, _ change: (inout Item) -> Void) {
        guard let i = items.firstIndex(where: { $0.id == id }) else { return }
        var item = items[i]
        change(&item)
        guard item != items[i] else { return }
        items[i] = item
        observers[id]?(item)
    }
}

/// A transfer's state in words
enum GuestTransferText {
    /// A transfer queued behind the ones before it
    static var waiting: String { String(localized: "Waiting for the transfers before it…") }

    /// A running transfer
    static func status(_ t: GuestTransfer) -> String {
        switch (t.kind, t.phase) {
        case (_, .queued):
            return String(localized: "Waiting for Android…")
        case (.deleting, _):
            return String(localized: "Deleting in Android…")
        case (.installing, .install):
            return String(localized: "Installing in Android…")
        case (.installing, .copy):
            return t.total > 0 ? String(localized: "Copying into Android: \(percent(t))")
                : String(localized: "Copying into Android…")
        case (.importing, _):
            return t.count > 1 ? String(localized: "Importing \(t.index) of \(t.count): \(percent(t))")
                : String(localized: "Importing: \(percent(t))")
        case (.exporting, _):
            return t.count > 1 ? String(localized: "Preparing \(t.index) of \(t.count): \(percent(t))")
                : String(localized: "Preparing: \(percent(t))")
        }
    }

    static func percent(_ t: GuestTransfer) -> String {
        (t.fraction ?? 0).formatted(.percent.precision(.fractionLength(0)))
    }

    /// An item of the queue: its wait, its progress or its end
    static func status(_ item: GuestTransferQueue.Item) -> String {
        switch item.state {
        case .queued: return waiting
        case .running: return status(item.progress)
        case .cancelled: return String(localized: "Cancelled")
        case .failed(let e): return e.localizedDescription
        case .done:
            switch item.progress.kind {
            case .importing: return String(localized: "Imported")
            case .exporting: return String(localized: "Ready to share")
            case .deleting: return String(localized: "Deleted")
            case .installing: return item.install?.text ?? String(localized: "The app is installed.")
            }
        }
    }
}
