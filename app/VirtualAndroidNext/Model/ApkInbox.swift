// SPDX-License-Identifier: GPL-2.0-or-later
//
// APK files opened from other apps (README.md, Open in): Files, Safari's
// downloads, Mail, WeChat's "Open in another app", the share sheet's
// "Open in" and "Copy to". Each file is made the app's own at once (iOS's
// copy, in Documents/Inbox or tmp/<bundle id>-Inbox, moved and removed
// also when that fails; any other URL copied: the sender's file may go),
// then asked about ("Install <name> on <device>?"); Install
// starts Android on that device when it is not running and waits for it
// (bounded), then installs through the guest's files (van_vm_install_apk:
// GuestApkInstaller, with its verify rule for big APKs on an iPhone),
// one after the other in the order they were answered; the result or the
// failure in the user's words, the app's copy deleted at the end. The
// device: the one whose Android runs, else the Device tab's. Foundation
// only, for the model tests; the app's glue to AppModel and GuestSession
// is UI/ApkInstallViews.swift.
import Foundation

/// Android on the device the files go to
enum ApkAndroidState: Equatable, Sendable {
    case running
    /// starting, booting, rebooting or stopping
    case busy
    /// not started, stopped
    case stopped
    /// its last start failed (the reason in the user's words)
    case failed(String)
}

/// What the inbox needs of the app: the device, its Android and its files
@MainActor
protocol ApkInstallDevice: AnyObject {
    /// The device's name for the question ("Android 17 · API 37.0"); nil:
    /// no device is installed
    var deviceName: String? { get }
    var android: ApkAndroidState { get }
    /// Starts Android on the device; nil when it starts, else why not (the
    /// user's words)
    func startAndroid() -> String?
    var files: any GuestFileService { get }
    /// An iPhone's or iPad's (the verify filter's rule)
    var onDevice: Bool { get }
}

/// Why a file was not installed
enum ApkInboxFailure: Equatable, Sendable {
    /// the file could not be made the app's own (the system's words)
    case receive(String)
    case noDevice
    /// Android could not be started (the app's words)
    case cannotStart(String)
    /// its start failed (the session's words)
    case startFailed(String)
    /// Android stopped while the install waited for it
    case stopped
    /// it did not run within the bound
    case timeout(minutes: Int)
    /// the transfer's error
    case transfer(GuestFileError)
    /// Android's installer refused it
    case installer(GuestInstallResult)
}

struct ApkInboxItem: Identifiable, Equatable, Sendable {
    enum State: Equatable, Sendable {
        /// the file is being made the app's own
        case receiving
        /// waits for Install or Cancel
        case asking
        /// Install was answered: Android starts, or is waited for
        case startingAndroid
        /// waits behind other transfers of the guest's files
        case queued
        /// the APK to Android (0...1, nil: not known)
        case copying(Double?)
        case installing
        case installed(GuestInstallResult)
        case failed(ApkInboxFailure)
        case cancelled
    }

    let id: UUID
    /// The file's name, as the sender gave it
    var name: String
    /// The app's copy
    var file: URL?
    var size: UInt64 = 0
    var manifest: ApkManifest?
    var state: State = .receiving

    var ended: Bool {
        switch state {
        case .installed, .failed, .cancelled: true
        default: false
        }
    }

    /// The question's subject: the app's label, else the file's name
    /// without .apk
    var title: String {
        if let label = manifest?.label, !label.isEmpty { return label }
        return name.lowercased().hasSuffix(".apk") ? String(name.dropLast(4)) : name
    }
}

@MainActor
final class ApkInbox: ObservableObject {
    @Published private(set) var items: [ApkInboxItem] = []
    /// The device the files go to (the app's glue; a file opened at a cold
    /// start may come before it is set: the question shows it once it is)
    var device: (any ApkInstallDevice)? {
        didSet { objectWillChange.send() }
    }
    /// The app's copies, one folder per file
    let folder: URL
    /// Where iOS copies a file another app opens in this one (moved from
    /// there): Documents/Inbox, and the `*-Inbox` folders of `temporary`
    /// (tmp/<bundle id>-Inbox)
    let systemInbox: URL?
    let temporary: URL?
    /// Android's start: at most this long
    var startTimeout: TimeInterval
    var pollInterval: Duration
    private let transfers = GuestTransferQueue()
    private var installers: [UUID: GuestApkInstaller] = [:]
    private var tasks: [UUID: Task<Void, Never>] = [:]
    /// The files being made the app's own (their paths): not swept
    private var receiving: Set<String> = []

