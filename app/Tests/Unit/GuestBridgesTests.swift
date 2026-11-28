// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host bridges (VirtualAndroidNext/Bridges; README.md, Host bridges),
// on macOS and in the Simulator, without a guest: the sensor ids are
// van/vm.h's; iOS's axes and units as Android's (acceleration = -iOS x g,
// kPa x 10 = hPa, the synthetic gravity of each physical orientation, the
// legacy orientation's degrees); the camera list's orientations (90 for
// each); NV12 to NV21 (the padding dropped, U and V swapped); the
// synthetic camera's frame (its bars decode to the colours
// the UI test looks for) and its frames pushed after the guest's start and
// none after its stop; the ring adapters (S16 interleaved to float with
// silence for what the ring lacks; the microphone's tone; the Simulator's
// microphone at real time by the host's clock, also when timer fires
// coalesce, and after a stall only its last 100 ms); the decision
// before a boot (what to ask, the plan, the fingerprint's finger; the
// Speaker, Motion and Vibration switches off); the van_vm_host a plan
// makes (module VanVMTypes: van/vm.h's types) and its callbacks reaching
// the bridges, everything off after stopAll(), the switches' offs in it,
// the start's keyboard in it (van/vm.h's values; the default while none
// was chosen); the battery's and the location's conversions; the haptics'
// pulse (a vibration under 30 ms a transient, else continuous), the
// transients' rate limit (one within 15 ms of the last played one
// dropped, by a test clock) and
// the guest's vibrations through van_vm_host.vibrate to them on the main
// queue, only while the runs are open, with the vibration in the plan and
// in the foreground, a vibration still playing stopped once at the runs'
// end and in the background; the per-instance switches and keyboard in
// settings.json (none stored by default, an unknown one dropped alone,
// the top-level `keyboards` of earlier builds read into the devices); a
// bounded await.
import AVFoundation
import CoreLocation
import Foundation
import simd
import XCTest
import VanVMTypes

/// What the bridges pushed
private final class RecordingSink: GuestPeripheralSink, @unchecked Sendable {
    private let lock = NSLock()
    private var frameLog: [(index: UInt32, bytes: Int, width: UInt32, height: UInt32)] = []
    private var sensorLog: [(GuestSensor, [Float])] = []
    private var batteryLog: [GuestBattery] = []

    var frames: [(index: UInt32, bytes: Int, width: UInt32, height: UInt32)] {
        lock.lock()
        defer { lock.unlock() }
        return frameLog
    }

    var batteries: [GuestBattery] {
        lock.lock()
        defer { lock.unlock() }
        return batteryLog
    }

    func sensor(_ sensor: GuestSensor, _ values: [Float]) {
        lock.lock()
        sensorLog.append((sensor, values))
        lock.unlock()
    }

    func location(_ fix: GuestLocationFix) {}

    func cameraFrame(index: UInt32, nv21: UnsafeRawBufferPointer, width: UInt32, height: UInt32, timestampNs: Int64) {
        lock.lock()
        frameLog.append((index, nv21.count, width, height))
        lock.unlock()
    }

    func battery(_ state: GuestBattery) {
        lock.lock()
        batteryLog.append(state)
        lock.unlock()
    }

    func fingerprint(_ finger: Int32) {}
    func keyboard(_ choice: GuestKeyboardChoice) {}
    func audioRead(_ pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int) -> Int { 0 }
    func audioWrite(_ pcm: UnsafePointer<Int16>, frames: Int, channels: Int) -> Int { frames }
}

/// What GuestHaptics.onPlay reported
@MainActor
private final class PlayLog {
    var counts: [Int] = []
}

private final class LineLog {
    var lines: [String] = []
}

/// The haptics' clock in a test (ns): moved by hand
private final class TestClock: @unchecked Sendable {
    private let lock = NSLock()
    private var t: UInt64 = 100_000_000_000

    var now: UInt64 {
        lock.lock()
        defer { lock.unlock() }
        return t
    }

    func advance(ms: UInt64) {
        lock.lock()
        t += ms * 1_000_000
        lock.unlock()
    }
}

private func waitUntil(timeout: TimeInterval, _ condition: () -> Bool) -> Bool {
    let end = Date().addingTimeInterval(timeout)
    while Date() < end {
        if condition() { return true }
        Thread.sleep(forTimeInterval: 0.02)
    }
    return condition()
}

private let synthetic = GuestCameraInfo(facing: .back, orientation: 90, sizes: CameraBridge.sizes, synthetic: true,
                                        name: "synthetic")
private let realBack = GuestCameraInfo(facing: .back, orientation: 90, sizes: CameraBridge.sizes, synthetic: false,
                                       name: "back")
private let realFront = GuestCameraInfo(facing: .front, orientation: 90, sizes: CameraBridge.sizes, synthetic: false,
                                        name: "front")

final class GuestBridgesTests: XCTestCase {
    // ---- sensors ----

    /// The ids are van/vm.h's (the old project's 9 was gravity; here it is
    /// the uncalibrated magnetic field)
    func testSensorIdsAreVmHs() {
        let vmh: [GuestSensor: van_vm_sensor] = [
            .acceleration: VAN_VM_SENSOR_ACCELERATION, .gyroscope: VAN_VM_SENSOR_GYROSCOPE,
            .magneticField: VAN_VM_SENSOR_MAGNETIC_FIELD, .orientation: VAN_VM_SENSOR_ORIENTATION,
            .temperature: VAN_VM_SENSOR_TEMPERATURE, .proximity: VAN_VM_SENSOR_PROXIMITY,
            .light: VAN_VM_SENSOR_LIGHT, .pressure: VAN_VM_SENSOR_PRESSURE, .humidity: VAN_VM_SENSOR_HUMIDITY,
            .magneticFieldUncalibrated: VAN_VM_SENSOR_MAGNETIC_FIELD_UNCALIBRATED,
            .gyroscopeUncalibrated: VAN_VM_SENSOR_GYROSCOPE_UNCALIBRATED,
            .hingeAngle0: VAN_VM_SENSOR_HINGE_ANGLE0, .hingeAngle1: VAN_VM_SENSOR_HINGE_ANGLE1,
            .hingeAngle2: VAN_VM_SENSOR_HINGE_ANGLE2, .heartRate: VAN_VM_SENSOR_HEART_RATE,
            .rgbcLight: VAN_VM_SENSOR_RGBC_LIGHT, .wristTilt: VAN_VM_SENSOR_WRIST_TILT,
            .accelerationUncalibrated: VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED, .heading: VAN_VM_SENSOR_HEADING,
            .lowLatencyOffbodyDetect: VAN_VM_SENSOR_LOW_LATENCY_OFFBODY_DETECT,
        ]
        XCTAssertEqual(GuestSensor.allCases.count, Int(VAN_VM_SENSOR_COUNT.rawValue))
        for s in GuestSensor.allCases {
            XCTAssertEqual(s.rawValue, Int32(vmh[s]!.rawValue), "\(s)")
        }
        XCTAssertEqual(GuestSensor.magneticFieldUncalibrated.rawValue, 9)
        XCTAssertEqual(GuestSensor.of(0b1000_0101), [.acceleration, .magneticField, .pressure])
    }

    /// Android = -iOS x g (an upright phone reads y = -1 g on iOS, +9.81 on
    /// Android; face up z), hPa = kPa x 10
    func testAxesAndUnits() {
        XCTAssertEqual(MotionBridge.acceleration(x: 0, y: -1, z: 0), [0, 9.80665, 0])
        XCTAssertEqual(MotionBridge.acceleration(x: 0, y: 0, z: -1), [0, 0, 9.80665])
        XCTAssertEqual(MotionBridge.acceleration(x: 0.5, y: 0, z: 0), [-4.903325, 0, 0])
        XCTAssertEqual(MotionBridge.pressure(kPa: 101.325), 1013.25, accuracy: 0.001)
    }

    /// The Simulator's gravity: the up direction in device axes
    func testSyntheticGravity() {
        let g = MotionBridge.standardGravity
        XCTAssertEqual(MotionBridge.gravity(.portrait), [0, g, 0])
        XCTAssertEqual(MotionBridge.gravity(.landscapeLeft), [g, 0, 0], "the right edge up")
        XCTAssertEqual(MotionBridge.gravity(.landscapeRight), [-g, 0, 0])
        XCTAssertEqual(MotionBridge.gravity(.portraitUpsideDown), [0, -g, 0])
        XCTAssertEqual(MotionBridge.gravity(.faceUp), [0, 0, g])
        XCTAssertEqual(MotionBridge.gravity(.faceDown), [0, 0, -g])
        XCTAssertEqual(MotionBridge.gravity(.unknown), [0, g, 0])
    }

    /// Core Motion's attitude (device to its reference frame: x magnetic
    /// north, y west, z up) of a phone whose top points to `heading`
    /// (degrees clockwise from north), raised by `pitch` degrees, its right
    /// edge level; and the gravity it reads (in g, the device's axes)
    private static func attitude(heading: Double, pitch: Double) -> (q: SIMD4<Double>, gravity: SIMD3<Double>) {
        let h = heading * .pi / 180, p = pitch * .pi / 180
        // the device's axes in east, north, up
        let x = SIMD3(cos(h), -sin(h), 0)
        let y = SIMD3(sin(h) * cos(p), cos(h) * cos(p), sin(p))
        let z = simd_cross(x, y)
        let nwu = { (v: SIMD3<Double>) in SIMD3(v.y, -v.x, v.z) }
        let q = simd_quatd(simd_double3x3(columns: (nwu(x), nwu(y), nwu(z))))
        return (SIMD4(q.imag.x, q.imag.y, q.imag.z, q.real), -SIMD3(x.z, y.z, z.z))
    }

