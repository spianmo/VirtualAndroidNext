// SPDX-License-Identifier: GPL-2.0-or-later
//
// Android's conversations as iOS's communication notifications
// (VirtualAndroidNext/Bridges/GuestCommunication.swift; README.md, Host
// bridges, Notifications) without a guest or iOS's centre: the look of a
// copy (one-to-one and a group: the sender with the avatar, a titled
// group's name, icon and recipients, the user and the other senders, at
// least two; an untitled group as its sender's message; the title,
// subtitle and body, a big picture alone attached; none without an image
// for the left or a sender), the intent and its persons built from it,
// without the message, the model's requests carrying it (its avatar part
// of the content), van_vm_notification's conversation fields as events
// (none without the struct's fields), the delivery's paths: the build's
// setting off, a copy without the look, a failed donation and a refused
// update each give today's content; a donation and an update the
// communication content, donated as incoming with the conversation's
// identifier; the log's words without a name; a removed copy's donations
// deleted (with the setting on), and the centre's adds on their way
// (GuestNotificationAdds: posted as the latest, dropped when superseded or
// removed, the removed one's donations deleted).
import Foundation
import Intents
import UserNotifications
import VanVMTypes
import XCTest

final class GuestCommunicationTests: XCTestCase {
    private static let png = Data([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 13])
    private static let jpeg = Data([0xff, 0xd8, 0xff, 0xe0, 0, 16])

    private func image(_ id: String, kind: GuestNotificationImage.Kind, jpeg: Bool = false) -> GuestNotificationImage {
        GuestNotificationImage(data: jpeg ? Self.jpeg : Self.png + Data(id.utf8), id: id, kind: kind.rawValue)!
    }

    private func oneToOne(avatar: Bool = true, image: GuestNotificationImage? = nil) -> GuestNotification {
        GuestNotification(key: "0|com.example.chat|1|null|10100", package: "com.example.chat", app: "Chat",
                          title: "Ann", text: "Hi there", postTimeMs: 1, image: image,
                          conversation: GuestConversation(sender: "Ann", id: "c-1",
                                                          avatar: avatar ? self.image("a1", kind: .sender) : nil))
    }

    private func group(avatar: Bool = true, icon: Bool = true, title: String = "Team") -> GuestNotification {
        GuestNotification(key: "0|com.example.chat|2|null|10100", package: "com.example.chat", app: "Chat",
                          title: "Team: Bob", text: "Yo", postTimeMs: 1, image: image("g1", kind: .large),
                          conversation: GuestConversation(sender: "Bob", title: title, participants: ["Cara", "Bob", "Dan"],
                                                          isGroup: true,
                                                          avatar: avatar ? image("b1", kind: .sender) : nil,
                                                          groupIcon: icon ? image("g1", kind: .large) : nil))
    }

    // ---- the look ----

    func testTheLookOfAOneToOneConversation() throws {
        let look = try XCTUnwrap(GuestCommunication.of(oneToOne(image: image("l1", kind: .large))))
        XCTAssertEqual(look.sender.name, "Ann")
        XCTAssertEqual(look.sender.handle, "com.example.chat/Ann")
        XCTAssertEqual(look.sender.image, image("a1", kind: .sender).data)
        XCTAssertEqual(look.recipients, [])
        XCTAssertNil(look.groupName)
        XCTAssertNil(look.groupImage)
        XCTAssertFalse(look.isGroup)
        XCTAssertEqual(look.conversationIdentifier, "com.example.chat/c-1")
        // the sender, then the Android app's name; the message
        XCTAssertEqual(look.title, "Ann")
        XCTAssertEqual(look.subtitle, "Chat")
        XCTAssertEqual(look.body, "Hi there")
        // the large icon (a person's picture) is not repeated on the right
        XCTAssertNil(look.attachment)
        XCTAssertEqual(look.logName, "one-to-one, its avatar")
        // without Android's id of the conversation: its notification's key
        var n = oneToOne()
        n.conversation?.id = ""
        XCTAssertEqual(GuestCommunication.of(n)?.conversationIdentifier, "com.example.chat/0|com.example.chat|1|null|10100")
    }

    func testABigPictureStaysTheAttachment() {
        let picture = image("p1", kind: .picture, jpeg: true)
        XCTAssertEqual(GuestCommunication.of(oneToOne(image: picture))?.attachment, picture)
        XCTAssertNil(GuestCommunication.of(oneToOne(image: image("x", kind: .app)))?.attachment)
    }

