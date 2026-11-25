// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's vibrations (van/vm.h: van_vm_host.vibrate, host version 2)
// to the HapticsBridge (README.md, Host bridges). The runtime calls
// vibrate on the device models' event loop thread; the call hops to the
// main queue (no Core Haptics or UIKit call on the guest's thread), where
// a vibration plays while a start's runs are open (begin() to end()), its
// plan has the vibration (the device's Vibration switch) and the
// application is in the foreground, and is counted as dropped otherwise.
// The bridge plays one shorter than 30 ms as a transient (a tap) and
// drops a transient within 15 ms of the last one it played (counted as
// dropped here); the guest's own stop (0 ms or amplitude 0) stops the one
// playing. Balanced on stop: end() (the runs ended: stopped, failed or
// the guest freed) and the background stop a vibration that may still
// play, whatever the guest's last call was. The session log gets a line of
// a start's first vibrations, with their length and kind (logLine()).
import Foundation

final class GuestHaptics: @unchecked Sendable {
    let bridge: HapticsBridge
    /// After each vibration the bridge played, with the count so far
    /// (main queue)
    var onPlay: (@MainActor @Sendable (Int) -> Void)?
    /// A line for the session log about a vibration (main queue; logLine())
    var onLog: (@MainActor @Sendable (String) -> Void)?

    /// The session log names each of a start's first `loggedFirst`
    /// vibrations and then every `loggedEvery`-th (an app that vibrates at
    /// each key press would fill it)
    static let loggedFirst = 10
    static let loggedEvery = 100

    // main queue
    private var open = false
    /// The start's plan plays the guest's vibrations (begin(playing:))
    private var allowed = true
    private var foreground = true
    private var playing = false
    private var playedCount = 0
    private var droppedCount = 0
    private var asked = 0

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
        guard let pulse = HapticsBridge.pulse(durationMs: durationMs, amplitude: amplitude) else {
            stopPlaying()  // the guest stopped it before its end
            return
        }
        asked += 1
        guard open, allowed, foreground else {
            drop(durationMs: durationMs, amplitude: amplitude, kind: pulse.kind,
                 why: !open ? "no run" : !allowed ? "switched off" : "in the background")
            return
        }
        guard case .played(let kind) = bridge.vibrate(durationMs: durationMs, amplitude: amplitude) else {
            drop(durationMs: durationMs, amplitude: amplitude, kind: pulse.kind, why: Self.skippedReason)
            return
        }
        playing = true
        playedCount += 1
        onPlay?(playedCount)
        if let line = Self.logLine(asked, durationMs: durationMs, amplitude: amplitude, kind: kind, dropped: nil) {
            onLog?(line)
        }
    }

    /// Why the bridge dropped a transient (HapticsBridge.transientSpacingNs)
    static var skippedReason: String {
        "within \(HapticsBridge.transientSpacingNs / 1_000_000) ms of the last"
    }

    @MainActor
    private func drop(durationMs: UInt32, amplitude: UInt32, kind: HapticsBridge.Kind, why: String) {
        droppedCount += 1
        if let line = Self.logLine(asked, durationMs: durationMs, amplitude: amplitude, kind: kind, dropped: why) {
            onLog?(line)
        }
    }

    /// A start's runs begin: the guest's vibrations play (`playing` false:
    /// the plan has no vibration, they are dropped), counted from 0
    @MainActor
    func begin(playing: Bool = true) {
        open = true
        allowed = playing
        playedCount = 0
        droppedCount = 0
        asked = 0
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

    /// The session log's line of the `n`-th vibration the guest asked for
    /// since the start (its kind, played or dropped and why); nil for one
    /// it leaves out
    static func logLine(_ n: Int, durationMs: UInt32, amplitude: UInt32, kind: HapticsBridge.Kind,
                        dropped: String?) -> String? {
        guard n <= loggedFirst || n % loggedEvery == 0 else { return nil }
        let length = durationMs == UInt32.max ? "until stopped" : "\(durationMs) ms"
        return "vibration \(n): \(length) at amplitude \(amplitude), \(kind.rawValue), "
            + (dropped.map { "dropped (\($0))" } ?? "played")
    }

    @MainActor
    private func stopPlaying() {
        guard playing else { return }
        playing = false
        bridge.stop()
    }
}
