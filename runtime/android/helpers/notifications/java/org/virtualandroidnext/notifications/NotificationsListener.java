// SPDX-License-Identifier: GPL-2.0-or-later
//
// The notification helper's listener (runtime/README.md, Guest settings;
// runtime/android/guest_notifications.h, the protocol). Android binds it
// once the listener is allowed (cmd notification allow_listener); while it
// is connected the channel listens, and to the host connected there it
// sends a hello, every notification Android shows (with the history flag),
// "synced", then each one posted and removed, each post with its image
// (Images: the picture, large icon, sender's avatar or app's icon) and a
// conversation's fields (Conversation: the sender's name and avatar, the
// conversation's title, a group's flag and icon, its id and the other
// senders), each image an "image" frame before the first post that names
// it on the connection, later ones naming its id alone. It passes on only what
// Android gives a listener (an app or channel the user blocked posts
// nothing; Android may redact what it keeps from untrusted listeners), and
// skips what is no message: ongoing and foreground-service notifications,
// group summaries, media sessions, those an app keeps on this device
// (local only) and those without a title or text. The host's "open" gets a
// one-time ticket for the key ("ready"); OpenActivity, which the runtime
// starts with it, fires the notification's content intent, as a tap in the
// shade does (an auto-cancel notification is cancelled after it), and the
// result goes back as "opened".
package org.virtualandroidnext.notifications;

import android.app.Activity;
import android.app.ActivityOptions;
import android.app.Notification;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.service.notification.NotificationListenerService;
import android.service.notification.StatusBarNotification;
import android.util.Log;

import java.util.HashMap;
import java.util.Iterator;
import java.util.Map;

public final class NotificationsListener extends NotificationListenerService implements Channel.Owner {
    /** The protocol's version (guest_notifications.h, kNotificationProtocol) */
    static final String PROTOCOL = "1";
    /** The manifest's versionCode (guest_notifications.h, kNotificationHelperVersion) */
    static final int VERSION = 6;
    static final int MAX_TITLE = 256;
    static final int MAX_TEXT = 2048;
    static final int MAX_LABEL = 128;
    /** posted's flags: Android shows it without alerting (low importance, Do Not Disturb) */
    static final int SILENT = 1;
    /** in the list sent at a connection: it was there before */
    static final int HISTORY = 2;
    /** an update of it alerts once only (FLAG_ONLY_ALERT_ONCE) */
    static final int ALERT_ONCE = 4;
    /** OpenActivity claims a ticket within this long of its "open" (the
     *  unlock that may follow has OpenActivity's own bound) */
    static final long TICKET_MS = 30000;
    static final int MAX_TICKETS = 16;
    static final int MIN_TICKET = 16;

    private static final int SKIPPED = Notification.FLAG_ONGOING_EVENT | Notification.FLAG_FOREGROUND_SERVICE
            | Notification.FLAG_LOCAL_ONLY | Notification.FLAG_GROUP_SUMMARY;

    /** A notification passed to the host: what a tap needs */
    private static final class Entry {
        final PendingIntent intent;
        final boolean autoCancel;

        Entry(PendingIntent intent, boolean autoCancel) {
            this.intent = intent;
            this.autoCancel = autoCancel;
        }
    }

    /** A ticket's key, its client and the end of its claim */
    static final class Ticket {
        final String key;
        final Channel.Client client;
        final long until;

        Ticket(String key, Channel.Client client, long until) {
            this.key = key;
            this.client = client;
            this.until = until;
        }
    }

    // the connected listener, for OpenActivity (the main thread's)
    private static NotificationsListener connected;
    // the main thread's: the listener's callbacks, the channel's and
    // OpenActivity's run there
    private final Handler main = new Handler(Looper.getMainLooper());
    private Channel channel;
    private Channel.Client client;
    private final Map<String, Entry> entries = new HashMap<>();
    private final Map<String, String> labels = new HashMap<>();
    private final Map<String, Ticket> tickets = new HashMap<>();
    private final Images images = new Images(this);
    // the images the connected client was sent (a new client: none)
    private ImageRules.Sent sent = new ImageRules.Sent(ImageRules.SENT);

    /** posted's fields and its images (null: none) */
    private static final class Post {
        final String[] fields;
        final Images.Image[] images;

        Post(String[] fields, Images.Image... images) {
            this.fields = fields;
            this.images = images;
        }
    }

    /** The connected listener (main thread) */
    static NotificationsListener running() {
        return connected;
    }

    @Override
    public void onListenerConnected() {
        connected = this;
        if (channel == null) {
            channel = new Channel(main, this);
            channel.start();
        }
    }

    @Override
    public void onListenerDisconnected() {
        stopChannel();
    }

    @Override
    public void onDestroy() {
        stopChannel();
        super.onDestroy();
    }

