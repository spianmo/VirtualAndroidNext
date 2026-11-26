// SPDX-License-Identifier: GPL-2.0-or-later
//
// Android's notifications in the iPhone's Notification Centre (README.md,
// Host bridges, Notifications): the runtime's notification() calls
// (van_vm_host version 8: the notification helper in Android passes every
// notification Android shows) become local notifications of this app, one
// thread per Android app, removed when Android removes them; a tap opens
// Android's screen and fires the notification's content intent
// (van_vm_notification_open()). GuestNotificationModel decides (pure, unit
// tested): nothing while Android's screen shows (Android's shade is
// enough) or iOS refuses, no copy of what was there before the channel
// connected, the same content once, Android's silent ones and those past
// an app's alert budget quietly, and none past an app's minute limit.
// Android's image of a notification (its picture, large icon, sender's
// avatar or app's icon: van_vm_notification.image) goes as the local
// notification's attachment (GuestNotificationImage: a file in the app's
// temporary directory, which iOS moves into its store; iOS shows it on
// the right and larger when expanded; the left icon is always the app's);
// a missing, oversized or unreadable one leaves the notification without.
// GuestNotifications runs its actions on a notification centre (iOS's,
// GuestSystemNotificationCenter, in the app; a fake in the tests).
import Foundation
#if canImport(VanVM)
import VanVM
#elseif canImport(VanVMTypes)
import VanVMTypes
#endif
#if canImport(UserNotifications) && os(iOS)
import UserNotifications
#endif

/// Android's image of a notification (van_vm_notification.image, POSTED),
/// checked: some bytes, at most maxBytes, a PNG or a JPEG, a kind of vm.h's
struct GuestNotificationImage: Equatable, Sendable {
    /// van/vm.h, enum van_vm_notification_image
    enum Kind: UInt32, Sendable {
        /// The notification's large icon
        case large = 1
        /// A conversation's: its last message's sender's avatar
        case sender = 2
        /// The posting app's icon
        case app = 3
        /// A big-picture notification's picture
        case picture = 4

        var logName: String {
            switch self {
            case .large: "large icon"
            case .sender: "sender"
            case .app: "app icon"
            case .picture: "picture"
            }
        }
    }

    enum Format: Sendable {
        case png, jpeg
    }

    /// The runtime's bound (guest_notifications.h, kMaxImage)
    static let maxBytes = 65535
    /// The attachment's identifier in a notification's content
    static let attachmentIdentifier = "android-image"

    let data: Data
    /// The runtime's id of it: the same id, the same bytes
    let id: String
    let kind: Kind
    let format: Format

    init?(data: Data, id: String, kind: UInt32) {
        guard !data.isEmpty, data.count <= Self.maxBytes, !id.isEmpty, let k = Kind(rawValue: kind) else { return nil }
        let head = [UInt8](data.prefix(8))
        if head == [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a] {
            format = .png
        } else if head.count >= 3, head[0] == 0xff, head[1] == 0xd8, head[2] == 0xff {
            format = .jpeg
        } else {
            return nil
        }
        self.data = data
        self.id = id
        self.kind = k
    }

    var fileExtension: String { format == .png ? "png" : "jpg" }
    /// Its uniform type (UNNotificationAttachmentOptionsTypeHintKey)
    var typeIdentifier: String { format == .png ? "public.png" : "public.jpeg" }

    /// Where the attachments' files are written (iOS moves each into its
    /// store when it takes the notification; what is left is removed)
    static var directory: URL {
        FileManager.default.temporaryDirectory.appendingPathComponent("android-notification-images", isDirectory: true)
    }

    /// The image as a new file in dir (made where missing) for one
    /// attachment: <name>.png or .jpg
    func write(into dir: URL, name: String = UUID().uuidString) throws -> URL {
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let url = dir.appendingPathComponent(name).appendingPathExtension(fileExtension)
        try data.write(to: url, options: .atomic)
        return url
    }

    /// The files a run before this process left
    static func removeFiles(in dir: URL = directory) {
        try? FileManager.default.removeItem(at: dir)
    }
}

/// One of Android's notifications as the runtime passes it (van_vm_notification, POSTED)
struct GuestNotification: Equatable, Sendable {
    var key: String
    var package: String
    /// The app's name in Android's language
    var app: String
    var title: String
    var text: String
    /// When the app posted it (Android's clock, ms since 1970)
    var postTimeMs: Int64 = 0
    /// VAN_VM_NOTIFICATION_SILENT, _HISTORY, _ALERT_ONCE
    var flags: UInt32 = 0
    /// Its image (nil: none, or one that was not a PNG or JPEG within the bound)
    var image: GuestNotificationImage?

