// SPDX-License-Identifier: GPL-2.0-or-later
//
// One client's frames for its writer thread (Channel.Client), in order and
// bounded both in count (MAX_FRAMES) and in bytes (MAX_BYTES: an image's
// frame is up to 64 KiB), so that a host that stopped reading ends its
// connection long before the queue could fill the helper's heap. One
// thread offers (the main one), one takes (the writer). Without Android's
// classes, so that runtime-notification-images runs it on a host's JVM.
package org.virtualandroidnext.notifications;

import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.atomic.AtomicLong;

final class Outbox {
    /** At most this many frames queued */
    static final int MAX_FRAMES = 4096;
    /** At most this many bytes of frames queued */
    static final long MAX_BYTES = 8L << 20;
    private final byte[] end = new byte[0];
    private final LinkedBlockingQueue<byte[]> frames = new LinkedBlockingQueue<>();
    private final AtomicLong bytes = new AtomicLong();

    /** The frame queued after the others; false, and nothing queued, where
     *  it would pass a bound */
    boolean offer(byte[] frame) {
        if (frames.size() >= MAX_FRAMES || bytes.get() + frame.length > MAX_BYTES) return false;
        bytes.addAndGet(frame.length);
        frames.offer(frame);
        return true;
    }

    /** The end, after the frames queued (whatever the bounds) */
    void end() {
        frames.offer(end);
    }

    /** The next frame, waiting for one; null at the end */
    byte[] take() throws InterruptedException {
        byte[] f = frames.take();
        if (f == end) return null;
        bytes.addAndGet(-f.length);
        return f;
    }

    /** The bytes of the frames queued */
    long bytes() {
        return bytes.get();
    }
}
