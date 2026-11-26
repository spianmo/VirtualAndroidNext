// SPDX-License-Identifier: GPL-2.0-or-later
//
// A tap on the host's copy of a notification (guest_notifications.h, the
// protocol's "open"): the runtime gave the listener a one-time ticket for
// the notification's key over the channel, then starts this activity with
// it through the guest's shell (am start, which the shell may do at any
// time; the activity asks for android.permission.DUMP, which the shell
// holds and apps do not get). It is transparent and finishes at once: it
// makes the helper the foreground app for the moment it fires the
// notification's content intent, as SystemUI is when the user taps the
// notification in the shade (Android blocks an activity start from a
// background app's PendingIntent send). On a locked guest it shows over the
// lock screen and, once it has the focus (the lock screen's occlusion
// done: asked during it, the bouncer would be cancelled), asks for the
// unlock, as the shade does, and fires the intent once unlocked.
package org.virtualandroidnext.notifications;

import android.app.Activity;
import android.app.KeyguardManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

public final class OpenActivity extends Activity {
    static final String EXTRA_TICKET = "ticket";
    /** The unlock is asked for at the latest this long after the start */
    static final long FOCUS_WAIT_MS = 2000;
    private final Handler main = new Handler(Looper.getMainLooper());
    private NotificationsListener listener;
    private String ticket;
    private boolean started;
    private boolean asked;
    private boolean ended;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        overridePendingTransitionCompat();
        // over the lock screen, so that the unlock can be asked for
        KeyguardManager km = getSystemService(KeyguardManager.class);
        if (km != null && km.isKeyguardLocked()) setShowWhenLocked(true);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (started) return;
        started = true;
        ticket = getIntent() == null ? null : getIntent().getStringExtra(EXTRA_TICKET);
        listener = NotificationsListener.running();
        if (listener == null || ticket == null) {
            Log.w(Channel.TAG, "open: " + (listener == null ? "the listener is not connected" : "no ticket"));
            end();
            return;
        }
        KeyguardManager km = getSystemService(KeyguardManager.class);
        if (km != null && km.isKeyguardLocked()) {
            if (hasWindowFocus()) {
                askUnlock();
            } else {
                main.postDelayed(this::askUnlock, FOCUS_WAIT_MS);
            }
            return;
        }
        listener.fire(this, ticket, null);
        end();
    }

    @Override
    public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus && started && !asked && listener != null && ticket != null) {
            KeyguardManager km = getSystemService(KeyguardManager.class);
            if (km != null && km.isKeyguardLocked()) askUnlock();
        }
    }

    private void askUnlock() {
        if (asked || ended) return;
        asked = true;
        main.removeCallbacksAndMessages(null);
        KeyguardManager km = getSystemService(KeyguardManager.class);
        if (km == null || !km.isKeyguardLocked()) {
            listener.fire(this, ticket, null);
            end();
            return;
        }
        km.requestDismissKeyguard(this, new KeyguardManager.KeyguardDismissCallback() {
            @Override
            public void onDismissSucceeded() {
                listener.fire(OpenActivity.this, ticket, null);
                end();
            }

            @Override
            public void onDismissCancelled() {
                listener.fire(OpenActivity.this, ticket, "locked");
                end();
            }

            @Override
            public void onDismissError() {
                listener.fire(OpenActivity.this, ticket, "locked: the unlock could not be asked for");
                end();
            }
        });
    }

    private void end() {
        if (ended) return;
        ended = true;
        main.removeCallbacksAndMessages(null);
        finish();
    }

    @Override
    public void finish() {
        super.finish();
        overridePendingTransitionCompat();
    }

    @SuppressWarnings("deprecation")
    private void overridePendingTransitionCompat() {
        overridePendingTransition(0, 0);
    }
}