    var silent: Bool { flags & 1 != 0 }
    var history: Bool { flags & 2 != 0 }
    var alertOnce: Bool { flags & 4 != 0 }
}

/// The notification helper's state (van/vm.h, enum van_vm_notifications_state)
enum GuestNotificationsLink: Int32, Sendable {
    /// No helper (off, or removed)
    case none = 0
    /// Its channel is up: notifications come
    case connected = 1
    /// Installed and allowed, its channel not up yet (or again)
    case connecting = 2
    /// Its access turned off in Android's Settings (the runtime does not
    /// allow it again)
    case revoked = 3
    /// Not installed or allowed in this Android (the runtime's detail says why)
    case unavailable = 4

    var logName: String {
        switch self {
        case .none: "none"
        case .connected: "connected"
        case .connecting: "connecting"
        case .revoked: "turned off in Android's Settings"
        case .unavailable: "unavailable"
        }
    }
}

/// The runtime's calls as Swift values
enum GuestNotificationEvent: Equatable, Sendable {
    case posted(GuestNotification)
    case removed(key: String, reason: Int32)
    /// The channel's list at its connection was sent (count of them)
    case synced(count: UInt32)
    /// A tap's outcome ("sent": its content intent fired)
    case opened(key: String, result: String)
    case state(GuestNotificationsLink, detail: String)

#if canImport(VanVM) || canImport(VanVMTypes)
    /// van_vm_notification's fields, copied (its strings are valid during the call only)
    static func from(_ n: van_vm_notification) -> GuestNotificationEvent? {
        func s(_ p: UnsafePointer<CChar>?) -> String { p.map { String(cString: $0) } ?? "" }
        switch n.kind {
        case Int32(VAN_VM_NOTIFICATION_POSTED.rawValue):
            return .posted(GuestNotification(key: s(n.key), package: s(n.package), app: s(n.app), title: s(n.title),
                                             text: s(n.text), postTimeMs: n.post_time_ms, flags: n.flags,
                                             image: image(n)))
        case Int32(VAN_VM_NOTIFICATION_REMOVED.rawValue):
            return .removed(key: s(n.key), reason: n.reason)
        case Int32(VAN_VM_NOTIFICATION_SYNCED.rawValue):
            return .synced(count: n.count)
        case Int32(VAN_VM_NOTIFICATION_OPENED.rawValue):
            return .opened(key: s(n.key), result: s(n.detail))
        case Int32(VAN_VM_NOTIFICATION_STATE.rawValue):
            return .state(GuestNotificationsLink(rawValue: n.state) ?? .unavailable, detail: s(n.detail))
        default:
            return nil
        }
    }

    /// The post's image, copied (nil: none, a struct without the fields, too large, not an image)
    static func image(_ n: van_vm_notification) -> GuestNotificationImage? {
        guard n.size >= UInt64(MemoryLayout<van_vm_notification>.size), let p = n.image, n.image_size > 0,
              n.image_size <= UInt64(GuestNotificationImage.maxBytes) else { return nil }
        let id = n.image_id.map { String(cString: $0) } ?? ""
        return GuestNotificationImage(data: Data(bytes: p, count: Int(n.image_size)), id: id, kind: n.image_kind)
    }
#endif
}

/// One local notification of the app for one of Android's
struct GuestNotificationRequest: Equatable, Sendable {
    /// GuestNotificationModel.identifier(key): the same key replaces it
    var identifier: String
    /// The Android app's package: one thread per app
    var thread: String
    /// The app's name; the notification's title; its text
    var title: String
    var subtitle: String
    var body: String
    /// Into the list without a banner or a sound (Android's silent ones,
    /// those past an app's alert budget, an update that alerts once)
    var passive: Bool
    var key: String
    var package: String
    /// Android's image: the attachment (nil: none)
    var image: GuestNotificationImage?
}

enum GuestNotificationAction: Equatable, Sendable {
    case deliver(GuestNotificationRequest)
    case remove([String])
}

