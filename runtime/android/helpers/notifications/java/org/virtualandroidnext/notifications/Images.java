// SPDX-License-Identifier: GPL-2.0-or-later
//
// A notification's images for the host (guest_notifications.h, the
// protocol's "image"; the sizes and the bound: ImageRules). Its image: a
// big-picture notification's picture (JPEG), else its large icon, else the
// avatar of the sender of a conversation's last message from another person
// (Conversation: MessagingStyle, API 30 on), else the posting app's icon (an
// adaptive one drawn with its mask). A conversation's also: the sender's
// avatar (its Person's icon, else one-to-one the large icon) and a group's
// icon (the conversation's icon, else the large icon; ConversationRules),
// each drawn once (one image can be several of them: one id). Each is
// drawn into a bitmap of at most ImageRules' size and encoded (PNG for the
// icons); the small icon (a status bar glyph) never, nor an Icon given as a
// URI but by the system's provider (ImageRules.draws: the next source
// instead). The app's icon comes from the
// ApplicationInfo Android puts into each notification's extras (so it needs
// no visibility of the app), else from the package; it is kept per package
// until the configuration changes. Anything that cannot be drawn or does
// not fit gives none: the notification goes without that image.
package org.virtualandroidnext.notifications;

import android.app.Notification;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.Icon;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Parcelable;
import android.service.notification.StatusBarNotification;

import java.io.ByteArrayOutputStream;
import java.util.LinkedHashMap;
import java.util.Map;

final class Images {
    /** Android's key of the posting app's ApplicationInfo in the extras
     *  (Notification.EXTRA_BUILDER_APPLICATION_INFO, set by the notification service) */
    static final String EXTRA_APP_INFO = "android.appInfo";
    /** The apps whose icon is kept */
    static final int APP_ICONS = 64;

    /** One image for the host */
    static final class Image {
        final String id;
        final String kind;
        final byte[] bytes;

        Image(String kind, byte[] bytes) {
            this.id = ImageRules.id(bytes);
            this.kind = kind;
            this.bytes = bytes;
        }
    }

    /** What is drawn: its own size (0 or less: none) and the drawing */
    private interface Source {
        int width();

        int height();

        void draw(Canvas c, int w, int h);
    }

    private final Context context;
    // per package; a null value: the app has none that can be drawn
    private final Map<String, Image> appIcons = new LinkedHashMap<String, Image>(16, 0.75f, true) {
        private static final long serialVersionUID = 1L;

        @Override
        protected boolean removeEldestEntry(Map.Entry<String, Image> eldest) {
            return size() > APP_ICONS;
        }
    };

    Images(Context context) {
        this.context = context;
    }

    /** The configuration changed (density, theme): the apps' icons drawn anew */
    void clear() {
        appIcons.clear();
    }

    /** A post's images: its image, a conversation's sender's avatar and
     *  group's icon (each null: none) */
    static final class Found {
        Image image;
        Image avatar;
        Image groupIcon;
    }

    /** The notification's images (c: its conversation, null for none) */
    Found of(StatusBarNotification sbn, Conversation c) {
        Notification n = sbn.getNotification();
        Bundle x = n.extras;
        Found out = new Found();
        // each source drawn once
        Image large = null;
        boolean largeDrawn = false;
        Image person = null;
        boolean personDrawn = false;
        out.image = draw(picture(x), ImageRules.PICTURE);
        if (out.image == null) {
            large = draw(large(n), ImageRules.LARGE);
            largeDrawn = true;
            out.image = large;
        }
        if (out.image == null && c != null) {
            person = draw(icon(c.senderIcon), ImageRules.SENDER);
            personDrawn = true;
            out.image = person;
        }
        if (out.image == null) out.image = app(sbn.getPackageName(), x);
        if (c == null) return out;
        if (!personDrawn) person = draw(icon(c.senderIcon), ImageRules.SENDER);
        boolean hasLarge = largeDrawn ? large != null : hasLarge(n);
        int a = ConversationRules.avatar(person != null, hasLarge, c.group);
        Image conversationIcon = c.group ? draw(icon(c.icon), ImageRules.LARGE) : null;
        int g = ConversationRules.groupIcon(conversationIcon != null, hasLarge, c.group);
        if ((a == ConversationRules.LARGE || g == ConversationRules.LARGE) && !largeDrawn) {
            large = draw(large(n), ImageRules.LARGE);
        }
        out.avatar = a == ConversationRules.PERSON ? person : a == ConversationRules.LARGE ? large : null;
        out.groupIcon = g == ConversationRules.CONVERSATION ? conversationIcon
                : g == ConversationRules.LARGE ? large : null;
        return out;
    }

    /** The notification has a large icon (drawn or not) */
    @SuppressWarnings("deprecation")
    private static boolean hasLarge(Notification n) {
        return n.getLargeIcon() != null || n.largeIcon != null;
    }

    // ---- the sources ----

    private Source picture(Bundle x) {
        if (x == null) return null;
        Bitmap b = parcelable(x, Notification.EXTRA_PICTURE, Bitmap.class);
        if (b != null) return bitmap(b);
        return icon(parcelable(x, Notification.EXTRA_PICTURE_ICON, Icon.class));
    }

