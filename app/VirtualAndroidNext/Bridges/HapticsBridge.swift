// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/HapticsBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: an
// amplitude (Android's 1..255) sets the intensity; a vibration of 0 ms or
// amplitude 0 stops the one playing; a vibration shorter than 30 ms (a
// key press of the guest's keyboard is 12 ms) plays as a transient, at
// most one per 15 ms; UIImpactFeedbackGenerator where Core Haptics has no
// engine; the guest's calls come through GuestHaptics (van_vm_host.vibrate,
// on the main queue).
//
// The guest's vibrator -> a Core Haptics transient event (a tap) for a
// vibration shorter than 30 ms, else a continuous event of the asked
// length; the intensity from the amplitude, the sharpness fixed per kind.
import Foundation
#if canImport(CoreHaptics)
import CoreHaptics
#endif
#if os(iOS)
import UIKit
#endif

final class HapticsBridge: @unchecked Sendable {
    /// How a vibration plays
    enum Kind: String, Sendable {
        /// One tap (a Core Haptics transient event): a vibration shorter
        /// than `transientBelowMs`, as a key press's
        case transient
        /// A Core Haptics continuous event of the vibration's length
        case continuous
    }

    /// One vibration as played: its kind, its length (s; a transient's tap
    /// is as long as the hardware's) and intensity (0..1)
    struct Pulse: Equatable, Sendable {
        var kind: Kind
        var duration: Double
        var intensity: Float
    }

    /// What vibrate() did with a call
    enum Outcome: Equatable, Sendable {
        /// The guest's stop (0 ms or amplitude 0): the one playing stops
        case stopped
        /// Played as this kind
        case played(Kind)
        /// A transient within `transientSpacingNs` of the last played
        /// transient's start: dropped
        case skipped
    }

    /// The longest vibration played (s)
    static let maximumDuration = 30.0
    /// A vibration shorter than this (ms) plays as a transient
    static let transientBelowMs: UInt32 = 30
    /// A transient's sharpness (Core Haptics' 0..1): a crisp tap, as a
    /// key's; without Core Haptics a rigid impact
    static let transientSharpness: Float = 0.7
    /// A continuous event's sharpness: halfway, neither dull nor buzzing;
    /// without Core Haptics a heavy impact
    static let continuousSharpness: Float = 0.5
    /// A transient this soon (ns: 15 ms) after the last played
    /// transient's start is dropped (fast typing queues no backlog of taps)
    static let transientSpacingNs: UInt64 = 15_000_000

    /// The transients' rate limit: one that arrives within
    /// `transientSpacingNs` of the last played transient's start is dropped,
    /// a dropped one moves nothing; continuous vibrations always pass
    struct TransientGate: Sendable {
        /// The last played transient's start (ns, the clock of admit())
        private(set) var lastStart: UInt64?

        /// Whether a vibration of `kind` arriving at `time` (ns, a
        /// monotonic clock) plays
        mutating func admit(_ kind: Kind, at time: UInt64) -> Bool {
            guard kind == .transient else { return true }
            if let lastStart, time >= lastStart, time - lastStart < HapticsBridge.transientSpacingNs {
                return false
            }
            lastStart = time
            return true
        }
    }

    private let queue = DispatchQueue(label: "van.bridges.haptics")
    /// The arrival time of a call (ns, monotonic)
    private let now: @Sendable () -> UInt64
    private let lock = NSLock()
    // lock
    private var gate = TransientGate()
    // queue
    private var count = 0
    private var transients = 0
    private var stops = 0
    private var skipped = 0
#if canImport(CoreHaptics)
    private var engine: CHHapticEngine?
    private var player: CHHapticPatternPlayer?
    private let supported = CHHapticEngine.capabilitiesForHardware().supportsHaptics
#else
    private let supported = false
#endif

    /// `now`: the clock a call's arrival is read on (ns, monotonic; the
    /// tests' own)
    init(now: @escaping @Sendable () -> UInt64 = { DispatchTime.now().uptimeNanoseconds }) {
        self.now = now
    }

