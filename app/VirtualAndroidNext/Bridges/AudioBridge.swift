// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/AudioBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: the
// rings are the runtime's (van/vm.h: van_vm_audio_read() pulls what the
// guest plays, van_vm_audio_write() pushes what it records), so the bridge
// only adapts formats; the guest's sound device starts and stops the
// streams (audio_stream); the microphone's permission is settled before
// the boot; audio pauses in the background.
//
// The guest's audio <-> AVAudioEngine.
//  * Speaker: an AVAudioSourceNode pulls S16 interleaved frames of the
//    stream's rate and channels on the render thread (real-time safe: no
//    lock, allocation or system call) and plays them as float; what the
//    ring lacks is silence.
//  * Microphone: an input tap converts to S16 interleaved at the stream's
//    rate and channels (AVAudioConverter) and pushes it; what the ring has
//    no room for is dropped. In the Simulator it is a 300 Hz tone at real
//    time by the host's clock (SyntheticMicrophone) unless the
//    launch argument -VANSimulatorMic YES asks for the Mac's microphone
//    (without the Mac's microphone permission for the Simulator, Core
//    Audio's input hangs and aborts the process).
//  * iOS's audio session: .playAndRecord with the speaker as the default
//    route and Bluetooth while the microphone records (haptics and system
//    sounds allowed while it records, so the guest's vibrations are felt),
//    else .playback mixing with others; a 5 ms I/O buffer (the guest's
//    buffers are short). Each direction has its own engine: a change of
//    one stream (the guest's sounds start and stop often) stops and starts
//    only its own engine, and both stop only when the session's category
//    changes (the microphone starts or stops) or it ends. After an
//    interruption (a call, Siri) or a route change the engines that
//    stopped start again; an engine's configuration change rebuilds that
//    engine; a media services reset rebuilds both.
//  * Counts (status, the session log): each direction's engine starts,
//    the speaker's frames pulled and how many of them were not silent,
//    the microphone's frames the ring took.
// The guest's virtio-snd (from API 33) starts and stops the streams.
import AVFoundation
import Foundation
import os

final class AudioBridge: @unchecked Sendable {
    enum Direction: Int32, Sendable {
        case speaker = 0   // VAN_VM_AUDIO_OUT
        case microphone = 1  // VAN_VM_AUDIO_IN
    }

    struct Stream: Equatable, Sendable {
        var rate: Int
        var channels: Int
    }

    /// Frames pulled at a time on the render thread
    static let scratchFrames = 1024

    private let output: GuestSinkBox
    private let queue = DispatchQueue(label: "van.bridges.audio")
    private let lock = NSLock()
    // the guest's streams and what this run takes (lock)
    private var speaker: Stream?
    private var mic: Stream?
    private var takes: (speaker: Bool, microphone: Bool) = (false, false)
    private var foreground = true
    // the engines (queue)
    private var speakerEngine: AVAudioEngine?
    private var micEngine: AVAudioEngine?
    private var syntheticMic: DispatchSourceTimer?
    // what runs (queue): each direction's stream, the session's state
    private var runningSpeaker: Stream?
    private var runningMic: Stream?
    private var sessionActive = false
    private var sessionRecords = false
    private let counters = AudioCounters()
    private let scratch = RenderScratch(frames: AudioBridge.scratchFrames, channels: 2)
    private var observers: [NSObjectProtocol] = []
    /// The microphone is a tone (the Simulator without -VANSimulatorMic)
    let microphoneSynthetic: Bool

