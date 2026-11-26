// SPDX-License-Identifier: GPL-2.0-or-later
//
// The helper's end of the channel (runtime/android/guest_notifications.h):
// an abstract-namespace socket, listened on while the listener is connected,
// that the runtime reaches through the guest's adbd ("localabstract:"
// stream). Only adbd's users may connect (uid shell, or root while adbd runs
// as root): the peer's credentials are checked at each accept, as any app of
// the guest could reach an abstract socket that SELinux lets it connect to.
// One client at a time: a new connection replaces the one before. Each
// client has a writer thread (frames queued in order, never written from the
// main thread) and a reader thread (the host's requests to the main thread).
package org.virtualandroidnext.notifications;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.os.Handler;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.util.List;
import java.util.concurrent.LinkedBlockingQueue;

final class Channel {
    static final String SOCKET = "virtualandroidnext.notifications";
    static final String TAG = "VanNotifications";
    private static final int ROOT_UID = 0;
    private static final int SHELL_UID = 2000;

    /** The listener's side: each call on the main thread */
    interface Owner {
        /** A client connected: send its hello and the notifications, then start it */
        void attached(Client client);

        void detached(Client client);

        /** The host asks to open a notification (its content intent): a ticket
         *  for OpenActivity */
        void open(Client client, String key, String ticket);
    }

    private final Handler main;
    private final Owner owner;
    private volatile LocalServerSocket server;
    private volatile boolean stopped;

    Channel(Handler main, Owner owner) {
        this.main = main;
        this.owner = owner;
    }

    void start() {
        new Thread(this::serve, "van-notifications-accept").start();
    }

    /** Stops listening (an accept in progress ends); the clients are the owner's to close */
    void stop() {
        stopped = true;
        LocalServerSocket s = server;
        if (s != null) shutdown(s);
    }

    private static void shutdown(LocalServerSocket s) {
        try {
            Os.shutdown(s.getFileDescriptor(), OsConstants.SHUT_RDWR);
        } catch (ErrnoException e) {
            // not connected: the close below ends it
        }
        try {
            s.close();
        } catch (IOException e) {
            // closed
        }
    }

    private void serve() {
        // the name may still be held for a moment by the socket of a
        // listener that disconnected just before
        LocalServerSocket s = null;
        for (int i = 0; s == null && !stopped; i++) {
            try {
                s = new LocalServerSocket(SOCKET);
            } catch (IOException e) {
                if (i >= 40) {
                    Log.w(TAG, "cannot listen on " + SOCKET + ": " + e);
                    return;
                }
                sleep(250);
            }
        }
        if (s == null) return;
        server = s;
        if (stopped) {
            shutdown(s);
            return;
        }
        Log.i(TAG, "listening on " + SOCKET);
        while (!stopped) {
            LocalSocket peer;
            try {
                peer = s.accept();
            } catch (IOException e) {
                if (!stopped) {
                    Log.w(TAG, "accept: " + e);
                    sleep(250);
                }
                continue;
            }
            int uid;
            try {
                uid = peer.getPeerCredentials().getUid();
            } catch (IOException e) {
                uid = -1;
            }
            if (uid != SHELL_UID && uid != ROOT_UID) {
                Log.w(TAG, "refused a connection of uid " + uid);
                closeQuietly(peer);
                continue;
            }
            Client c = new Client(peer);
            main.post(() -> owner.attached(c));
        }
        shutdown(s);
    }

    private static void sleep(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    static void closeQuietly(LocalSocket s) {
        try {
            s.close();
        } catch (IOException e) {
            // closed
        }
    }

    /** One connection of the host */
    final class Client {
        /** Frames queued past this end the client (a host that stopped reading) */
        static final int MAX_QUEUED = 4096;
        private final LocalSocket socket;
        private final LinkedBlockingQueue<byte[]> out = new LinkedBlockingQueue<>();
        private final byte[] end = new byte[0];
        private volatile boolean closed;
        private Thread writer;

        Client(LocalSocket socket) {
            this.socket = socket;
        }

        /** Queued for the writer, in order; dropped once closed */
        void send(byte[] frame) {
            if (closed) return;
            if (out.size() >= MAX_QUEUED) {
                Log.w(TAG, "the host reads nothing: connection closed");
                close();
                return;
            }
            out.offer(frame);
        }

        /** Ends the connection: both threads end, the reader reports it */
        void close() {
            if (closed) return;
            closed = true;
            try {
                socket.shutdownInput();
            } catch (IOException e) {
                // closed
            }
            try {
                socket.shutdownOutput();
            } catch (IOException e) {
                // closed
            }
            out.offer(end);
        }

        void start() {
            writer = new Thread(this::write, "van-notifications-write");
            writer.start();
            new Thread(this::read, "van-notifications-read").start();
        }

        private void write() {
            try {
                OutputStream os = socket.getOutputStream();
                while (true) {
                    byte[] f = out.take();
                    if (f == end || closed) break;
                    os.write(f);
                }
            } catch (IOException e) {
                // the host went away
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            close();
        }

        private void read() {
            try {
                DataInputStream in = new DataInputStream(new BufferedInputStream(socket.getInputStream()));
                while (!closed) {
                    List<String> f = Wire.read(in);
                    if (f.size() >= 3 && "open".equals(f.get(0))) {
                        String key = f.get(1);
                        String ticket = f.get(2);
                        main.post(() -> owner.open(this, key, ticket));
                    }
                }
            } catch (IOException e) {
                // the host closed it, or sent a bad frame
            }
            close();
            try {
                if (writer != null) writer.join(2000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            closeQuietly(socket);
            main.post(() -> owner.detached(this));
        }
    }
}