    /// The folder's leftovers of an earlier process go (it never holds a
    /// file across launches); iOS's copies are not touched here, as a cold
    /// start's file is there before its URL comes (sweepSystemInbox)
    init(folder: URL = FileManager.default.temporaryDirectory.appendingPathComponent("ApkInbox", isDirectory: true),
         systemInbox: URL? = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first?
             .appendingPathComponent("Inbox", isDirectory: true),
         temporary: URL? = FileManager.default.temporaryDirectory,
         startTimeout: TimeInterval = 600, pollInterval: Duration = .seconds(1)) {
        self.folder = folder
        self.systemInbox = systemInbox
        self.temporary = temporary
        self.startTimeout = startTimeout
        self.pollInterval = pollInterval
        try? FileManager.default.removeItem(at: folder)
    }

    /// Something to show: files asked about, installing or with a result
    var shown: Bool { !items.isEmpty }
    /// A file still waits for an answer or is on its way
    var busy: Bool { items.contains { !$0.ended } }
    var asking: [ApkInboxItem] { items.filter { $0.state == .asking } }

    /// The name of the device the files go to
    var deviceName: String? { device?.deviceName }

    /// The device or its name changed (the installed images listed, a
    /// start, another device picked): the question shows the new one
    func deviceChanged() {
        objectWillChange.send()
    }

    // MARK: Files from other apps

    /// A file another app handed over (a file URL): made the app's own at
    /// once, then asked about; `install`: answered Install as soon as it is
    /// the app's (the debug launch argument -VANOpenURLInstall)
    @discardableResult
    func receive(_ url: URL, install: Bool = false) -> UUID {
        let id = UUID()
        items.append(ApkInboxItem(id: id, name: url.lastPathComponent))
        let dir = folder.appendingPathComponent(id.uuidString, isDirectory: true)
        let target = dir.appendingPathComponent(url.lastPathComponent.isEmpty ? "app.apk" : url.lastPathComponent)
        let inbox = systemInbox, temporary = temporary
        let source = url.resolvingSymlinksInPath().path
        receiving.insert(source)
        tasks[id] = Task { [weak self] in
            let outcome = await Task.detached(priority: .userInitiated) { () -> Result<(UInt64, ApkManifest?), Error> in
                do {
                    try Self.take(url, to: target, inbox: inbox, temporary: temporary)
                    let size = (try? target.resourceValues(forKeys: [.fileSizeKey]).fileSize).map { UInt64($0) } ?? 0
                    return .success((size, ApkManifest.read(target)))
                } catch {
                    return .failure(error)
                }
            }.value
            guard let self else { return }
            self.tasks[id] = nil
            self.receiving.remove(source)
            switch outcome {
            case .success(let (size, manifest)):
                // cancelled meanwhile: its copy goes
                guard self.item(id)?.state == .receiving,
                      self.update(id, { $0.file = target; $0.size = size; $0.manifest = manifest; $0.state = .asking })
                else { return Self.removeFolder(of: target) }
                if install { self.install(id) }
            case .failure(let error):
                Self.removeFolder(of: target)
                self.update(id) { $0.state = .failed(.receive(error.localizedDescription)) }
            }
        }
        return id
    }

    /// The sender's file at `target`: iOS's copy (systemFolder) moved, and
    /// removed when it cannot be (the app's container keeps no copy of
    /// it), its folder removed once empty; any other file copied (a cloud
    /// file downloaded first; security-scoped where the URL is)
    nonisolated static func take(_ url: URL, to target: URL, inbox: URL?, temporary: URL?) throws {
        let fm = FileManager.default
        if let system = systemFolder(of: url, inbox: inbox, temporary: temporary) {
            defer { removeIfEmpty(system) }
            do {
                try fm.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
                try fm.moveItem(at: url, to: target)
            } catch {
                try? fm.removeItem(at: url)
                throw error
            }
            return
        }
        try fm.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        var coordinated: NSError?
        var failure: Error?
        NSFileCoordinator().coordinate(readingItemAt: url, options: .withoutChanges, error: &coordinated) { readable in
            do {
                try fm.copyItem(at: readable, to: target)
            } catch {
                failure = error
            }
        }
        if let error = coordinated ?? failure { throw error }
    }

