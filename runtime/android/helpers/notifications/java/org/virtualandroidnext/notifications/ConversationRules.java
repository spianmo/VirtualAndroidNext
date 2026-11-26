// SPDX-License-Identifier: GPL-2.0-or-later
//
// The rules of a conversation's fields for the host (guest_notifications.h,
// posted's conversation fields; Conversation reads them from Android's
// MessagingStyle extras), without Android's classes, so that
// runtime-notification-images runs them on a host's JVM: which message's
// sender is the conversation's sender (the last one from another person,
// as Android's own title and text take it), who else took part, whether it
// is a group, and where the sender's avatar and the group's icon come from
// (Android's conversation layout shows the large icon as the conversation's
// picture: the other person's in a one-to-one conversation, the group's in
// a group).
package org.virtualandroidnext.notifications;

import java.util.ArrayList;
import java.util.List;

final class ConversationRules {
    /** A name's length at most (UTF-16 units) */
    static final int MAX_NAME = 128;
    /** The other senders sent at most */
    static final int MAX_PARTICIPANTS = 8;
    /** API 28 (P): an app targeting an earlier one makes a group of a conversation with a title */
    static final int GROUP_FLAG_SINCE = 28;
    /** Where an image comes from (posted's fields name only its id) */
    static final int NONE = 0;
    static final int PERSON = 1;
    static final int LARGE = 2;
    static final int CONVERSATION = 3;

    private ConversationRules() {}

    /** A name as it is sent: one line, trimmed, at most MAX_NAME */
    static String name(CharSequence name) {
        if (name == null) return "";
        String s = name.toString().replace('\n', ' ').replace('\r', ' ');
        return Wire.cut(s.trim(), MAX_NAME).trim();
    }

    /** A message's sender is the user (the device's owner): Android's
     *  MessagingStyle gives the user's own messages no sender, or the
     *  user's Person, which matches by its key where both have one, else
     *  by its name */
    static boolean isUser(String name, String key, String userName, String userKey) {
        if (name == null || name.isEmpty()) return true;
        boolean keys = key != null && !key.isEmpty() && userKey != null && !userKey.isEmpty();
        if (keys) return key.equals(userKey);
        return userName != null && !userName.isEmpty() && name.equals(userName);
    }

    /** The index of the conversation's sender among the messages' senders
     *  (each a name, "" for the user's own: isUser): the last one from
     *  another person; -1 for none (only the user's own messages) */
    static int sender(List<String> senders) {
        for (int i = senders.size() - 1; i >= 0; i--) {
            String s = senders.get(i);
            if (s != null && !s.isEmpty()) return i;
        }
        return -1;
    }

    /** The other people of the conversation: the messages' senders but the
     *  user and the sender, each once, the most recent first, at most
     *  MAX_PARTICIPANTS */
    static List<String> participants(List<String> senders, String sender) {
        List<String> out = new ArrayList<>();
        for (int i = senders.size() - 1; i >= 0 && out.size() < MAX_PARTICIPANTS; i--) {
            String s = senders.get(i);
            if (s == null || s.isEmpty() || s.equals(sender) || out.contains(s)) continue;
            out.add(s);
        }
        return out;
    }

    /** The participants' field: one name per line */
    static String joined(List<String> names) {
        return String.join("\n", names);
    }

    /** A group conversation: Android's flag, or, for an app that targets an
     *  API before 28 (MessagingStyle.isGroupConversation), a title of its own */
    static boolean group(boolean flag, String title, int targetSdk) {
        if (targetSdk > 0 && targetSdk < GROUP_FLAG_SINCE) return title != null && !title.isEmpty();
        return flag;
    }

    /** The sender's avatar: the sender's own picture (its Person's icon);
     *  else, one-to-one, the notification's large icon (the other person's
     *  picture); else none. A group's large icon is the group's */
    static int avatar(boolean personIcon, boolean largeIcon, boolean group) {
        if (personIcon) return PERSON;
        return !group && largeIcon ? LARGE : NONE;
    }

    /** A group's icon: the conversation's (its shortcut's, as Android has it
     *  in the extras); else the large icon; none for one-to-one */
    static int groupIcon(boolean conversationIcon, boolean largeIcon, boolean group) {
        if (!group) return NONE;
        if (conversationIcon) return CONVERSATION;
        return largeIcon ? LARGE : NONE;
    }
}
