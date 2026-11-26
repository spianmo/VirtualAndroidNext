// SPDX-License-Identifier: GPL-2.0-or-later
//
// Android's notifications in the iPhone's Notification Centre
// (VirtualAndroidNext/Bridges/GuestNotifications.swift; README.md, Host
// bridges, Notifications) without a guest: the model's decisions (one
// thread per Android app, the same key replaced, the same content once,
// Android's removal removing the copy, the channel's list dropping copies
// of notifications gone meanwhile, the helper off or turned off in
// Android's Settings and the run's end removing every copy; nothing while
// Android's screen shows or iOS refuses, and none of what was there before
// the channel connected; Android's silent ones and those past 5 a minute of
// an app quiet, past 20 a minute of an app none; a tap's identifier back to
// its key; a key in the session log as its package and hash, never its
// tag; the foreground presentation, Android's as the model made them and
// any other of the app's as iOS shows them), Android's image of a notification (a PNG or JPEG within 65535
// bytes and of a kind of vm.h's, else none; written as the attachment's
// file; carried by each delivery, its id part of the content),
// van_vm_notification's fields as events (its image copied; none past the
// bound or without the struct's fields), the bridge on the main
// queue to a centre (a fake), the switch (off by default, its plan only
// with iOS's permission, iOS asked only for it), the van_vm_host of a plan
// (ON with the callback, else OFF) and the card's line for the helper
// turned off in Android's Settings.
import Foundation
import VanVMTypes
import XCTest

final class GuestNotificationsTests: XCTestCase {
    typealias Model = GuestNotificationModel

    private func posted(_ key: String, pkg: String = "com.example.chat", app: String = "Chat", title: String = "Ann",
                        text: String = "Hi", flags: UInt32 = 0) -> GuestNotificationEvent {
        .posted(GuestNotification(key: key, package: pkg, app: app, title: title, text: text, postTimeMs: 1, flags: flags))
    }

    private func ready() -> Model {
        var m = Model()
        m.authorized = true
        m.screenVisible = false
        _ = m.handle(.state(.connected, detail: ""), now: Date(timeIntervalSince1970: 0))
        return m
    }

    private func delivered(_ actions: [GuestNotificationAction]) -> [GuestNotificationRequest] {
        actions.compactMap { if case .deliver(let r) = $0 { return r } else { return nil } }
    }

    private let t0 = Date(timeIntervalSince1970: 1_000)

    func testOneThreadPerAppAndTheKeyReplaced() {
        var m = ready()
        let a = delivered(m.handle(posted("0|com.example.chat|1|null|10100"), now: t0))
        XCTAssertEqual(a.count, 1)
        XCTAssertEqual(a[0].identifier, "van.notification.0|com.example.chat|1|null|10100")
        XCTAssertEqual(a[0].thread, "com.example.chat")
        XCTAssertEqual(a[0].title, "Chat")
        XCTAssertEqual(a[0].subtitle, "Ann")
        XCTAssertEqual(a[0].body, "Hi")
        XCTAssertFalse(a[0].passive)
        // another app: its own thread
        let b = delivered(m.handle(posted("0|com.example.mail|7|null|10101", pkg: "com.example.mail", app: "Mail"),
                                   now: t0))
        XCTAssertEqual(b.first?.thread, "com.example.mail")
        // the same content again: nothing; new content: the same identifier
        XCTAssertEqual(m.handle(posted("0|com.example.chat|1|null|10100"), now: t0), [])
        let c = delivered(m.handle(posted("0|com.example.chat|1|null|10100", text: "Hi again"), now: t0))
        XCTAssertEqual(c.map(\.identifier), ["van.notification.0|com.example.chat|1|null|10100"])
        XCTAssertEqual(c.first?.body, "Hi again")
        // an update of an alert-once one: quiet
        let d = delivered(m.handle(posted("0|com.example.chat|1|null|10100", text: "Hi 3", flags: 4), now: t0))
        XCTAssertEqual(d.first?.passive, true)
        // without an app name: the package
        let e = delivered(m.handle(posted("0|p|1|null|1", pkg: "p", app: ""), now: t0))
        XCTAssertEqual(e.first?.title, "p")
        XCTAssertEqual(Set(m.delivered), ["0|com.example.chat|1|null|10100", "0|com.example.mail|7|null|10101",
                                          "0|p|1|null|1"])
    }