    init(output: GuestSinkBox) {
        self.output = output
#if targetEnvironment(simulator)
        microphoneSynthetic = !UserDefaults.standard.bool(forKey: "VANSimulatorMic")
#else
        microphoneSynthetic = false
#endif
        let nc = NotificationCenter.default
#if os(iOS)
        observers.append(nc.addObserver(forName: AVAudioSession.interruptionNotification, object: nil,
                                        queue: nil) { [weak self] note in
            guard let raw = note.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt,
                  AVAudioSession.InterruptionType(rawValue: raw) == .ended else { return }
            guard let self else { return }
            self.queue.async { self.restart() }
        })
        observers.append(nc.addObserver(forName: AVAudioSession.routeChangeNotification, object: nil,
                                        queue: nil) { [weak self] _ in
            guard let self else { return }
            self.queue.async { self.restart() }
        })
        observers.append(nc.addObserver(forName: AVAudioSession.mediaServicesWereResetNotification, object: nil,
                                        queue: nil) { [weak self] _ in
            guard let self else { return }
            self.queue.async { self.restart(force: true) }
        })
#endif
        // an engine whose configuration changed stopped itself: that one is
        // made again, the other runs on
        observers.append(nc.addObserver(forName: .AVAudioEngineConfigurationChange, object: nil,
                                        queue: nil) { [weak self] note in
            guard let self, let engine = note.object as? AVAudioEngine else { return }
            let changed = ObjectIdentifier(engine)
            self.queue.async { self.rebuild(changed) }
        })
    }

    deinit {
        for o in observers { NotificationCenter.default.removeObserver(o) }
    }

    /// The directions this run takes (van_vm_host.audio), set before its start
    func setTakes(speaker: Bool, microphone: Bool) {
        lock.lock()
        takes = (speaker, microphone)
        lock.unlock()
    }

    // ---- the guest's streams (the sound device's thread: return at once) ----

    /// The guest started (on) or stopped a stream of S16LE frames
    func stream(_ dir: Direction, on: Bool, rate: Int, channels: Int) {
        let s = on && rate > 0 && (1...2).contains(channels) ? Stream(rate: rate, channels: channels) : nil
        lock.lock()
        switch dir {
        case .speaker: speaker = takes.speaker ? s : nil
        case .microphone: mic = takes.microphone ? s : nil
        }
        lock.unlock()
        queue.async { self.reconfigure() }
    }

    /// The run ended: nothing stays on
    func stopAll() {
        lock.lock()
        speaker = nil
        mic = nil
        lock.unlock()
        queue.async { self.reconfigure() }
    }

    /// Stops every engine before it returns (the guest is freed next)
    func stopAllNow() {
        stopAll()
        queue.sync {}
    }

    /// In the background nothing plays or records; the streams come back
    func setForeground(_ on: Bool) {
        lock.lock()
        foreground = on
        lock.unlock()
        queue.async { self.reconfigure() }
    }

    var streams: (speaker: Stream?, microphone: Stream?) {
        lock.lock()
        defer { lock.unlock() }
        return (speaker, mic)
    }

    var status: String {
        let s = streams
        let c = counts
        return "audio: " + [s.speaker.map { "speaker \($0.rate) Hz/\($0.channels) ch" } ?? "speaker off",
                            s.microphone.map { "microphone \($0.rate) Hz/\($0.channels) ch\(microphoneSynthetic ? " (tone)" : "")" }
                                ?? "microphone off",
                            "speaker starts \(c.speakerStarts), \(c.speakerFrames) frames pulled, \(c.speakerSounding) not silent",
                            "microphone starts \(c.microphoneStarts), \(c.microphoneFrames) frames taken"]
            .joined(separator: ", ")
    }

    /// What ran since the bridge was made
    struct Counts: Equatable, Sendable {
        var speakerStarts = 0
        var microphoneStarts = 0
        /// The speaker's frames pulled from the guest, and of them those
        /// with a sample other than 0
        var speakerFrames = 0
        var speakerSounding = 0
        /// The microphone's frames the guest's ring took
        var microphoneFrames = 0
        /// The speaker's sounding frames over their stream's rate
        var soundMicroseconds = 0
    }

    var counts: Counts { counters.snapshot() }

    /// Seconds of the guest's sound the speaker played (its frames that
    /// were not silent, at the stream's rate)
    var soundSeconds: Double { Double(counts.soundMicroseconds) / 1_000_000 }

    /// Returns once what was asked of the engines before it is done
    func settle() {
        queue.sync {}
    }

