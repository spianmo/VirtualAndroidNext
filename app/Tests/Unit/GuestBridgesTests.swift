// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host bridges (VirtualAndroidNext/Bridges; README.md, Host bridges),
// on macOS and in the Simulator, without a guest: the sensor ids are
// van/vm.h's; iOS's axes and units as Android's (acceleration = -iOS x g,
// kPa x 10 = hPa, the synthetic gravity of each physical orientation, the
// legacy orientation's degrees); NV12 to NV21 (the padding dropped, U and
// V swapped); the synthetic camera's frame (its bars decode to the colours
// the UI test looks for) and its frames pushed after the guest's start and
// none after its stop; the ring adapters (S16 interleaved to float with
// silence for what the ring lacks; the microphone's tone); the decision
// before a boot (what to ask, the plan, the fingerprint's finger); the
// van_vm_host a plan makes (module VanVMTypes: van/vm.h's types) and its
// callbacks reaching the bridges, everything off after stopAll(), the
// start's keyboard in it (van/vm.h's values; the default while none was
// chosen); the battery's and the location's conversions; the haptics' pulse and the
// guest's vibrations through van_vm_host.vibrate to them on the main
// queue, only while the runs are open and in the foreground, a vibration
// still playing stopped once at the runs' end and in the background; the
// per-instance switches and keyboard in settings.json (none stored by
// default, an unknown one dropped alone, the top-level `keyboards` of
// earlier builds read into the devices); a bounded await.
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
private let realFront = GuestCameraInfo(facing: .front, orientation: 270, sizes: CameraBridge.sizes, synthetic: false,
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

    /// Core Motion's identity attitude (x magnetic north, z up; the phone
    /// flat, its top to the west): Android's azimuth 270, pitch 0, roll 0
    func testOrientationDegrees() {
        let q = MotionBridge.androidRotation(attitude: SIMD4(0, 0, 0, 1), gravity: SIMD3(0, 0, -1))
        let o = MotionBridge.orientationDegrees(q)
        XCTAssertEqual(o[0], 270, accuracy: 0.01)
        XCTAssertEqual(o[1], 0, accuracy: 0.01)
        XCTAssertEqual(o[2], 0, accuracy: 0.01)
        // the same attitude given the other way round: the gravity decides
        let flipped = MotionBridge.androidRotation(attitude: SIMD4(0, 0, 0.7071068, 0.7071068),
                                                   gravity: SIMD3(0, 0, -1))
        let o2 = MotionBridge.orientationDegrees(flipped)
        XCTAssertEqual(o2[1], 0, accuracy: 0.01)
        XCTAssertEqual(o2[2], 0, accuracy: 0.01)
    }

    // ---- the camera ----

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

    // ---- the decision before a boot ----

    private let undecided = GuestPermissionSnapshot(camera: .undecided, microphone: .undecided, location: .undecided)
    private let granted = GuestPermissionSnapshot(camera: .granted, microphone: .granted, location: .granted)

    func testDecisionAsksOnlyWhatIsOnAndUndecided() {
        let iphone = GuestHostCapabilities(cameras: [realBack, realFront], sensors: 0b1000_0111)
        let all = GuestPeripheralSwitches()
        XCTAssertEqual(GuestPeripheralDecision.requests(all, undecided, iphone), [.camera, .microphone, .location])
        XCTAssertEqual(GuestPeripheralDecision.requests(all, granted, iphone), [])
        var off = GuestPeripheralSwitches()
        off.camera = false
        off.microphone = false
        off.location = false
        XCTAssertEqual(GuestPeripheralDecision.requests(off, undecided, iphone), [])
        // the Simulator: a synthetic camera and microphone need no permission
        var simulator = GuestHostCapabilities(cameras: [synthetic], sensors: GuestSensor.acceleration.bit)
        simulator.microphoneSynthetic = true
        XCTAssertEqual(GuestPeripheralDecision.requests(all, undecided, simulator), [.location])
        var denied = undecided
        denied.location = .denied
        XCTAssertEqual(GuestPeripheralDecision.requests(all, denied, simulator), [], "a denial is not asked again")
    }

    func testDecisionPlans() {
        let iphone = GuestHostCapabilities(cameras: [realBack, realFront], sensors: 0b1000_0111)
        let all = GuestPeripheralSwitches()
        let full = GuestPeripheralDecision.plan(all, granted, iphone)
        XCTAssertEqual(full.cameras, [realBack, realFront])
        XCTAssertTrue(full.microphone && full.speaker && full.location && full.network)
        XCTAssertEqual(full.audioBits, 3)
        XCTAssertEqual(full.sensors, 0b1000_0111)
        XCTAssertTrue(full.notes.isEmpty)

        // denied: no host camera (the guest's own test camera stays), silence, no fix
        let denied = GuestPermissionSnapshot(camera: .denied, microphone: .denied, location: .denied)
        let none = GuestPeripheralDecision.plan(all, denied, iphone)
        XCTAssertEqual(none.cameras, [])
        XCTAssertFalse(none.microphone)
        XCTAssertFalse(none.location)
        XCTAssertTrue(none.speaker)
        XCTAssertEqual(none.audioBits, 1)
        XCTAssertEqual(none.notes.count, 3)
        // unanswered counts as not allowed for this start
        XCTAssertEqual(GuestPeripheralDecision.plan(all, undecided, iphone).cameras, [])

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
        XCTAssertEqual(quiet.sensors, 0b1000_0111, "the sensors have no switch")

        // the Simulator: the synthetic camera and microphone without permissions
        var simulator = GuestHostCapabilities(cameras: [synthetic], sensors: GuestSensor.acceleration.bit)
        simulator.microphoneSynthetic = true
        let sim = GuestPeripheralDecision.plan(all, undecided, simulator)
        XCTAssertEqual(sim.cameras, [synthetic])
        XCTAssertTrue(sim.microphone)
        XCTAssertFalse(sim.location)
        XCTAssertEqual(sim.summary, "camera synthetic, microphone, no location, 1 sensors, network")
    }

    func testFingerprintFinger() {
        XCTAssertEqual(GuestPeripheralDecision.fingerprint(biometrics: false, passed: false, cancelled: false), 1)
        XCTAssertEqual(GuestPeripheralDecision.fingerprint(biometrics: true, passed: true, cancelled: false), 1)
        XCTAssertEqual(GuestPeripheralDecision.fingerprint(biometrics: true, passed: false, cancelled: false), 2)
        XCTAssertNil(GuestPeripheralDecision.fingerprint(biometrics: true, passed: false, cancelled: true))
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

    /// The start's keyboard: van_vm_host.keyboard (at the runtime's
    /// version), van/vm.h's values, the runtime's default (never chosen,
    /// the guest's setting left alone) without a choice, which the app never
    /// gives (its default is the Android keyboard: AppModel.keyboard(for:))
    func testHostKeyboard() {
        let bridges = GuestBridges()
        let plan = GuestPeripheralPlan()
        XCTAssertEqual(bridges.makeHost(plan).version, VAN_VM_HOST_VERSION, "the version that has the keyboard")
        XCTAssertEqual(bridges.makeHost(plan).keyboard, VAN_VM_KEYBOARD_DEFAULT.rawValue)
        XCTAssertEqual(bridges.makeHost(plan, keyboard: nil).keyboard, VAN_VM_KEYBOARD_DEFAULT.rawValue)
        XCTAssertEqual(bridges.makeHost(plan, keyboard: .ios).keyboard, VAN_VM_KEYBOARD_HOST.rawValue)
        XCTAssertEqual(bridges.makeHost(plan, keyboard: .android).keyboard, VAN_VM_KEYBOARD_GUEST.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.ios.vmValue, VAN_VM_KEYBOARD_HOST.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.android.vmValue, VAN_VM_KEYBOARD_GUEST.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.vmValue(nil), VAN_VM_KEYBOARD_DEFAULT.rawValue)
        XCTAssertEqual(GuestKeyboardChoice.allCases, [.ios, .android], "the pickers' order")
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
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 300, amplitude: 255), HapticsBridge.Pulse(duration: 0.3, intensity: 1))
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 60000, amplitude: 51),
                       HapticsBridge.Pulse(duration: 30, intensity: 0.2))
        XCTAssertEqual(HapticsBridge.pulse(durationMs: 10, amplitude: 4000)?.intensity, 1)
        // on this host (no haptics hardware): counted, nothing fails
        let h = HapticsBridge()
        h.vibrate(durationMs: 100, amplitude: 128)
        h.stop()
        XCTAssertEqual(h.counts.vibrations, 1)
        XCTAssertEqual(h.counts.stops, 1)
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

    /// The session log names a start's first vibrations with their length
    /// and amplitude (played, or dropped and why), then every 100th
    @MainActor
    func testHapticsLogTheFirstVibrations() throws {
        let haptics = GuestBridges().haptics
        let lines = LineLog()
        haptics.onLog = { lines.lines.append($0) }
        haptics.handle(durationMs: 300, amplitude: 200)  // before the runs
        haptics.begin()
        haptics.handle(durationMs: 300, amplitude: 200)
        haptics.handle(durationMs: 0, amplitude: 0)  // a stop: no line
        haptics.handle(durationMs: UInt32.max, amplitude: 255)
        haptics.setForeground(false)
        haptics.handle(durationMs: 40, amplitude: 10)
        haptics.setForeground(true)
        XCTAssertEqual(lines.lines, [
            "vibration 1: 300 ms at amplitude 200, dropped (no run)",
            "vibration 1: 300 ms at amplitude 200, played",
            "vibration 2: until stopped at amplitude 255, played",
            "vibration 3: 40 ms at amplitude 10, dropped (in the background)",
        ])
        for _ in 4...250 { haptics.handle(durationMs: 20, amplitude: 100) }
        XCTAssertEqual(lines.lines.count, 4 + (GuestHaptics.loggedFirst - 3) + 2, "the first 10, then the 100th and 200th")
        XCTAssertEqual(lines.lines.last, "vibration 200: 20 ms at amplitude 100, played")
        haptics.end()
        XCTAssertNil(GuestHaptics.logLine(11, durationMs: 1, amplitude: 1, dropped: nil))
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