    func testRemovals() {
        var m = ready()
        _ = m.handle(posted("a"), now: t0)
        _ = m.handle(posted("b"), now: t0)
        XCTAssertEqual(m.handle(.removed(key: "a", reason: 10), now: t0), [.remove(["van.notification.a"])])
        XCTAssertEqual(m.handle(.removed(key: "a", reason: 10), now: t0), [], "once")
        XCTAssertEqual(m.handle(.removed(key: "never", reason: 2), now: t0), [])
        // the channel came back: its list has c (shown before) but not b,
        // which Android removed meanwhile
        XCTAssertEqual(delivered(m.handle(posted("c", flags: 2), now: t0)), [], "there before: no copy")
        XCTAssertEqual(m.handle(.synced(count: 1), now: t0), [.remove(["van.notification.b"])])
        XCTAssertEqual(m.delivered, [])
        // the helper turned off in Android's Settings: every copy goes
        _ = m.handle(posted("d"), now: t0)
        XCTAssertEqual(m.handle(.state(.revoked, detail: ""), now: t0), [.remove(["van.notification.d"])])
        XCTAssertEqual(m.link, .revoked)
        // off (none) too, and the run's end
        _ = m.handle(.state(.connected, detail: ""), now: t0)
        _ = m.handle(posted("e"), now: t0)
        XCTAssertEqual(m.handle(.state(.none, detail: ""), now: t0), [.remove(["van.notification.e"])])
        _ = m.handle(.state(.connected, detail: ""), now: t0)
        _ = m.handle(posted("f"), now: t0)
        _ = m.handle(posted("g"), now: t0)
        XCTAssertEqual(m.endRun(), [.remove(["van.notification.f", "van.notification.g"])])
        XCTAssertEqual(m.endRun(), [])
        // connecting, unavailable and an open keep the copies
        _ = m.handle(posted("h"), now: t0)
        XCTAssertEqual(m.handle(.state(.connecting, detail: ""), now: t0), [])
        XCTAssertEqual(m.handle(.state(.unavailable, detail: "x"), now: t0), [])
        XCTAssertEqual(m.handle(.opened(key: "h", result: "sent"), now: t0), [])
        XCTAssertEqual(m.delivered, ["h"])
    }

    func testVisibilityAndPermission() {
        var m = ready()
        // Android's screen shows: no copy, but seen (not delivered later)
        m.screenVisible = true
        XCTAssertEqual(m.handle(posted("a"), now: t0), [])
        m.screenVisible = false
        XCTAssertEqual(m.handle(posted("a"), now: t0), [], "seen in Android already")
        XCTAssertEqual(delivered(m.handle(posted("a", text: "new"), now: t0)).count, 1, "new content: a copy")
        // iOS refuses: none
        m.authorized = false
        XCTAssertEqual(m.handle(posted("b"), now: t0), [])
        m.authorized = true
        // what was there before the channel connected: no copy
        XCTAssertEqual(m.handle(posted("c", flags: 2), now: t0), [])
        // ... but a copy iOS has of it is updated quietly (the channel came back)
        let again = delivered(m.handle(posted("a", text: "newer", flags: 2), now: t0))
        XCTAssertEqual(again.first?.passive, true)
        XCTAssertEqual(again.first?.body, "newer")
        // the removal of one never copied: nothing
        XCTAssertEqual(m.handle(.removed(key: "c", reason: 1), now: t0), [])
        // Android's silent ones: quiet
        XCTAssertEqual(delivered(m.handle(posted("s", flags: 1), now: t0)).first?.passive, true)
    }

    func testRateLimit() {
        var m = ready()
        var alerting = 0, quiet = 0
        for i in 0..<25 {
            for r in delivered(m.handle(posted("k\(i)"), now: t0.addingTimeInterval(Double(i)))) {
                if r.passive { quiet += 1 } else { alerting += 1 }
            }
        }
        XCTAssertEqual(alerting, Model.alertsPerMinute, "5 alert a minute")
        XCTAssertEqual(quiet, Model.postsPerMinute - Model.alertsPerMinute, "the rest of the 20 quiet")
        XCTAssertFalse(m.delivered.contains("k24"), "past 20 a minute: dropped")
        // another app has its own budget
        XCTAssertEqual(delivered(m.handle(posted("x", pkg: "other"), now: t0.addingTimeInterval(25))).first?.passive,
                       false)
        // a minute later the app alerts again, and a dropped key can still come
        let later = t0.addingTimeInterval(90)
        let r = delivered(m.handle(posted("k24"), now: later))
        XCTAssertEqual(r.first?.passive, false)
    }

