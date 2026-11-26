// SPDX-License-Identifier: GPL-2.0-or-later
//
// The snapshots of the virtual devices (images/README.md, Snapshots; the
// Device tab's Snapshots row and sheet): each device's list, and the
// operations on them, one at a time, off the main actor: take (no storage
// resize pending and the free space checked first, then Android, when it
// runs the device, stopped: a power cut, as Stop is), restore (the snapshot
// checked first, a pending resize among the library's refusals, then
// Android stopped), rename and delete. A refusal comes before the stop: it
// leaves Android running. Every operation and its failure is a line of the
// device's logs/<image>/snapshots.log. Failures reach the sheet in plain
// words (`problem`). The listing also says how much space is free: a
// clone's blocks the device changes afterwards need new space, and a full
// volume fails Android's writes (`lowSpace`).
import Foundation

/// What the snapshots need of the guest session: whether it runs, the
/// device it runs, and its stop (GuestSession; the tests' stand-in)
@MainActor
protocol SnapshotGuest: AnyObject {
    var isActive: Bool { get }
    /// The instance directory's name of the device of the last start
    var snapshotDevice: String? { get }
    func stop()
}

extension GuestSession: SnapshotGuest {
    var snapshotDevice: String? { configuration?.image }
}

@MainActor
final class DeviceSnapshots: ObservableObject {
    /// A device's snapshots as last listed
    struct Listing: Equatable, Sendable {
        /// Newest first
        var snapshots: [DeviceSnapshot] = []
        /// The bytes only each snapshot holds now (by id): what deleting it
        /// frees; missing where the system cannot tell
        var own: [String: UInt64] = [:]
        /// The volume clones files: a snapshot shares its space with the device
        var cloning = true
        /// The listing failed: the library's message
        var error: String?
        /// The volume's free bytes when listed; nil when unknown
        var available: UInt64?

        var latest: DeviceSnapshot? { snapshots.first }
        /// The bytes the snapshots hold of their own (as far as known)
        var pinned: UInt64 { own.values.reduce(0, +) }
        /// Some snapshot shares blocks with the device (a clone)
        var sharesBlocks: Bool { snapshots.contains { $0.cloned } }
    }

    enum Kind: Equatable, Sendable {
        case taking, restoring, renaming, deleting
    }

    /// The operation in progress
    struct Running: Equatable, Sendable {
        /// The instance directory's name
        var instance: String
        var kind: Kind
        /// The snapshot's id (restore, rename, delete)
        var snapshot: String?
        /// 0...1 (take, restore)
        var fraction: Double = 0
    }

    /// A failure as the sheet shows it
    struct Problem: Identifiable, Equatable {
        let id = UUID()
        var title: String
        var message: String
    }

    @Published private(set) var listings: [String: Listing] = [:]
    @Published private(set) var running: Running?
    @Published var problem: Problem?

    let paths: AppPaths
    /// Called once an operation changed a device's files (the storage is
    /// measured again)
    var onChange: (() -> Void)?
    /// The text a snapshot's manifest names as its creator
    var creator = "VirtualAndroidNext"
    private var generations: [String: Int] = [:]
    /// The free space and the device's size (the tests give their own)
    var measureSpace: @Sendable (URL) -> Space = { DeviceSnapshots.space($0) }

    /// Free space kept beyond what a snapshot itself needs: the device's
    /// writes after it take new blocks of a cloned file
    nonisolated static let reserveBytes: UInt64 = 512 << 20

    init(paths: AppPaths) {
        self.paths = paths
    }

    // MARK: Listing

    func listing(for image: InstalledImage) -> Listing? {
        listings[image.dir.lastPathComponent]
    }

    /// Whether an operation runs on the image's device
    func isBusy(_ image: InstalledImage) -> Bool {
        running?.instance == image.dir.lastPathComponent
    }

    /// Whether a take or a restore runs on the image's device: the
    /// operations that hold the instance's lock, so the library refuses a
    /// storage grow, retry or cancel as busy meanwhile (the Storage sheet's
    /// words); a rename or a delete takes no lock
    func holdsInstanceLock(_ image: InstalledImage) -> Bool {
        Self.holdsInstanceLock(running, device: image.dir.lastPathComponent)
    }

    nonisolated static func holdsInstanceLock(_ running: Running?, device: String) -> Bool {
        guard let running, running.instance == device else { return false }
        switch running.kind {
        case .taking, .restoring: return true
        case .renaming, .deleting: return false
        }
    }