    func testTheLookOfAGroup() throws {
        let look = try XCTUnwrap(GuestCommunication.of(group()))
        XCTAssertTrue(look.isGroup)
        XCTAssertEqual(look.sender.name, "Bob")
        XCTAssertEqual(look.sender.image, image("b1", kind: .sender).data)
        // the user, then the other senders, the sender not among them, no images
        XCTAssertEqual(look.recipients.map(\.name), ["", "Cara", "Dan"])
        XCTAssertEqual(look.recipients.map(\.isMe), [true, false, false])
        XCTAssertEqual(look.recipients.map(\.handle),
                       ["com.example.chat#me", "com.example.chat/Cara", "com.example.chat/Dan"])
        XCTAssertTrue(look.recipients.allSatisfy { $0.image == nil })
        XCTAssertEqual(look.groupName, "Team")
        XCTAssertEqual(look.groupImage, image("g1", kind: .large).data)
        // the group's name, then the sender
        XCTAssertEqual(look.title, "Team")
        XCTAssertEqual(look.subtitle, "Bob")
        XCTAssertEqual(look.body, "Yo")
        XCTAssertNil(look.attachment)
        XCTAssertEqual(look.logName, "a group, its avatar, the group's icon")
        // the group's icon stands for a missing avatar
        XCTAssertNotNil(GuestCommunication.of(group(avatar: false)))
        XCTAssertNotNil(GuestCommunication.of(group(icon: false)))
        // a group without a title: its sender's message (no group name, no
        // recipients, no group icon; the sender, then the app's name)
        let untitled = try XCTUnwrap(GuestCommunication.of(group(title: "")))
        XCTAssertNil(untitled.groupName)
        XCTAssertNil(untitled.groupImage)
        XCTAssertEqual(untitled.recipients, [])
        XCTAssertEqual(untitled.title, "Bob")
        XCTAssertEqual(untitled.subtitle, "Chat")
        XCTAssertEqual(untitled.logName, "a group without a title, its avatar")
    }

    func testNoLookWithoutASenderOrAnAvatar() {
        XCTAssertNil(GuestCommunication.of(oneToOne(avatar: false)))
        XCTAssertNil(GuestCommunication.of(group(avatar: false, icon: false)))
        var n = oneToOne()
        n.conversation?.sender = ""
        XCTAssertNil(GuestCommunication.of(n))
        n.conversation = nil
        XCTAssertNil(GuestCommunication.of(n))
    }

    // ---- the intent ----

    func testTheIntentOfAOneToOneConversation() throws {
        let i = try XCTUnwrap(GuestCommunication.of(oneToOne())).intent()
        XCTAssertEqual(i.sender?.displayName, "Ann")
        XCTAssertEqual(i.sender?.personHandle?.value, "com.example.chat/Ann")
        XCTAssertEqual(i.sender?.personHandle?.type, .unknown)
        XCTAssertEqual(i.sender?.customIdentifier, "com.example.chat/Ann")
        XCTAssertNotNil(i.sender?.image)
        // one-to-one: no recipients, no group
        XCTAssertNil(i.recipients)
        XCTAssertNil(i.speakableGroupName)
        XCTAssertEqual(i.conversationIdentifier, "com.example.chat/c-1")
        // the message is the copy's body, never the donation's
        XCTAssertNil(i.content)
        XCTAssertEqual(i.outgoingMessageType, .outgoingMessageText)
        XCTAssertNil(i.serviceName)
    }

    func testTheIntentOfAGroup() throws {
        let i = try XCTUnwrap(GuestCommunication.of(group())).intent()
        XCTAssertEqual(i.sender?.displayName, "Bob")
        XCTAssertNotNil(i.sender?.image)
        XCTAssertFalse(i.sender?.isMe ?? true)
        // the user first (no name, a handle no sender has), then the other senders
        XCTAssertEqual(i.recipients?.map(\.isMe), [true, false, false])
        XCTAssertEqual(i.recipients?.map { $0.personHandle?.value },
                       ["com.example.chat#me", "com.example.chat/Cara", "com.example.chat/Dan"])
        XCTAssertEqual(i.recipients?.dropFirst().map(\.displayName), ["Cara", "Dan"])
        XCTAssertTrue(i.recipients?.allSatisfy { $0.image == nil } ?? false)
        XCTAssertEqual(i.speakableGroupName?.spokenPhrase, "Team")
        XCTAssertNil(i.content)
    }