    // ---- the ring adapters (pure; unit-tested) ----

    /// Fills `frames` frames of float buffers (one per channel, or one
    /// interleaved buffer) from S16 interleaved frames that `read` moves
    /// into `scratch` (up to `scratchFrames` at a time; it returns the frames
    /// it moved); what it lacks is silence. The frames read.
    static func fill(_ buffers: UnsafeMutableAudioBufferListPointer, frames: Int, channels: Int,
                     scratch: UnsafeMutablePointer<Int16>, scratchFrames: Int,
                     read: (UnsafeMutablePointer<Int16>, Int) -> Int) -> Int {
        var done = 0, got = 0
        let interleaved = buffers.count == 1 && channels > 1
        while done < frames {
            let chunk = min(scratchFrames, frames - done)
            let n = got == done ? max(0, min(chunk, read(scratch, chunk))) : 0
            got += n
            for c in 0..<(interleaved ? 1 : min(channels, buffers.count)) {
                guard let out = buffers[c].mData?.assumingMemoryBound(to: Float.self) else { continue }
                if interleaved {
                    for i in 0..<(chunk * channels) {
                        out[done * channels + i] = i < n * channels ? Float(scratch[i]) / 32768 : 0
                    }
                } else {
                    for f in 0..<chunk {
                        out[done + f] = f < n ? Float(scratch[f * channels + c]) / 32768 : 0
                    }
                }
            }
            done += chunk
        }
        return got
    }

    /// A tone into S16 interleaved frames (every channel the same); the
    /// phase carried on
    static func tone(into pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int, rate: Int, hz: Double,
                     amplitude: Double, phase: inout Double) {
        let step = 2 * Double.pi * hz / Double(rate)
        for f in 0..<frames {
            let v = Int16(max(-32768, min(32767, sin(phase) * amplitude * 32767)))
            for c in 0..<channels { pcm[f * channels + c] = v }
            phase += step
        }
        phase = phase.truncatingRemainder(dividingBy: 2 * Double.pi)
    }

    // ---- the engines (queue) ----

    /// The engines and the session as the streams want them: a direction
    /// whose stream changed stops and starts again, the other runs on;
    /// both stop first when the session's category changes or it ends.
    /// reapplySession: the session's category and activity set again (an
    /// interruption deactivated it, the media services were reset)
    private func reconfigure(reapplySession: Bool = false) {
        let sink = output.sink
        lock.lock()
        let sp = foreground && sink != nil ? speaker : nil
        let mc = foreground && sink != nil ? mic : nil
        lock.unlock()
        let records = mc != nil && !microphoneSynthetic
        let change = Self.engineChange(running: (runningSpeaker, runningMic), records: sessionRecords,
                                       want: (sp, mc), wantRecords: records)
        if change.stopSpeaker { stopSpeaker() }
        if change.stopMic { stopMic() }
        // the session first (iOS: the microphone needs .playAndRecord before the engine starts)
        updateSession(active: sp != nil || mc != nil, records: records, force: reapplySession)
        if change.startSpeaker, let sp, let sink { startSpeaker(sp, sink) }
        if change.startMic, let mc, let sink { startMic(mc, sink) }
    }

    /// What a reconfigure does to the engines (pure; unit-tested)
    struct EngineChange: Equatable, Sendable {
        var stopSpeaker = false
        var stopMic = false
        var startSpeaker = false
        var startMic = false
    }

    /// From the engines that run (their streams; records: the session
    /// records) to the streams wanted: a direction whose stream changed
    /// stops and starts again and the other runs on; both stop when the
    /// session's category changes (the microphone starts or stops
    /// recording) or nothing is wanted
    static func engineChange(running: (speaker: Stream?, mic: Stream?), records: Bool,
                             want: (speaker: Stream?, mic: Stream?), wantRecords: Bool) -> EngineChange {
        let category = (want.speaker == nil && want.mic == nil) || wantRecords != records
        var c = EngineChange()
        c.stopSpeaker = running.speaker != nil && (category || want.speaker != running.speaker)
        c.stopMic = running.mic != nil && (category || want.mic != running.mic)
        c.startSpeaker = want.speaker != nil && (running.speaker == nil || c.stopSpeaker)
        c.startMic = want.mic != nil && (running.mic == nil || c.stopMic)
        return c
    }

