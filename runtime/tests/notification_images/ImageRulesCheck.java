// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-notification-images' checks on a host's JVM
// (test_notification_images.py compiles this with the helper's Wire.java,
// ImageRules.java, Outbox.java and ConversationRules.java, which use no
// Android class): the sizes
// tried and the fit (shape kept, never enlarged, a drawable without a size
// square), the one-field bound, the image's id (the SHA-256 prefix the
// script computes too: argument 1 its bytes' hex, argument 2 the id), the
// ids a connection sent (least recently used dropped first) against a
// model of the host's cache of 32 (each id a post names is there), an
// image's frame (its bytes as one field, a field past 65535 bytes
// refused), the icons drawn (one given as a URI only from the system's
// provider) and the writer's queue (its bounds of count and bytes: 8 MiB
// of image frames at most, the frames in order, the end after them); and
// a notification key's log label (Wire.keyLabel: FNV-1a's test vector,
// its package, never its tag); a conversation's rules (the sender: the last
// message from another person, the user's own told by key or name; the
// other senders, each once, at most 8; a group, also by an old app's title;
// the avatar and the group's icon from the person's icon, the large icon or
// the conversation's icon; a name on one line, cut) and up to three ids a
// post names against the host's cache.
package org.virtualandroidnext.notifications;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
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

    private static List<String> list(String... names) {
        return new ArrayList<>(Arrays.asList(names));
    }

    /** ConversationRules: the sender, the participants, a group, the images' sources */
    private static void conversations() {
        // the sender: the last message from another person ("" the user's own)
        check(ConversationRules.sender(list("Ann", "", "Bob", "")) == 2, "the sender: the last from another person");
        check(ConversationRules.sender(list("", "")) == -1 && ConversationRules.sender(list()) == -1,
                "only the user's own messages: no sender");
        check(ConversationRules.isUser("", "k", "Me", "k") && ConversationRules.isUser(null, null, "Me", null),
                "a message without a sender's name is the user's");
        check(ConversationRules.isUser("Me", "u1", "Me", "u1") && !ConversationRules.isUser("Me", "u2", "Me", "u1"),
                "the user told by the key where both have one");
        check(ConversationRules.isUser("Me", null, "Me", "u1") && !ConversationRules.isUser("Ann", null, "Me", null),
                "else by the name");
        check(!ConversationRules.isUser("Ann", null, "", null), "a user without a name: nobody is the user");
        // the other senders
        check(ConversationRules.participants(list("Cara", "Bob", "", "Dan", "Cara", "Bob"), "Bob")
                .equals(list("Cara", "Dan")), "the other senders: each once, the most recent first");
        List<String> many = new ArrayList<>();
        for (int i = 0; i < 20; i++) many.add("P" + i);
        List<String> eight = ConversationRules.participants(many, "P19");
        check(eight.size() == ConversationRules.MAX_PARTICIPANTS && eight.get(0).equals("P18")
                && eight.get(7).equals("P11"), "at most 8 other senders");
        check(ConversationRules.joined(list("Cara", "Dan")).equals("Cara\nDan")
                && ConversationRules.joined(list()).isEmpty(), "one name per line");
        // a name: one line, cut
        check(ConversationRules.name(" Ann\nB ").equals("Ann B") && ConversationRules.name(null).isEmpty(),
                "a name on one line, trimmed");
        StringBuilder longName = new StringBuilder();
        for (int i = 0; i < 300; i++) longName.append('n');
        check(ConversationRules.name(longName).length() == ConversationRules.MAX_NAME, "a name cut to 128");
        // a group
        check(ConversationRules.group(true, "", 36) && !ConversationRules.group(false, "T", 36),
                "a group: Android's flag (API 28 on)");
        check(ConversationRules.group(false, "T", 27) && !ConversationRules.group(true, "", 27),
                "an app targeting API 27: a title of its own makes a group");
        check(ConversationRules.group(true, "", 0), "no target known: Android's flag");
        // the avatar and the group's icon
        check(ConversationRules.avatar(true, true, false) == ConversationRules.PERSON
                && ConversationRules.avatar(true, true, true) == ConversationRules.PERSON,
                "the avatar: the sender's own picture first");
        check(ConversationRules.avatar(false, true, false) == ConversationRules.LARGE,
                "one-to-one without it: the large icon (the other person's)");
        check(ConversationRules.avatar(false, true, true) == ConversationRules.NONE
                && ConversationRules.avatar(false, false, false) == ConversationRules.NONE,
                "a group's large icon is not the sender's; none without");
        check(ConversationRules.groupIcon(true, true, true) == ConversationRules.CONVERSATION
                && ConversationRules.groupIcon(false, true, true) == ConversationRules.LARGE
                && ConversationRules.groupIcon(false, false, true) == ConversationRules.NONE,
                "the group's icon: the conversation's, else the large icon");
        check(ConversationRules.groupIcon(true, true, false) == ConversationRules.NONE, "one-to-one: no group icon");
    }

    public static void main(String[] args) {
        // a key in a log line (Wire.keyLabel): its package and FNV-1a, as
        // guest_notifications.h's notification_key_label() and the app's
        check(Wire.keyLabel("a").equals("? #e40c292c") && Wire.keyLabel("").equals("? #811c9dc5"),
                "a key's label: FNV-1a's test vector");
        String mail = Wire.keyLabel("0|com.example.mail|7|ann@example.org|10123");
        check(mail.equals("com.example.mail #c1ce2180") && !mail.contains("ann@"),
                "a key's label: its package and hash, never its tag: " + mail);
        check(Wire.keyLabel("a|b").startsWith("? #") && Wire.keyLabel("0||1|t|2").startsWith("? #"),
                "a key's label without a package: ?");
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
        // a post names up to three ids (its image, the avatar, the group's
        // icon): their frames first, then the post, which the host resolves
        host.clear();
        ImageRules.Sent helper3 = new ImageRules.Sent(ImageRules.SENT);
        named = 0;
        missing = 0;
        for (int i = 0; i < 20000; i++) {
            List<String> ids = new ArrayList<>();
            for (int k = 0; k < 3; k++) {
                ids.add("j" + (r.nextInt(4) == 0 ? r.nextInt(300) : r.nextInt(30)));
            }
            List<String> known = new ArrayList<>();
            for (String id : ids) {
                if (helper3.use(id)) {
                    known.add(id);
                } else {
                    host.put(id, Boolean.TRUE);  // its image frame
                }
            }
            for (String id : ids) {
                if (host.get(id) == null) {   // the post resolves each
                    missing++;
                } else if (known.contains(id)) {
                    named++;
                }
            }
        }
        check(named > 1000 && missing == 0, "three ids a post: each in the host's cache of 32 (" + named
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
        // the icons drawn: a bitmap, its bytes, a resource; a URI's only
        // as content: of the system's provider (Icon.TYPE_BITMAP 1,
        // TYPE_RESOURCE 2, TYPE_DATA 3, TYPE_URI 4, TYPE_ADAPTIVE_BITMAP 5,
        // TYPE_URI_ADAPTIVE_BITMAP 6)
        check(ImageRules.draws(1, null, -1) && ImageRules.draws(2, null, -1) && ImageRules.draws(3, null, -1)
                && ImageRules.draws(5, null, -1), "a bitmap's, a resource's and data's icon drawn");
        check(ImageRules.draws(4, "content", 1000) && ImageRules.draws(6, "content", 1000),
                "a content: URI of the system's provider drawn (Android 17's offloaded big picture)");
        check(!ImageRules.draws(4, "content", 10123) && !ImageRules.draws(6, "content", 10123)
                && !ImageRules.draws(4, "content", 2000),
                "another app's content: URI never drawn (read on the main thread)");
        check(!ImageRules.draws(4, "content", -1), "a content: URI without a provider found never drawn");
        check(!ImageRules.draws(4, "file", 1000) && !ImageRules.draws(4, null, 1000)
                && !ImageRules.draws(6, "file", -1), "a file: URI, or one without a scheme, never drawn");
        // the writer's queue: an image frame of 65582 bytes, with the host reading nothing
        Outbox out = new Outbox();
        int queued = 0;
        while (out.offer(f)) queued++;
        check(queued == (int) (Outbox.MAX_BYTES / f.length) && out.bytes() == (long) queued * f.length
                && out.bytes() <= 8L << 20, "image frames queued up to 8 MiB at most (" + queued + " of "
                + f.length + " bytes)");
        check(!out.offer(f) && out.bytes() == (long) queued * f.length, "an image frame past the bytes' bound refused");
        byte[] small = Wire.frame("removed", "k", "18");
        boolean inOrder = true;
        try {
            inOrder = out.take() == f;
            check(out.bytes() == (long) (queued - 1) * f.length, "a frame taken: its bytes off the bound");
            check(out.offer(small), "room again: queued");
            for (int i = 1; i < queued; i++) inOrder &= out.take() == f;
            inOrder &= out.take() == small;
            check(inOrder && out.bytes() == 0, "the frames taken in order, no bytes left");
            Outbox counted = new Outbox();
            int n = 0;
            while (counted.offer(small)) n++;
            check(n == Outbox.MAX_FRAMES, "at most 4096 frames queued (" + n + ")");
            counted.end();
            int left = 0;
            while (counted.take() != null) left++;
            check(left == n, "the end after the frames queued, whatever the bounds");
        } catch (InterruptedException e) {
            check(false, "interrupted");
        }
        conversations();
        System.out.println(failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
