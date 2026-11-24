// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's vibrations (van/vm.h: van_vm_host.vibrate, host version 2)
// to the HapticsBridge (README.md, Host bridges). The runtime calls
// vibrate on the device models' event loop thread; the call hops to the
// main queue (no Core Haptics or UIKit call on the guest's thread), where
// a vibration plays while a start's runs are open (begin() to end()) and
// the application is in the foreground, and is counted as dropped
// otherwise. The guest's own stop (0 ms or amplitude 0) stops the one
// playing. Balanced on stop: end() (the runs ended: stopped, failed or
// the guest freed) and the background stop a vibration that may still
// play, whatever the guest's last call was.
import Foundation

final class GuestHaptics: @unchecked Sendable {
    let bridge: HapticsBridge
    /// After each vibration that reached the bridge, with the count so far
    /// (main queue)
    var onPlay: (@MainActor @Sendable (Int) -> Void)?

    // main queue
    private var open = false
    private var foreground = true
    private var playing = false
    private var playedCount = 0
    private var droppedCount = 0

    init(bridge: HapticsBridge = HapticsBridge()) {
        self.bridge = bridge
    }

    /// The guest's call (any thread, at once): to the main queue
    func guestVibrated(durationMs: UInt32, amplitude: UInt32) {
        DispatchQueue.main.async {
            MainActor.assumeIsolated { self.handle(durationMs: durationMs, amplitude: amplitude) }
        }
    }

    /// One call of the guest's, on the main queue
    @MainActor
    func handle(durationMs: UInt32, amplitude: UInt32) {
        guard HapticsBridge.pulse(durationMs: durationMs, amplitude: amplitude) != nil else {
            stopPlaying()  // the guest stopped it before its end
            return
        }
        guard open, foreground else {
            droppedCount += 1
            return
        }
        bridge.vibrate(durationMs: durationMs, amplitude: amplitude)
        playing = true
        playedCount += 1
        onPlay?(playedCount)
    }

    /// A start's runs begin: the guest's vibrations play, counted from 0
    @MainActor
    func begin() {
        open = true
        playedCount = 0
        droppedCount = 0
    }

    /// The runs ended: a vibration still playing stops, later calls drop
    @MainActor
    func end() {
        open = false
        stopPlaying()
    }

    /// The application left the foreground (false: what plays stops, the
    /// guest's vibrations meanwhile drop) or came back
    @MainActor
    func setForeground(_ on: Bool) {
        foreground = on
        if !on { stopPlaying() }
    }

    /// The vibrations played and dropped since begin() (main queue)
    @MainActor
    var counts: (played: Int, dropped: Int) { (playedCount, droppedCount) }

    @MainActor
    var status: String { "\(bridge.status) played=\(playedCount) dropped=\(droppedCount)" }

    @MainActor
    private func stopPlaying() {
        guard playing else { return }
        playing = false
        bridge.stop()
    }
}