    /// After an interruption or a route change: the engines that stopped
    /// start again, with the session set again; force (a media services
    /// reset): every engine and the session anew
    private func restart(force: Bool = false) {
        let speakerStopped = speakerEngine.map { !$0.isRunning } ?? false
        let micStopped = micEngine.map { !$0.isRunning } ?? false
        if force || speakerStopped { stopSpeaker() }
        if force || micStopped { stopMic() }
        reconfigure(reapplySession: force || speakerStopped || micStopped)
    }

    /// An engine's configuration changed (it stopped itself): that engine
    /// anew
    private func rebuild(_ engine: ObjectIdentifier) {
        if let e = speakerEngine, ObjectIdentifier(e) == engine { stopSpeaker() }
        if let e = micEngine, ObjectIdentifier(e) == engine { stopMic() }
        reconfigure()
    }

    private func stopSpeaker() {
        speakerEngine?.stop()
        speakerEngine = nil
        runningSpeaker = nil
    }

    private func stopMic() {
        syntheticMic?.cancel()
        syntheticMic = nil
        if let e = micEngine {
            e.inputNode.removeTap(onBus: 0)
            e.stop()
        }
        micEngine = nil
        runningMic = nil
    }

    private func startSpeaker(_ s: Stream, _ sink: any GuestPeripheralSink) {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: Double(s.rate),
                                         channels: AVAudioChannelCount(s.channels)) else { return }
        let scratch = self.scratch
        let rendered = RenderCounts(counters)
        let ch = s.channels
        let rate = s.rate
        let source = AVAudioSourceNode(format: format) { _, _, frameCount, abl -> OSStatus in
            let buffers = UnsafeMutableAudioBufferListPointer(abl)
            _ = AudioBridge.fill(buffers, frames: Int(frameCount), channels: ch, scratch: scratch.pcm,
                                 scratchFrames: scratch.frames) { pcm, n in
                let got = sink.audioRead(pcm, frames: n, channels: ch)
                rendered.pulled(pcm, frames: got, channels: ch, rate: rate)
                return got
            }
            return noErr
        }
        let engine = AVAudioEngine()
        engine.attach(source)
        engine.connect(source, to: engine.mainMixerNode, format: format)
        counters.started(speaker: true)
        do {
            try engine.start()
            speakerEngine = engine
            runningSpeaker = s
        } catch {
            NSLog("VirtualAndroidNext: the speaker's engine did not start: \(error)")
        }
    }

    private func startMic(_ s: Stream, _ sink: any GuestPeripheralSink) {
        let counters = self.counters
        if microphoneSynthetic {
            counters.started(speaker: false)
            let mic = SyntheticMicrophone(rate: s.rate, channels: s.channels, startNs: DispatchTime.now().uptimeNanoseconds)
            let t = DispatchSource.makeTimerSource(queue: queue)
            t.schedule(deadline: .now(), repeating: .milliseconds(20))
            t.setEventHandler {
                mic.tick(nowNs: DispatchTime.now().uptimeNanoseconds) { pcm, frames in
                    let taken = sink.audioWrite(pcm, frames: frames, channels: s.channels)
                    counters.taken(taken)
                    return taken
                }
            }
            t.resume()
            syntheticMic = t
            runningMic = s
            return
        }
        // the permission was settled before the boot: without it nothing records
        guard AVAudioApplication.shared.recordPermission == .granted else { return }
        let engine = AVAudioEngine()
        let input = engine.inputNode
        let inFormat = input.outputFormat(forBus: 0)
        guard inFormat.sampleRate > 0,
              let outFormat = AVAudioFormat(commonFormat: .pcmFormatInt16, sampleRate: Double(s.rate),
                                            channels: AVAudioChannelCount(s.channels), interleaved: true),
              let converter = AVAudioConverter(from: inFormat, to: outFormat) else {
            NSLog("VirtualAndroidNext: no usable microphone input")
            return
        }
        let box = ConverterBox(converter)
        let ch = s.channels
        input.installTap(onBus: 0, bufferSize: 1024, format: inFormat) { buffer, _ in
            let capacity = AVAudioFrameCount(Double(buffer.frameLength) * outFormat.sampleRate / inFormat.sampleRate) + 32
            guard let out = AVAudioPCMBuffer(pcmFormat: outFormat, frameCapacity: capacity) else { return }
            let fed = FedOnce(buffer)
            var error: NSError?
            box.converter.convert(to: out, error: &error) { _, status in
                fed.next(status)
            }
            if error == nil, let data = out.int16ChannelData?[0], out.frameLength > 0 {
                counters.taken(sink.audioWrite(data, frames: Int(out.frameLength), channels: ch))
            }
        }
        counters.started(speaker: false)
        do {
            try engine.start()
            micEngine = engine
            runningMic = s
        } catch {
            input.removeTap(onBus: 0)
            NSLog("VirtualAndroidNext: the microphone's engine did not start: \(error)")
        }
    }

    /// The session's category and activity, set only when they change
    /// (or force: after an interruption or a reset)
    private func updateSession(active: Bool, records: Bool, force: Bool) {
        guard force || active != sessionActive || (active && records != sessionRecords) else { return }
        let wasActive = sessionActive
        sessionActive = active
        sessionRecords = active && records
#if os(iOS)
        guard active || wasActive else { return }
        let session = AVAudioSession.sharedInstance()
        do {
            if active {
                if records {
                    try session.setCategory(.playAndRecord, mode: .default,
                                            options: [.defaultToSpeaker, .allowBluetoothHFP, .allowBluetoothA2DP,
                                                      .mixWithOthers])
                    // the guest's vibrations (Core Haptics) while the microphone records
                    try session.setAllowHapticsAndSystemSoundsDuringRecording(true)
                } else {
                    try session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
                }
                try session.setPreferredIOBufferDuration(0.005)
                try session.setActive(true)
            } else {
                try session.setActive(false, options: .notifyOthersOnDeactivation)
            }
        } catch {
            NSLog("VirtualAndroidNext: audio session: \(error)")
        }
#else
        _ = wasActive
#endif
    }
}

