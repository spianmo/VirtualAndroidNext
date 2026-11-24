// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/HapticsBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: an
// amplitude (Android's 1..255) sets the intensity; a vibration of 0 ms or
// amplitude 0 stops the one playing; UIImpactFeedbackGenerator where Core
// Haptics has no engine. Not connected to the guest yet: van/vm.h has no
// vibration callback (the board's vibration path is a later item).
//
// The guest's vibrator -> a Core Haptics continuous event of the asked
// length and intensity.
import Foundation
#if canImport(CoreHaptics)
import CoreHaptics
#endif
#if os(iOS)
import UIKit
#endif

final class HapticsBridge: @unchecked Sendable {
    /// One vibration as played: its length (s) and intensity (0..1)
    struct Pulse: Equatable, Sendable {
        var duration: Double
        var intensity: Float
    }

    /// The longest vibration played (s)
    static let maximumDuration = 30.0

    private let queue = DispatchQueue(label: "van.bridges.haptics")
    // queue
    private var count = 0
    private var stops = 0
#if canImport(CoreHaptics)
    private var engine: CHHapticEngine?
    private var player: CHHapticPatternPlayer?
    private let supported = CHHapticEngine.capabilitiesForHardware().supportsHaptics
#else
    private let supported = false
#endif

    /// What a vibration plays: nil stops the one playing (0 ms or amplitude
    /// 0); amplitude 1..255 (Android's VibrationEffect scale; more is 255)
    /// is the intensity, the length at most 30 s
    static func pulse(durationMs: UInt32, amplitude: UInt32) -> Pulse? {
        guard durationMs > 0, amplitude > 0 else { return nil }
        return Pulse(duration: min(Double(durationMs) / 1000, maximumDuration),
                     intensity: Float(min(amplitude, 255)) / 255)
    }

    /// Any thread: plays the vibration (or stops the one playing); returns at once
    func vibrate(durationMs: UInt32, amplitude: UInt32) {
        let pulse = Self.pulse(durationMs: durationMs, amplitude: amplitude)
        queue.async { [self] in
            guard let pulse else {
                stops += 1
                stopPlaying()
                return
            }
            count += 1
            play(pulse)
        }
    }

    func stop() { vibrate(durationMs: 0, amplitude: 0) }

    /// The vibrations played and stopped so far (after the ones asked
    /// before it were handled)
    var counts: (vibrations: Int, stops: Int) {
        queue.sync { (count, stops) }
    }

    var status: String {
        let c = counts
        return "haptics \(supported ? "Core Haptics" : "without Core Haptics") vibrations=\(c.vibrations)"
    }

    // ---- queue ----

    private func play(_ pulse: Pulse) {
#if canImport(CoreHaptics)
        if supported {
            do {
                let engine = try self.engine ?? makeEngine()
                let event = CHHapticEvent(eventType: .hapticContinuous, parameters: [
                    CHHapticEventParameter(parameterID: .hapticIntensity, value: pulse.intensity),
                    CHHapticEventParameter(parameterID: .hapticSharpness, value: 0.5),
                ], relativeTime: 0, duration: pulse.duration)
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
        DispatchQueue.main.async {
            MainActor.assumeIsolated {
                let g = UIImpactFeedbackGenerator(style: .heavy)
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