    // ---- Android's image ----

    private static let pngBytes = Data([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 13]
                                       + Array("IHDR".utf8) + [0, 0, 0, 144, 0, 0, 0, 144, 8, 6, 0, 0, 0])
    private static let jpegBytes = Data([0xff, 0xd8, 0xff, 0xe0, 0, 16] + Array("JFIF".utf8) + [0, 1, 1, 0])

    private func image(_ data: Data = pngBytes, id: String = "0123456789abcdef0123456789abcdef",
                       kind: UInt32 = 1) -> GuestNotificationImage? {
        GuestNotificationImage(data: data, id: id, kind: kind)
    }

    func testImagesChecked() throws {
        let png = try XCTUnwrap(image())
        XCTAssertEqual(png.format, .png)
        XCTAssertEqual(png.kind, .large)
        XCTAssertEqual(png.fileExtension, "png")
        XCTAssertEqual(png.typeIdentifier, "public.png")
        let jpeg = try XCTUnwrap(image(Self.jpegBytes, kind: 4))
        XCTAssertEqual(jpeg.format, .jpeg)
        XCTAssertEqual(jpeg.kind, .picture)
        XCTAssertEqual(jpeg.fileExtension, "jpg")
        XCTAssertEqual(jpeg.typeIdentifier, "public.jpeg")
        XCTAssertEqual(image(kind: 2)?.kind, .sender)
        XCTAssertEqual(image(kind: 3)?.kind, .app)
        // none: empty, past 65535 bytes, not a PNG or JPEG, another kind, no id
        XCTAssertNil(image(Data()))
        var big = Self.pngBytes
        big.append(Data(count: GuestNotificationImage.maxBytes + 1 - big.count))
        XCTAssertEqual(big.count, 65536)
        XCTAssertNil(image(big))
        XCTAssertNotNil(image(big.prefix(65535)))
        XCTAssertNil(image(Data("GIF89a and more".utf8)))
        XCTAssertNil(image(kind: 0))
        XCTAssertNil(image(kind: 5))
        XCTAssertNil(image(id: ""))
    }

    func testAttachmentFileWritten() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("van-images-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: dir) }
        let png = try XCTUnwrap(image())
        let a = try png.write(into: dir)
        XCTAssertEqual(a.pathExtension, "png")
        XCTAssertEqual(a.deletingLastPathComponent().standardizedFileURL, dir.standardizedFileURL)
        XCTAssertEqual(try Data(contentsOf: a), Self.pngBytes)
        // one file per attachment (iOS moves each into its store)
        let b = try png.write(into: dir)
        XCTAssertNotEqual(a, b)
        let jpeg = try XCTUnwrap(image(Self.jpegBytes, kind: 4)).write(into: dir, name: "n")
        XCTAssertEqual(jpeg.lastPathComponent, "n.jpg")
        XCTAssertEqual(try Data(contentsOf: jpeg), Self.jpegBytes)
        XCTAssertEqual(GuestNotificationImage.attachmentIdentifier, "android-image")
        XCTAssertEqual(GuestNotificationImage.directory.lastPathComponent, "android-notification-images")
        // what a run left goes at the next launch
        GuestNotificationImage.removeFiles(in: dir)
        XCTAssertFalse(FileManager.default.fileExists(atPath: dir.path))
    }