/// The Simulator's microphone (AudioBridge's queue only): a 300 Hz tone at
/// real time by the host's clock, so timer fires that coalesce under load
/// still deliver every frame due since the stream's start; after a gap
/// longer than the runtime's ring (about 100 ms) only the last 100 ms of it
/// are written, the rest dropped, as a real microphone's overrun
final class SyntheticMicrophone: @unchecked Sendable {
    let rate: Int
    let channels: Int
    /// At most this many frames a tick (100 ms)
    let maxFrames: Int
    private let startNs: UInt64
    private var produced: Int64 = 0
    private(set) var dropped: Int64 = 0
    private var phase = 0.0
    private var buffer: [Int16]

    init(rate: Int, channels: Int, startNs: UInt64) {
        self.rate = max(1, rate)
        self.channels = max(1, channels)
        self.startNs = startNs
        maxFrames = max(1, self.rate / 10)
        buffer = [Int16](repeating: 0, count: maxFrames * self.channels)
    }

    /// Writes the frames due at nowNs (the host's monotonic clock) in
    /// buffers of 20 ms at most, through write (the frames the ring took);
    /// the frames written
    @discardableResult
    func tick(nowNs: UInt64, _ write: (UnsafePointer<Int16>, Int) -> Int) -> Int {
        guard nowNs > startNs else { return 0 }
        let elapsed = nowNs - startNs, r = UInt64(rate)
        let due = Int64(elapsed / 1_000_000_000 * r + elapsed % 1_000_000_000 * r / 1_000_000_000)
        var owed = due - produced
        guard owed > 0 else { return 0 }
        if owed > Int64(maxFrames) {
            dropped += owed - Int64(maxFrames)
            produced += owed - Int64(maxFrames)
            owed = Int64(maxFrames)
        }
        let n = Int(owed)
        produced += owed
        let chunk = max(1, rate / 50)
        var done = 0
        buffer.withUnsafeMutableBufferPointer { b in
            let pcm = b.baseAddress!
            AudioBridge.tone(into: pcm, frames: n, channels: channels, rate: rate, hz: 300, amplitude: 0.1,
                             phase: &phase)
            while done < n {
                let m = min(chunk, n - done)
                _ = write(pcm + done * channels, m)
                done += m
            }
        }
        return n
    }
}