    /// Android's orientation (azimuth, pitch, roll) of the phone flat with
    /// its top to the west (Core Motion's identity: 270, 0, 0), to the
    /// north (0) and turned clockwise to the east (90); of one tilted 60
    /// degrees with its top to the west (270, -60, 0), also when its
    /// attitude comes the other way round (conjugated), which only its
    /// gravity tells apart
    func testOrientationDegrees() {
        func degrees(_ a: SIMD4<Double>, _ g: SIMD3<Double>) -> [Float] {
            MotionBridge.orientationDegrees(MotionBridge.androidRotation(attitude: a, gravity: g))
        }
        func check(_ o: [Float], _ want: [Float], _ what: String) {
            XCTAssertEqual(o[0], want[0], accuracy: 0.05, "\(what): azimuth \(o)")
            XCTAssertEqual(o[1], want[1], accuracy: 0.05, "\(what): pitch \(o)")
            XCTAssertEqual(o[2], want[2], accuracy: 0.05, "\(what): roll \(o)")
        }
        check(degrees(SIMD4(0, 0, 0, 1), SIMD3(0, 0, -1)), [270, 0, 0], "identity")
        for (heading, azimuth) in [(0.0, Float(0)), (90, 90), (180, 180), (270, 270)] {
            let a = Self.attitude(heading: heading, pitch: 0)
            let o = degrees(a.q, a.gravity)
            XCTAssertEqual(min(abs(o[0] - azimuth), 360 - abs(o[0] - azimuth)), 0, accuracy: 0.05,
                           "flat, top to \(heading): azimuth \(o)")
        }
        let tilted = Self.attitude(heading: 270, pitch: 60)
        check(degrees(tilted.q, tilted.gravity), [270, -60, 0], "tilted")
        let conjugated = SIMD4(-tilted.q.x, -tilted.q.y, -tilted.q.z, tilted.q.w)
        // the conjugate's up (its matrix's third row) is against the gravity here
        let m = simd_matrix3x3(simd_quatd(ix: conjugated.x, iy: conjugated.y, iz: conjugated.z, r: conjugated.w))
        XCTAssertLessThan(simd_dot(SIMD3(m.columns.0.z, m.columns.1.z, m.columns.2.z), -tilted.gravity), 0)
        check(degrees(conjugated, tilted.gravity), [270, -60, 0], "tilted, conjugated")
    }

    // ---- the camera ----

    /// The camera list's orientations: the iPhone's back and front cameras
    /// at 90 (both deliver their buffers turned alike; the front at 270
    /// showed its preview upside down), the synthetic camera at 90; a host
    /// without camera hardware (macOS, the Simulator) lists it alone
    func testCameraListOrientations() {
        XCTAssertEqual(CameraBridge.info(.back), realBack)
        XCTAssertEqual(CameraBridge.info(.front), realFront)
        XCTAssertEqual(CameraBridge.info(.synthetic), synthetic)
        for kind in CameraBridge.Kind.allCases {
            XCTAssertEqual(CameraBridge.info(kind).orientation, 90, "\(kind)")
        }
        XCTAssertEqual(CameraBridge.info(.front).facing, .front)
        XCTAssertEqual(CameraBridge(output: GuestSinkBox()).available, [synthetic])
    }

    /// The rows without their padding, U and V swapped
    func testNV12ToNV21() {
        let w = 4, h = 2, yStride = 6, uvStride = 8
        var y = [UInt8](repeating: 0xEE, count: yStride * h)
        var uv = [UInt8](repeating: 0xEE, count: uvStride * h / 2)
        for r in 0..<h { for c in 0..<w { y[r * yStride + c] = UInt8(r * 10 + c) } }
        uv[0] = 100; uv[1] = 200; uv[2] = 101; uv[3] = 201   // U V U V
        var out = [UInt8](repeating: 0, count: w * h * 3 / 2)
        y.withUnsafeBufferPointer { yp in
            uv.withUnsafeBufferPointer { uvp in
                out.withUnsafeMutableBufferPointer { o in
                    CameraBridge.nv12ToNV21(y: yp.baseAddress!, yStride: yStride, uv: uvp.baseAddress!,
                                            uvStride: uvStride, width: w, height: h, into: o.baseAddress!)
                }
            }
        }
        XCTAssertEqual(out, [0, 1, 2, 3, 10, 11, 12, 13, 200, 100, 201, 101])
    }

    /// The synthetic frame: the bars left to right (their full-range
    /// decode the colours GuestBridgesUITests looks for), the checker in
    /// the top-left quarter, the blue square
    func testSyntheticFrame() {
        let w = 320, h = 240
        let f = CameraBridge.syntheticFrame(width: w, height: h, tick: 3)
        XCTAssertEqual(f.count, w * h * 3 / 2)
        // a row below the checker and away from the square
        let r = h - 2
        for bar in 0..<8 {
            let c = bar * w / 8 + w / 16
            XCTAssertEqual(f[r * w + c], CameraBridge.bars[bar].y, "bar \(bar) luma")
            let vu = w * h + (r / 2) * w + (c & ~1)
            XCTAssertEqual(f[vu], CameraBridge.bars[bar].v, "bar \(bar) V")
            XCTAssertEqual(f[vu + 1], CameraBridge.bars[bar].u, "bar \(bar) U")
        }
        // the checker: 16-pixel cells, black at the corner
        XCTAssertEqual(f[0], 0)
        XCTAssertEqual(f[16], 255)
        XCTAssertEqual(f[16 * w], 255)
        XCTAssertEqual(f[16 * w + 16], 0)
        // the square: h / 6 = 40, at x = 24 for tick 3, centred vertically
        XCTAssertEqual(f[(h / 2) * w + 24 + 5], CameraBridge.bars[6].y)
        // JFIF decode of the bars: the colours named for the preview
        for (i, named) in CameraBridge.barColors.enumerated() {
            let b = CameraBridge.bars[i]
            let yv = Double(b.y), u = Double(b.u) - 128, v = Double(b.v) - 128
            let rgb = [yv + 1.402 * v, yv - 0.344136 * u - 0.714136 * v, yv + 1.772 * u]
                .map { Int(max(0, min(255, $0.rounded()))) }
            let want = [Int(named.rgb.0), Int(named.rgb.1), Int(named.rgb.2)]
            for k in 0..<3 {
                XCTAssertLessThanOrEqual(abs(rgb[k] - want[k]), 2, "\(named.name): \(rgb) vs \(want)")
            }
        }
    }

    /// The guest's start (through van_vm_host's callback) runs the synthetic
    /// camera at that size; its stop ends the frames; a size that is not
    /// even, or a camera that is not there, fails the open
    func testSyntheticCameraFrames() throws {
        let bridges = GuestBridges()
        let sink = RecordingSink()
        bridges.sink = sink
        var plan = GuestPeripheralPlan()
        plan.cameras = [synthetic]
        bridges.begin(plan)
        let host = bridges.makeHost(plan)
        let start = try XCTUnwrap(host.camera_start), stop = try XCTUnwrap(host.camera_stop)
        XCTAssertEqual(start(host.opaque, 0, 321, 240), -1)
        XCTAssertEqual(start(host.opaque, 3, 320, 240), -1)
        XCTAssertEqual(start(host.opaque, 0, 320, 240), 0)
        XCTAssertTrue(waitUntil(timeout: 10) { sink.frames.count >= 3 }, "frames after the start: \(sink.frames.count)")
        for f in sink.frames {
            XCTAssertEqual(f.index, 0)
            XCTAssertEqual(f.width, 320)
            XCTAssertEqual(f.height, 240)
            XCTAssertEqual(f.bytes, 320 * 240 * 3 / 2)
        }
        stop(host.opaque, 0)
        XCTAssertTrue(waitUntil(timeout: 5) { bridges.camera.state.active == nil })
        Thread.sleep(forTimeInterval: 0.3)
        let after = sink.frames.count
        Thread.sleep(forTimeInterval: 0.3)
        XCTAssertEqual(sink.frames.count, after, "no frame after the stop")
        XCTAssertGreaterThanOrEqual(bridges.camera.state.pushed, 3)
    }

    // ---- audio ----

