// SPDX-License-Identifier: GPL-2.0-or-later
//
// The rules of a notification's image for the host (guest_notifications.h,
// the protocol's "image"), without Android's classes, so that
// runtime-notification-images runs them on a host's JVM: the sizes tried
// (an icon's longer side at most ICON_PX, then SMALL_ICON_PX, as PNG; a big
// picture's PICTURE_PX, then SMALL_PICTURE_PX, as JPEG; never enlarged),
// the bound (one field: MAX_BYTES), the image's id (its bytes' SHA-256),
// the ids a connection sent (the host keeps more of them: an image is sent
// once while the host still has it) and the icons drawn (a URI's only from
// the system's own provider).
package org.virtualandroidnext.notifications;

import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.LinkedHashMap;
import java.util.Map;

final class ImageRules {
    /** An icon's longer side at most (PNG), then the smaller where its PNG is too large */
    static final int ICON_PX = 144;
    static final int SMALL_ICON_PX = 96;
    /** A big picture's longer side at most (JPEG), then the smaller */
    static final int PICTURE_PX = 480;
    static final int SMALL_PICTURE_PX = 320;
    static final int JPEG_QUALITY = 85;
    /** An image is one field: at most this many bytes (guest_notifications.h, kMaxImage) */
    static final int MAX_BYTES = Wire.MAX_FIELD;
    /** The ids a connection remembers as sent; the host keeps the last
     *  kImageCache (32) it was sent or named, so it has each of these */
    static final int SENT = 16;
    /** The image's kinds (posted's field) */
    static final String LARGE = "large";
    static final String SENDER = "sender";
    static final String APP = "app";
    static final String PICTURE = "picture";
    /** android.graphics.drawable.Icon's types (getType(), API 28) given as a
     *  URI: TYPE_URI and TYPE_URI_ADAPTIVE_BITMAP */
    static final int ICON_URI = 4;
    static final int ICON_URI_ADAPTIVE = 6;
    /** The system's uid (android.os.Process.SYSTEM_UID): system_server's */
    static final int SYSTEM_UID = 1000;

    private ImageRules() {}

    /** An Icon of the type is drawn: a bitmap, its bytes or a resource
     *  always; one given as a URI only as content: of a provider that
     *  runs as the system (providerUid: the uid of the URI's provider, -1
     *  none found), as Android 17's offload of a big picture's bitmap
     *  (content://com.android.bitmapoffload/, the "android" package's).
     *  Icon.loadDrawable opens and decodes a URI on the calling thread, the
     *  listener's main one, with no deadline: another app's provider (or a
     *  file:) could stall the helper, so it gives no image */
    static boolean draws(int iconType, String scheme, int providerUid) {
        if (iconType != ICON_URI && iconType != ICON_URI_ADAPTIVE) return true;
        return "content".equals(scheme) && providerUid == SYSTEM_UID;
    }

    /** The longer sides to try for an image of the kind, in order */
    static int[] sides(String kind) {
        return PICTURE.equals(kind) ? new int[] {PICTURE_PX, SMALL_PICTURE_PX} : new int[] {ICON_PX, SMALL_ICON_PX};
    }

    static boolean jpeg(String kind) {
        return PICTURE.equals(kind);
    }

    /** w x h fitted into side x side with its shape kept, never enlarged, at
     *  least 1 x 1; without a size of its own (a colour, a vector without
     *  one: 0 or less) side x side */
    static int[] fit(int w, int h, int side) {
        if (w <= 0 || h <= 0) return new int[] {side, side};
        if (w <= side && h <= side) return new int[] {w, h};
        if (w >= h) {
            return new int[] {side, Math.max(1, (int) Math.round((double) h * side / w))};
        }
        return new int[] {Math.max(1, (int) Math.round((double) w * side / h)), side};
    }

    /** The bytes go as an image: some, and within one field */
    static boolean fits(byte[] bytes) {
        return bytes != null && bytes.length > 0 && bytes.length <= MAX_BYTES;
    }

    /** The image's id: the first 16 bytes of its bytes' SHA-256 as 32 hex digits */
    static String id(byte[] bytes) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-256").digest(bytes);
            StringBuilder b = new StringBuilder(32);
            for (int i = 0; i < 16; i++) {
                b.append(Character.forDigit((d[i] >> 4) & 15, 16)).append(Character.forDigit(d[i] & 15, 16));
            }
            return b.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static byte[] ascii(String s) {
        return s.getBytes(StandardCharsets.US_ASCII);
    }

    /** The ids one connection sent, least recently used first */
    static final class Sent {
        private final int max;
        private final LinkedHashMap<String, Boolean> ids;

        Sent(int max) {
            this.max = max;
            this.ids = new LinkedHashMap<String, Boolean>(16, 0.75f, true) {
                private static final long serialVersionUID = 1L;

                @Override
                protected boolean removeEldestEntry(Map.Entry<String, Boolean> eldest) {
                    return size() > Sent.this.max;
                }
            };
        }

        /** A post names the id: true when the connection sent it already
         *  (the host has it), false when it is to be sent now (remembered) */
        boolean use(String id) {
            if (ids.get(id) != null) return true;
            ids.put(id, Boolean.TRUE);
            return false;
        }

        int size() {
            return ids.size();
        }
    }
}