/// The bridge's counts, under an unfair lock the render thread only tries
/// (RenderCounts: what it cannot add at once waits for its next call)
final class AudioCounters: Sendable {
    private let state = OSAllocatedUnfairLock(initialState: AudioBridge.Counts())

    func started(speaker: Bool) {
        state.withLock {
            if speaker { $0.speakerStarts += 1 } else { $0.microphoneStarts += 1 }
        }
    }

    func taken(_ frames: Int) {
        guard frames > 0 else { return }
        state.withLock { $0.microphoneFrames += frames }
    }

    /// The render thread's adds: never waits; true when they were added
    func tryAdd(frames: Int, sounding: Int, microseconds: Int) -> Bool {
        let added: Bool? = state.withLockIfAvailable { (c: inout AudioBridge.Counts) -> Bool in
            c.speakerFrames += frames
            c.speakerSounding += sounding
            c.soundMicroseconds += microseconds
            return true
        }
        return added == true
    }

    func snapshot() -> AudioBridge.Counts { state.withLock { $0 } }
}

/// One speaker engine's counts on its render thread (that thread only)
final class RenderCounts: @unchecked Sendable {
    private let counters: AudioCounters
    private var frames = 0, sounding = 0, microseconds = 0

    init(_ counters: AudioCounters) { self.counters = counters }

    /// Frames pulled (S16 interleaved): those with a sample other than 0
    /// are the guest's sound
    func pulled(_ pcm: UnsafePointer<Int16>, frames n: Int, channels: Int, rate: Int) {
        guard n > 0 else { return }
        var loud = 0
        for f in 0..<n {
            for c in 0..<channels where pcm[f * channels + c] != 0 {
                loud += 1
                break
            }
        }
        frames += n
        sounding += loud
        if rate > 0 { microseconds += loud * 1_000_000 / rate }
        if counters.tryAdd(frames: frames, sounding: sounding, microseconds: microseconds) {
            frames = 0
            sounding = 0
            microseconds = 0
        }
    }
}

/// The render thread's buffer, made once (no allocation on that thread)
final class RenderScratch: @unchecked Sendable {
    let pcm: UnsafeMutablePointer<Int16>
    let frames: Int

    init(frames: Int, channels: Int) {
        self.frames = frames
        pcm = .allocate(capacity: frames * channels)
        pcm.initialize(repeating: 0, count: frames * channels)
    }

    deinit { pcm.deallocate() }
}

/// An AVAudioConverter used by the tap's thread only
private final class ConverterBox: @unchecked Sendable {
    let converter: AVAudioConverter
    init(_ converter: AVAudioConverter) { self.converter = converter }
}

/// The converter's input: the tap's buffer once, then no data now
private final class FedOnce: @unchecked Sendable {
    private let buffer: AVAudioPCMBuffer
    private var fed = false
    init(_ buffer: AVAudioPCMBuffer) { self.buffer = buffer }

    func next(_ status: UnsafeMutablePointer<AVAudioConverterInputStatus>) -> AVAudioBuffer? {
        if fed {
            status.pointee = .noDataNow
            return nil
        }
        fed = true
        status.pointee = .haveData
        return buffer
    }
}