    /// The speaker's pull: S16 interleaved to float per channel, in chunks
    /// of the scratch; once the ring runs short the rest is silence
    func testAudioFill() {
        let frames = 10, channels = 2
        var ring: [Int16] = []
        for f in 0..<6 { ring += [Int16(f * 1000), Int16(-f * 1000)] }   // 6 frames in the ring
        var position = 0
        let left = UnsafeMutablePointer<Float>.allocate(capacity: frames)
        let right = UnsafeMutablePointer<Float>.allocate(capacity: frames)
        let scratch = UnsafeMutablePointer<Int16>.allocate(capacity: 4 * channels)
        defer {
            left.deallocate()
            right.deallocate()
            scratch.deallocate()
        }
        let abl = AudioBufferList.allocate(maximumBuffers: 2)
        defer { free(abl.unsafeMutablePointer) }
        abl[0] = AudioBuffer(mNumberChannels: 1, mDataByteSize: UInt32(frames * 4), mData: left)
        abl[1] = AudioBuffer(mNumberChannels: 1, mDataByteSize: UInt32(frames * 4), mData: right)
        var reads: [Int] = []
        let got = AudioBridge.fill(abl, frames: frames, channels: channels, scratch: scratch, scratchFrames: 4) { pcm, n in
            reads.append(n)
            let available = min(n, ring.count / channels - position)
            for i in 0..<(available * channels) { pcm[i] = ring[position * channels + i] }
            position += available
            return available
        }
        XCTAssertEqual(got, 6)
        XCTAssertEqual(reads, [4, 4], "no read once the ring ran short")
        XCTAssertEqual((0..<frames).map { left[$0] }, (0..<frames).map { $0 < 6 ? Float($0 * 1000) / 32768 : 0 })
        XCTAssertEqual((0..<frames).map { right[$0] }, (0..<frames).map { $0 < 6 ? Float(-$0 * 1000) / 32768 : 0 })

        // one interleaved buffer
        let both = UnsafeMutablePointer<Float>.allocate(capacity: 4 * channels)
        defer { both.deallocate() }
        let one = AudioBufferList.allocate(maximumBuffers: 1)
        defer { free(one.unsafeMutablePointer) }
        one[0] = AudioBuffer(mNumberChannels: 2, mDataByteSize: UInt32(4 * channels * 4), mData: both)
        let n = AudioBridge.fill(one, frames: 4, channels: channels, scratch: scratch, scratchFrames: 4) { pcm, _ in
            pcm[0] = 16384
            pcm[1] = -16384
            return 1
        }
        XCTAssertEqual(n, 1)
        XCTAssertEqual((0..<8).map { both[$0] }, [0.5, -0.5, 0, 0, 0, 0, 0, 0])
    }

    /// The engines a stream's change touches: its own direction's only;
    /// both when the session's category changes (the microphone starts or
    /// stops recording) or nothing is wanted
    func testEngineChange() {
        typealias C = AudioBridge.EngineChange
        let s48 = AudioBridge.Stream(rate: 48000, channels: 2), s44 = AudioBridge.Stream(rate: 44100, channels: 2)
        let m48 = AudioBridge.Stream(rate: 48000, channels: 1)
        func change(_ running: (AudioBridge.Stream?, AudioBridge.Stream?), _ records: Bool,
                    _ want: (AudioBridge.Stream?, AudioBridge.Stream?), _ wantRecords: Bool) -> C {
            AudioBridge.engineChange(running: running, records: records, want: want, wantRecords: wantRecords)
        }
        // the guest's sounds start and stop the speaker while the microphone records: it runs on
        XCTAssertEqual(change((nil, m48), true, (s48, m48), true), C(startSpeaker: true))
        XCTAssertEqual(change((s48, m48), true, (nil, m48), true), C(stopSpeaker: true))
        XCTAssertEqual(change((s48, m48), true, (s44, m48), true), C(stopSpeaker: true, startSpeaker: true))
        // the microphone stops or starts recording while the speaker plays: the category changes
        XCTAssertEqual(change((s48, m48), true, (s48, nil), false), C(stopSpeaker: true, stopMic: true, startSpeaker: true))
        XCTAssertEqual(change((s48, nil), false, (s48, m48), true), C(stopSpeaker: true, startSpeaker: true, startMic: true))
        // a synthetic microphone records nothing: neither direction touches the other
        XCTAssertEqual(change((s48, nil), false, (s48, m48), false), C(startMic: true))
        XCTAssertEqual(change((s48, m48), false, (nil, m48), false), C(stopSpeaker: true))
        // the same streams: nothing; nothing wanted: everything stops
        XCTAssertEqual(change((s48, m48), true, (s48, m48), true), C())
        XCTAssertEqual(change((s48, m48), true, (nil, nil), false), C(stopSpeaker: true, stopMic: true))
        XCTAssertEqual(change((nil, nil), false, (nil, nil), false), C())
    }

    /// The guest's sounds start and stop the speaker three times while the
    /// microphone takes: the speaker's engine starts each time, the
    /// microphone's (where it is the synthetic tone) once
    func testSpeakerChangesKeepTheMicrophone() {
        let box = GuestSinkBox()
        box.sink = RecordingSink()
        let audio = AudioBridge(output: box)
        audio.setTakes(speaker: true, microphone: true)
        audio.stream(.microphone, on: true, rate: 48000, channels: 1)
        for _ in 0..<3 {
            audio.stream(.speaker, on: true, rate: 48000, channels: 2)
            audio.settle()
            audio.stream(.speaker, on: false, rate: 0, channels: 0)
            audio.settle()
        }
        let c = audio.counts
        XCTAssertEqual(c.speakerStarts, 3)
        if audio.microphoneSynthetic {
            XCTAssertEqual(c.microphoneStarts, 1, "the microphone ran on")
        }
        audio.stopAllNow()
    }

    /// The Simulator's microphone: a tone, every channel the same, its
    /// phase carried from one block to the next
    func testTone() {
        var phase = 0.0
        var a = [Int16](repeating: 0, count: 48 * 2), b = [Int16](repeating: 0, count: 48 * 2)
        a.withUnsafeMutableBufferPointer {
            AudioBridge.tone(into: $0.baseAddress!, frames: 48, channels: 2, rate: 48000, hz: 1000, amplitude: 0.5,
                             phase: &phase)
        }
        b.withUnsafeMutableBufferPointer {
            AudioBridge.tone(into: $0.baseAddress!, frames: 48, channels: 2, rate: 48000, hz: 1000, amplitude: 0.5,
                             phase: &phase)
        }
        XCTAssertLessThanOrEqual(zip(a, b).map { abs(Int($0) - Int($1)) }.max() ?? 0, 1, "1 ms of 1 kHz: whole periods")
        XCTAssertEqual(a[0], 0)
        XCTAssertEqual(a[24], a[25], "both channels")
        XCTAssertEqual(a.map { abs(Int($0)) }.max() ?? 0, 16383, accuracy: 2)
    }

    /// The Simulator's microphone at real time by the host's clock: timer
    /// fires that came late or coalesced under load still write every
    /// frame due, in buffers of at most 20 ms, the tone continuous; a gap
    /// past 100 ms writes the last 100 ms of it
    func testSyntheticMicrophoneKeepsRealTime() {
        let ms: UInt64 = 1_000_000
        let start: UInt64 = 5_000 * ms
        let mic = SyntheticMicrophone(rate: 48000, channels: 2, startNs: start)
        var got: [Int16] = []
        var sizes: [Int] = []
        func tick(_ at: UInt64) -> Int {
            mic.tick(nowNs: start + at * ms) { pcm, n in
                got.append(contentsOf: UnsafeBufferPointer(start: pcm, count: n * 2))
                sizes.append(n)
                return n
            }
        }
        XCTAssertEqual(tick(0), 0, "nothing due at the start")
        XCTAssertEqual(tick(20), 960)
        // three fires coalesced into one at 80 ms
        XCTAssertEqual(tick(80), 2880, "every frame due since the last")
        XCTAssertEqual(tick(80), 0)
        XCTAssertEqual(tick(100), 960)
        XCTAssertEqual(got.count / 2, 4800, "100 ms of frames at 100 ms")
        XCTAssertLessThanOrEqual(sizes.max() ?? 0, 960, "buffers of at most 20 ms")
        // the tone continuous across the buffers (300 Hz at 0.1 of full scale: a step of at most 129)
        let left = stride(from: 0, to: got.count, by: 2).map { Int(got[$0]) }
        XCTAssertLessThanOrEqual(zip(left, left.dropFirst()).map { abs($1 - $0) }.max() ?? 0, 130)
        XCTAssertEqual(left.map(abs).max() ?? 0, 3276, accuracy: 2)
        // a stall of 1 s: the last 100 ms of it, the rest dropped
        XCTAssertEqual(tick(1100), 4800)
        XCTAssertEqual(mic.dropped, 43200)
        XCTAssertEqual(tick(1120), 960, "real time again after it")
    }

    // ---- the decision before a boot ----

    private let undecided = GuestPermissionSnapshot(camera: .undecided, microphone: .undecided, location: .undecided,
                                                    motion: .undecided)
    private let granted = GuestPermissionSnapshot(camera: .granted, microphone: .granted, location: .granted,
                                                  motion: .granted)
    /// An iPhone's: two cameras; accelerometer, gyroscope, magnetometer and
    /// barometer, which needs Motion & Fitness
    private let iphone = GuestHostCapabilities(cameras: [realBack, realFront], sensors: 0b1000_0111,
                                               pressureNeedsPermission: true)