    // ---- an image on the left, a group as iOS takes one, no message in the donation ----

    func testAnUntitledGroupWithOnlyItsIconGoesAsToday() {
        // no group name to set the icon for and no avatar: the plain copy,
        // its image (the icon) attached
        XCTAssertNil(GuestCommunication.of(group(avatar: false, title: "")))
        // every look shows an image on the left: the sender's avatar or a named group's icon
        for avatar in [false, true] {
            for icon in [false, true] {
                for title in ["", "Team"] {
                    guard let look = GuestCommunication.of(group(avatar: avatar, icon: icon, title: title)) else { continue }
                    XCTAssertTrue(look.sender.image != nil || (look.groupName != nil && look.groupImage != nil),
                                  "avatar \(avatar) icon \(icon) title '\(title)'")
                }
            }
        }
    }

    func testAGroupsIntentHasTheUserAndTwoRecipientsOrMore() throws {
        // iOS shows a group's name and icon only for two recipients or more
        let i = try XCTUnwrap(GuestCommunication.of(group())).intent()
        let all = try XCTUnwrap(i.recipients)
        XCTAssertEqual(all.filter(\.isMe).count, 1)
        XCTAssertEqual(all.filter { !$0.isMe }.map(\.displayName), ["Cara", "Dan"])
        // only the sender spoke: the user and the sender
        var only = group(avatar: false)
        only.conversation?.participants = []
        let j = try XCTUnwrap(GuestCommunication.of(only)).intent()
        let two = try XCTUnwrap(j.recipients)
        XCTAssertEqual(two.count, 2)
        XCTAssertEqual(two.filter(\.isMe).count, 1)
        XCTAssertEqual(two.filter { !$0.isMe }.map(\.displayName), ["Bob"])
        XCTAssertEqual(j.speakableGroupName?.spokenPhrase, "Team")
        // one other sender: the user and that one
        only.conversation?.participants = ["Cara"]
        XCTAssertEqual(try XCTUnwrap(GuestCommunication.of(only)).intent().recipients?.count, 2)
        // one-to-one, and a group without a title (its sender's message): none
        XCTAssertNil(try XCTUnwrap(GuestCommunication.of(oneToOne())).intent().recipients)
        XCTAssertNil(try XCTUnwrap(GuestCommunication.of(group(title: ""))).intent().recipients)
    }

    func testTheDonationCarriesNoMessage() throws {
        XCTAssertNil(try XCTUnwrap(GuestCommunication.of(oneToOne())).intent().content)
        XCTAssertNil(try XCTUnwrap(GuestCommunication.of(group())).intent().content)
    }

    // ---- the model's requests ----

    func testTheModelsRequestsCarryTheLook() {
        var m = GuestNotificationModel()
        m.authorized = true
        _ = m.handle(.state(.connected, detail: ""), now: Date(timeIntervalSince1970: 0))
        func delivered(_ a: [GuestNotificationAction]) -> [GuestNotificationRequest] {
            a.compactMap { if case .deliver(let r) = $0 { return r } else { return nil } }
        }
        let t = Date(timeIntervalSince1970: 1_000)
        let first = delivered(m.handle(.posted(oneToOne()), now: t))
        XCTAssertEqual(first.count, 1)
        XCTAssertEqual(first.first?.communication, GuestCommunication.of(oneToOne()))
        // today's fields stay as they were: the app's name, the title, the text
        XCTAssertEqual(first.first?.title, "Chat")
        XCTAssertEqual(first.first?.subtitle, "Ann")
        // the same again: once; another avatar: new content
        XCTAssertTrue(delivered(m.handle(.posted(oneToOne()), now: t)).isEmpty)
        var other = oneToOne()
        other.conversation?.avatar = image("a2", kind: .sender)
        XCTAssertEqual(delivered(m.handle(.posted(other), now: t)).count, 1)
        // another participant or the group flag: new content too
        var g = group()
        XCTAssertEqual(delivered(m.handle(.posted(g), now: t)).count, 1)
        g.conversation?.participants = ["Cara"]
        XCTAssertEqual(delivered(m.handle(.posted(g), now: t)).count, 1)
        // a notification that is no conversation: no look
        let plain = GuestNotification(key: "0|com.example.mail|3|null|10101", package: "com.example.mail", app: "Mail",
                                      title: "T", text: "X", postTimeMs: 1)
        XCTAssertNil(delivered(m.handle(.posted(plain), now: t)).first?.communication)
    }