    func testDeliveriesCarryTheImage() throws {
        var m = ready()
        let png = try XCTUnwrap(image(kind: 3))
        func post(_ key: String, text: String = "Hi", image: GuestNotificationImage?, flags: UInt32 = 0)
            -> GuestNotificationEvent {
            .posted(GuestNotification(key: key, package: "com.example.chat", app: "Chat", title: "Ann", text: text,
                                      postTimeMs: 1, flags: flags, image: image))
        }
        let a = delivered(m.handle(post("k", image: png), now: t0))
        XCTAssertEqual(a.count, 1)
        XCTAssertEqual(a.first?.image, png)
        XCTAssertEqual(a.first?.identifier, "van.notification.k")
        XCTAssertEqual(a.first?.thread, "com.example.chat")
        // the same content and image: once; another image (its id): again, the same identifier
        XCTAssertEqual(m.handle(post("k", image: png), now: t0), [])
        let other = try XCTUnwrap(image(id: "ffffffffffffffffffffffffffffffff", kind: 1))
        let b = delivered(m.handle(post("k", image: other), now: t0))
        XCTAssertEqual(b.map(\.identifier), ["van.notification.k"])
        XCTAssertEqual(b.first?.image?.kind, .large)
        // none: a delivery without an attachment
        let c = delivered(m.handle(post("k2", image: nil), now: t0))
        XCTAssertEqual(c.count, 1)
        XCTAssertNil(c.first?.image)
        // a history one updating a copy iOS has (quietly) keeps its image
        let d = delivered(m.handle(post("k2", text: "new", image: png, flags: 2), now: t0))
        XCTAssertEqual(d.first?.passive, true)
        XCTAssertEqual(d.first?.image, png)
    }

    func testTapsAndIdentifiers() {
        let m = ready()
        XCTAssertEqual(m.tapped("van.notification.0|com.example.chat|1|null|10100"), "0|com.example.chat|1|null|10100")
        XCTAssertNil(m.tapped("another.app.notification"))
        XCTAssertEqual(Model.key(of: Model.identifier("-1|android|19|null|1000")), "-1|android|19|null|1000")
        // the foreground: Android's as the model made them, any other as iOS shows it
        XCTAssertEqual(Model.foreground(identifier: Model.identifier("k"), passive: false), .banner)
        XCTAssertEqual(Model.foreground(identifier: Model.identifier("k"), passive: true), .list)
        XCTAssertEqual(Model.foreground(identifier: "van.call.incoming", passive: false), .standard)
        XCTAssertEqual(Model.foreground(identifier: "van.call.incoming", passive: true), .standard)
        // a key in the log: its package and FNV-1a ("a": e40c292c), never its tag
        XCTAssertEqual(Model.logLabel("a"), "? #e40c292c")
        XCTAssertEqual(Model.logLabel(""), "? #811c9dc5")
        // the same as the runtime's and the helper's (their tests pin it too)
        XCTAssertEqual(Model.logLabel("0|com.example.mail|7|ann@example.org|10123"), "com.example.mail #c1ce2180")
        XCTAssertEqual(Model.logLabel("a|b"), "? #294c7dd6")  // no second "|": no package
    }