/// The decisions, pure: what of Android's notifications goes to iOS's
/// notification centre and what leaves it.
/// - Nothing is delivered while Android's screen shows (screenVisible: the
///   guest screen up and the app active; Android's shade is enough), while
///   iOS refuses the app notifications (authorized false), or for one that
///   was there when the channel connected (HISTORY: after a boot those are
///   old, Android shows them already); each is noted as seen, so the same
///   content is not delivered later; a copy delivered before with other
///   content is updated (quietly) where it was a history one.
/// - The same key with the same content (app, title, text, its image's
///   id) is delivered once; new content replaces the copy (the same
///   identifier). The image goes with every delivery as its attachment.
/// - Per Android app and rolling minute: at most alertsPerMinute
///   deliveries alert (a banner and a sound), the rest of that minute's go
///   quietly into the list (passive), as do Android's silent ones and an
///   update of an alert-once one; past postsPerMinute deliveries a
///   minute an app's are dropped (a flood), not noted as seen, so a later
///   update can still come.
/// - Android's removal removes the copy; at the channel's list (synced) the
///   copies of notifications no longer in it are removed (Android removed
///   them while no channel was up); the helper off or turned off in
///   Android's Settings, and the run's end (Android's notifications go with
///   it), remove every copy.
struct GuestNotificationModel: Sendable {
    static let alertsPerMinute = 5
    static let postsPerMinute = 20
    static let window: TimeInterval = 60
    static let prefix = "van.notification."

    var screenVisible = false
    var authorized = false
    private(set) var link = GuestNotificationsLink.none

    private struct Seen: Equatable {
        var content: String
        var delivered: Bool
    }

    private var seen: [String: Seen] = [:]
    private var historyKeys: Set<String> = []
    private var posts: [String: [Date]] = [:]
    private var alerts: [String: [Date]] = [:]

    static func identifier(_ key: String) -> String { prefix + key }

    /// The Android key of one of the app's identifiers (nil: not a guest notification)
    static func key(of identifier: String) -> String? {
        identifier.hasPrefix(prefix) ? String(identifier.dropFirst(prefix.count)) : nil
    }

    /// A key for the session log: its package (the key's second "|" field,
    /// "?" without one) and "#" with 8 hex digits of the key's FNV-1a
    /// (32-bit, of its UTF-8; the runtime's and the helper's logs give the
    /// same), never the key, whose tag is the posting app's own string
    static func logLabel(_ key: String) -> String {
        var h: UInt32 = 0x811c_9dc5
        for b in key.utf8 {
            h ^= UInt32(b)
            h = h &* 0x0100_0193
        }
        let fields = key.split(separator: "|", omittingEmptySubsequences: false)
        let package = fields.count >= 3 && !fields[1].isEmpty ? String(fields[1].prefix(160)) : "?"
        let hex = String(h, radix: 16)
        return package + " #" + String(repeating: "0", count: 8 - hex.count) + hex
    }

    /// How the app's notification delegate presents a notification while
    /// the app is in the foreground: Android's copies as the model made
    /// them (a passive one in the list only, else a banner with its
    /// sound), any other of the app's notifications as iOS would in the
    /// background (banner, list, sound and badge)
    enum Foreground: Equatable { case list, banner, standard }
    static func foreground(identifier: String, passive: Bool) -> Foreground {
        guard key(of: identifier) != nil else { return .standard }
        return passive ? .list : .banner
    }

    /// The keys of the copies iOS has
    var delivered: [String] { seen.filter(\.value.delivered).keys.sorted() }

    mutating func handle(_ event: GuestNotificationEvent, now: Date) -> [GuestNotificationAction] {
        switch event {
        case .posted(let n):
            return posted(n, now: now)
        case .removed(let key, _):
            return forget([key])
        case .synced:
            // copies of notifications not in the channel's list are gone
            let stale = seen.keys.filter { !historyKeys.contains($0) }
            historyKeys = []
            return forget(stale)
        case .opened:
            return []
        case .state(let l, _):
            link = l
            return l == .revoked || l == .none ? forget(Array(seen.keys)) : []
        }
    }

    /// The run ended: Android's notifications went with it
    mutating func endRun() -> [GuestNotificationAction] {
        historyKeys = []
        posts = [:]
        alerts = [:]
        link = .none
        return forget(Array(seen.keys))
    }

    /// The Android key a tap of this identifier opens
    func tapped(_ identifier: String) -> String? { Self.key(of: identifier) }

    private mutating func forget(_ keys: [String]) -> [GuestNotificationAction] {
        var ids: [String] = []
        for k in keys.sorted() {
            if seen.removeValue(forKey: k)?.delivered == true { ids.append(Self.identifier(k)) }
        }
        return ids.isEmpty ? [] : [.remove(ids)]
    }