    /// The folder of iOS's copy that holds `url`: `inbox` (Documents/Inbox)
    /// or a `*-Inbox` folder of `temporary`; nil for any other URL (the
    /// sender's own file)
    nonisolated static func systemFolder(of url: URL, inbox: URL?, temporary: URL?) -> URL? {
        let path = url.resolvingSymlinksInPath().path
        if let inbox, path.hasPrefix(inbox.resolvingSymlinksInPath().path + "/") { return inbox }
        guard let temporary else { return nil }
        let tmp = temporary.resolvingSymlinksInPath().path + "/"
        guard path.hasPrefix(tmp) else { return nil }
        let rest = path.dropFirst(tmp.count).split(separator: "/", omittingEmptySubsequences: false)
        guard rest.count >= 2, let first = rest.first, first.hasSuffix("-Inbox"), first.count > 6 else { return nil }
        return temporary.appendingPathComponent(String(first), isDirectory: true)
    }

    /// The folder removed when it is empty, never its contents (rmdir(2):
    /// a file iOS puts there meanwhile stays)
    @discardableResult
    nonisolated static func removeIfEmpty(_ folder: URL) -> Bool {
        rmdir(folder.path) == 0
    }

    /// iOS's copies of APKs left in Documents/Inbox (a launch that ended
    /// before its file was taken) deleted, but for the files being taken
    /// and `keeping`; the Inbox removed once empty. Called when the app
    /// goes to the background, when no open-in waits to be handed over
    /// (Documents/Inbox is in the device's backup; tmp's copies are left
    /// to iOS, which empties tmp, and to the app's own pickers)
    func sweepSystemInbox(keeping: [URL] = []) {
        guard let inbox = systemInbox else { return }
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: inbox.path) else { return }
        let kept = Set(keeping.map { $0.resolvingSymlinksInPath().path }).union(receiving)
        for name in names where name.lowercased().hasSuffix(".apk") {
            let url = inbox.appendingPathComponent(name)
            var isFolder: ObjCBool = false
            guard fm.fileExists(atPath: url.path, isDirectory: &isFolder), !isFolder.boolValue,
                  !kept.contains(url.resolvingSymlinksInPath().path) else { continue }
            try? fm.removeItem(at: url)
        }
        Self.removeIfEmpty(inbox)
    }

    // MARK: Answers

    /// Install: Android started when it does not run, then the install
    func install(_ id: UUID) {
        guard item(id)?.state == .asking else { return }
        update(id) { $0.state = .startingAndroid }
        tasks[id] = Task { [weak self] in await self?.run(id) }
    }

    func installAll() {
        for item in asking { install(item.id) }
    }

    /// Cancel: a question or a wait dropped, an install's transfer
    /// cancelled (the guest's installer may still finish it: the runtime's
    /// rule); its copy deleted at its end
    func cancel(_ id: UUID) {
        guard let state = item(id)?.state else { return }
        switch state {
        case .receiving, .asking, .startingAndroid:
            end(id, .cancelled)
        case .queued, .copying, .installing:
            installers[id]?.cancel()
        case .installed, .failed, .cancelled:
            break
        }
    }

    /// The ended files out of the list
    func clearEnded() {
        items.removeAll { $0.ended }
    }

    // MARK: The install

    private func run(_ id: UUID) async {
        guard let device, device.deviceName != nil else { return end(id, .failed(.noDevice)) }
        // Android on the device, started when it is stopped or failed
        switch device.android {
        case .stopped, .failed:
            if let why = device.startAndroid() { return end(id, .failed(.cannotStart(why))) }
        case .running, .busy:
            break
        }
        let deadline = Date().addingTimeInterval(startTimeout)
        while device.android != .running {
            if Task.isCancelled { return }
            if case .failed(let why) = device.android { return end(id, .failed(.startFailed(why))) }
            if device.android == .stopped { return end(id, .failed(.stopped)) }
            if Date() >= deadline {
                return end(id, .failed(.timeout(minutes: Int((startTimeout / 60).rounded(.up)))))
            }
            try? await Task.sleep(for: pollInterval)
        }
        guard !Task.isCancelled, item(id)?.state == .startingAndroid, let file = item(id)?.file else { return }
        let installer = GuestApkInstaller(service: device.files, transfers: transfers, device: device.onDevice)
        installers[id] = installer
        update(id) { $0.state = .queued }
        installer.install(host: file, scoped: false)
        // the installer's states as the item's, until it ended
        var started = false
        while !Task.isCancelled {
            switch installer.state {
            case .idle:
                // back to idle once its queue's item was cancelled
                if started { return end(id, .cancelled) }
            case .queued:
                started = true
                update(id) { $0.state = .queued }
            case .working(let t):
                started = true
                update(id) {
                    switch t.phase {
                    case .install: $0.state = .installing
                    case .queued: $0.state = .queued
                    case .copy: $0.state = .copying(t.fraction)
                    }
                }
            case .done(let result):
                return end(id, result.installed ? .installed(result) : .failed(.installer(result)))
            case .failed(let error):
                return end(id, error.kind == .cancelled ? .cancelled : .failed(.transfer(error)))
            }
            try? await Task.sleep(for: .milliseconds(100))
        }
    }

    /// The file's end: its state, its copy deleted
    private func end(_ id: UUID, _ state: ApkInboxItem.State) {
        tasks[id]?.cancel()
        tasks[id] = nil
        installers[id] = nil
        let file = item(id)?.file
        update(id) {
            $0.state = state
            $0.file = nil
        }
        if let file { Self.removeFolder(of: file) }
    }

    nonisolated private static func removeFolder(of file: URL) {
        try? FileManager.default.removeItem(at: file.deletingLastPathComponent())
    }

    private func item(_ id: UUID) -> ApkInboxItem? { items.first { $0.id == id } }

    /// false when the item is gone (cleared)
    @discardableResult
    private func update(_ id: UUID, _ change: (inout ApkInboxItem) -> Void) -> Bool {
        guard let i = items.firstIndex(where: { $0.id == id }) else { return false }
        var item = items[i]
        change(&item)
        if item != items[i] { items[i] = item }
        return true
    }
}