    /// What a vibration plays: nil stops the one playing (0 ms or amplitude
    /// 0); amplitude 1..255 (Android's VibrationEffect scale; more is 255)
    /// is the intensity, the length at most 30 s; shorter than 30 ms a
    /// transient
    static func pulse(durationMs: UInt32, amplitude: UInt32) -> Pulse? {
        guard durationMs > 0, amplitude > 0 else { return nil }
        return Pulse(kind: durationMs < transientBelowMs ? .transient : .continuous,
                     duration: min(Double(durationMs) / 1000, maximumDuration),
                     intensity: Float(min(amplitude, 255)) / 255)
    }

    /// Any thread: plays the vibration (or stops the one playing), a
    /// transient only outside the last one's 15 ms; returns at once with
    /// what it does
    @discardableResult
    func vibrate(durationMs: UInt32, amplitude: UInt32) -> Outcome {
        guard let pulse = Self.pulse(durationMs: durationMs, amplitude: amplitude) else {
            queue.async { [self] in
                stops += 1
                stopPlaying()
            }
            return .stopped
        }
        let time = now()
        lock.lock()
        let admitted = gate.admit(pulse.kind, at: time)
        lock.unlock()
        guard admitted else {
            queue.async { [self] in skipped += 1 }
            return .skipped
        }
        queue.async { [self] in
            count += 1
            if pulse.kind == .transient { transients += 1 }
            play(pulse)
        }
        return .played(pulse.kind)
    }

    func stop() { vibrate(durationMs: 0, amplitude: 0) }

    /// The vibrations played (the transients among them), stopped and
    /// skipped so far (after the ones asked before it were handled)
    var counts: (vibrations: Int, transients: Int, stops: Int, skipped: Int) {
        queue.sync { (count, transients, stops, skipped) }
    }

    var status: String {
        let c = counts
        return "haptics \(supported ? "Core Haptics" : "without Core Haptics") vibrations=\(c.vibrations) "
            + "transient=\(c.transients) continuous=\(c.vibrations - c.transients) skipped=\(c.skipped)"
    }

    // ---- queue ----

    private func play(_ pulse: Pulse) {
#if canImport(CoreHaptics)
        if supported {
            do {
                let engine = try self.engine ?? makeEngine()
                let intensity = CHHapticEventParameter(parameterID: .hapticIntensity, value: pulse.intensity)
                let event = switch pulse.kind {
                case .transient:
                    CHHapticEvent(eventType: .hapticTransient, parameters: [
                        intensity,
                        CHHapticEventParameter(parameterID: .hapticSharpness, value: Self.transientSharpness),
                    ], relativeTime: 0)
                case .continuous:
                    CHHapticEvent(eventType: .hapticContinuous, parameters: [
                        intensity,
                        CHHapticEventParameter(parameterID: .hapticSharpness, value: Self.continuousSharpness),
                    ], relativeTime: 0, duration: pulse.duration)
                }
                try? player?.stop(atTime: CHHapticTimeImmediate)
                let p = try engine.makePlayer(with: CHHapticPattern(events: [event], parameters: []))
                try engine.start()
                try p.start(atTime: CHHapticTimeImmediate)
                player = p
            } catch {
                engine = nil
                player = nil
            }
            return
        }
#endif
#if os(iOS) && !targetEnvironment(simulator)
        let intensity = CGFloat(pulse.intensity)
        let transient = pulse.kind == .transient
        DispatchQueue.main.async {
            MainActor.assumeIsolated {
                let g = UIImpactFeedbackGenerator(style: transient ? .rigid : .heavy)
                g.impactOccurred(intensity: intensity)
            }
        }
#endif
    }

    private func stopPlaying() {
#if canImport(CoreHaptics)
        try? player?.stop(atTime: CHHapticTimeImmediate)
        player = nil
#endif
    }

#if canImport(CoreHaptics)
    private func makeEngine() throws -> CHHapticEngine {
        let e = try CHHapticEngine()
        e.isAutoShutdownEnabled = true
        e.resetHandler = { [weak self] in
            guard let self else { return }
            self.queue.async {
                self.engine = nil
                self.player = nil
            }
        }
        engine = e
        return e
    }
#endif
}
