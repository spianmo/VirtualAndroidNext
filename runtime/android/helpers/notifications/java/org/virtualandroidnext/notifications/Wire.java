// SPDX-License-Identifier: GPL-2.0-or-later
//
// The helper's frames (runtime/android/guest_notifications.h, the
// protocol): a frame is a 4-byte big-endian length (1..MAX_FRAME) and that
// many bytes of fields, each a 2-byte big-endian length and its UTF-8
// bytes (an image's field: its bytes); the first field names the message.
package org.virtualandroidnext.notifications;

import java.io.DataInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

final class Wire {
    static final int MAX_FRAME = 262144;
    static final int MAX_FIELD = 65535;

    private Wire() {}

    /** The frame of the fields (each cut to MAX_FIELD bytes at a character's start) */
    static byte[] frame(String... fields) {
        byte[][] bytes = new byte[fields.length][];
        for (int i = 0; i < fields.length; i++) bytes[i] = utf8(fields[i] == null ? "" : fields[i], MAX_FIELD);
        return frame(bytes);
    }

    /** The frame of fields given as bytes (an image's), each at most MAX_FIELD */
    static byte[] frame(byte[]... bytes) {
        int size = 0;
        for (byte[] b : bytes) {
            if (b.length > MAX_FIELD) throw new IllegalArgumentException("a field of " + b.length + " bytes");
            size += 2 + b.length;
        }
        if (size > MAX_FRAME) throw new IllegalArgumentException("frame of " + size + " bytes");
        byte[] out = new byte[4 + size];
        put32(out, 0, size);
        int at = 4;
        for (byte[] b : bytes) {
            out[at] = (byte) (b.length >> 8);
            out[at + 1] = (byte) b.length;
            System.arraycopy(b, 0, out, at + 2, b.length);
            at += 2 + b.length;
        }
        return out;
    }

    /** The next frame's fields; EOFException at the stream's end, another IOException for a bad frame */
    static List<String> read(DataInputStream in) throws IOException {
        int size = in.readInt();
        if (size <= 0 || size > MAX_FRAME) throw new IOException("bad frame length " + size);
        byte[] b = new byte[size];
        in.readFully(b);
        List<String> fields = new ArrayList<>();
        int at = 0;
        while (at < size) {
            if (size - at < 2) throw new IOException("a field length past the frame");
            int n = ((b[at] & 0xff) << 8) | (b[at + 1] & 0xff);
            at += 2;
            if (n > size - at) throw new IOException("a field past the frame");
            fields.add(new String(b, at, n, StandardCharsets.UTF_8));
            at += n;
        }
        return fields;
    }

    /** The text's UTF-8, cut to at most max bytes at a character's start */
    static byte[] utf8(String text, int max) {
        byte[] b = text.getBytes(StandardCharsets.UTF_8);
        if (b.length <= max) return b;
        int end = max;
        while (end > 0 && (b[end] & 0xc0) == 0x80) end--;
        byte[] cut = new byte[end];
        System.arraycopy(b, 0, cut, 0, end);
        return cut;
    }

    /** At most max UTF-16 units, not ending inside a surrogate pair */
    static String cut(CharSequence text, int max) {
        if (text == null) return "";
        String s = text.toString();
        if (s.length() <= max) return s;
        int end = max;
        if (Character.isHighSurrogate(s.charAt(end - 1))) end--;
        return s.substring(0, end);
    }

    /** A notification's key for a log line: its package (the key's second
     *  '|' field, "?" without one) and "#" with 8 hex digits of the key's
     *  FNV-1a (32-bit, of its UTF-8 bytes; guest_notifications.h's
     *  notification_key_label()), never the key, whose tag is the posting
     *  app's own string */
    static String keyLabel(String key) {
        int h = 0x811c9dc5;
        for (byte b : (key == null ? "" : key).getBytes(StandardCharsets.UTF_8)) {
            h ^= b & 0xff;
            h *= 0x01000193;
        }
        String pkg = "";
        int a = key == null ? -1 : key.indexOf('|');
        int z = a < 0 ? -1 : key.indexOf('|', a + 1);
        if (z > a) pkg = cut(key.substring(a + 1, z), 160);
        return (pkg.isEmpty() ? "?" : pkg) + " #" + String.format(java.util.Locale.ROOT, "%08x", h);
    }

    private static void put32(byte[] b, int at, int v) {
        b[at] = (byte) (v >>> 24);
        b[at + 1] = (byte) (v >>> 16);
        b[at + 2] = (byte) (v >>> 8);
        b[at + 3] = (byte) v;
    }
}