    // ---- van_vm_notification's conversation fields ----

    func testConversationFromTheRuntimesStruct() {
        let avatar = [UInt8](Self.png), icon = [UInt8](Self.png + Data([1]))
        func posted(_ body: (inout van_vm_notification) -> Void) -> GuestNotification? {
            avatar.withUnsafeBufferPointer { a in
                icon.withUnsafeBufferPointer { g in
                    "k".withCString { k in
                        "Bob".withCString { sender in
                            "Team".withCString { title in
                                "s-9".withCString { cid in
                                    "Cara\n\nDan".withCString { names in
                                        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa".withCString { aid in
                                            "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb".withCString { gid in
                                                var n = van_vm_notification()
                                                n.size = UInt64(MemoryLayout<van_vm_notification>.size)
                                                n.kind = Int32(VAN_VM_NOTIFICATION_POSTED.rawValue)
                                                n.key = k
                                                n.sender = sender
                                                n.conversation = title
                                                n.conversation_id = cid
                                                n.participants = names
                                                n.conversation_flags = VAN_VM_NOTIFICATION_GROUP
                                                n.avatar = a.baseAddress
                                                n.avatar_size = UInt64(a.count)
                                                n.avatar_id = aid
                                                n.group_icon = g.baseAddress
                                                n.group_icon_size = UInt64(g.count)
                                                n.group_icon_id = gid
                                                body(&n)
                                                if case .posted(let p) = GuestNotificationEvent.from(n) { return p }
                                                return nil
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        let c = posted { _ in }?.conversation
        XCTAssertEqual(c?.sender, "Bob")
        XCTAssertEqual(c?.title, "Team")
        XCTAssertEqual(c?.id, "s-9")
        XCTAssertEqual(c?.participants, ["Cara", "Dan"])
        XCTAssertEqual(c?.isGroup, true)
        XCTAssertEqual(c?.avatar?.data, Self.png)
        XCTAssertEqual(c?.avatar?.id, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")
        XCTAssertEqual(c?.avatar?.kind, .sender)
        XCTAssertEqual(c?.groupIcon?.data, Self.png + Data([1]))
        XCTAssertEqual(c?.groupIcon?.kind, .large)
        // one-to-one, without the icons
        let one = posted {
            $0.conversation_flags = 0
            $0.avatar = nil
            $0.group_icon_size = 0
        }?.conversation
        XCTAssertEqual(one?.isGroup, false)
        XCTAssertNil(one?.avatar)
        XCTAssertNil(one?.groupIcon)
        // no sender: no conversation; a struct without the fields (an
        // earlier runtime's): none, the post kept
        XCTAssertNil(posted { $0.sender = nil }?.conversation)
        let earlier = posted { $0.size = UInt64(MemoryLayout<van_vm_notification>.offset(of: \.sender)!) }
        XCTAssertNotNil(earlier)
        XCTAssertNil(earlier?.conversation)
        // an image past the bound: none
        XCTAssertNil(posted { $0.avatar_size = 65536 }?.conversation?.avatar)
    }

    // ---- the delivery ----

    /// A delivery whose donation and update are the test's
    private final class Fake: @unchecked Sendable {
        var donated: [INInteraction] = []
        var updated: [UNNotificationContent] = []
        var forgotten: [[String]] = []
        var forgotAll = 0
        var donationError: (any Error)?
        var updateError: (any Error)?

        func delivery(enabled: Bool = true) -> GuestCommunicationDelivery {
            GuestCommunicationDelivery(enabled: enabled, donate: { i, done in
                self.donated.append(i)
                done(self.donationError)
            }, update: { content, _ in
                if let e = self.updateError { throw e }
                self.updated.append(content)
                return content
            }, forget: { ids in
                self.forgotten.append(ids)
            }, forgetAll: {
                self.forgotAll += 1
            })
        }
    }

    private final class Result: @unchecked Sendable {
        var content: UNNotificationContent?
        var path: GuestCommunicationDelivery.Path?
    }

    private func deliver(_ n: GuestNotification, _ d: GuestCommunicationDelivery,
                         attachments: [UNNotificationAttachment] = []) -> (UNMutableNotificationContent, Result) {
        let r = GuestNotificationRequest(identifier: GuestNotificationModel.identifier(n.key), thread: n.package,
                                         title: n.app, subtitle: n.title, body: n.text, passive: false, key: n.key,
                                         package: n.package, image: n.image, communication: GuestCommunication.of(n))
        let plain = UNMutableNotificationContent()
        plain.title = r.title
        plain.subtitle = r.subtitle
        plain.body = r.body
        plain.attachments = attachments
        let out = Result()
        d.content(for: r, plain: plain) { c, p in
            out.content = c
            out.path = p
        }
        return (plain, out)
    }

    func testTheSettingOffGivesTodaysNotification() {
        let fake = Fake()
        let (plain, out) = deliver(oneToOne(), fake.delivery(enabled: false))
        XCTAssertTrue(out.content === plain)
        XCTAssertEqual(out.path, .plain("communication notifications are off in this build"))
        XCTAssertTrue(fake.donated.isEmpty && fake.updated.isEmpty)
    }

    func testACopyWithoutTheLookGoesAsToday() {
        let fake = Fake()
        let (plain, out) = deliver(oneToOne(avatar: false), fake.delivery())
        XCTAssertTrue(out.content === plain)
        XCTAssertEqual(out.path, .plain("not a conversation with an avatar"))
        XCTAssertTrue(fake.donated.isEmpty)
    }

    func testAFailedDonationGivesTodaysNotification() {
        let fake = Fake()
        fake.donationError = NSError(domain: "IntentsErrorDomain", code: 1901,
                                     userInfo: [NSLocalizedDescriptionKey: "Ann said: Hi there"])
        let (plain, out) = deliver(oneToOne(), fake.delivery())
        XCTAssertTrue(out.content === plain)
        // the error's domain and code, never its text
        XCTAssertEqual(out.path, .plain("the donation failed: IntentsErrorDomain 1901"))
        XCTAssertEqual(fake.donated.count, 1)
        XCTAssertTrue(fake.updated.isEmpty)
    }

    func testARefusedUpdateGivesTodaysNotification() {
        let fake = Fake()
        fake.updateError = NSError(domain: UNErrorDomain, code: 1900)
        let (plain, out) = deliver(group(), fake.delivery())
        XCTAssertTrue(out.content === plain)
        XCTAssertEqual(out.path, .plain("iOS refused the update: \(UNErrorDomain) 1900"))
        XCTAssertEqual(out.path?.logName, "plain (iOS refused the update: \(UNErrorDomain) 1900)")
    }

    func testTheCommunicationNotification() throws {
        let fake = Fake()
        let (plain, out) = deliver(group(), fake.delivery())
        XCTAssertEqual(out.path, .communication)
        XCTAssertEqual(out.path?.logName, "a communication notification")
        let c = try XCTUnwrap(out.content)
        XCTAssertFalse(c === plain)
        XCTAssertEqual(c.title, "Team")
        XCTAssertEqual(c.subtitle, "Bob")
        XCTAssertEqual(c.body, "Yo")
        // today's content kept for a fallback
        XCTAssertEqual(plain.title, "Chat")
        XCTAssertEqual(plain.subtitle, "Team: Bob")
        // donated as incoming, the copy's identifier, the conversation's group
        let i = try XCTUnwrap(fake.donated.first)
        XCTAssertEqual(i.direction, .incoming)
        XCTAssertEqual(i.identifier, GuestNotificationModel.identifier("0|com.example.chat|2|null|10100"))
        XCTAssertEqual(i.groupIdentifier, "com.example.chat/0|com.example.chat|2|null|10100")
        let intent = try XCTUnwrap(i.intent as? INSendMessageIntent)
        XCTAssertEqual(intent.sender?.displayName, "Bob")
        XCTAssertEqual(intent.speakableGroupName?.spokenPhrase, "Team")
        XCTAssertEqual(intent.recipients?.count, 3)
        XCTAssertNil(intent.content)
        XCTAssertEqual(fake.updated.count, 1)
        // nothing deleted while the copy is there
        XCTAssertTrue(fake.forgotten.isEmpty)
    }

    func testAnUntitledGroupWithOnlyItsIconKeepsTodaysAttachment() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("van-comm-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: dir) }
        let icon = image("g1", kind: .large)
        let url = try icon.write(into: dir)
        let attachment = try UNNotificationAttachment(identifier: GuestNotificationImage.attachmentIdentifier, url: url,
                                                      options: [UNNotificationAttachmentOptionsTypeHintKey:
                                                                icon.typeIdentifier])
        let fake = Fake()
        let (plain, out) = deliver(group(avatar: false, title: ""), fake.delivery(), attachments: [attachment])
        XCTAssertEqual(out.path, .plain("not a conversation with an avatar"))
        XCTAssertTrue(out.content === plain)
        XCTAssertEqual(out.content?.attachments.count, 1)
        XCTAssertTrue(fake.donated.isEmpty)
    }

    // ---- the donations' deletion ----

    func testARemovedCopysDonationsAreDeleted() {
        let fake = Fake()
        let ids = [GuestNotificationModel.identifier("0|com.example.chat|1|null|10100")]
        fake.delivery().removed(ids)
        XCTAssertEqual(fake.forgotten, [ids])
        // nothing to delete: no call
        fake.delivery().removed([])
        XCTAssertEqual(fake.forgotten.count, 1)
        // a build with the setting off donates none
        let off = Fake()
        off.delivery(enabled: false).removed(ids)
        XCTAssertTrue(off.forgotten.isEmpty)
        XCTAssertEqual(off.forgotAll, 0)
    }

    func testTheCentresAddsOnTheirWay() {
        var adds = GuestNotificationAdds()
        let a = adds.add("van.notification.a")
        XCTAssertEqual(adds.ready("van.notification.a", a), .post)
        // a later add of the same copy: the earlier one superseded, posted or not
        let b = adds.add("van.notification.a")
        XCTAssertEqual(adds.ready("van.notification.a", a), .superseded)
        XCTAssertEqual(adds.ready("van.notification.a", b), .post)
        XCTAssertEqual(adds.ready("van.notification.a", b), .post)
        // another copy is its own
        let c = adds.add("van.notification.c")
        XCTAssertEqual(adds.ready("van.notification.c", c), .post)
        XCTAssertEqual(adds.count, 2)
        // removed before its content was ready: removed (its donation deleted), the map bounded
        adds.remove(["van.notification.a"])
        XCTAssertEqual(adds.ready("van.notification.a", b), .removed)
        XCTAssertEqual(adds.ready("van.notification.a", a), .removed)
        XCTAssertEqual(adds.ready("van.notification.c", c), .post)
        XCTAssertEqual(adds.count, 1)
        // added again after its removal: the new add posts, the old ones superseded
        let d = adds.add("van.notification.a")
        XCTAssertEqual(adds.ready("van.notification.a", d), .post)
        XCTAssertEqual(adds.ready("van.notification.a", b), .superseded)
        adds.remove(["van.notification.a", "van.notification.c"])
        XCTAssertEqual(adds.count, 0)
    }

    func testTheAttachmentOfACommunicationNotification() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("van-comm-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: dir) }
        let picture = image("p1", kind: .picture, jpeg: true)
        let url = try picture.write(into: dir)
        let attachment = try UNNotificationAttachment(identifier: GuestNotificationImage.attachmentIdentifier, url: url,
                                                      options: [UNNotificationAttachmentOptionsTypeHintKey:
                                                                picture.typeIdentifier])
        // a big picture: kept
        let fake = Fake()
        let (_, out) = deliver(oneToOne(image: picture), fake.delivery(), attachments: [attachment])
        XCTAssertEqual(out.path, .communication)
        XCTAssertEqual(out.content?.attachments.map(\.identifier), [GuestNotificationImage.attachmentIdentifier])
        // the large icon (the plain copy's attachment): not on the right
        let (plain, icon) = deliver(oneToOne(image: image("l1", kind: .large)), fake.delivery(), attachments: [attachment])
        XCTAssertEqual(icon.path, .communication)
        XCTAssertEqual(icon.content?.attachments.count, 0)
        XCTAssertEqual(plain.attachments.count, 1)
    }

    func testTheBuildSettingIsOffWithoutTheKey() {
        // the test bundle's Info.plist has no VANCommunicationNotifications
        XCTAssertFalse(GuestCommunicationDelivery.buildSetting(Bundle(for: Self.self)))
    }
}