    private static func prune(_ times: [Date]?, now: Date) -> [Date] {
        (times ?? []).filter { now.timeIntervalSince($0) < window }
    }

    private mutating func posted(_ n: GuestNotification, now: Date) -> [GuestNotificationAction] {
        if n.history { historyKeys.insert(n.key) }
        let content = [n.app, n.title, n.text, n.image?.id ?? ""].joined(separator: "\n")
        let before = seen[n.key]
        if before?.content == content { return [] }
        let wasDelivered = before?.delivered ?? false
        if screenVisible || !authorized || n.history {
            // old, or seen in Android: noted; a copy iOS has is updated
            // quietly where it is a history one (the channel came back)
            guard n.history, wasDelivered, authorized else {
                seen[n.key] = Seen(content: content, delivered: wasDelivered)
                return []
            }
            seen[n.key] = Seen(content: content, delivered: true)
            return [.deliver(request(n, passive: true))]
        }
        var p = Self.prune(posts[n.package], now: now)
        guard p.count < Self.postsPerMinute else {
            posts[n.package] = p
            return []
        }
        var a = Self.prune(alerts[n.package], now: now)
        let passive = n.silent || a.count >= Self.alertsPerMinute || (n.alertOnce && before != nil)
        if !passive { a.append(now) }
        p.append(now)
        posts[n.package] = p
        alerts[n.package] = a
        seen[n.key] = Seen(content: content, delivered: true)
        return [.deliver(request(n, passive: passive))]
    }

    private func request(_ n: GuestNotification, passive: Bool) -> GuestNotificationRequest {
        // a notification with a text alone: the text is the notification
        GuestNotificationRequest(identifier: Self.identifier(n.key), thread: n.package,
                                 title: n.app.isEmpty ? n.package : n.app, subtitle: n.title, body: n.text,
                                 passive: passive, key: n.key, package: n.package, image: n.image)
    }
}

/// Where the requests go (main queue): iOS's notification centre in the
/// app (GuestSystemNotificationCenter); a fake in the tests
protocol GuestNotificationCenter: AnyObject {
    func add(_ request: GuestNotificationRequest)
    func remove(_ identifiers: [String])
}

/// The bridge: the runtime's calls (its thread) hop to the main queue and go
/// through the model to the centre; the guest screen's visibility, iOS's
/// answer and the run's end come from GuestSession (main queue).
final class GuestNotifications: @unchecked Sendable {
    // main queue
    private(set) var model = GuestNotificationModel()
    var center: (any GuestNotificationCenter)?
    /// A line for the session log
    var onLog: (@MainActor @Sendable (String) -> Void)?
    /// The helper's state changed
    var onLink: (@MainActor @Sendable (GuestNotificationsLink, String) -> Void)?
    var clock: @Sendable () -> Date = { Date() }
    private var counts = (posted: 0, delivered: 0, removed: 0, images: 0)

    /// The runtime's call, on its thread: copied, then handled on the main queue
    func guestNotified(_ event: GuestNotificationEvent) {
        DispatchQueue.main.async { MainActor.assumeIsolated { self.handle(event) } }
    }

    @MainActor
    func handle(_ event: GuestNotificationEvent) {
        switch event {
        case .posted(let n):
            counts.posted += 1
            if n.image != nil { counts.images += 1 }
            if counts.posted <= 10 || counts.posted % 100 == 0 {
                let image = n.image.map { ", \($0.kind.logName) \($0.fileExtension) \($0.data.count) bytes" } ?? ""
                onLog?("notifications: posted \(n.package) (flags \(n.flags)\(n.history ? ", there before" : "")\(image))")
            }
        case .removed(let key, let reason):
            if model.delivered.contains(key) { onLog?("notifications: removed in Android (reason \(reason))") }
        case .synced(let count):
            onLog?("notifications: Android's list at the connection: \(count)")
        case .opened(let key, let result):
            onLog?("notifications: opened \(GuestNotificationModel.logLabel(key)): \(result)")
        case .state(let link, let detail):
            onLog?("notifications: \(link.logName)\(detail.isEmpty ? "" : " (\(detail))")")
            onLink?(link, detail)
        }
        run(model.handle(event, now: clock()))
    }

    /// Android's screen shows (the guest screen up, the app active)
    @MainActor
    func setVisible(_ visible: Bool) {
        model.screenVisible = visible
    }