    /// Lists the image's device's snapshots in the background; only the
    /// newest listing of a device is kept
    func refresh(_ image: InstalledImage) {
        let name = image.dir.lastPathComponent
        let instance = paths.instance(for: image)
        generations[name, default: 0] += 1
        let generation = generations[name, default: 0]
        Task.detached(priority: .utility) { [weak self] in
            let listing = Self.read(instance)
            await self?.listed(listing, name: name, generation: generation)
        }
    }

    /// Lists the device's snapshots and waits for the listing, which it
    /// returns (and publishes unless a newer listing was asked for
    /// meanwhile: the caller acts on what it read)
    @discardableResult
    func reload(_ image: InstalledImage) async -> Listing {
        let name = image.dir.lastPathComponent
        let instance = paths.instance(for: image)
        generations[name, default: 0] += 1
        let generation = generations[name, default: 0]
        let listing = await Task.detached(priority: .userInitiated) { Self.read(instance) }.value
        listed(listing, name: name, generation: generation)
        return listing
    }

    /// Drops what is known of a device (its image was deleted)
    func forget(_ image: InstalledImage) {
        let name = image.dir.lastPathComponent
        generations[name, default: 0] += 1
        listings[name] = nil
    }

    private func listed(_ listing: Listing, name: String, generation: Int) {
        guard generations[name] == generation else { return }
        listings[name] = listing
    }

    nonisolated static func read(_ instance: URL) -> Listing {
        var l = Listing()
        l.cloning = canClone(instance)
        l.available = available(instance)
        guard FileManager.default.fileExists(atPath: instance.path) else { return l }
        do {
            l.snapshots = try Snapshots.list(instance: instance)
        } catch {
            l.error = error.localizedDescription
            return l
        }
        for s in l.snapshots {
            if let own = try? Snapshots.usage(instance: instance, id: s.id).own { l.own[s.id] = own }
        }
        return l
    }

    // MARK: Texts

    /// The Snapshots row's value: "None" or "3 snapshots, latest <date>"
    nonisolated static func summary(_ listing: Listing?) -> String {
        guard let listing, let latest = listing.latest else {
            return String(localized: "None", comment: "Device tab: a device without snapshots")
        }
        let date = latest.created.formatted(date: .abbreviated, time: .shortened)
        return String(localized: "\(listing.snapshots.count) snapshots, latest \(date)",
                      comment: "Device tab: the device's snapshots; their count, the newest one's date")
    }

    /// A snapshot's size in the list: its files' length and how much of it
    /// is its own (a clone shares the rest with the device)
    nonisolated static func sizeText(_ s: DeviceSnapshot, own: UInt64?) -> String {
        let size = ByteFormat.string(s.size)
        guard s.cloned else { return size }
        if let own, own > 0 {
            return String(localized: "\(size) · \(ByteFormat.string(own)) of its own",
                          comment: "A snapshot's size and the bytes only it holds")
        }
        return String(localized: "\(size) · shares its space with the device",
                      comment: "A snapshot's size; it holds no bytes of its own")
    }

    /// The name a snapshot gets when the user gives none: the date
    nonisolated static func defaultName(_ date: Date = Date()) -> String {
        date.formatted(date: .abbreviated, time: .shortened)
    }

    /// Little free space is left while a snapshot shares blocks with the
    /// device: what the device changes of them needs new space, and a full
    /// volume fails Android's writes (its data can be damaged)
    nonisolated static func lowSpace(_ listing: Listing?) -> Bool {
        guard let listing, listing.sharesBlocks, let free = listing.available else { return false }
        return free < reserveBytes
    }

    /// The free space a snapshot needs: a reserve where the volume clones
    /// (the clones take no space until the device writes), else the
    /// device's allocated bytes and the reserve
    nonisolated static func spaceNeeded(deviceAllocated: UInt64, canClone: Bool) -> UInt64 {
        canClone ? reserveBytes : deviceAllocated + reserveBytes
    }

    /// The failure of an operation in the user's words
    nonisolated static func problem(_ kind: Kind, _ failure: SnapshotFailure) -> (title: String, message: String) {
        let title: String
        switch kind {
        case .taking: title = String(localized: "Cannot take the snapshot")
        case .restoring: title = String(localized: "Cannot restore the snapshot")
        case .renaming: title = String(localized: "Cannot rename the snapshot")
        case .deleting: title = String(localized: "Cannot delete the snapshot")
        }
        let message: String
        switch failure {
        case .inUse:
            message = String(localized: "Android is using the device's storage. Stop Android, wait until it has stopped and try again.")
        case .otherImage:
            message = String(localized: "This snapshot was taken with another revision of the Android image. It can be restored only on a device of that image.")
        case .diskFull:
            message = String(localized: "There is not enough free space. Delete a snapshot or other data and try again.")
        case .cancelled:
            message = String(localized: "It was cancelled. The device's storage is unchanged.")
        case .growPending:
            message = String(localized: "A resize of the device's storage has not finished yet. Try again once it has applied or has been cancelled (Storage, Resize).",
                             comment: "Snapshots: refused while a grow of the storage has not applied (pending, tried again or given up)")
        case .other(let reason):
            message = reason
        }
        return (title, message)
    }