    func testDecisionAsksOnlyWhatIsOnAndUndecided() {
        let all = GuestPeripheralSwitches()
        XCTAssertEqual(GuestPeripheralDecision.requests(all, undecided, iphone),
                       [.camera, .microphone, .location, .motion])
        XCTAssertEqual(GuestPeripheralDecision.requests(all, granted, iphone), [])
        var off = GuestPeripheralSwitches()
        off.camera = false
        off.microphone = false
        off.location = false
        XCTAssertEqual(GuestPeripheralDecision.requests(off, undecided, iphone), [.motion],
                       "the barometer's Motion & Fitness: Motion is on")
        var still = off
        still.motion = false
        XCTAssertEqual(GuestPeripheralDecision.requests(still, undecided, iphone), [],
                       "Motion off: no Motion & Fitness prompt")
        var silent = GuestPeripheralSwitches()
        silent.speaker = false
        silent.vibration = false
        XCTAssertEqual(GuestPeripheralDecision.requests(silent, undecided, iphone),
                       [.camera, .microphone, .location, .motion], "the speaker and the vibration need no permission")
        var motionDenied = undecided
        motionDenied.motion = .denied
        XCTAssertEqual(GuestPeripheralDecision.requests(off, motionDenied, iphone), [])
        var noBarometer = iphone
        noBarometer.sensors &= ~GuestSensor.pressure.bit
        XCTAssertEqual(GuestPeripheralDecision.requests(off, undecided, noBarometer), [])
        // the Simulator: a synthetic camera and microphone need no permission
        var simulator = GuestHostCapabilities(cameras: [synthetic], sensors: GuestSensor.acceleration.bit)
        simulator.microphoneSynthetic = true
        XCTAssertEqual(GuestPeripheralDecision.requests(all, undecided, simulator), [.location])
        var denied = undecided
        denied.location = .denied
        XCTAssertEqual(GuestPeripheralDecision.requests(all, denied, simulator), [], "a denial is not asked again")
    }

    func testDecisionPlans() {
        let all = GuestPeripheralSwitches()
        let full = GuestPeripheralDecision.plan(all, granted, iphone)
        XCTAssertEqual(full.cameras, [realBack, realFront])
        XCTAssertTrue(full.microphone && full.speaker && full.location && full.network && full.vibration)
        XCTAssertEqual(full.audioBits, 3)
        XCTAssertEqual(full.sensors, 0b1000_0111)
        XCTAssertTrue(full.notes.isEmpty)

        // denied: no host camera (the guest's own test camera stays), silence, no fix, no barometer
        let denied = GuestPermissionSnapshot(camera: .denied, microphone: .denied, location: .denied, motion: .denied)
        let none = GuestPeripheralDecision.plan(all, denied, iphone)
        XCTAssertEqual(none.cameras, [])
        XCTAssertFalse(none.microphone)
        XCTAssertFalse(none.location)
        XCTAssertTrue(none.speaker)
        XCTAssertEqual(none.audioBits, 1)
        XCTAssertEqual(none.sensors, 0b0000_0111, "no barometer without Motion & Fitness")
        XCTAssertEqual(none.notes.count, 4)
        XCTAssertTrue(none.notes.contains { $0.hasPrefix("barometer: not allowed") })
        // unanswered counts as not allowed for this start
        let unanswered = GuestPeripheralDecision.plan(all, undecided, iphone)
        XCTAssertEqual(unanswered.cameras, [])
        XCTAssertEqual(unanswered.sensors, 0b0000_0111)
        // only the barometer depends on it
        var noMotion = granted
        noMotion.motion = .denied
        let rest = GuestPeripheralDecision.plan(all, noMotion, iphone)
        XCTAssertEqual(rest.sensors, 0b0000_0111)
        XCTAssertEqual(rest.cameras, [realBack, realFront])
        XCTAssertEqual(rest.notes, ["barometer: not allowed (Settings > Privacy > Motion & Fitness)"])

        // the switches off: nothing, however allowed
        var off = GuestPeripheralSwitches()
        off.camera = false
        off.microphone = false
        off.location = false
        off.network = false
        let quiet = GuestPeripheralDecision.plan(off, granted, iphone)
        XCTAssertEqual(quiet.cameras, [])
        XCTAssertFalse(quiet.microphone || quiet.location || quiet.network)
        XCTAssertTrue(quiet.notes.isEmpty)
        XCTAssertEqual(quiet.sensors, 0b1000_0111, "Motion on: the sensors")
        XCTAssertTrue(quiet.speaker && quiet.vibration)
        XCTAssertEqual(quiet.audioBits, 1)
        // Speaker, Motion and Vibration off too: paced silence, the sensors
        // at rest (no barometer note however Motion & Fitness answered), no
        // vibration played
        off.speaker = false
        off.motion = false
        off.vibration = false
        for permissions in [granted, denied, undecided] {
            let nothing = GuestPeripheralDecision.plan(off, permissions, iphone)
            XCTAssertEqual(nothing.sensors, 0)
            XCTAssertFalse(nothing.speaker || nothing.vibration)
            XCTAssertEqual(nothing.audioBits, 0)
            XCTAssertTrue(nothing.notes.isEmpty, "\(nothing.notes)")
            XCTAssertEqual(nothing.summary,
                           "no host camera, no microphone, no speaker, no location, sensors at rest, no network, no vibration, "
                           + "virtual SIM")
        }
        // each alone
        var speakerOff = GuestPeripheralSwitches()
        speakerOff.speaker = false
        let mute = GuestPeripheralDecision.plan(speakerOff, granted, iphone)
        XCTAssertFalse(mute.speaker)
        XCTAssertEqual(mute.audioBits, 2, "the microphone without the speaker")
        XCTAssertEqual(mute.sensors, 0b1000_0111)
        var motionOff = GuestPeripheralSwitches()
        motionOff.motion = false
        let atRest = GuestPeripheralDecision.plan(motionOff, noMotion, iphone)
        XCTAssertEqual(atRest.sensors, 0)
        XCTAssertTrue(atRest.notes.isEmpty, "Motion off: no barometer note")
        XCTAssertTrue(atRest.speaker && atRest.vibration && atRest.cameras.count == 2)
        var vibrationOff = GuestPeripheralSwitches()
        vibrationOff.vibration = false
        let unfelt = GuestPeripheralDecision.plan(vibrationOff, granted, iphone)
        XCTAssertFalse(unfelt.vibration)
        XCTAssertEqual(unfelt.audioBits, 3)
        XCTAssertEqual(unfelt.sensors, 0b1000_0111)

        // the Simulator: the synthetic camera and microphone without permissions
        var simulator = GuestHostCapabilities(cameras: [synthetic], sensors: GuestSensor.acceleration.bit)
        simulator.microphoneSynthetic = true
        let sim = GuestPeripheralDecision.plan(all, undecided, simulator)
        XCTAssertEqual(sim.cameras, [synthetic])
        XCTAssertTrue(sim.microphone)
        XCTAssertFalse(sim.location)
        XCTAssertEqual(sim.summary,
                       "camera synthetic, microphone, speaker, no location, 1 sensors, network, vibration, virtual SIM")
        XCTAssertTrue(sim.cellular)
        // the virtual SIM off: none, whatever iOS allows
        var noSim = GuestPeripheralSwitches()
        noSim.cellular = false
        for permissions in [granted, undecided] {
            let plain = GuestPeripheralDecision.plan(noSim, permissions, iphone)
            XCTAssertFalse(plain.cellular)
            XCTAssertTrue(plain.network && plain.speaker)
            XCTAssertTrue(plain.summary.hasSuffix("no SIM"), plain.summary)
        }
    }

    func testFingerprintFinger() {
        XCTAssertEqual(GuestPeripheralDecision.fingerprint(biometrics: false, passed: false, cancelled: false), 1)
        XCTAssertEqual(GuestPeripheralDecision.fingerprint(biometrics: true, passed: true, cancelled: false), 1)
        XCTAssertEqual(GuestPeripheralDecision.fingerprint(biometrics: true, passed: false, cancelled: false), 2)
        XCTAssertNil(GuestPeripheralDecision.fingerprint(biometrics: true, passed: false, cancelled: true))
    }

    /// The fingerprint button's check: the owner's finger at once only
    /// where neither Face ID nor Touch ID is set up; a lockout asks for the
    /// passcode, a refusal in iOS Settings touches nothing
    func testFingerprintButtonCheck() {
        XCTAssertEqual(GuestPeripheralDecision.fingerprintCheck(.available), .biometrics)
        XCTAssertEqual(GuestPeripheralDecision.fingerprintCheck(.lockedOut), .passcode)
        XCTAssertEqual(GuestPeripheralDecision.fingerprintCheck(.denied), .refused)
        XCTAssertEqual(GuestPeripheralDecision.fingerprintCheck(.notEnrolled), .atOnce)
        XCTAssertEqual(GuestPeripheralDecision.fingerprintCheck(.none), .atOnce)
    }

    // ---- van_vm_host ----

