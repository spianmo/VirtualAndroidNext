// SPDX-License-Identifier: GPL-2.0-or-later
//
// Android's conversations as iOS's communication notifications (README.md,
// Host bridges, Notifications; Signing): a copy of a MessagingStyle
// notification whose sender has an avatar (or whose group has a title and
// an icon) shows the sender's name and avatar on the left, a group's name
// and icon, as a messages app's notification does, this app's icon a badge
// on it. GuestCommunication (pure, unit tested) is that look of a copy: the
// sender, a titled group's recipients (the user and its other senders),
// the group's name and icon, the conversation's identifier, the title,
// subtitle and body, and a big picture alone as the attachment (an icon
// that is the person's or the app's is not repeated on the right); its
// intent() is the incoming INSendMessageIntent (an INPerson for the sender
// with the avatar as INImage(imageData:), the recipients, the group's name
// as speakableGroupName with the group's icon set for it; never the
// message). GuestCommunicationDelivery decides at run time: with the
// build's capability (Info.plist VANCommunicationNotifications, from the
// build setting VAN_COMMUNICATION_NOTIFICATIONS) the interaction is donated
// (INInteraction, incoming) and the content updated from the intent
// (UNNotificationContent.updating(from:)); the setting off, a copy without
// the look, a failed donation or a refused update: the copy as the others
// (today's content, its image attached). A removed copy's donations are
// deleted, and all of the app's at its launch. Its path, never a name or
// the content, goes to the session log.
import Foundation
#if canImport(Intents)
import Intents
#endif
#if canImport(UserNotifications)
import UserNotifications
#endif

/// The communication look of one copy (built from a conversation with an
/// avatar or a titled group's icon: an image on the left)
struct GuestCommunication: Equatable, Sendable {
    /// One person of the conversation: the name, a stable handle, the
    /// avatar's bytes (PNG; nil: none); the user (isMe) has no name
    struct Person: Equatable, Sendable {
        var name: String
        var handle: String
        var image: Data?
        var isMe = false
    }

    var sender: Person
    /// A titled group's recipients: the user, then its other senders (the
    /// sender where there is no other: iOS takes an intent with two
    /// recipients or more as a group's); none otherwise
    var recipients: [Person]
    /// A group's name (nil: one-to-one, or a group without a title, which
    /// goes as its sender's message)
    var groupName: String?
    /// A titled group's icon (PNG; nil: none)
    var groupImage: Data?
    /// Android's group flag
    var isGroup: Bool
    /// The same for each message of the conversation: the package and
    /// Android's id of it (its shortcut's), else its notification's key
    var conversationIdentifier: String
    var title: String
    var subtitle: String
    var body: String
    /// A big picture alone (nil: none)
    var attachment: GuestNotificationImage?

    /// The look of a notification's copy: nil without a conversation, a
    /// sender, or an image for the left (the sender's avatar; a titled
    /// group's icon stands for it)
    static func of(_ n: GuestNotification) -> GuestCommunication? {
        guard let c = n.conversation, !c.sender.isEmpty else { return nil }
        let group = c.isGroup && !c.title.isEmpty ? c.title : nil
        let groupImage = group == nil ? nil : c.groupIcon?.data
        guard c.avatar != nil || groupImage != nil else { return nil }
        func person(_ name: String, _ image: Data? = nil) -> Person {
            Person(name: name, handle: n.package + "/" + name, image: image)
        }
        let sender = person(c.sender, c.avatar?.data)
        var recipients: [Person] = []
        if group != nil {
            // the user's handle has no "/": no sender's can be the same
            let others = c.participants.filter { $0 != c.sender }.map { person($0) }
            recipients = [Person(name: "", handle: n.package + "#me", isMe: true)] + (others.isEmpty ? [sender] : others)
        }
        let app = n.app.isEmpty ? n.package : n.app
        return GuestCommunication(sender: sender, recipients: recipients, groupName: group, groupImage: groupImage,
                                  isGroup: c.isGroup,
                                  conversationIdentifier: n.package + "/" + (c.id.isEmpty ? n.key : c.id),
                                  // a group's name and the sender, else the sender and the Android app's name
                                  title: group ?? c.sender, subtitle: group == nil ? app : c.sender, body: n.text,
                                  attachment: n.image?.kind == .picture ? n.image : nil)
    }

    /// The session log's word for it: its shape, never a name
    var logName: String {
        (groupName != nil ? "a group" : isGroup ? "a group without a title" : "one-to-one")
            + (sender.image == nil ? "" : ", its avatar") + (groupImage == nil ? "" : ", the group's icon")
    }
}

#if canImport(Intents)
extension GuestCommunication {
    private static func inPerson(_ p: Person) -> INPerson {
        INPerson(personHandle: INPersonHandle(value: p.handle, type: .unknown), nameComponents: nil,
                 displayName: p.name.isEmpty ? nil : p.name, image: p.image.map { INImage(imageData: $0) },
                 contactIdentifier: nil, customIdentifier: p.handle, isMe: p.isMe,
                 suggestionType: INPersonSuggestionType.none)
    }

