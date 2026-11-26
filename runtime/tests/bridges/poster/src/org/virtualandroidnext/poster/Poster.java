// SPDX-License-Identifier: GPL-2.0-or-later
//
// The bridges boot test's conversation poster (runtime/README.md, Host
// bridges: notifications), a receiver run with
//
//   am broadcast -n org.virtualandroidnext.poster/.Poster -f 32 --es mode one|group|clear
//
// (32: FLAG_INCLUDE_STOPPED_PACKAGES, the poster is stopped after its
// install); its notifications stay until it is uninstalled.
// mode one: a one-to-one MessagingStyle notification (id 1, shortcut id
// "van-ann"): the user "VanMe" (key "me"), a message from "VanAnn" (key
// "ann"), whose Person has a red 96 x 96 bitmap icon; the notification's
// large icon a blue 120 x 120 bitmap. mode group: a group conversation
// (id 2, title "VAN group"): a message from "VanCara" (no icon), one of
// the user's own, then one from "VanBob" (a green 64 x 64 bitmap icon), the
// large icon (the group's picture) a yellow 100 x 100 bitmap. mode clear:
// the poster's notifications cancelled. Each on the channel "van"
// (default importance). The broadcast's result data: "ok <mode>" or
// "fail <why>".
package org.virtualandroidnext.poster;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Person;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.drawable.Icon;

public final class Poster extends BroadcastReceiver {
    static final String CHANNEL = "van";

    @Override
    public void onReceive(Context context, Intent intent) {
        String mode = intent.getStringExtra("mode");
        String result;
        try {
            result = "ok " + post(context, mode == null ? "one" : mode);
        } catch (RuntimeException e) {
            result = "fail " + e;
        }
        setResultData(result);
    }

    private static Bitmap square(int side, int color) {
        Bitmap b = Bitmap.createBitmap(side, side, Bitmap.Config.ARGB_8888);
        b.eraseColor(color);
        return b;
    }

    private static Person person(String name, String key, Bitmap icon) {
        Person.Builder p = new Person.Builder().setName(name).setKey(key);
        if (icon != null) p.setIcon(Icon.createWithBitmap(icon));
        return p.build();
    }

    static String post(Context c, String mode) {
        NotificationManager nm = c.getSystemService(NotificationManager.class);
        if ("clear".equals(mode)) {
            nm.cancelAll();
            return mode;
        }
        nm.createNotificationChannel(new NotificationChannel(CHANNEL, "VAN", NotificationManager.IMPORTANCE_DEFAULT));
        Person me = person("VanMe", "me", null);
        long now = System.currentTimeMillis();
        Notification.Builder b = new Notification.Builder(c, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_notify_chat)
                .setWhen(now);
        int id;
        if ("one".equals(mode)) {
            id = 1;
            Person ann = person("VanAnn", "ann", square(96, 0xffd02020));
            b.setStyle(new Notification.MessagingStyle(me).addMessage("VAN hello from Ann", now, ann))
                    .setLargeIcon(square(120, 0xff2040d0))
                    .setShortcutId("van-ann");
        } else if ("group".equals(mode)) {
            id = 2;
            Person bob = person("VanBob", "bob", square(64, 0xff20a040));
            Person cara = person("VanCara", "cara", null);
            b.setStyle(new Notification.MessagingStyle(me).setConversationTitle("VAN group")
                    .setGroupConversation(true)
                    .addMessage("VAN hi all", now - 2000, cara)
                    .addMessage("VAN my reply", now - 1000, (Person) null)
                    .addMessage("VAN group hello", now, bob))
                    .setLargeIcon(square(100, 0xffe0c020));
        } else {
            throw new IllegalArgumentException("mode " + mode);
        }
        nm.notify(id, b.build());
        return mode;
    }
}
