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
//    no room for is dropped. In the Simulator it is a 300 Hz tone unless the
//    launch argument -VANSimulatorMic YES asks for the Mac's microphone
//    (without the Mac's microphone permission for the Simulator, Core
//    Audio's input hangs and aborts the process).
//  * iOS's audio session: .playAndRecord with the speaker as the default
//    route and Bluetooth while the microphone records, else .playback
//    mixing with others; a 5 ms I/O buffer (the guest's buffers are short).
//    After an interruption (a call, Siri) or a route or configuration
//    change the engines start again.
// Until the board has a sound device no stream starts and nothing runs.
import AVFoundation
import Foundation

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
    private var syntheticPhase = 0.0
    private var sessionActive = false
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
        observers.append(nc.addObserver(forName: .AVAudioEngineConfigurationChange, object: nil,
                                        queue: nil) { [weak self] _ in
            guard let self else { return }
            self.queue.async { self.restart(force: true) }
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
        return "audio: " + [s.speaker.map { "speaker \($0.rate) Hz/\($0.channels) ch" } ?? "speaker off",
                            s.microphone.map { "microphone \($0.rate) Hz/\($0.channels) ch\(microphoneSynthetic ? " (tone)" : "")" }
                                ?? "microphone off"].joined(separator: ", ")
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

    private func reconfigure() {
        let sink = output.sink
        lock.lock()
        let sp = foreground && sink != nil ? speaker : nil
        let mc = foreground && sink != nil ? mic : nil
        lock.unlock()
        stopSpeaker()
        stopMic()
        // the session first (iOS: the microphone needs .playAndRecord before the engine starts)
        updateSession(speaker: sp != nil, microphone: mc != nil && !microphoneSynthetic)
        if let sp, let sink { startSpeaker(sp, sink) }
        if let mc, let sink { startMic(mc, sink) }
    }

    private func restart(force: Bool = false) {
        lock.lock()
        let sp = foreground ? speaker : nil
        let mc = foreground ? mic : nil
        lock.unlock()
        if force || (sp != nil && speakerEngine?.isRunning != true)
            || (mc != nil && !microphoneSynthetic && micEngine?.isRunning != true) {
            reconfigure()
        }
    }

    private func stopSpeaker() {
        speakerEngine?.stop()
        speakerEngine = nil
    }

    private func stopMic() {
        syntheticMic?.cancel()
        syntheticMic = nil
        if let e = micEngine {
            e.inputNode.removeTap(onBus: 0)
            e.stop()
        }
        micEngine = nil
    }

    private func startSpeaker(_ s: Stream, _ sink: any GuestPeripheralSink) {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: Double(s.rate),
                                         channels: AVAudioChannelCount(s.channels)) else { return }
        let scratch = self.scratch
        let ch = s.channels
        let source = AVAudioSourceNode(format: format) { _, _, frameCount, abl -> OSStatus in
            let buffers = UnsafeMutableAudioBufferListPointer(abl)
            _ = AudioBridge.fill(buffers, frames: Int(frameCount), channels: ch, scratch: scratch.pcm,
                                 scratchFrames: scratch.frames) { pcm, n in
                sink.audioRead(pcm, frames: n, channels: ch)
            }
            return noErr
        }
        let engine = AVAudioEngine()
        engine.attach(source)
        engine.connect(source, to: engine.mainMixerNode, format: format)
        do {
            try engine.start()
            speakerEngine = engine
        } catch {
            NSLog("VirtualAndroidNext: the speaker's engine did not start: \(error)")
        }
    }

    private func startMic(_ s: Stream, _ sink: any GuestPeripheralSink) {
        if microphoneSynthetic {
            let t = DispatchSource.makeTimerSource(queue: queue)
            t.schedule(deadline: .now(), repeating: .milliseconds(20))
            t.setEventHandler { [weak self] in
                guard let self else { return }
                var buf = [Int16](repeating: 0, count: s.rate / 50 * s.channels)
                buf.withUnsafeMutableBufferPointer { b in
                    Self.tone(into: b.baseAddress!, frames: s.rate / 50, channels: s.channels, rate: s.rate, hz: 300,
                              amplitude: 0.1, phase: &self.syntheticPhase)
                    _ = sink.audioWrite(b.baseAddress!, frames: s.rate / 50, channels: s.channels)
                }
            }
            t.resume()
            syntheticMic = t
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
                _ = sink.audioWrite(data, frames: Int(out.frameLength), channels: ch)
            }
        }
        do {
            try engine.start()
            micEngine = engine
        } catch {
            input.removeTap(onBus: 0)
            NSLog("VirtualAndroidNext: the microphone's engine did not start: \(error)")
        }
    }

    private func updateSession(speaker: Bool, microphone: Bool) {
#if os(iOS)
        guard speaker || microphone || sessionActive else { return }
        sessionActive = speaker || microphone
        let session = AVAudioSession.sharedInstance()
        do {
            if microphone {
                try session.setCategory(.playAndRecord, mode: .default,
                                        options: [.defaultToSpeaker, .allowBluetoothHFP, .allowBluetoothA2DP,
                                                  .mixWithOthers])
            } else {
                try session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
            }
            try session.setPreferredIOBufferDuration(0.005)
            if speaker || microphone {
                try session.setActive(true)
            } else {
                try session.setActive(false, options: .notifyOthersOnDeactivation)
            }
        } catch {
            NSLog("VirtualAndroidNext: audio session: \(error)")
        }
#endif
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
