// SPDX-License-Identifier: GPL-2.0-or-later
//
// A conversation's fields of a notification for the host
// (guest_notifications.h, posted's conversation fields; the rules:
// ConversationRules): from a MessagingStyle notification's extras, which a
// listener reads without a permission (API 30 on: the public reader of the
// messages, Notification.MessagingStyle.Message.getMessagesFromBundleArray),
// the sender of the last message from another person (its name and its
// Person's icon), the conversation's title, whether it is a group, the
// conversation's icon (where Android has one in the extras), its shortcut's
// id and the other senders' names. Other notifications have none.
package org.virtualandroidnext.notifications;

import android.app.Notification;
import android.app.Person;
import android.content.pm.ApplicationInfo;
import android.graphics.drawable.Icon;
import android.os.Build;
import android.os.Bundle;
import android.os.Parcelable;

import java.util.ArrayList;
import java.util.List;

final class Conversation {
    /** The conversation's icon in the extras (Notification.EXTRA_CONVERSATION_ICON, hidden) */
    static final String EXTRA_CONVERSATION_ICON = "android.conversationIcon";

    final String sender;
    /** The sender's Person's icon (null: none) */
    final Icon senderIcon;
    final String title;
    final boolean group;
    /** The conversation's icon (null: none) */
    final Icon icon;
    /** Android's shortcut id of the conversation ("" none) */
    final String id;
    final List<String> participants;

    private Conversation(String sender, Icon senderIcon, String title, boolean group, Icon icon, String id,
                         List<String> participants) {
        this.sender = sender;
        this.senderIcon = senderIcon;
        this.title = title;
        this.group = group;
        this.icon = icon;
        this.id = id;
        this.participants = participants;
    }

    /** The notification's conversation, or null (not a MessagingStyle one,
     *  only the user's own messages, before API 30) */
    static Conversation of(Notification n) {
        Bundle x = n.extras;
        if (x == null || Build.VERSION.SDK_INT < 30) return null;
        Parcelable[] bundles = Images.parcelables(x, Notification.EXTRA_MESSAGES);
        if (bundles == null || bundles.length == 0) return null;
        List<Notification.MessagingStyle.Message> messages =
                Notification.MessagingStyle.Message.getMessagesFromBundleArray(bundles);
        if (messages.isEmpty()) return null;
        Person user = Images.parcelable(x, Notification.EXTRA_MESSAGING_PERSON, Person.class);
        String userName = user == null ? "" : ConversationRules.name(user.getName());
        String userKey = user == null ? null : user.getKey();
        List<String> senders = new ArrayList<>();
        List<Person> people = new ArrayList<>();
        Parcelable[] historic = Images.parcelables(x, Notification.EXTRA_HISTORIC_MESSAGES);
        List<Notification.MessagingStyle.Message> all = new ArrayList<>();
        if (historic != null) all.addAll(Notification.MessagingStyle.Message.getMessagesFromBundleArray(historic));
        int first = all.size();
        all.addAll(messages);
        for (Notification.MessagingStyle.Message m : all) {
            Person p = m.getSenderPerson();
            String name = p == null ? "" : ConversationRules.name(p.getName());
            boolean mine = p == null || ConversationRules.isUser(name, p.getKey(), userName, userKey);
            senders.add(mine ? "" : name);
            people.add(mine ? null : p);
        }
        // the sender among the current messages (the historic ones only name participants)
        int at = ConversationRules.sender(senders.subList(first, senders.size()));
        if (at < 0) return null;
        at += first;
        String sender = senders.get(at);
        Person p = people.get(at);
        CharSequence t = x.getCharSequence(Notification.EXTRA_CONVERSATION_TITLE);
        String title = t == null ? "" : Wire.cut(t, NotificationsListener.MAX_TITLE).trim();
        ApplicationInfo ai = Images.parcelable(x, Images.EXTRA_APP_INFO, ApplicationInfo.class);
        boolean group = ConversationRules.group(x.getBoolean(Notification.EXTRA_IS_GROUP_CONVERSATION), title,
                ai == null ? 0 : ai.targetSdkVersion);
        Icon icon = Images.parcelable(x, EXTRA_CONVERSATION_ICON, Icon.class);
        String id = n.getShortcutId();
        return new Conversation(sender, p == null ? null : p.getIcon(), title, group, icon,
                id == null ? "" : Wire.cut(id, NotificationsListener.MAX_TITLE),
                ConversationRules.participants(senders, sender));
    }
}