    /// The struct a plan makes, and its callbacks reaching the bridges;
    /// stopAll() leaves nothing on
    func testHostStructAndCallbacks() throws {
        let bridges = GuestBridges()
        var plan = GuestPeripheralPlan()
        plan.sensors = GuestSensor.acceleration.bit | GuestSensor.pressure.bit
        plan.cameras = [realBack, synthetic, realFront]
        plan.location = true
        plan.microphone = false
        plan.network = true
        bridges.begin(plan)
        let host = bridges.makeHost(plan)
        XCTAssertEqual(host.size, UInt64(MemoryLayout<van_vm_host>.size))
        XCTAssertEqual(host.version, VAN_VM_HOST_VERSION)
        XCTAssertEqual(host.sensors, plan.sensors)
        XCTAssertEqual(host.location, 1)
        XCTAssertEqual(host.audio, 1, "the speaker only")
        XCTAssertEqual(host.network, 1)
        XCTAssertEqual(host.cellular, 0, "the plan has no virtual SIM")
        XCTAssertEqual(host.camera_count, 2, "at most VAN_VM_MAX_CAMERAS")
        XCTAssertEqual(host.opaque, Unmanaged.passUnretained(bridges).toOpaque())
        var h = host
        let cams = withUnsafePointer(to: &h.cameras) {
            $0.withMemoryRebound(to: van_vm_camera.self, capacity: 2) { Array(UnsafeBufferPointer(start: $0, count: 2)) }
        }
        XCTAssertEqual(cams.map(\.facing), [0, 0])
        XCTAssertEqual(cams.map(\.orientation_deg), [90, 90])
        var sizes = cams[0].sizes
        let listed = withUnsafePointer(to: &sizes) {
            $0.withMemoryRebound(to: van_vm_camera_size.self, capacity: 16) {
                Array(UnsafeBufferPointer(start: $0, count: 16))
            }
        }
        XCTAssertEqual(listed.prefix(4).map { [$0.width, $0.height] }, [[1280, 720], [640, 480], [320, 240], [0, 0]])
        XCTAssertNotNil(host.sensor_enable)
        XCTAssertNotNil(host.camera_stop)

        let sensorEnable = try XCTUnwrap(host.sensor_enable)
        let locationEnable = try XCTUnwrap(host.location_enable)
        let audioStream = try XCTUnwrap(host.audio_stream)
        sensorEnable(host.opaque, 0, 1, 5)
        if bridges.motion.offered & GuestSensor.acceleration.bit != 0 {
            XCTAssertEqual(bridges.motion.enabled[.acceleration], MotionBridge.minimumPeriodMs, "at least 10 ms")
        } else {
            XCTAssertEqual(bridges.motion.enabled, [:], "a sensor this host does not feed")
        }
        // a sensor the plan does not offer (here: the gyroscope) is never fed
        sensorEnable(host.opaque, GuestSensor.gyroscope.rawValue, 1, 20)
        XCTAssertNil(bridges.motion.enabled[.gyroscope], "not in this start's plan")
        locationEnable(host.opaque, 1)
        XCTAssertTrue(bridges.location.isEnabled)
        audioStream(host.opaque, 0, 1, 48000, 2)
        audioStream(host.opaque, 1, 1, 16000, 1)
        XCTAssertEqual(bridges.audio.streams.speaker, AudioBridge.Stream(rate: 48000, channels: 2))
        XCTAssertNil(bridges.audio.streams.microphone, "the plan takes no microphone")
        audioStream(host.opaque, 0, 0, 0, 0)
        XCTAssertNil(bridges.audio.streams.speaker)
        locationEnable(host.opaque, 0)
        XCTAssertFalse(bridges.location.isEnabled)

        audioStream(host.opaque, 0, 1, 44100, 1)
        locationEnable(host.opaque, 1)
        bridges.stopAll()
        XCTAssertFalse(bridges.location.isEnabled)
        XCTAssertNil(bridges.audio.streams.speaker)
        XCTAssertEqual(bridges.motion.enabled, [:])
        XCTAssertNil(bridges.camera.state.active)
    }

    /// The start's keyboard: van_vm_host version 4's keyboard (at the
    /// runtime's version), van/vm.h's values, the runtime's default (never chosen,
    /// the guest's setting left alone) without a choice, which the app never
    /// gives (its default is the Android keyboard: AppModel.keyboard(for:))
    func testHostKeyboard() throws {
        let bridges = GuestBridges()
        let plan = GuestPeripheralPlan()
        XCTAssertEqual(bridges.makeHost(plan).version, VAN_VM_HOST_VERSION)
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 4, "keyboard is version 4's")
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 6, "cellular is version 6's")
        var sim = plan
        sim.cellular = true
        XCTAssertEqual(bridges.makeHost(sim).cellular, 1, "the virtual SIM")
        XCTAssertEqual(bridges.makeHost(plan).cellular, 0)
        XCTAssertEqual(bridges.makeHost(plan).keyboard, VAN_VM_KEYBOARD_DEFAULT.rawValue)
        XCTAssertEqual(bridges.makeHost(plan, keyboard: nil).keyboard, VAN_VM_KEYBOARD_DEFAULT.rawValue)
        XCTAssertEqual(bridges.makeHost(plan, keyboard: .ios).keyboard, VAN_VM_KEYBOARD_HOST.rawValue)
        XCTAssertEqual(bridges.makeHost(plan, keyboard: .android).keyboard, VAN_VM_KEYBOARD_GUEST.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.ios.vmValue, VAN_VM_KEYBOARD_HOST.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.android.vmValue, VAN_VM_KEYBOARD_GUEST.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.vmValue(nil), VAN_VM_KEYBOARD_DEFAULT.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.allCases, [.ios, .android], "the pickers' order")
        // Android 13 to 15 show their own keyboard beside a hardware keyboard
        // (their images' default, which the runtime keeps): a note there only
        for api in [28, 32, 36, 37] {
            XCTAssertFalse(GuestKeyboardChoice.imageShowsAndroidKeyboard(apiMajor: api), "API \(api)")
            XCTAssertNil(GuestKeyboardChoice.levelNote(apiMajor: api, android: "x"), "API \(api)")
        }
        let note = try XCTUnwrap(GuestKeyboardChoice.levelNote(apiMajor: 34, android: "14"))
        XCTAssertEqual(String(localized: note), "On Android 14, Android's own keyboard also shows with the iOS "
                       + "keyboard: this Android turns it on beside a hardware keyboard, and the app leaves "
                       + "Android's setting as it is.")
        XCTAssertNotNil(GuestKeyboardChoice.levelNote(apiMajor: 33, android: "13"))
        XCTAssertNotNil(GuestKeyboardChoice.levelNote(apiMajor: 35, android: "15"))
    }

    /// The switches' offs in the van_vm_host: no speaker in `audio`, no
    /// sensors, `vibrate` still there (the runtime sets the guest's
    /// vibrate_input_devices with it) and the haptics dropping what it
    /// brings; the next start with the vibration plays again
    @MainActor
    func testSwitchedOffHost() throws {
        var off = GuestPeripheralSwitches()
        off.speaker = false
        off.motion = false
        off.vibration = false
        let plan = GuestPeripheralDecision.plan(off, granted, iphone)
        let bridges = GuestBridges()
        bridges.begin(plan)
        let host = bridges.makeHost(plan)
        XCTAssertEqual(host.audio, 2, "the microphone alone")
        XCTAssertEqual(host.sensors, 0)
        XCTAssertNotNil(host.vibrate, "vibrate offered: the runtime still sets vibrate_input_devices")
        let sensorEnable = try XCTUnwrap(host.sensor_enable)
        sensorEnable(host.opaque, GuestSensor.acceleration.rawValue, 1, 20)
        XCTAssertEqual(bridges.motion.enabled, [:], "no sensor fed")
        let audioStream = try XCTUnwrap(host.audio_stream)
        audioStream(host.opaque, 0, 1, 48000, 2)
        XCTAssertNil(bridges.audio.streams.speaker, "no speaker: the guest plays to paced silence")
        let haptics = bridges.haptics
        let lines = LineLog()
        haptics.onLog = { lines.lines.append($0) }
        haptics.begin(playing: plan.vibration)
        haptics.handle(durationMs: 300, amplitude: 200)
        XCTAssertEqual(haptics.counts.played, 0)
        XCTAssertEqual(haptics.counts.dropped, 1)
        XCTAssertEqual(haptics.bridge.counts.vibrations, 0)
        XCTAssertEqual(lines.lines, ["vibration 1: 300 ms at amplitude 200, continuous, dropped (switched off)"])
        haptics.end()
        XCTAssertEqual(haptics.bridge.counts.stops, 0, "nothing played, nothing stopped")
        haptics.begin(playing: true)
        haptics.handle(durationMs: 300, amplitude: 200)
        XCTAssertEqual(haptics.counts.played, 1)
        XCTAssertEqual(haptics.bridge.counts.vibrations, 1)
        haptics.end()
        bridges.stopAll()
    }

    // ---- battery, location, haptics ----

    func testBatteryState() {
        XCTAssertEqual(BatteryBridge.state(level: 0.42, charging: true, full: false, external: true),
                       GuestBattery(percent: 42, charging: true, external: true))
        XCTAssertEqual(BatteryBridge.state(level: 1, charging: false, full: true, external: true),
                       GuestBattery(percent: 100, charging: false, external: true))
        XCTAssertEqual(BatteryBridge.state(level: 0.154, charging: false, full: false, external: false),
                       GuestBattery(percent: 15, charging: false, external: false))
        XCTAssertEqual(BatteryBridge.state(level: -1, charging: false, full: false, external: false), .unknown)
        XCTAssertEqual(BatteryBridge.state(level: nil, charging: true, full: false, external: true), .unknown)
        XCTAssertEqual(GuestBattery.unknown.percent, -1)
    }

    /// The battery pushed at its start (kept by the runtime for every run)
    @MainActor
    func testBatteryPushedAtStart() {
        let bridges = GuestBridges()
        let sink = RecordingSink()
        bridges.sink = sink
        bridges.battery.start()
        XCTAssertEqual(sink.batteries.last, bridges.battery.current)
    }

