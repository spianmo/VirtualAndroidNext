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
// background app's PendingIntent send). It claims the ticket as it starts
// (within the listener's TICKET_MS of the host's open: "expired" after).
// On a locked guest it shows over the lock screen and, once it has the
// focus (the lock screen's occlusion done: asked during it, the bouncer
// would be cancelled), asks for the unlock, as the shade does, and fires
// the intent once unlocked; "locked" where the unlock is cancelled or does
// not come within UNLOCK_MS.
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
    /** The unlock (a PIN's entry) is waited for this long */
    static final long UNLOCK_MS = 120000;
    private final Handler main = new Handler(Looper.getMainLooper());
    private NotificationsListener listener;
    private NotificationsListener.Ticket ticket;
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
        String id = getIntent() == null ? null : getIntent().getStringExtra(EXTRA_TICKET);
        listener = NotificationsListener.running();
        if (listener == null || id == null) {
            Log.w(Channel.TAG, "open: " + (listener == null ? "the listener is not connected" : "no ticket"));
            end();
            return;
        }
        ticket = listener.claim(id);
        if (ticket == null) {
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
        fire(null);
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
            fire(null);
            return;
        }
        main.postDelayed(() -> fire("locked: no unlock within " + UNLOCK_MS / 1000 + " s"), UNLOCK_MS);
        km.requestDismissKeyguard(this, new KeyguardManager.KeyguardDismissCallback() {
            @Override
            public void onDismissSucceeded() {
                fire(null);
            }

            @Override
            public void onDismissCancelled() {
                fire("locked");
            }

            @Override
            public void onDismissError() {
                fire("locked: the unlock could not be asked for");
            }
        });
    }

    /** The claimed ticket's outcome, once; then the end */
    private void fire(String notFired) {
        if (ended) return;
        listener.fire(this, ticket, notFired);
        end();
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