    @SuppressWarnings("deprecation")
    private Source large(Notification n) {
        Source s = icon(n.getLargeIcon());
        if (s == null && n.largeIcon != null) s = bitmap(n.largeIcon);
        return s;
    }

    private Image app(String pkg, Bundle x) {
        if (appIcons.containsKey(pkg)) return appIcons.get(pkg);
        PackageManager pm = context.getPackageManager();
        Drawable d = null;
        try {
            ApplicationInfo ai = x == null ? null : parcelable(x, EXTRA_APP_INFO, ApplicationInfo.class);
            d = ai != null && pkg.equals(ai.packageName) ? pm.getApplicationIcon(ai) : pm.getApplicationIcon(pkg);
        } catch (PackageManager.NameNotFoundException | RuntimeException e) {
            d = null;
        }
        Image i = draw(drawable(d), ImageRules.APP);
        appIcons.put(pkg, i);
        return i;
    }

    private Source icon(Icon icon) {
        if (icon == null) return null;
        try {
            int type = icon.getType();
            String scheme = null;
            int uid = -1;
            if (type == ImageRules.ICON_URI || type == ImageRules.ICON_URI_ADAPTIVE) {
                Uri uri = icon.getUri();
                scheme = uri == null ? null : uri.getScheme();
                uid = providerUid(uri);
            }
            if (!ImageRules.draws(type, scheme, uid)) return null;
            return drawable(icon.loadDrawable(context));
        } catch (RuntimeException e) {
            // another app's resource or URI that cannot be read
            return null;
        }
    }

    /** The uid of the content: URI's provider (package manager's, no call
     *  of the provider), -1 for none found */
    private int providerUid(Uri uri) {
        if (uri == null || !"content".equals(uri.getScheme()) || uri.getAuthority() == null) return -1;
        ProviderInfo p = context.getPackageManager().resolveContentProvider(uri.getAuthority(), 0);
        return p == null || p.applicationInfo == null ? -1 : p.applicationInfo.uid;
    }

    private static Source drawable(Drawable d) {
        if (d == null) return null;
        return new Source() {
            @Override
            public int width() {
                return d.getIntrinsicWidth();
            }

            @Override
            public int height() {
                return d.getIntrinsicHeight();
            }

            @Override
            public void draw(Canvas c, int w, int h) {
                d.setBounds(0, 0, w, h);
                d.draw(c);
            }
        };
    }

    private static Source bitmap(Bitmap b) {
        if (b == null || b.isRecycled()) return null;
        final Bitmap soft = b.getConfig() == Bitmap.Config.HARDWARE ? b.copy(Bitmap.Config.ARGB_8888, false) : b;
        if (soft == null) return null;
        return new Source() {
            @Override
            public int width() {
                return soft.getWidth();
            }

            @Override
            public int height() {
                return soft.getHeight();
            }

            @Override
            public void draw(Canvas c, int w, int h) {
                c.drawBitmap(soft, null, new Rect(0, 0, w, h), new Paint(Paint.FILTER_BITMAP_FLAG));
            }
        };
    }

    // ---- drawing and encoding ----

    /** The source drawn and encoded at the kind's sizes in order: the first that fits */
    private static Image draw(Source s, String kind) {
        if (s == null) return null;
        try {
            for (int side : ImageRules.sides(kind)) {
                byte[] bytes = encode(s, side, ImageRules.jpeg(kind));
                if (bytes == null) return null;
                if (ImageRules.fits(bytes)) return new Image(kind, bytes);
            }
        } catch (RuntimeException | OutOfMemoryError e) {
            // a hardware bitmap in a drawable, a drawable that fails to draw
        }
        return null;
    }

    private static byte[] encode(Source s, int side, boolean jpeg) {
        int[] wh = ImageRules.fit(s.width(), s.height(), side);
        Bitmap b = Bitmap.createBitmap(wh[0], wh[1], Bitmap.Config.ARGB_8888);
        try {
            Canvas c = new Canvas(b);
            if (jpeg) c.drawColor(Color.WHITE);
            s.draw(c, wh[0], wh[1]);
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            boolean ok = jpeg ? b.compress(Bitmap.CompressFormat.JPEG, ImageRules.JPEG_QUALITY, out)
                    : b.compress(Bitmap.CompressFormat.PNG, 100, out);
            return ok ? out.toByteArray() : null;
        } finally {
            b.recycle();
        }
    }

    // ---- the extras ----

    @SuppressWarnings("deprecation")
    static <T> T parcelable(Bundle x, String key, Class<T> type) {
        try {
            if (Build.VERSION.SDK_INT >= 33) return x.getParcelable(key, type);
            Object o = x.getParcelable(key);
            return type.isInstance(o) ? type.cast(o) : null;
        } catch (RuntimeException e) {
            // another type under the key, or one that cannot be read
            return null;
        }
    }

    @SuppressWarnings("deprecation")
    static Parcelable[] parcelables(Bundle x, String key) {
        try {
            if (Build.VERSION.SDK_INT >= 33) return x.getParcelableArray(key, Parcelable.class);
            return x.getParcelableArray(key);
        } catch (RuntimeException e) {
            return null;
        }
    }
}