#if os(macOS)
    /// The power sources' notification ends with its bridge: a change of
    /// the Mac's power after a session's bridges went never reaches them
    @MainActor
    func testBatterySourceEndsWithItsBridge() throws {
        var bridges: GuestBridges? = GuestBridges()
        bridges?.battery.start()
        guard let source = bridges?.battery.source else {
            throw XCTSkip("no power sources' notification on this Mac")
        }
        XCTAssertTrue(CFRunLoopSourceIsValid(source))
        bridges = nil
        XCTAssertFalse(CFRunLoopSourceIsValid(source), "the source still calls a freed bridge")
    }
#endif

    func testLocationFix() {
        let l = CLLocation(coordinate: CLLocationCoordinate2D(latitude: 51.477928, longitude: -0.001545), altitude: 46,
                           horizontalAccuracy: 5, verticalAccuracy: 3, course: 90, speed: 1.5, timestamp: Date())
        XCTAssertEqual(LocationBridge.fix(l), GuestLocationFix(latitude: 51.477928, longitude: -0.001545, altitude: 46,
                                                              speed: 1.5, bearing: 90, horizontalAccuracy: 5))
        let unknown = CLLocation(coordinate: CLLocationCoordinate2D(latitude: 1, longitude: 2), altitude: 0,
                                 horizontalAccuracy: -1, verticalAccuracy: -1, course: -1, speed: -1, timestamp: Date())
        XCTAssertEqual(LocationBridge.fix(unknown), GuestLocationFix(latitude: 1, longitude: 2))
        XCTAssertTrue(LocationBridge.fix(unknown).altitude.isNaN)
    }

    func testHapticsPulse() {
        XCTAssertNil(HapticsBridge.pulse(durationMs: 0, amplitude: 255), "0 ms stops")
        XCTAssertNil(HapticsBridge.pulse(durationMs: 300, amplitude: 0), "amplitude 0 stops")
        XCTAssertNil(HapticsBridge.pulse(durationMs: 12, amplitude: 0), "amplitude 0 stops a short one too")
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 300, amplitude: 255),
                       HapticsBridge.Pulse(kind: .continuous, duration: 0.3, intensity: 1))
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 60000, amplitude: 51),
                       HapticsBridge.Pulse(kind: .continuous, duration: 30, intensity: 0.2))
        XCTAssertEqual(HapticsBridge.pulse(durationMs: UInt32.max, amplitude: 255),
                       HapticsBridge.Pulse(kind: .continuous, duration: 30, intensity: 1), "until stopped: 30 s")
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 10, amplitude: 4000)?.intensity, 1)
        // shorter than 30 ms: a transient (LatinIME's key press is 12 ms
        // at full amplitude), its intensity the amplitude's as well
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 12, amplitude: 255),
                       HapticsBridge.Pulse(kind: .transient, duration: 0.012, intensity: 1))
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 1, amplitude: 51),
                       HapticsBridge.Pulse(kind: .transient, duration: 0.001, intensity: 0.2))
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 29, amplitude: 128)?.kind, .transient)
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 30, amplitude: 128)?.kind, .continuous, "30 ms: continuous")
        XCTAssertEqual(HapticsBridge.transientBelowMs, 30)
        XCTAssertTrue((0...1).contains(HapticsBridge.transientSharpness))
        XCTAssertTrue((0...1).contains(HapticsBridge.continuousSharpness))
        // on this host (no haptics hardware): counted, nothing fails
        let h = HapticsBridge()
        XCTAssertEqual(h.vibrate(durationMs: 100, amplitude: 128), .played(.continuous))
        XCTAssertEqual(h.vibrate(durationMs: 12, amplitude: 255), .played(.transient))
        h.stop()
        XCTAssertEqual(h.vibrate(durationMs: 0, amplitude: 0), .stopped)
        let c = h.counts
        XCTAssertEqual(c.vibrations, 2)
        XCTAssertEqual(c.transients, 1)
        XCTAssertEqual(c.stops, 2)
        XCTAssertEqual(c.skipped, 0)
        XCTAssertTrue(h.status.hasSuffix("vibrations=2 transient=1 continuous=1 skipped=0"), h.status)
    }

    /// The transients' rate limit: one that arrives within 15 ms of the
    /// last played transient's start is dropped, a dropped one moves
    /// nothing, a continuous vibration always plays and moves nothing
    func testHapticsTransientGate() {
        XCTAssertEqual(HapticsBridge.transientSpacingNs, 15_000_000)
        let ms: UInt64 = 1_000_000
        let t0: UInt64 = 10_000 * ms
        var gate = HapticsBridge.TransientGate()
        XCTAssertNil(gate.lastStart)
        XCTAssertTrue(gate.admit(.transient, at: t0), "the first")
        XCTAssertFalse(gate.admit(.transient, at: t0), "at the same time")
        XCTAssertFalse(gate.admit(.transient, at: t0 + 10 * ms), "10 ms on")
        XCTAssertTrue(gate.admit(.continuous, at: t0 + 11 * ms), "a continuous one within it plays")
        XCTAssertEqual(gate.lastStart, t0, "and moves nothing")
        XCTAssertFalse(gate.admit(.transient, at: t0 + 15 * ms - 1), "just under 15 ms on")
        XCTAssertEqual(gate.lastStart, t0, "a dropped one moves nothing")
        XCTAssertTrue(gate.admit(.transient, at: t0 + 15 * ms), "15 ms on")
        XCTAssertEqual(gate.lastStart, t0 + 15 * ms)
        XCTAssertTrue(gate.admit(.transient, at: t0 + 115 * ms), "a key press 100 ms later")
        // a burst every 5 ms for 100 ms: one in each 15 ms (at 0, 15, ...)
        var burst = HapticsBridge.TransientGate()
        let played = (0..<20).filter { burst.admit(.transient, at: t0 + UInt64($0) * 5 * ms) }
        XCTAssertEqual(played, [0, 3, 6, 9, 12, 15, 18])
        // a clock that went back (never: monotonic) does not lock it
        var back = HapticsBridge.TransientGate()
        XCTAssertTrue(back.admit(.transient, at: t0))
        XCTAssertTrue(back.admit(.transient, at: t0 - ms))
    }

    /// The bridge's own rate limit by the arrival of its calls (a test
    /// clock): a fast typist's key presses do not queue; what it skips is
    /// counted, and a continuous vibration plays within the 15 ms
    func testHapticsTransientsRateLimited() {
        let clock = TestClock()
        let h = HapticsBridge(now: { clock.now })
        XCTAssertEqual(h.vibrate(durationMs: 12, amplitude: 255), .played(.transient))
        clock.advance(ms: 5)
        XCTAssertEqual(h.vibrate(durationMs: 12, amplitude: 255), .skipped)
        XCTAssertEqual(h.vibrate(durationMs: 300, amplitude: 200), .played(.continuous))
        clock.advance(ms: 5)
        XCTAssertEqual(h.vibrate(durationMs: 0, amplitude: 0), .stopped)
        XCTAssertEqual(h.vibrate(durationMs: 20, amplitude: 100), .skipped, "10 ms after the transient")
        clock.advance(ms: 5)
        XCTAssertEqual(h.vibrate(durationMs: 12, amplitude: 255), .played(.transient), "15 ms after it")
        for _ in 0..<100 { XCTAssertEqual(h.vibrate(durationMs: 12, amplitude: 255), .skipped) }
        clock.advance(ms: 100)
        XCTAssertEqual(h.vibrate(durationMs: 12, amplitude: 255), .played(.transient))
        let c = h.counts
        XCTAssertEqual(c.vibrations, 4)
        XCTAssertEqual(c.transients, 3)
        XCTAssertEqual(c.skipped, 102)
        XCTAssertEqual(c.stops, 1)
    }

    /// The guest's vibrations through van_vm_host.vibrate (the runtime's
    /// thread) to the haptics on the main queue, only while the runs are
    /// open and in the foreground; the runs' end and the background stop a
    /// vibration that may still play (balanced), and nothing plays after
    @MainActor
    func testHapticsFromTheGuestBalanced() throws {
        let bridges = GuestBridges()
        let haptics = bridges.haptics
        let plays = PlayLog()
        haptics.onPlay = { plays.counts.append($0) }
        let host = bridges.makeHost(GuestPeripheralPlan())
        XCTAssertEqual(host.version, VAN_VM_HOST_VERSION)
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 2, "vibrate is version 2's")
        let vibrate = try XCTUnwrap(host.vibrate, "every plan offers vibrate")
        let opaque = UInt(bitPattern: host.opaque)
        // a call on another thread, then the main queue drained up to it
        func guestCall(_ ms: UInt32, _ amplitude: UInt32) {
            let called = DispatchSemaphore(value: 0)
            Thread.detachNewThread {
                vibrate(UnsafeMutableRawPointer(bitPattern: opaque), ms, amplitude)
                called.signal()
            }
            XCTAssertEqual(called.wait(timeout: .now() + 5), .success)
            let drained = expectation(description: "the main queue")
            DispatchQueue.main.async { drained.fulfill() }
            wait(for: [drained], timeout: 5)
        }
        // before the runs: dropped, nothing reaches the bridge
        guestCall(300, 200)
        XCTAssertEqual(haptics.counts.played, 0)
        XCTAssertEqual(haptics.counts.dropped, 1)
        XCTAssertEqual(haptics.bridge.counts.vibrations, 0)

        haptics.begin()
        XCTAssertEqual(haptics.counts.dropped, 0, "counted from the start")
        guestCall(300, 200)
        guestCall(0, 0)  // the guest's stop before its end
        XCTAssertEqual(haptics.counts.played, 1)
        XCTAssertEqual(haptics.bridge.counts.vibrations, 1)
        XCTAssertEqual(haptics.bridge.counts.stops, 1)
        guestCall(0, 0)  // nothing plays: no second stop
        XCTAssertEqual(haptics.bridge.counts.stops, 1)
        // UINT32_MAX: until the next call (the bridge plays at most 30 s)
        guestCall(UInt32.max, 255)
        XCTAssertEqual(plays.counts, [1, 2])
        // the runs end with it playing: stopped once, later calls drop
        haptics.end()
        XCTAssertEqual(haptics.bridge.counts.vibrations, 2)
        XCTAssertEqual(haptics.bridge.counts.stops, 2)
        haptics.end()
        XCTAssertEqual(haptics.bridge.counts.stops, 2, "balanced: one stop per vibration that played")
        guestCall(300, 200)
        XCTAssertEqual(haptics.counts.dropped, 1)
        XCTAssertEqual(haptics.bridge.counts.vibrations, 2)

        // the background stops what plays; none plays there
        haptics.begin()
        guestCall(500, 100)
        haptics.setForeground(false)
        XCTAssertEqual(haptics.bridge.counts.stops, 3)
        guestCall(500, 100)
        XCTAssertEqual(haptics.counts.played, 1)
        XCTAssertEqual(haptics.counts.dropped, 1)
        haptics.setForeground(true)
        guestCall(500, 100)
        XCTAssertEqual(haptics.counts.played, 2)
        haptics.end()
        XCTAssertEqual(haptics.bridge.counts.vibrations, 4)
        XCTAssertEqual(haptics.bridge.counts.stops, 4)
        XCTAssertTrue(haptics.status.contains("played=2 dropped=1"), haptics.status)
    }

    /// Telecom's ring as the runtime passes it on (runtime/README.md, Host
    /// bridges: vibration): a 1000 ms play at 255 every 2 s, the off
    /// step no call, and at the ring's stop the runtime's vibrate(0, 0) of
    /// the play in progress and nothing after. Each call keeps its order
    /// from the runtime's thread through the main queue to the bridge's
    /// queue (a stop right behind its play stops it, not the other way
    /// round); a stop after a play's end changes nothing that plays; the
    /// background drops the plays and stops what plays once
    @MainActor
    func testHapticsRingPatternInOrder() throws {
        let bridges = GuestBridges()
        let haptics = bridges.haptics
        let host = bridges.makeHost(GuestPeripheralPlan())
        let vibrate = try XCTUnwrap(host.vibrate)
        let opaque = UInt(bitPattern: host.opaque)
        // calls on one thread of the runtime's, back to back, then the main
        // queue and the bridge's queue drained up to them
        func guestCalls(_ calls: [(UInt32, UInt32)]) {
            let called = DispatchSemaphore(value: 0)
            Thread.detachNewThread {
                for (ms, amplitude) in calls { vibrate(UnsafeMutableRawPointer(bitPattern: opaque), ms, amplitude) }
                called.signal()
            }
            XCTAssertEqual(called.wait(timeout: .now() + 5), .success)
            let drained = expectation(description: "the main queue")
            DispatchQueue.main.async { drained.fulfill() }
            wait(for: [drained], timeout: 5)
        }
        haptics.begin()
        // three periods of the ring: three continuous plays of 1 s at
        // intensity 1, no stop (each ends by its length)
        for _ in 0..<3 { guestCalls([(1000, 255)]) }
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 1000, amplitude: 255),
                       HapticsBridge.Pulse(kind: .continuous, duration: 1, intensity: 1))
        XCTAssertEqual(haptics.counts.played, 3)
        XCTAssertEqual(haptics.bridge.counts.vibrations, 3)
        XCTAssertEqual(haptics.bridge.counts.stops, 0)
        // the ring stops mid-play: the play and the runtime's stop right
        // behind it, in that order: what plays stops, and nothing plays after
        guestCalls([(1000, 255), (0, 0)])
        XCTAssertEqual(haptics.bridge.counts.vibrations, 4)
        XCTAssertEqual(haptics.bridge.counts.stops, 1)
        haptics.setForeground(false)
        XCTAssertEqual(haptics.bridge.counts.stops, 1, "the stop came after the play: nothing played any more")
        haptics.setForeground(true)
        // a stop after the play's end (the guest's own at the end is no
        // call; a late one stops nothing new)
        guestCalls([(1000, 255)])
        guestCalls([(0, 0)])
        guestCalls([(0, 0)])
        XCTAssertEqual(haptics.bridge.counts.stops, 2, "one stop per vibration that played")
        // the background: the play in progress stopped once, the ring's
        // plays dropped there, the next one in the foreground plays
        guestCalls([(1000, 255)])
        haptics.setForeground(false)
        XCTAssertEqual(haptics.bridge.counts.stops, 3)
        guestCalls([(1000, 255), (1000, 255)])
        guestCalls([(0, 0)])
        XCTAssertEqual(haptics.bridge.counts.vibrations, 6)
        XCTAssertEqual(haptics.bridge.counts.stops, 3, "nothing played in the background")
        XCTAssertEqual(haptics.counts.dropped, 2)
        haptics.setForeground(true)
        guestCalls([(1000, 255)])
        XCTAssertEqual(haptics.bridge.counts.vibrations, 7)
        // the run's end stops it; later calls drop
        haptics.end()
        XCTAssertEqual(haptics.bridge.counts.stops, 4)
        guestCalls([(1000, 255)])
        XCTAssertEqual(haptics.bridge.counts.vibrations, 7)
        XCTAssertTrue(haptics.status.contains("continuous=7 skipped=0 played=7 dropped=3"), haptics.status)
    }

    /// The session log names a start's first vibrations with their length
    /// and amplitude (played, or dropped and why), then every 100th
    @MainActor
    func testHapticsLogTheFirstVibrations() throws {
        let clock = TestClock()
        let haptics = GuestHaptics(bridge: HapticsBridge(now: { clock.now }))
        let lines = LineLog()
        let plays = PlayLog()
        haptics.onLog = { lines.lines.append($0) }
        haptics.onPlay = { plays.counts.append($0) }
        haptics.handle(durationMs: 300, amplitude: 200)  // before the runs
        haptics.begin()
        haptics.handle(durationMs: 300, amplitude: 200)
        haptics.handle(durationMs: 0, amplitude: 0)  // a stop: no line
        haptics.handle(durationMs: UInt32.max, amplitude: 255)
        haptics.setForeground(false)
        haptics.handle(durationMs: 40, amplitude: 10)
        haptics.handle(durationMs: 12, amplitude: 255)
        haptics.setForeground(true)
        // key presses: a transient, one 5 ms after it dropped, one 15 ms
        // after the first played
        haptics.handle(durationMs: 12, amplitude: 255)
        clock.advance(ms: 5)
        haptics.handle(durationMs: 12, amplitude: 255)
        clock.advance(ms: 10)
        haptics.handle(durationMs: 12, amplitude: 255)
        XCTAssertEqual(lines.lines, [
            "vibration 1: 300 ms at amplitude 200, continuous, dropped (no run)",
            "vibration 1: 300 ms at amplitude 200, continuous, played",
            "vibration 2: until stopped at amplitude 255, continuous, played",
            "vibration 3: 40 ms at amplitude 10, continuous, dropped (in the background)",
            "vibration 4: 12 ms at amplitude 255, transient, dropped (in the background)",
            "vibration 5: 12 ms at amplitude 255, transient, played",
            "vibration 6: 12 ms at amplitude 255, transient, dropped (within 15 ms of the last)",
            "vibration 7: 12 ms at amplitude 255, transient, played",
        ])
        XCTAssertEqual(plays.counts, [1, 2, 3, 4], "the played ones only")
        XCTAssertEqual(haptics.counts.played, 4)
        XCTAssertEqual(haptics.counts.dropped, 3, "the background's and the skipped one")
        for _ in 8...250 {
            clock.advance(ms: 100)
            haptics.handle(durationMs: 20, amplitude: 100)
        }
        XCTAssertEqual(lines.lines.count, 8 + (GuestHaptics.loggedFirst - 7) + 2, "the first 10, then the 100th and 200th")
        XCTAssertEqual(lines.lines.last, "vibration 200: 20 ms at amplitude 100, transient, played")
        XCTAssertTrue(haptics.status.contains("transient=245 continuous=2 skipped=1 played=247 dropped=3"),
                      haptics.status)
        haptics.end()
        XCTAssertNil(GuestHaptics.logLine(11, durationMs: 1, amplitude: 1, kind: .transient, dropped: nil))
    }

    // ---- settings, waits ----

    /// The switches default to on, a stored file keeps what it says, the
    /// rest of a partial entry defaults (they are the device's settings:
    /// DeviceSettings.peripherals, DeviceSettingsTests for the older forms)
    func testPeripheralSwitchesInSettings() throws {
        let partial = try JSONDecoder().decode(GuestPeripheralSwitches.self, from: Data(#"{"camera": false}"#.utf8))
        XCTAssertFalse(partial.camera)
        XCTAssertTrue(partial.microphone && partial.location && partial.network)
        var s = AppSettings()
        XCTAssertEqual(s.peripherals(for: "x-r1"), GuestPeripheralSwitches())
        var off = GuestPeripheralSwitches()
        off.location = false
        s.devices["x-r1"] = DeviceSettings(peripherals: off)
        let data = try JSONEncoder().encode(s)
        let back = try JSONDecoder().decode(AppSettings.self, from: data)
        XCTAssertEqual(back.peripherals(for: "x-r1"), off)
        XCTAssertEqual(back.peripherals(for: "y-r2"), GuestPeripheralSwitches())
        // a broken entry: the switches default, the other settings stay
        let broken = try JSONDecoder().decode(AppSettings.self,
                                              from: Data(#"{"ramMiB": 4096, "peripherals": 3}"#.utf8))
        XCTAssertEqual(broken.ramMiB, 4096)
        XCTAssertEqual(broken.devices, [:])
    }

    /// The keyboard of an instance, its device's setting: none until chosen
    /// (the app's default then: AppModel.keyboard(for:)) and then written, a
    /// stored one kept beside the device's other settings, an unknown one
    /// dropped alone (that entry's other settings kept), kept where the old
    /// peripheral switches join the device, and the top-level `keyboards`
    /// of earlier builds (by instance) read into the devices that name
    /// none, never written again
    func testKeyboardInSettings() throws {
        var s = AppSettings()
        XCTAssertNil(s.keyboard(for: "x-r1"))
        s.devices["x-r1"] = DeviceSettings(vcpus: 2, keyboard: .android)
        s.devices["z-r3"] = DeviceSettings(keyboard: .ios)
        s.devices["w-r4"] = DeviceSettings(vcpus: 3)
        let data = try JSONEncoder().encode(s)
        let back = try JSONDecoder().decode(AppSettings.self, from: data)
        XCTAssertEqual(back, s)
        XCTAssertEqual(back.keyboard(for: "x-r1"), .android)
        XCTAssertEqual(back.device("x-r1").vcpus, 2)
        XCTAssertEqual(back.keyboard(for: "z-r3"), .ios, "the iOS keyboard chosen is kept")
        XCTAssertNil(back.keyboard(for: "w-r4"))
        XCTAssertNil(back.keyboard(for: "y-r2"))
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        let devices = try XCTUnwrap(json["devices"] as? [String: [String: Any]])
        XCTAssertEqual(devices["x-r1"]?["keyboard"] as? String, "android")
        XCTAssertNil(devices["w-r4"]?["keyboard"], "written only once chosen")
        let edited = try JSONDecoder().decode(AppSettings.self, from: Data(#"""
            {"ramMiB": 2048, "devices": {"x-r1": {"vcpus": 3, "keyboard": "android"},
             "y-r2": {"keyboard": "swype", "includeInBackup": true}, "z-r3": {"keyboard": 1}}}
            """#.utf8))
        XCTAssertEqual(edited.ramMiB, 2048)
        XCTAssertEqual(edited.device("x-r1"), DeviceSettings(vcpus: 3, keyboard: .android))
        XCTAssertEqual(edited.device("y-r2"), DeviceSettings(includeInBackup: true), "an unknown keyboard alone dropped")
        XCTAssertEqual(edited.device("z-r3"), DeviceSettings())
        let joined = try JSONDecoder().decode(AppSettings.self, from: Data(#"""
            {"peripherals": {"x-r1": {"camera": false}}, "devices": {"x-r1": {"keyboard": "android"}}}
            """#.utf8))
        var off = GuestPeripheralSwitches()
        off.camera = false
        XCTAssertEqual(joined.device("x-r1"), DeviceSettings(peripherals: off, keyboard: .android))
        XCTAssertNil(AppSettings().devices.values.first { $0.keyboard != nil }, "nothing stored by default")
        let earlier = try JSONDecoder().decode(AppSettings.self, from: Data(#"""
            {"ramMiB": 3072, "vmImage": "a-r1", "peripherals": {"a-r1": {"camera": false}},
             "devices": {"c-r3": {"vcpus": 2, "keyboard": "android"}, "e-r5": {"vcpus": 4}},
             "keyboards": {"a-r1": "android", "b-r2": "ios", "c-r3": "ios", "d-r4": "swype", "e-r5": "ios",
                           "f-r6": 7}}
            """#.utf8))
        XCTAssertEqual(earlier.device("a-r1"), DeviceSettings(ramMiB: 3072, peripherals: off, keyboard: .android),
                       "joined with the old switches")
        XCTAssertEqual(earlier.device("b-r2"), DeviceSettings(ramMiB: 3072, keyboard: .ios), "the iOS keyboard kept")
        XCTAssertEqual(earlier.device("c-r3"), DeviceSettings(vcpus: 2, keyboard: .android), "the device's own wins")
        XCTAssertEqual(earlier.device("e-r5"), DeviceSettings(vcpus: 4, keyboard: .ios))
        XCTAssertNil(earlier.devices["d-r4"], "an unknown keyboard dropped alone")
        XCTAssertNil(earlier.devices["f-r6"])
        let resaved = try XCTUnwrap(JSONSerialization.jsonObject(with: JSONEncoder().encode(earlier)) as? [String: Any])
        XCTAssertNil(resaved["keyboards"], "the old key is not written")
        let resavedDevices = try XCTUnwrap(resaved["devices"] as? [String: [String: Any]])
        XCTAssertEqual(resavedDevices["b-r2"]?["keyboard"] as? String, "ios")
    }

    /// -VANForgetKeyboards (Debug builds): every device's keyboard dropped
    /// at launch and from settings.json, the rest of the settings (the
    /// devices' other settings too) kept
    @MainActor
    func testForgetKeyboardsAtLaunch() throws {
        let name = "GuestBridgesTests-\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: name))
        defer { defaults.removePersistentDomain(forName: name) }
        XCTAssertFalse(LaunchOptions.fromArguments(defaults).forgetKeyboards)
        defaults.set(true, forKey: "VANForgetKeyboards")
        XCTAssertTrue(LaunchOptions.fromArguments(defaults).forgetKeyboards)

        let root = try Fixtures.scratch(self, "keyboards")
        let paths = AppPaths.rooted(at: root)
        try paths.create()
        var stored = AppSettings()
        stored.ramMiB = 3072
        stored.devices = ["x-r1": DeviceSettings(vcpus: 2, keyboard: .android), "z-r3": DeviceSettings(keyboard: .ios)]
        try stored.save(to: paths.settingsFile)
        let kept = AppModel(paths: paths, profilesDirectory: nil)
        XCTAssertEqual(kept.settings.keyboard(for: "x-r1"), .android, "kept without the argument")
        XCTAssertEqual(kept.settings.keyboard(for: "z-r3"), .ios)
        var options = LaunchOptions(dataRoot: root)
        options.forgetKeyboards = true
        let forgot = AppModel(paths: paths, profilesDirectory: nil, launchOptions: options)
        XCTAssertNil(forgot.settings.keyboard(for: "x-r1"), "never chosen")
        XCTAssertNil(forgot.settings.keyboard(for: "z-r3"))
        XCTAssertEqual(forgot.keyboard(for: "z-r3"), .android, "the app's default again")
        XCTAssertEqual(forgot.settings.device("x-r1"), DeviceSettings(vcpus: 2), "the device's other settings kept")
        XCTAssertEqual(forgot.settings.ramMiB, 3072)
        let saved = AppSettings.load(from: paths.settingsFile)
        XCTAssertEqual(saved, forgot.settings, "settings.json without them")
        XCTAssertNil(saved.keyboard(for: "x-r1"))
    }

    /// The time zone of the prepare is the device's (qemu.timezone)
    func testPrepareTimeZone() throws {
        let zone = try XCTUnwrap(TimeZone(identifier: "America/Los_Angeles"))
        XCTAssertEqual(AppSettings().prepareSettings(timeZone: zone).timezone, "America/Los_Angeles")
        XCTAssertEqual(AppSettings().prepareSettings().timezone, TimeZone.current.identifier)
    }

    func testAwaitBounded() async {
        let fast = await awaitBounded(seconds: 5) { 7 }
        XCTAssertEqual(fast, 7)
        let start = Date()
        let slow: Int? = await awaitBounded(seconds: 0.2) {
            try? await Task.sleep(nanoseconds: 3_000_000_000)
            return 1
        }
        XCTAssertNil(slow)
        XCTAssertLessThan(Date().timeIntervalSince(start), 2, "bounded")
    }
}