    /// van_vm_notification's fields as events (VanVMTypes: vm.h's types)
    func testEventsFromTheRuntimesStruct() {
        func with(_ kind: van_vm_notification_kind, _ body: (inout van_vm_notification) -> Void = { _ in })
            -> GuestNotificationEvent? {
            "k".withCString { k in
                "pkg".withCString { p in
                    "App".withCString { a in
                        "T".withCString { t in
                            "X 中文".withCString { x in
                                "sent".withCString { d in
                                    var n = van_vm_notification()
                                    n.size = UInt64(MemoryLayout<van_vm_notification>.size)
                                    n.kind = Int32(kind.rawValue)
                                    n.key = k
                                    n.package = p
                                    n.app = a
                                    n.title = t
                                    n.text = x
                                    n.detail = d
                                    n.flags = 3
                                    n.reason = 18
                                    n.count = 4
                                    n.post_time_ms = 1795663502615
                                    n.state = 3
                                    body(&n)
                                    return GuestNotificationEvent.from(n)
                                }
                            }
                        }
                    }
                }
            }
        }
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_POSTED),
                       .posted(GuestNotification(key: "k", package: "pkg", app: "App", title: "T", text: "X 中文",
                                                 postTimeMs: 1795663502615, flags: 3)))
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_REMOVED), .removed(key: "k", reason: 18))
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_SYNCED), .synced(count: 4))
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_OPENED), .opened(key: "k", result: "sent"))
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_STATE), .state(.revoked, detail: "sent"))
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_STATE) { $0.state = 99 }, .state(.unavailable, detail: "sent"))
        XCTAssertEqual(with(VAN_VM_NOTIFICATION_POSTED) { $0.title = nil },
                       .posted(GuestNotification(key: "k", package: "pkg", app: "App", title: "", text: "X 中文",
                                                 postTimeMs: 1795663502615, flags: 3)))
        XCTAssertNil(with(VAN_VM_NOTIFICATION_POSTED) { $0.kind = 77 })
        // its image, copied; none past the bound, without the struct's fields, or of no image
        let png = [UInt8](Self.pngBytes)
        func withImage(_ bytes: [UInt8], size: UInt64? = nil, kind: UInt32 = 3,
                       _ body: (inout van_vm_notification) -> Void = { _ in }) -> GuestNotificationImage? {
            bytes.withUnsafeBufferPointer { b in
                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa".withCString { id in
                    let e = with(VAN_VM_NOTIFICATION_POSTED) { n in
                        n.image = b.baseAddress
                        n.image_size = size ?? UInt64(b.count)
                        n.image_id = id
                        n.image_kind = kind
                        body(&n)
                    }
                    if case .posted(let p) = e { return p.image }
                    return nil
                }
            }
        }
        let got = withImage(png)
        XCTAssertEqual(got?.data, Self.pngBytes)
        XCTAssertEqual(got?.id, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")
        XCTAssertEqual(got?.kind, .app)
        XCTAssertNil(withImage(png, size: 65536))
        XCTAssertNil(withImage(png, size: 0))
        XCTAssertNil(withImage(png, kind: 0))
        XCTAssertNil(withImage(Array("not an image".utf8)))
        XCTAssertNil(withImage(png) { $0.size = UInt64(MemoryLayout<van_vm_notification>.offset(of: \.image)!) })
        XCTAssertNil(withImage(png) { $0.image = nil })
    }

    @MainActor
    private final class Links {
        var seen: [GuestNotificationsLink] = []
    }

    @MainActor
    private final class Lines {
        var seen: [String] = []
    }

    private final class FakeCenter: GuestNotificationCenter {
        var added: [GuestNotificationRequest] = []
        var removed: [String] = []
        func add(_ request: GuestNotificationRequest) { added.append(request) }
        func remove(_ identifiers: [String]) { removed += identifiers }
    }

    /// The bridge: the runtime's calls hop to the main queue and reach the
    /// centre through the model; the screen's visibility and iOS's answer
    /// from the session; the run's end removes every copy
    @MainActor
    func testBridgeToTheCentre() async throws {
        let n = GuestNotifications()
        let center = FakeCenter()
        n.center = center
        let links = Links()
        n.onLink = { l, _ in links.seen.append(l) }
        n.setAuthorized(true)
        n.setVisible(false)
        n.handle(.state(.connected, detail: ""))
        // from another thread, as the runtime calls it
        let done = expectation(description: "delivered")
        DispatchQueue.global().async {
            n.guestNotified(.posted(GuestNotification(key: "k", package: "p", app: "A", title: "T", text: "X")))
            DispatchQueue.main.async { done.fulfill() }
        }
        await fulfillment(of: [done], timeout: 5)
        XCTAssertEqual(center.added.map(\.identifier), ["van.notification.k"])
        // while Android's screen shows: none
        n.setVisible(true)
        n.handle(.posted(GuestNotification(key: "k2", package: "p", app: "A", title: "T", text: "X")))
        XCTAssertEqual(center.added.count, 1)
        n.setVisible(false)
        n.handle(.removed(key: "k", reason: 10))
        XCTAssertEqual(center.removed, ["van.notification.k"])
        n.handle(.posted(GuestNotification(key: "k3", package: "p", app: "A", title: "T", text: "X")))
        n.endRun()
        XCTAssertEqual(center.removed, ["van.notification.k", "van.notification.k3"])
        XCTAssertEqual(links.seen, [.connected, .none])
        XCTAssertEqual(n.tapped("van.notification.k3"), "k3")
        // a tap's outcome in the session log: the key's package and hash, never its tag
        let lines = Lines()
        n.onLog = { lines.seen.append($0) }
        n.handle(.opened(key: "0|com.example.mail|7|ann@example.org|10123", result: "sent"))
        XCTAssertEqual(lines.seen, ["notifications: opened com.example.mail #c1ce2180: sent"])
        XCTAssertFalse(lines.seen.joined().contains("ann@"))
    }

    // ---- the switch, the plan, the van_vm_host ----

    private let iphone = GuestHostCapabilities(cameras: [], sensors: 0, notifications: true)

    func testSwitchAskedAndPlanned() {
        var on = GuestPeripheralSwitches()
        XCTAssertFalse(on.notifications, "off by default")
        let undecided = GuestPermissionSnapshot(camera: .granted, microphone: .granted, location: .granted,
                                                motion: .granted)
        XCTAssertEqual(GuestPeripheralDecision.requests(on, undecided, iphone), [])
        on.notifications = true
        XCTAssertEqual(GuestPeripheralDecision.requests(on, undecided, iphone), [.notifications])
        var granted = undecided
        granted.notifications = .granted
        XCTAssertEqual(GuestPeripheralDecision.requests(on, granted, iphone), [])
        XCTAssertTrue(GuestPeripheralDecision.plan(on, granted, iphone).notifications)
        XCTAssertTrue(GuestPeripheralDecision.plan(on, granted, iphone).summary.contains("notifications"))
        // iOS refuses, or no answer: off, the helper removed
        var denied = undecided
        denied.notifications = .denied
        let refused = GuestPeripheralDecision.plan(on, denied, iphone)
        XCTAssertFalse(refused.notifications)
        XCTAssertEqual(refused.notes, ["notifications: not allowed (Settings > Notifications); Android's helper removed"])
        XCTAssertFalse(GuestPeripheralDecision.plan(on, undecided, iphone).notifications)
        // a host without a notification centre (the macOS viewer): never
        var viewer = iphone
        viewer.notifications = false
        XCTAssertEqual(GuestPeripheralDecision.requests(on, undecided, viewer), [])
        XCTAssertFalse(GuestPeripheralDecision.plan(on, granted, viewer).notifications)
        XCTAssertTrue(GuestPeripheralDecision.plan(on, granted, viewer).notes.isEmpty)
        // off: nothing asked, nothing planned, however allowed
        XCTAssertFalse(GuestPeripheralDecision.plan(GuestPeripheralSwitches(), granted, iphone).notifications)
    }

    func testHostOfAPlan() {
        let bridges = GuestBridges()
        var plan = GuestPeripheralPlan()
        var h = bridges.makeHost(plan)
        XCTAssertEqual(h.version, VAN_VM_HOST_VERSION)
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 8)
        XCTAssertEqual(h.notifications, GuestBridges.notificationsMode(plan, offered: GuestBridges.notificationsOffered))
        XCTAssertEqual(h.notification != nil, GuestBridges.notificationsOffered)
        // the iOS app: off removes the helper, on keeps it
        XCTAssertEqual(GuestBridges.notificationsMode(plan, offered: true), UInt32(VAN_VM_NOTIFICATIONS_OFF.rawValue))
        plan.notifications = true
        XCTAssertEqual(GuestBridges.notificationsMode(plan, offered: true), UInt32(VAN_VM_NOTIFICATIONS_ON.rawValue))
        h = bridges.makeHost(plan)
        XCTAssertEqual(h.notifications, GuestBridges.notificationsMode(plan, offered: GuestBridges.notificationsOffered))
        // the macOS viewer: nothing chosen, the guest's helper left alone
        XCTAssertEqual(GuestBridges.notificationsMode(plan, offered: false),
                       UInt32(VAN_VM_NOTIFICATIONS_DEFAULT.rawValue))
    }

    func testCardLineForTheHelper() {
        typealias L = DeviceFeatures.AndroidNotifications
        XCTAssertEqual(DeviceFeatures.notificationsLine(on: true, inUse: true, link: .revoked), L.offInAndroidSettings)
        XCTAssertEqual(DeviceFeatures.notificationsLine(on: true, inUse: true, link: .unavailable), L.unavailable)
        XCTAssertNil(DeviceFeatures.notificationsLine(on: true, inUse: true, link: .connected))
        XCTAssertNil(DeviceFeatures.notificationsLine(on: true, inUse: true, link: .connecting))
        XCTAssertNil(DeviceFeatures.notificationsLine(on: true, inUse: nil, link: .revoked), "Android not running")
        XCTAssertNil(DeviceFeatures.notificationsLine(on: false, inUse: true, link: .revoked), "switched off since")
        XCTAssertNil(DeviceFeatures.notificationsLine(on: true, inUse: false, link: .revoked))
        XCTAssertEqual(DeviceFeatures.switches[.notifications], \GuestPeripheralSwitches.notifications)
    }
}