    @Override
    public void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        labels.clear();
        images.clear();
    }

    private void stopChannel() {
        if (connected == this) connected = null;
        tickets.clear();
        if (channel != null) {
            channel.stop();
            channel = null;
        }
        if (client != null) {
            client.close();
            client = null;
        }
        entries.clear();
    }

    @Override
    public void attached(Channel.Client c) {
        if (channel == null) {
            c.close();
            c.start();
            return;
        }
        if (client != null) client.close();
        client = c;
        entries.clear();
        tickets.clear();
        sent = new ImageRules.Sent(ImageRules.SENT);
        // its writer first: the history goes out while it is drawn (the
        // host's requests wait for this call's end on the main thread)
        c.start();
        c.send(Wire.frame("hello", PROTOCOL, Integer.toString(VERSION)));
        int n = 0;
        try {
            StatusBarNotification[] active = getActiveNotifications();
            RankingMap ranking = getCurrentRanking();
            if (active != null) {
                for (StatusBarNotification sbn : active) {
                    Post p = record(sbn, ranking, true);
                    if (p != null) {
                        send(c, p);
                        n++;
                    }
                }
            }
        } catch (RuntimeException e) {
            Log.w(Channel.TAG, "the active notifications: " + e);
        }
        c.send(Wire.frame("synced", Integer.toString(n)));
        Log.i(Channel.TAG, "host connected: " + n + " notifications");
    }

    @Override
    public void detached(Channel.Client c) {
        if (client == c) {
            client = null;
            entries.clear();
            tickets.clear();
        }
    }

    @Override
    public void onNotificationPosted(StatusBarNotification sbn, RankingMap ranking) {
        if (client == null || sbn == null) return;
        Post p = record(sbn, ranking, false);
        if (p != null) {
            send(client, p);
        } else if (entries.remove(sbn.getKey()) != null) {
            // an update that is no longer one to pass on (it became ongoing)
            client.send(Wire.frame("removed", sbn.getKey(), "0"));
        }
    }

    @Override
    public void onNotificationRemoved(StatusBarNotification sbn, RankingMap ranking, int reason) {
        if (sbn == null) return;
        if (entries.remove(sbn.getKey()) != null && client != null) {
            client.send(Wire.frame("removed", sbn.getKey(), Integer.toString(reason)));
        }
    }

    @Override
    public void open(Channel.Client c, String key, String ticket) {
        long now = SystemClock.elapsedRealtime();
        for (Iterator<Ticket> i = tickets.values().iterator(); i.hasNext(); ) {
            if (i.next().until <= now) i.remove();
        }
        if (c != client || ticket.length() < MIN_TICKET || tickets.size() >= MAX_TICKETS) {
            c.send(Wire.frame("opened", key, "refused"));
        } else if (!entries.containsKey(key)) {
            c.send(Wire.frame("opened", key, "gone"));
        } else {
            tickets.put(ticket, new Ticket(key, c, now + TICKET_MS));
            c.send(Wire.frame("ready", key));
        }
    }

    /** OpenActivity's start: its ticket, taken (once) within TICKET_MS of
     *  its "open"; null for an unknown one, and for a late one, which is
     *  answered "expired" */
    Ticket claim(String ticket) {
        Ticket t = tickets.remove(ticket);
        if (t == null) {
            Log.w(Channel.TAG, "open: an unknown ticket");
            return null;
        }
        if (t.until <= SystemClock.elapsedRealtime()) {
            Log.i(Channel.TAG, "open " + Wire.keyLabel(t.key) + ": expired");
            t.client.send(Wire.frame("opened", t.key, "expired"));
            return null;
        }
        return t;
    }

    /** A claimed ticket: the notification's content intent fired from the
     *  activity, or, with notFired, not (the guest stayed locked) */
    void fire(Activity from, Ticket t, String notFired) {
        Entry e = entries.get(t.key);
        String result;
        if (notFired != null) {
            result = notFired;
        } else if (e == null) {
            result = "gone";
        } else if (e.intent == null) {
            result = "no-intent";
        } else {
            try {
                e.intent.send(from, 0, null, null, null, null, options(e.intent));
                result = "sent";
                if (e.autoCancel) cancelNotification(t.key);
            } catch (PendingIntent.CanceledException x) {
                result = "canceled";
            } catch (RuntimeException x) {
                result = "failed: " + x;
            }
        }
        Log.i(Channel.TAG, "open " + Wire.keyLabel(t.key) + ": " + result);
        t.client.send(Wire.frame("opened", t.key, result));
    }

    /** An activity's start from the tap: the sender's (the helper's, in front
     *  with OpenActivity) privilege to start it, which Android 14 and later
     *  give a PendingIntent's start only when its sender opts in */
    @SuppressWarnings("deprecation")
    private static Bundle options(PendingIntent pi) {
        if (Build.VERSION.SDK_INT < 34 || !pi.isActivity()) return null;
        ActivityOptions o = ActivityOptions.makeBasic();
        o.setPendingIntentBackgroundActivityStartMode(Build.VERSION.SDK_INT >= 36
                ? ActivityOptions.MODE_BACKGROUND_ACTIVITY_START_ALLOW_IF_VISIBLE
                : ActivityOptions.MODE_BACKGROUND_ACTIVITY_START_ALLOWED);
        return o.toBundle();
    }

    /** A post to the client: its images first where the client was not sent them */
    private void send(Channel.Client c, Post p) {
        for (Images.Image i : p.images) {
            if (i != null && !sent.use(i.id)) {
                c.send(Wire.frame(ImageRules.ascii("image"), ImageRules.ascii(i.id), i.bytes));
            }
        }
        c.send(Wire.frame(p.fields));
    }

    /** The notification's images; none where it fails */
    private Images.Found images(StatusBarNotification sbn, Conversation conversation) {
        try {
            return images.of(sbn, conversation);
        } catch (RuntimeException | OutOfMemoryError e) {
            Log.w(Channel.TAG, "an image of " + sbn.getPackageName() + ": " + e);
            return new Images.Found();
        }
    }

    /** The notification's conversation (Conversation); none where it fails */
    private static Conversation conversation(StatusBarNotification sbn) {
        try {
            return Conversation.of(sbn.getNotification());
        } catch (RuntimeException e) {
            Log.w(Channel.TAG, "a conversation of " + sbn.getPackageName() + ": " + e);
            return null;
        }
    }

    private static String id(Images.Image i) {
        return i == null ? "" : i.id;
    }

    /** posted's fields and image, or null for one not to pass on (its entry kept for a tap) */
    private Post record(StatusBarNotification sbn, RankingMap rankingMap, boolean history) {
        Notification n = sbn.getNotification();
        String pkg = sbn.getPackageName();
        if (n == null || (n.flags & SKIPPED) != 0 || getPackageName().equals(pkg)) return null;
        Bundle x = n.extras;
        if (x != null && x.containsKey(Notification.EXTRA_MEDIA_SESSION)) return null;
        Ranking r = new Ranking();
        boolean ranked = rankingMap != null && rankingMap.getRanking(sbn.getKey(), r);
        if (ranked && (r.getImportance() == NotificationManager.IMPORTANCE_NONE || r.isSuspended())) return null;
        String title = text(x, Notification.EXTRA_TITLE, MAX_TITLE);
        if (title.isEmpty()) title = text(x, Notification.EXTRA_TITLE_BIG, MAX_TITLE);
        if (title.isEmpty()) title = text(x, Notification.EXTRA_CONVERSATION_TITLE, MAX_TITLE);
        String body = text(x, Notification.EXTRA_BIG_TEXT, MAX_TEXT);
        if (body.isEmpty()) body = text(x, Notification.EXTRA_TEXT, MAX_TEXT);
        if (body.isEmpty()) body = lines(x);
        if (title.isEmpty() && body.isEmpty()) return null;
        int flags = history ? HISTORY : 0;
        if (ranked && (r.getImportance() < NotificationManager.IMPORTANCE_DEFAULT || !r.matchesInterruptionFilter())) {
            flags |= SILENT;
        }
        if ((n.flags & Notification.FLAG_ONLY_ALERT_ONCE) != 0) flags |= ALERT_ONCE;
        entries.put(sbn.getKey(), new Entry(n.contentIntent, (n.flags & Notification.FLAG_AUTO_CANCEL) != 0));
        Conversation c = conversation(sbn);
        Images.Found found = images(sbn, c);
        Images.Image image = found.image;
        return new Post(new String[] {"posted", sbn.getKey(), pkg, label(pkg), title, body,
                Long.toString(sbn.getPostTime()), Integer.toString(flags), id(image), image == null ? "" : image.kind,
                c == null ? "" : c.sender, id(found.avatar), c == null ? "" : c.title,
                c != null && c.group ? "1" : "0", id(found.groupIcon), c == null ? "" : c.id,
                c == null ? "" : ConversationRules.joined(c.participants)},
                image, found.avatar, found.groupIcon);
    }

    private static String text(Bundle x, String key, int max) {
        if (x == null) return "";
        CharSequence cs = x.getCharSequence(key);
        return cs == null ? "" : Wire.cut(cs, max).trim();
    }

    /** An inbox's lines, one per line */
    private static String lines(Bundle x) {
        if (x == null) return "";
        CharSequence[] lines = x.getCharSequenceArray(Notification.EXTRA_TEXT_LINES);
        if (lines == null) return "";
        StringBuilder b = new StringBuilder();
        for (CharSequence l : lines) {
            if (l == null) continue;
            if (b.length() > 0) b.append('\n');
            b.append(l);
        }
        return Wire.cut(b, MAX_TEXT).trim();
    }

    /** The app's label in the guest's language; its package where it cannot be read */
    private String label(String pkg) {
        String l = labels.get(pkg);
        if (l != null) return l;
        PackageManager pm = getPackageManager();
        try {
            ApplicationInfo ai = pm.getApplicationInfo(pkg, 0);
            l = Wire.cut(pm.getApplicationLabel(ai), MAX_LABEL).trim();
        } catch (PackageManager.NameNotFoundException | RuntimeException e) {
            l = "";
        }
        if (l.isEmpty()) l = pkg;
        labels.put(pkg, l);
        return l;
    }
}