    /// iOS lets the app post notifications
    @MainActor
    func setAuthorized(_ authorized: Bool) {
        if authorized != model.authorized { onLog?("notifications: iOS \(authorized ? "allows" : "refuses") them") }
        model.authorized = authorized
    }

    /// The runs ended: every copy removed
    @MainActor
    func endRun() {
        if counts.posted > 0 {
            onLog?("notifications: at the end: \(counts.posted) from Android (\(counts.images) with an image), "
                   + "\(counts.delivered) to iOS, \(counts.removed) removed")
        }
        counts = (0, 0, 0, 0)
        run(model.endRun())
        onLink?(.none, "")
    }

    /// The Android key of a tapped notification of the app (nil: not one of Android's)
    @MainActor
    func tapped(_ identifier: String) -> String? { model.tapped(identifier) }

    @MainActor
    private func run(_ actions: [GuestNotificationAction]) {
        for a in actions {
            switch a {
            case .deliver(let r):
                counts.delivered += 1
                center?.add(r)
            case .remove(let ids):
                counts.removed += ids.count
                center?.remove(ids)
            }
        }
    }
}

#if canImport(UserNotifications) && os(iOS)
/// iOS's notification centre: each request as a local notification of the
/// app, delivered at once; after each the session log has how many of
/// Android's iOS shows (its delivered list: the on-device check)
final class GuestSystemNotificationCenter: GuestNotificationCenter {
    /// A line for the session log (main queue)
    var onLog: (@MainActor @Sendable (String) -> Void)?

    func add(_ r: GuestNotificationRequest) {
        let c = UNMutableNotificationContent()
        c.title = r.title
        c.subtitle = r.subtitle
        c.body = r.body
        c.threadIdentifier = r.thread
        c.interruptionLevel = r.passive ? .passive : .active
        c.sound = r.passive ? nil : .default
        c.userInfo = [GuestNotificationTaps.keyInfo: r.key, "van.package": r.package]
        let log = onLog
        var file: URL?
        var unattached: String?
        do {
            if let a = try Self.attachment(r, file: &file) { c.attachments = [a] }
        } catch {
            unattached = "notifications: an image not attached: \(error.localizedDescription)"
        }
        let request = UNNotificationRequest(identifier: r.identifier, content: c, trigger: nil)
        let kind = (r.passive ? "quiet" : "alerting") + (c.attachments.isEmpty ? "" : ", with its image")
        let thread = r.thread
        let written = file
        let notAttached = unattached
        // iOS schedules nothing of a request whose attachment it refuses:
        // that one goes again without its image
        let plain = c.attachments.isEmpty ? nil : Self.Plain(request: Self.withoutImage(request))
        UNUserNotificationCenter.current().add(request) { error in
            // iOS moved the file into its store when it took the request; a refused one's is left
            if let written { try? FileManager.default.removeItem(at: written) }
            let before = [notAttached].compactMap { $0 }
            guard let error, let plain else {
                let refused = error.map { ["notifications: iOS refused one: \($0.localizedDescription)"] } ?? []
                Self.report(before + refused, kind: kind, thread: thread, log: log)
                return
            }
            let failed = before + ["notifications: iOS refused one with its image (\(error.localizedDescription)): "
                                   + "sent without it"]
            UNUserNotificationCenter.current().add(plain.request) { again in
                let refused = again.map { ["notifications: iOS refused one: \($0.localizedDescription)"] } ?? []
                Self.report(failed + refused, kind: "without its image", thread: thread, log: log)
            }
        }
    }

    /// A request for the completion handlers (UNNotificationRequest is immutable)
    private struct Plain: @unchecked Sendable {
        let request: UNNotificationRequest
    }

    /// The request without its attachments
    private static func withoutImage(_ r: UNNotificationRequest) -> UNNotificationRequest {
        let c = (r.content.mutableCopy() as? UNMutableNotificationContent) ?? UNMutableNotificationContent()
        c.attachments = []
        return UNNotificationRequest(identifier: r.identifier, content: c, trigger: nil)
    }