    // MARK: Operations

    /// Takes a snapshot of the image's device named `name` (blank: the
    /// date). No storage resize may be pending and the free space is
    /// checked first; then Android, when it runs this device, is stopped (a
    /// power cut, as Stop is). True when it was taken.
    @discardableResult
    func take(_ image: InstalledImage, name: String, session: (any SnapshotGuest)?) async -> Bool {
        guard running == nil else { return false }
        let device = image.dir.lastPathComponent
        let instance = paths.instance(for: image)
        let logs = paths.logs(for: image)
        running = Running(instance: device, kind: .taking)
        defer { running = nil }
        let label = name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? Self.defaultName() : name
        if await Task.detached(priority: .userInitiated, operation: { Self.growPending(instance) }).value {
            fail(.taking, .growPending, logs: logs)
            return false
        }
        let measure = measureSpace
        let space = await Task.detached(priority: .userInitiated) { measure(instance) }.value
        let needed = Self.spaceNeeded(deviceAllocated: space.deviceAllocated, canClone: space.canClone)
        if let free = space.available, free < needed {
            let message = String(localized: "A snapshot needs about \(ByteFormat.string(needed)) of free space; \(ByteFormat.string(free)) are free. Delete a snapshot or other data and try again.",
                                 comment: "Snapshots: the space needed, the space free")
            Self.log("take refused: \(ByteFormat.string(free)) free, \(ByteFormat.string(needed)) needed", logs: logs)
            problem = Problem(title: Self.problem(.taking, .diskFull).title, message: message)
            return false
        }
        guard await stopIfRunning(device, session, logs: logs) else {
            fail(.taking, .inUse, logs: logs)
            return false
        }
        let creator = self.creator
        let started = Date()
        let result = await Task.detached(priority: .userInitiated) { [weak self] () -> Result<String, Error> in
            var shown = -1.0
            do {
                return .success(try Snapshots.create(instance: instance, name: label, creator: creator) { _, done, total in
                    let f = total > 0 ? Double(done) / Double(total) : 0
                    if f - shown >= 0.01 || f >= 1 {
                        shown = f
                        Task { @MainActor [weak self] in self?.progressed(f) }
                    }
                    return true
                })
            } catch {
                return .failure(error)
            }
        }.value
        switch result {
        case .success(let id):
            let after = await Task.detached(priority: .utility) { measure(instance) }.value
            let usage = try? Snapshots.usage(instance: instance, id: id)
            Self.log("take: \(id) \"\(label)\" in \(Self.seconds(since: started)); its own \(Self.bytes(usage?.own)), "
                     + "allocated \(Self.bytes(usage?.allocated)); free \(Self.bytes(space.available)) before, "
                     + "\(Self.bytes(after.available)) after", logs: logs)
            await reload(image)
            onChange?()
            return true
        case .failure(let error):
            fail(.taking, SnapshotFailure(error), logs: logs)
            await reload(image)
            return false
        }
    }

