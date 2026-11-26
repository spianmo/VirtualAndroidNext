// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-notification-images' checks on a host's JVM
// (test_notification_images.py compiles this with the helper's Wire.java
// and ImageRules.java, which use no Android class): the sizes tried and
// the fit (shape kept, never enlarged, a drawable without a size square),
// the one-field bound, the image's id (the SHA-256 prefix the script
// computes too: argument 1 its bytes' hex, argument 2 the id), the ids a
// connection sent (least recently used dropped first) against a model of
// the host's cache of 32 (each id a post names is there), and an image's
// frame (its bytes as one field, a field past 65535 bytes refused).
package org.virtualandroidnext.notifications;

import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Random;

public final class ImageRulesCheck {
    private static int failures;

    private static void check(boolean ok, String what) {
        System.out.println((ok ? "ok   " : "FAIL ") + what);
        if (!ok) failures++;
    }

    private static boolean fit(int w, int h, int side, int ew, int eh) {
        int[] got = ImageRules.fit(w, h, side);
        return got[0] == ew && got[1] == eh;
    }

    private static byte[] hex(String s) {
        byte[] b = new byte[s.length() / 2];
        for (int i = 0; i < b.length; i++) b[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
        return b;
    }

    public static void main(String[] args) {
        // the sizes
        check(Arrays.equals(ImageRules.sides(ImageRules.LARGE), new int[] {144, 96}), "an icon: 144 px, then 96 px");
        check(Arrays.equals(ImageRules.sides(ImageRules.APP), new int[] {144, 96}), "an app's icon: 144 px, then 96 px");
        check(Arrays.equals(ImageRules.sides(ImageRules.SENDER), new int[] {144, 96}), "a sender's: 144 px, then 96 px");
        check(Arrays.equals(ImageRules.sides(ImageRules.PICTURE), new int[] {480, 320}),
                "a picture: 480 px, then 320 px");
        check(ImageRules.jpeg(ImageRules.PICTURE) && !ImageRules.jpeg(ImageRules.LARGE)
                && !ImageRules.jpeg(ImageRules.APP), "JPEG for a picture alone");
        // the fit
        check(fit(288, 288, 144, 144, 144), "288 x 288 into 144: 144 x 144");
        check(fit(400, 200, 144, 144, 72), "400 x 200 into 144: 144 x 72 (its shape)");
        check(fit(200, 400, 144, 72, 144), "200 x 400 into 144: 72 x 144");
        check(fit(64, 48, 144, 64, 48), "64 x 48 into 144: never enlarged");
        check(fit(-1, -1, 144, 144, 144) && fit(0, 10, 96, 96, 96), "no size of its own: square");
        check(fit(10000, 1, 144, 144, 1), "a line stays at least 1 px");
        check(fit(1080, 2340, 480, 222, 480), "a tall picture into 480");
        // the bound
        check(ImageRules.MAX_BYTES == 65535, "at most 65535 bytes (one field)");
        check(ImageRules.fits(new byte[65535]) && !ImageRules.fits(new byte[65536]) && !ImageRules.fits(new byte[0])
                && !ImageRules.fits(null), "fits: 1..65535 bytes");
        // the id
        if (args.length == 2) {
            check(ImageRules.id(hex(args[0])).equals(args[1]), "the id is the SHA-256's first 16 bytes in hex");
        } else {
            check(false, "the id: no bytes and id given");
        }
        check(ImageRules.id(new byte[] {1}).matches("[0-9a-f]{32}"), "an id is 32 hex digits");
        // the ids sent, against the host's cache (an LRU of 32: each named id is there)
        ImageRules.Sent sent = new ImageRules.Sent(ImageRules.SENT);
        check(!sent.use("a") && sent.use("a"), "an id is sent once, then named");
        for (int i = 0; i < ImageRules.SENT - 1; i++) sent.use("x" + i);
        check(sent.use("a"), "16 ids remembered");
        sent.use("y");
        check(!sent.use("x0"), "the least recently used dropped: sent again");
        check(sent.size() == ImageRules.SENT, "at most 16 remembered");
        final int hostKeeps = 32;
        Map<String, Boolean> host = new LinkedHashMap<String, Boolean>(16, 0.75f, true) {
            private static final long serialVersionUID = 1L;

            @Override
            protected boolean removeEldestEntry(Map.Entry<String, Boolean> e) {
                return size() > hostKeeps;
            }
        };
        ImageRules.Sent helper = new ImageRules.Sent(ImageRules.SENT);
        Random r = new Random(7);
        int named = 0;
        int missing = 0;
        for (int i = 0; i < 20000; i++) {
            String id = "i" + (r.nextInt(4) == 0 ? r.nextInt(200) : r.nextInt(24));
            if (helper.use(id)) {
                named++;
                if (host.get(id) == null) missing++;
            } else {
                host.put(id, Boolean.TRUE);  // the image frame
                host.get(id);                // the post that names it
            }
        }
        check(named > 1000 && missing == 0, "every id a post names is in the host's cache of 32 (" + named
                + " named, " + missing + " missing)");
        // the image's frame
        byte[] png = new byte[65535];
        png[0] = (byte) 0x89;
        byte[] f = Wire.frame(ImageRules.ascii("image"), ImageRules.ascii("0123456789abcdef0123456789abcdef"), png);
        int size = ((f[0] & 0xff) << 24) | ((f[1] & 0xff) << 16) | ((f[2] & 0xff) << 8) | (f[3] & 0xff);
        check(size == 2 + 5 + 2 + 32 + 2 + 65535 && f.length == 4 + size, "an image's frame: three fields");
        check((f[4 + 2 + 5 + 2 + 32] & 0xff) == 0xff && (f[4 + 2 + 5 + 2 + 32 + 1] & 0xff) == 0xff
                && (f[4 + 2 + 5 + 2 + 32 + 2] & 0xff) == 0x89, "its bytes as one field of 65535");
        boolean refused = false;
        try {
            Wire.frame(ImageRules.ascii("image"), ImageRules.ascii("id"), new byte[65536]);
        } catch (IllegalArgumentException e) {
            refused = true;
        }
        check(refused, "a field past 65535 bytes refused");
        check(Arrays.equals(Wire.frame("removed", "k", "18"),
                Wire.frame(ImageRules.ascii("removed"), ImageRules.ascii("k"), ImageRules.ascii("18"))),
                "text fields frame as their bytes");
        System.out.println(failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