    /// The add's lines and the count of Android's copies iOS shows (the session log)
    private static func report(_ failed: [String], kind: String, thread: String,
                               log: (@MainActor @Sendable (String) -> Void)?) {
        delivered { ids in
            let count = ids.count
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    for line in failed { log?(line) }
                    log?("notifications: iOS's Notification Centre has \(count) of Android's (\(kind), thread \(thread))")
                }
            }
        }
    }

    /// The request's image as an attachment (nil: none); file: the file written for it
    static func attachment(_ r: GuestNotificationRequest, file: inout URL?) throws -> UNNotificationAttachment? {
        guard let image = r.image else { return nil }
        let url = try image.write(into: GuestNotificationImage.directory)
        file = url
        return try UNNotificationAttachment(identifier: GuestNotificationImage.attachmentIdentifier, url: url,
                                            options: [UNNotificationAttachmentOptionsTypeHintKey: image.typeIdentifier])
    }

    func remove(_ identifiers: [String]) {
        let center = UNUserNotificationCenter.current()
        center.removeDeliveredNotifications(withIdentifiers: identifiers)
        center.removePendingNotificationRequests(withIdentifiers: identifiers)
    }

    /// The copies a run before this process left (Android's notifications
    /// went with that run), and its images' files
    static func removeAll() {
        GuestNotificationImage.removeFiles()
        UNUserNotificationCenter.current().getDeliveredNotifications { list in
            let ids = list.map(\.request.identifier).filter { GuestNotificationModel.key(of: $0) != nil }
            if !ids.isEmpty { UNUserNotificationCenter.current().removeDeliveredNotifications(withIdentifiers: ids) }
        }
    }

    /// The identifiers of Android's notifications in the centre now (the
    /// session log's debug dump)
    static func delivered(_ done: @escaping @Sendable ([String]) -> Void) {
        UNUserNotificationCenter.current().getDeliveredNotifications { list in
            done(list.map(\.request.identifier).filter { GuestNotificationModel.key(of: $0) != nil })
        }
    }
}

/// iOS's permission for the app's notifications
enum GuestNotificationPermission {
    static func current() async -> GuestPermission {
        let s = await UNUserNotificationCenter.current().notificationSettings()
        switch s.authorizationStatus {
        case .authorized, .provisional, .ephemeral: return .granted
        case .notDetermined: return .undecided
        default: return .denied
        }
    }

    /// iOS's prompt (once; later calls answer at once), up to `seconds`
    static func request(seconds: Double = 300) async -> GuestPermission {
        let granted = await awaitBounded(seconds: seconds) {
            (try? await UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .sound, .badge]))
                ?? false
        }
        if let granted { return granted ? .granted : .denied }
        return await current()
    }
}

/// Taps of Android's notifications (the app's one UNUserNotificationCenter
/// delegate, set before the app finished launching): the Android key to
/// open, handed to `onOpen` (RootView: Android's screen, then
/// GuestSession.openNotification), or kept until it is set (a tap that
/// launched the app). In the foreground the app's notifications show as
/// `GuestNotificationModel.foreground` says (Android's as banners, passive
/// ones in the list only; any other as iOS shows it in the background); a
/// tap of a notification that is not Android's is not handled here.
final class GuestNotificationTaps: NSObject, UNUserNotificationCenterDelegate, @unchecked Sendable {
    static let shared = GuestNotificationTaps()
    static let keyInfo = "van.key"
    // main queue
    var onOpen: (@MainActor (String) -> Void)? {
        didSet {
            if let onOpen, let key = pending {
                pending = nil
                MainActor.assumeIsolated { onOpen(key) }
            }
        }
    }
    private var pending: String?

    static func install() {
        UNUserNotificationCenter.current().delegate = shared
    }

    func userNotificationCenter(_ center: UNUserNotificationCenter, willPresent notification: UNNotification,
                                withCompletionHandler done: @escaping (UNNotificationPresentationOptions) -> Void) {
        switch GuestNotificationModel.foreground(identifier: notification.request.identifier,
                                                 passive: notification.request.content.interruptionLevel == .passive) {
        case .list: done([.list])
        case .banner: done([.banner, .list, .sound])
        case .standard: done([.banner, .list, .sound, .badge])
        }
    }

    func userNotificationCenter(_ center: UNUserNotificationCenter, didReceive response: UNNotificationResponse,
                                withCompletionHandler done: @escaping () -> Void) {
        let id = response.notification.request.identifier
        let key = response.notification.request.content.userInfo[Self.keyInfo] as? String
            ?? GuestNotificationModel.key(of: id)
        if response.actionIdentifier == UNNotificationDefaultActionIdentifier, let key {
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    if let onOpen = self.onOpen {
                        onOpen(key)
                    } else {
                        self.pending = key
                    }
                }
            }
        }
        done()
    }
}
#endif