    /// The incoming message as iOS's intent: the sender with the avatar, a
    /// titled group's recipients and name (its icon set for the name on
    /// iOS, before the donation); no content (iOS shows the copy's body:
    /// the donation keeps no message)
    func intent() -> INSendMessageIntent {
        let i = INSendMessageIntent(recipients: recipients.isEmpty ? nil : recipients.map(Self.inPerson),
                                    outgoingMessageType: .outgoingMessageText, content: nil,
                                    speakableGroupName: groupName.map { INSpeakableString(spokenPhrase: $0) },
                                    conversationIdentifier: conversationIdentifier, serviceName: nil,
                                    sender: Self.inPerson(sender), attachments: nil)
#if os(iOS)
        if let groupImage {
            i.setImage(INImage(imageData: groupImage), forParameterNamed: \.speakableGroupName)
        }
#endif
        return i
    }
}
#endif

#if canImport(Intents) && canImport(UserNotifications)
/// How a copy reaches iOS's centre: as a communication notification where
/// the build has the capability and iOS takes the donation and the
/// update, else as the others (README.md, Host bridges, Notifications)
struct GuestCommunicationDelivery: @unchecked Sendable {
    /// The build's setting (Info.plist VANCommunicationNotifications YES)
    var enabled: Bool
    /// The interaction's donation (INInteraction.donate): nil or its error
    var donate: (INInteraction, @escaping @Sendable ((any Error)?) -> Void) -> Void
    /// The content updated from the intent (UNNotificationContent.updating(from:))
    var update: (UNNotificationContent, INSendMessageIntent) throws -> UNNotificationContent
    /// The interactions donated with these identifiers deleted (INInteraction.delete(with:))
    var forget: @Sendable ([String]) -> Void
    /// Every interaction the app donated deleted (INInteraction.deleteAll)
    var forgetAll: @Sendable () -> Void

    /// The path a copy took
    enum Path: Equatable, Sendable {
        case communication
        /// The others' (the setting off; not a conversation with an avatar;
        /// the donation failed; iOS refused the update)
        case plain(String)

        var logName: String {
            switch self {
            case .communication: "a communication notification"
            case .plain(let why): "plain (\(why))"
            }
        }
    }

    /// iOS's: the build's setting, INInteraction.donate, updating(from:), the deletions
    static func system(bundle: Bundle = .main) -> GuestCommunicationDelivery {
        GuestCommunicationDelivery(enabled: buildSetting(bundle),
                                   donate: { interaction, done in interaction.donate(completion: done) },
                                   update: { content, intent in try content.updating(from: intent) },
                                   forget: { ids in INInteraction.delete(with: ids, completion: nil) },
                                   forgetAll: { INInteraction.deleteAll(completion: nil) })
    }

    /// The build's setting, read from the app's Info.plist
    static func buildSetting(_ bundle: Bundle = .main) -> Bool {
        (bundle.object(forInfoDictionaryKey: "VANCommunicationNotifications") as? String)?.uppercased() == "YES"
    }

    /// An error as the log has it: its domain and code (its text may name the content)
    static func describe(_ error: any Error) -> String {
        let e = error as NSError
        return "\(e.domain) \(e.code)"
    }

    /// The copies with these identifiers are gone (removed, or removed
    /// before their content was ready): their donations deleted (a build
    /// with the setting off donates none)
    func removed(_ identifiers: [String]) {
        if enabled, !identifiers.isEmpty { forget(identifiers) }
    }

    /// Values for the completion handlers (a struct of their own: a
    /// generic box of a tuple with the update's closure in it crashed)
    private struct Plain: @unchecked Sendable {
        let content: UNNotificationContent
    }

    private struct Pending: @unchecked Sendable {
        let base: UNMutableNotificationContent
        let intent: INSendMessageIntent
    }

    /// The content of the request's copy and its path: plain, the
    /// others' content (with its image attached); with the look, its
    /// title, subtitle and body and a big picture alone attached (plain's
    /// attachment where that is it), donated (the copy's identifier),
    /// then updated from the intent. done runs once, on the donation's
    /// queue (at once without one).
    func content(for r: GuestNotificationRequest, plain: UNMutableNotificationContent,
                 done: @escaping @Sendable (UNNotificationContent, Path) -> Void) {
        let today = Plain(content: plain)
        guard let look = r.communication else {
            done(today.content, .plain("not a conversation with an avatar"))
            return
        }
        guard enabled else {
            done(today.content, .plain("communication notifications are off in this build"))
            return
        }
        let base = (plain.mutableCopy() as? UNMutableNotificationContent) ?? UNMutableNotificationContent()
        base.title = look.title
        base.subtitle = look.subtitle
        base.body = look.body
        base.attachments = look.attachment == nil ? [] : plain.attachments
        let intent = look.intent()
        let interaction = INInteraction(intent: intent, response: nil)
        interaction.direction = .incoming
        interaction.identifier = r.identifier
        interaction.groupIdentifier = look.conversationIdentifier
        let pending = Pending(base: base, intent: intent)
        let delivery = self
        donate(interaction) { error in
            if let error {
                done(today.content, .plain("the donation failed: \(Self.describe(error))"))
                return
            }
            do {
                done(try delivery.update(pending.base, pending.intent), .communication)
            } catch {
                done(today.content, .plain("iOS refused the update: \(Self.describe(error))"))
            }
        }
    }
}
#endif