    /// Replaces the device's storage with the snapshot's (after the user
    /// confirmed). The snapshot is checked first (of this image and
    /// revision, not damaged); then Android, when it runs this device, is
    /// stopped.
    @discardableResult
    func restore(_ image: InstalledImage, id: String, session: (any SnapshotGuest)?) async -> Bool {
        guard running == nil else { return false }
        let device = image.dir.lastPathComponent
        let instance = paths.instance(for: image)
        let logs = paths.logs(for: image)
        running = Running(instance: device, kind: .restoring, snapshot: id)
        defer { running = nil }
        let checked = await Task.detached(priority: .userInitiated) { () -> Result<Void, Error> in
            Result { try Snapshots.checkRestore(instance: instance, id: id) }
        }.value
        if case .failure(let error) = checked {
            fail(.restoring, SnapshotFailure(error), logs: logs)
            await reload(image)
            return false
        }
        guard await stopIfRunning(device, session, logs: logs) else {
            fail(.restoring, .inUse, logs: logs)
            return false
        }
        let started = Date()
        let measure = measureSpace
        let before = await Task.detached(priority: .utility) { measure(instance) }.value
        let userdata = instance.appendingPathComponent("userdata.img")
        let fileBefore = Self.fileNumber(userdata)
        let result = await Task.detached(priority: .userInitiated) { [weak self] () -> Result<Void, Error> in
            var shown = -1.0
            do {
                try Snapshots.restore(instance: instance, id: id) { _, done, total in
                    let f = total > 0 ? Double(done) / Double(total) : 0
                    if f - shown >= 0.01 || f >= 1 {
                        shown = f
                        Task { @MainActor [weak self] in self?.progressed(f) }
                    }
                    return true
                }
                return .success(())
            } catch {
                return .failure(error)
            }
        }.value
        switch result {
        case .success:
            let after = await Task.detached(priority: .utility) { measure(instance) }.value
            Self.log("restore: \(id) in \(Self.seconds(since: started)); free \(Self.bytes(before.available)) before, "
                     + "\(Self.bytes(after.available)) after; userdata.img file \(Self.number(fileBefore)) before, "
                     + "\(Self.number(Self.fileNumber(userdata))) after", logs: logs)
            await reload(image)
            onChange?()
            return true
        case .failure(let error):
            fail(.restoring, SnapshotFailure(error), logs: logs)
            await reload(image)
            return false
        }
    }

    @discardableResult
    func rename(_ image: InstalledImage, id: String, to name: String) async -> Bool {
        guard running == nil else { return false }
        let instance = paths.instance(for: image)
        let logs = paths.logs(for: image)
        let label = name.trimmingCharacters(in: .whitespacesAndNewlines)
        running = Running(instance: image.dir.lastPathComponent, kind: .renaming, snapshot: id)
        defer { running = nil }
        let result = await Task.detached(priority: .userInitiated) { () -> Result<Void, Error> in
            Result { try Snapshots.rename(instance: instance, id: id, to: label) }
        }.value
        await reload(image)
        if case .failure(let error) = result {
            fail(.renaming, SnapshotFailure(error), logs: logs)
            return false
        }
        Self.log("rename: \(id) to \"\(label)\"", logs: logs)
        return true
    }

    @discardableResult
    func delete(_ image: InstalledImage, id: String) async -> Bool {
        guard running == nil else { return false }
        let instance = paths.instance(for: image)
        let logs = paths.logs(for: image)
        running = Running(instance: image.dir.lastPathComponent, kind: .deleting, snapshot: id)
        defer { running = nil }
        let before = await Task.detached(priority: .utility) { Self.space(instance) }.value
        let result = await Task.detached(priority: .userInitiated) { () -> Result<Void, Error> in
            Result { try Snapshots.delete(instance: instance, id: id) }
        }.value
        await reload(image)
        if case .failure(let error) = result {
            fail(.deleting, SnapshotFailure(error), logs: logs)
            return false
        }
        let after = await Task.detached(priority: .utility) { Self.space(instance) }.value
        Self.log("delete: \(id); free \(Self.bytes(before.available)) before, \(Self.bytes(after.available)) after",
                 logs: logs)
        onChange?()
        return true
    }

    /// The launch arguments' snapshot actions (Debug builds; README.md,
    /// Launch arguments), before the device's start or, with a session,
    /// while Android runs: take a snapshot named `take`, restore the newest
    /// named `restore`, delete every one named `delete`, in this order
    func runLaunchActions(take: String?, restore: String?, delete: String?, image: InstalledImage,
                          session: (any SnapshotGuest)? = nil) async {
        let logs = paths.logs(for: image)
        if let session {
            Self.log("launch arguments while Android \(session.isActive ? "runs" : "is stopped")", logs: logs)
        }
        if let take {
            Self.log("launch argument: take \"\(take)\"", logs: logs)
            await self.take(image, name: take, session: session)
        }
        if let restore {
            if let s = await reload(image).snapshots.first(where: { $0.name == restore }) {
                Self.log("launch argument: restore \"\(restore)\" (\(s.id))", logs: logs)
                await self.restore(image, id: s.id, session: session)
            } else {
                Self.log("launch argument: no snapshot named \"\(restore)\" to restore", logs: logs)
            }
        }
        if let delete {
            for s in await reload(image).snapshots where s.name == delete {
                Self.log("launch argument: delete \"\(delete)\" (\(s.id))", logs: logs)
                await self.delete(image, id: s.id)
            }
        }
    }

    // MARK: Helpers