/// The question, the states and the failures in the user's words
enum ApkInboxText {
    /// "Install “K-9 Mail” on Android 17 · API 37.0?"
    static func question(_ item: ApkInboxItem, device: String, bundle: Bundle = .main, locale: Locale = .current) -> String {
        String(localized: "Install “\(item.title)” on \(device)?", bundle: bundle, locale: locale,
               comment: "Open in: the question; the app, the device")
    }

    /// What is known of the file: its package, version and size
    static func details(_ item: ApkInboxItem, bundle: Bundle = .main, locale: Locale = .current) -> String {
        var parts: [String] = []
        if let m = item.manifest, !m.package.isEmpty { parts.append(m.package) }
        if let v = item.manifest?.versionName, !v.isEmpty {
            parts.append(String(localized: "version \(v)", bundle: bundle, locale: locale,
                                comment: "Open in: an APK's versionName"))
        }
        if item.size > 0 { parts.append(ByteFormat.string(item.size)) }
        if parts.isEmpty { parts.append(item.name) }
        return parts.joined(separator: " · ")
    }

    static func state(_ item: ApkInboxItem, bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch item.state {
        case .receiving:
            String(localized: "Receiving the file…", bundle: bundle, locale: locale, comment: "Open in: a state")
        case .asking:
            String(localized: "Waiting for your answer", bundle: bundle, locale: locale, comment: "Open in: a state")
        case .startingAndroid:
            String(localized: "Starting Android…", bundle: bundle, locale: locale, comment: "Open in: a state")
        case .queued:
            String(localized: "Waiting for other transfers…", bundle: bundle, locale: locale, comment: "Open in: a state")
        case .copying(let f):
            if let f {
                String(localized: "Copying to Android… \(f.formatted(.percent.precision(.fractionLength(0)).locale(locale)))",
                       bundle: bundle, locale: locale, comment: "Open in: a state; the share copied")
            } else {
                String(localized: "Copying to Android…", bundle: bundle, locale: locale, comment: "Open in: a state")
            }
        case .installing:
            String(localized: "Installing…", bundle: bundle, locale: locale, comment: "Open in: a state")
        case .installed(let r):
            r.text
        case .failed(let f):
            String(localized: "Not installed: \(failure(f, bundle: bundle, locale: locale))", bundle: bundle,
                   locale: locale, comment: "Open in: a failure; the reason")
        case .cancelled:
            String(localized: "Cancelled.", bundle: bundle, locale: locale)
        }
    }

    static func failure(_ f: ApkInboxFailure, bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch f {
        case .receive(let why):
            String(localized: "The file could not be received: \(why)", bundle: bundle, locale: locale,
                   comment: "Open in: the system's reason")
        case .noDevice:
            String(localized: "No Android device is installed. Install an image on the Images tab first.",
                   bundle: bundle, locale: locale, comment: "Open in: no device")
        case .cannotStart(let why):
            why
        case .startFailed(let why):
            String(localized: "Android did not start: \(why)", bundle: bundle, locale: locale,
                   comment: "Open in: the session's reason")
        case .stopped:
            String(localized: "Android stopped before the app was installed.", bundle: bundle, locale: locale,
                   comment: "Open in")
        case .timeout(let minutes):
            String(localized: "Android did not start within \(minutes) minutes.", bundle: bundle, locale: locale,
                   comment: "Open in: the bound of the wait")
        case .transfer(let error):
            error.fullText
        case .installer(let result):
            result.text
        }
    }
}