    private func progressed(_ f: Double) {
        guard var r = running, r.kind == .taking || r.kind == .restoring else { return }
        r.fraction = min(1, max(r.fraction, f))
        running = r
    }

    private func fail(_ kind: Kind, _ failure: SnapshotFailure, logs: URL) {
        let p = Self.problem(kind, failure)
        let what: String
        switch kind {
        case .taking: what = "take"
        case .restoring: what = "restore"
        case .renaming: what = "rename"
        case .deleting: what = "delete"
        }
        Self.log("\(what) failed: \(failure)", logs: logs)
        problem = Problem(title: p.title, message: p.message)
    }

    /// Stops Android when it runs the device (up to `stopWait`); false when
    /// it did not stop. The runtime lets go of the instance's lock before
    /// it reports the stop, so the operation can follow at once.
    private func stopIfRunning(_ device: String, _ session: (any SnapshotGuest)?, logs: URL) async -> Bool {
        guard let session, session.isActive, session.snapshotDevice == device else { return true }
        Self.log("stopping Android first", logs: logs)
        session.stop()
        let deadline = Date().addingTimeInterval(stopWait)
        while session.isActive {
            if Date() > deadline { return false }
            try? await Task.sleep(for: .milliseconds(200))
        }
        return true
    }

    /// How long a take or restore waits for Android to stop
    var stopWait: TimeInterval = 60

    struct Space: Sendable {
        /// The volume's free bytes; nil when unknown
        var available: UInt64?
        var canClone: Bool
        /// The device's own files (its directory without its snapshots)
        var deviceAllocated: UInt64
    }

    /// A grow of the device's storage has not applied (its record exists:
    /// pending, tried again or given up; images/README.md, Snapshots): the
    /// library refuses a take and a restore until a start applies it (after
    /// the Storage sheet's Try again where the runtime gave up) or the sheet
    /// cancels it. A record the library cannot read counts too.
    nonisolated static func growPending(_ instance: URL) -> Bool {
        do {
            return try Images.userdataInfo(instance: instance).grow != nil
        } catch {
            return FileManager.default.fileExists(atPath: instance.appendingPathComponent("userdata-grow.json").path)
        }
    }

    nonisolated static func space(_ instance: URL) -> Space {
        Space(available: available(instance), canClone: canClone(instance),
              deviceAllocated: InstanceUsage.measure(instance).allocated)
    }

    /// The free bytes of the instance's volume; nil when unknown
    nonisolated static func available(_ instance: URL) -> UInt64? {
        var probe = instance
        while !FileManager.default.fileExists(atPath: probe.path), probe.pathComponents.count > 1 {
            probe.deleteLastPathComponent()
        }
        let free = (try? probe.resourceValues(forKeys: [.volumeAvailableCapacityKey]))?.volumeAvailableCapacity
        return free.map { UInt64(max(0, $0)) }
    }

    nonisolated static func canClone(_ url: URL) -> Bool {
        var probe = url
        while !FileManager.default.fileExists(atPath: probe.path), probe.pathComponents.count > 1 {
            probe.deleteLastPathComponent()
        }
        return (try? probe.resourceValues(forKeys: [.volumeSupportsFileCloningKey]))?.volumeSupportsFileCloning ?? false
    }

    /// A file's number (its inode) on its volume; nil when it is missing.
    /// A restore puts another file in the device's place: the log says so.
    nonisolated static func fileNumber(_ url: URL) -> UInt64? {
        (try? FileManager.default.attributesOfItem(atPath: url.path)[.systemFileNumber] as? NSNumber)?.uint64Value
    }

    nonisolated private static func number(_ n: UInt64?) -> String {
        n.map { String($0) } ?? "none"
    }

    nonisolated private static func bytes(_ n: UInt64?) -> String {
        n.map { "\($0) bytes" } ?? "unknown"
    }

    nonisolated private static func seconds(since start: Date) -> String {
        String(format: "%.2f s", Date().timeIntervalSince(start))
    }

    /// A line of the device's snapshots.log (its log directory), with the time
    nonisolated static func log(_ line: String, logs: URL) {
        let fm = FileManager.default
        try? fm.createDirectory(at: logs, withIntermediateDirectories: true)
        let file = logs.appendingPathComponent("snapshots.log")
        let stamp = ISO8601DateFormatter().string(from: Date())
        let data = Data("\(stamp) \(line)\n".utf8)
        if let h = try? FileHandle(forWritingTo: file) {
            defer { try? h.close() }
            _ = try? h.seekToEnd()
            try? h.write(contentsOf: data)
        } else {
            try? data.write(to: file)
        }
    }
}
