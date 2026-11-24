// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/MotionBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: the
// sensor ids are van/vm.h's (the old 9 was gravity, here it is the
// uncalibrated magnetic field; gravity, linear acceleration and the
// rotation vector are not host sensors there: Android derives them), the
// values go to van_vm_sensor_event(), the synthetic gravity follows the
// device's physical orientation, updates pause in the background.
//
// Core Motion -> Android sensors.
//
// Axis and unit mapping:
//  * Both platforms use the same device-fixed axes: +x toward the right edge,
//    +y toward the top edge, +z out of the screen (right-handed).
//  * Accelerometer: iOS reports units of g and the *opposite* sign: an upright
//    phone reads y = -1 g, face-up on a table z = -1 g. Android reports the
//    specific force in m/s^2: upright y = +9.81, face-up z = +9.81.
//    => android = -ios * 9.80665.
//  * Gyroscope: rad/s, right-hand rule about the same axes => unchanged
//    (bias-corrected CMDeviceMotion.rotationRate when available).
//  * Magnetic field: uT, same axes => unchanged (calibrated
//    CMDeviceMotion.magneticField when its accuracy is known, else raw).
//  * Pressure: CMAltimeter reports kPa => hPa = kPa * 10.
//  * Orientation (legacy, degrees: azimuth, pitch, roll): from the attitude
//    turned into Android's world frame (X = east, Y = north, Z = up;
//    Core Motion's is X = magnetic north, Z = up), as
//    SensorManager.getOrientation() computes it; azimuth wrapped to 0..360.
// Without motion hardware (the Simulator) the acceleration is gravity
// synthesized from the device's physical orientation (UIDevice), as the
// Android emulator's virtual sensors do, so the guest's auto-rotate works;
// macOS feeds nothing (the guest keeps its sensors at rest). The barometer
// needs Motion & Fitness, settled before the boot (GuestPermissions); a
// start offers what its plan allows (setAllowed), the rest is never fed.
import Foundation
import simd
#if os(iOS)
import CoreMotion
import UIKit
#endif

final class MotionBridge: @unchecked Sendable {
    static let standardGravity: Float = 9.80665
    /// The fastest period asked of Core Motion (the guest's clamp is 10 ms)
    static let minimumPeriodMs: UInt32 = 10

    /// The device's physical orientation (UIDeviceOrientation's cases)
    enum DeviceOrientation: Sendable {
        case portrait, portraitUpsideDown, landscapeLeft, landscapeRight, faceUp, faceDown, unknown
    }

    private let output: GuestSinkBox
    private let lock = NSLock()
    private var wanted: [GuestSensor: UInt32] = [:]   // sensor -> period ms (lock)
    private var foreground = true
    private var orientation = DeviceOrientation.portrait
    private var samples: [GuestSensor: UInt64] = [:]
    private var allowed: UInt64 = 0   // this start's (lock)
    /// The sensors this host can feed (GuestSensor bits)
    let offered: UInt64
    /// The barometer needs the Motion & Fitness permission
    let pressureNeedsPermission: Bool
    let synthetic: Bool

#if os(iOS)
    private let manager = CMMotionManager()
    private let altimeter = CMAltimeter()
    private let queue: OperationQueue = {
        let q = OperationQueue()
        q.name = "van.bridges.motion"
        q.maxConcurrentOperationCount = 1
        q.qualityOfService = .userInitiated
        return q
    }()
    private var altimeterRunning = false
    private var synthTimer: DispatchSourceTimer?
    private var orientationObserver: NSObjectProtocol?
#endif

    init(output: GuestSinkBox) {
        self.output = output
        var mask: UInt64 = 0
        var synthetic = false
        var pressurePermission = false
#if os(iOS)
        if manager.isAccelerometerAvailable {
            mask |= GuestSensor.acceleration.bit
        } else {
#if targetEnvironment(simulator)
            mask |= GuestSensor.acceleration.bit   // synthesized from the device's orientation
            synthetic = true
#endif
        }
        if manager.isGyroAvailable { mask |= GuestSensor.gyroscope.bit }
        if manager.isMagnetometerAvailable { mask |= GuestSensor.magneticField.bit }
        if manager.isDeviceMotionAvailable { mask |= GuestSensor.orientation.bit }
        if CMAltimeter.isRelativeAltitudeAvailable() {
            mask |= GuestSensor.pressure.bit
            pressurePermission = true
        }
#endif
        offered = mask
        pressureNeedsPermission = pressurePermission
        self.synthetic = synthetic
    }

    /// The sensors a start offers (its plan's), before van_vm_start()
    func setAllowed(_ mask: UInt64) {
        lock.lock()
        allowed = mask & offered
        lock.unlock()
    }

    /// The barometer's Motion & Fitness permission now
    static var motionPermission: GuestPermission {
#if os(iOS)
        switch CMAltimeter.authorizationStatus() {
        case .authorized: return .granted
        case .notDetermined: return .undecided
        default: return .denied
        }
#else
        return .denied
#endif
    }

    /// Asks for Motion & Fitness: its system prompt comes with an
    /// altimeter's first start, stopped at its first answer (data or an
    /// error), or after `seconds`
    static func requestMotionPermission(seconds: Double) async -> GuestPermission {
#if os(iOS)
        guard CMAltimeter.isRelativeAltitudeAvailable(), motionPermission == .undecided else { return motionPermission }
        let probe = AltimeterProbe()
        _ = await awaitBounded(seconds: seconds) {
            await withCheckedContinuation { (k: CheckedContinuation<Void, Never>) in
                probe.once.arm(k)
                probe.start()
            }
        }
        probe.stop()
        return motionPermission
#else
        return .denied
#endif
    }

    // ---- the guest's enables (the pipe services' thread: return at once) ----

    /// The guest turned a sensor on (at its fastest client's period) or off
    func setEnabled(_ sensor: GuestSensor, on: Bool, periodMs: UInt32) {
        lock.lock()
        guard allowed & sensor.bit != 0 else {
            lock.unlock()
            return
        }
        if on {
            wanted[sensor] = max(Self.minimumPeriodMs, periodMs == 0 ? 200 : periodMs)
        } else {
            wanted.removeValue(forKey: sensor)
        }
        lock.unlock()
        schedule()
    }

    /// The run ended: nothing stays on
    func stopAll() {
        lock.lock()
        wanted.removeAll()
        lock.unlock()
        schedule()
    }

    /// In the background no updates run; what the guest turned on comes back
    func setForeground(_ on: Bool) {
        lock.lock()
        foreground = on
        lock.unlock()
        schedule()
    }

    /// The sensors on and their periods (ms)
    var enabled: [GuestSensor: UInt32] {
        lock.lock()
        defer { lock.unlock() }
        return wanted
    }

    var status: String {
        lock.lock()
        defer { lock.unlock() }
        if wanted.isEmpty { return "sensors idle" }
        return "sensors " + wanted.keys.sorted { $0.rawValue < $1.rawValue }
            .map { "\($0) \(1000 / max(1, wanted[$0]!)) Hz n=\(samples[$0] ?? 0)" }.joined(separator: ", ")
    }

    // ---- conversions (Android's units and axes) ----

    /// iOS's acceleration (g, the opposite sign) as Android's (m/s^2)
    static func acceleration(x: Double, y: Double, z: Double) -> [Float] {
        [Float(-x) * standardGravity, Float(-y) * standardGravity, Float(-z) * standardGravity]
    }

    /// CMAltimeter's kPa as hPa
    static func pressure(kPa: Double) -> Float { Float(kPa * 10) }

    /// The gravity Android's accelerometer reads at rest in a physical
    /// orientation (the up direction in device axes)
    static func gravity(_ o: DeviceOrientation) -> [Float] {
        let g = standardGravity
        switch o {
        case .landscapeLeft: return [g, 0, 0]        // the right edge up
        case .landscapeRight: return [-g, 0, 0]      // the left edge up
        case .portraitUpsideDown: return [0, -g, 0]
        case .faceUp: return [0, 0, g]
        case .faceDown: return [0, 0, -g]
        case .portrait, .unknown: return [0, g, 0]
        }
    }

    /// Device->world (ENU) quaternion in Android's convention, from Core
    /// Motion's attitude (x, y, z, w) and gravity (g)
    static func androidRotation(attitude a: SIMD4<Double>, gravity: SIMD3<Double>) -> simd_quatf {
        var q = simd_quatf(ix: Float(a.x), iy: Float(a.y), iz: Float(a.z), r: Float(a.w))
        // If q maps device->reference, the reference "up" axis in device
        // coordinates is the third row of its matrix; it must point against gravity.
        let m = simd_matrix3x3(q)            // columns
        let upInDevice = SIMD3<Float>(m.columns.0.z, m.columns.1.z, m.columns.2.z)
        let up = -SIMD3<Float>(Float(gravity.x), Float(gravity.y), Float(gravity.z))
        if simd_dot(upInDevice, up) < 0 {
            q = q.conjugate
        }
        let northWestUpToENU = simd_quatf(angle: .pi / 2, axis: SIMD3<Float>(0, 0, 1))
        var out = simd_normalize(northWestUpToENU * q)
        if out.real < 0 { out = simd_quatf(vector: -out.vector) }
        return out
    }

    /// Legacy TYPE_ORIENTATION: azimuth, pitch, roll in degrees
    static func orientationDegrees(_ q: simd_quatf) -> [Float] {
        let m = simd_matrix3x3(q)            // v_world = m * v_device
        // Row-major accessors like Android's float[9] R.
        func r(_ row: Int, _ col: Int) -> Float { m[col][row] }
        let azimuth = atan2(r(0, 1), r(1, 1))
        let pitch = asin(max(-1, min(1, -r(2, 1))))
        let roll = atan2(-r(2, 0), r(2, 2))
        let deg: Float = 180 / .pi
        var az = azimuth * deg
        if az < 0 { az += 360 }
        return [az, pitch * deg, roll * deg]
    }

    // ---- the host's updates ----

    private func emit(_ sensor: GuestSensor, _ values: [Float]) {
        lock.lock()
        samples[sensor, default: 0] += 1
        lock.unlock()
        output.sink?.sensor(sensor, values)
    }

    private func snapshot() -> [GuestSensor: UInt32] {
        lock.lock()
        defer { lock.unlock() }
        return foreground ? wanted : [:]
    }

#if os(iOS)
    private func schedule() {
        queue.addOperation { [weak self] in self?.reconfigure() }
    }

    // the motion queue
    private func reconfigure() {
        let s = snapshot()
        if synthetic {
            reconfigureSynthetic(s)
            return
        }

        if let p = s[.acceleration], manager.isAccelerometerAvailable {
            manager.accelerometerUpdateInterval = Double(p) / 1000
            if !manager.isAccelerometerActive {
                manager.startAccelerometerUpdates(to: queue) { [weak self] data, _ in
                    guard let self, let a = data?.acceleration else { return }
                    self.emit(.acceleration, Self.acceleration(x: a.x, y: a.y, z: a.z))
                }
            }
        } else if manager.isAccelerometerActive {
            manager.stopAccelerometerUpdates()
        }

        // Device motion (fused): the gyroscope, the calibrated field, the orientation
        let fused = [GuestSensor.gyroscope, .magneticField, .orientation].compactMap { s[$0] }.min()
        if let fused, manager.isDeviceMotionAvailable {
            manager.deviceMotionUpdateInterval = Double(fused) / 1000
            if !manager.isDeviceMotionActive {
                let frames = CMMotionManager.availableAttitudeReferenceFrames()
                let frame: CMAttitudeReferenceFrame = frames.contains(.xMagneticNorthZVertical)
                    ? .xMagneticNorthZVertical : .xArbitraryZVertical
                manager.startDeviceMotionUpdates(using: frame, to: queue) { [weak self] motion, _ in
                    guard let self, let motion else { return }
                    self.handleDeviceMotion(motion)
                }
            }
        } else if manager.isDeviceMotionActive {
            manager.stopDeviceMotionUpdates()
        }

        // Raw gyroscope only without device motion
        if let p = s[.gyroscope], !manager.isDeviceMotionAvailable, manager.isGyroAvailable {
            manager.gyroUpdateInterval = Double(p) / 1000
            if !manager.isGyroActive {
                manager.startGyroUpdates(to: queue) { [weak self] data, _ in
                    guard let self, let r = data?.rotationRate else { return }
                    self.emit(.gyroscope, [Float(r.x), Float(r.y), Float(r.z)])
                }
            }
        } else if manager.isGyroActive {
            manager.stopGyroUpdates()
        }

        // The raw magnetometer while the fused field is uncalibrated
        if let p = s[.magneticField], manager.isMagnetometerAvailable {
            manager.magnetometerUpdateInterval = Double(p) / 1000
            if !manager.isMagnetometerActive {
                manager.startMagnetometerUpdates(to: queue) { [weak self] data, _ in
                    guard let self, let f = data?.magneticField else { return }
                    if let dm = self.manager.deviceMotion, dm.magneticField.accuracy != .uncalibrated { return }
                    self.emit(.magneticField, [Float(f.x), Float(f.y), Float(f.z)])
                }
            }
        } else if manager.isMagnetometerActive {
            manager.stopMagnetometerUpdates()
        }

        // The barometer
        if s[.pressure] != nil, CMAltimeter.isRelativeAltitudeAvailable() {
            if !altimeterRunning {
                altimeterRunning = true
                altimeter.startRelativeAltitudeUpdates(to: queue) { [weak self] data, _ in
                    guard let self, let data else { return }
                    self.emit(.pressure, [Self.pressure(kPa: data.pressure.doubleValue)])
                }
            }
        } else if altimeterRunning {
            altimeterRunning = false
            altimeter.stopRelativeAltitudeUpdates()
        }
    }

    private func handleDeviceMotion(_ m: CMDeviceMotion) {
        let s = snapshot()
        if s[.gyroscope] != nil {
            let r = m.rotationRate
            emit(.gyroscope, [Float(r.x), Float(r.y), Float(r.z)])
        }
        if s[.magneticField] != nil, m.magneticField.accuracy != .uncalibrated {
            let f = m.magneticField.field
            emit(.magneticField, [Float(f.x), Float(f.y), Float(f.z)])
        }
        if s[.orientation] != nil {
            let a = m.attitude.quaternion
            let q = Self.androidRotation(attitude: SIMD4(a.x, a.y, a.z, a.w),
                                         gravity: SIMD3(m.gravity.x, m.gravity.y, m.gravity.z))
            emit(.orientation, Self.orientationDegrees(q))
        }
    }

    // The Simulator: gravity from the device's physical orientation, pushed
    // when it changes and once a second, the orientation read again then
    // (a turn whose notification did not come is not missed for long; the
    // guest reports the latest value at its own period)
    private func reconfigureSynthetic(_ s: [GuestSensor: UInt32]) {
        if s[.acceleration] != nil {
            guard synthTimer == nil else { return }
            DispatchQueue.main.async { [weak self] in
                MainActor.assumeIsolated { self?.observeOrientation(true) }
            }
            let timer = DispatchSource.makeTimerSource(queue: .global(qos: .userInitiated))
            timer.schedule(deadline: .now() + .milliseconds(100), repeating: .seconds(1))
            timer.setEventHandler { [weak self] in
                guard let self else { return }
                DispatchQueue.main.async { [weak self] in
                    MainActor.assumeIsolated {
                        guard let self else { return }
                        if !self.orientationChanged() { self.emitSynthetic() }
                    }
                }
            }
            timer.resume()
            synthTimer = timer
        } else if let timer = synthTimer {
            timer.cancel()
            synthTimer = nil
            DispatchQueue.main.async { [weak self] in
                MainActor.assumeIsolated { self?.observeOrientation(false) }
            }
        }
    }

    @MainActor
    private func observeOrientation(_ on: Bool) {
        let device = UIDevice.current
        if on {
            guard orientationObserver == nil else { return }
            device.beginGeneratingDeviceOrientationNotifications()
            orientationObserver = NotificationCenter.default.addObserver(
                forName: UIDevice.orientationDidChangeNotification, object: nil, queue: .main) { [weak self] _ in
                    MainActor.assumeIsolated { _ = self?.orientationChanged() }
                }
            orientationChanged()
        } else if let o = orientationObserver {
            NotificationCenter.default.removeObserver(o)
            orientationObserver = nil
            device.endGeneratingDeviceOrientationNotifications()
        }
    }

    /// The device's orientation read again: true when it changed (and was
    /// pushed)
    @MainActor
    @discardableResult
    private func orientationChanged() -> Bool {
        let o: DeviceOrientation
        switch UIDevice.current.orientation {
        case .portrait: o = .portrait
        case .portraitUpsideDown: o = .portraitUpsideDown
        case .landscapeLeft: o = .landscapeLeft
        case .landscapeRight: o = .landscapeRight
        case .faceUp: o = .faceUp
        case .faceDown: o = .faceDown
        default: o = .unknown
        }
        lock.lock()
        let changed = o != .unknown && o != orientation
        if o != .unknown { orientation = o }
        lock.unlock()
        if changed { emitSynthetic() }
        return changed
    }

    private func emitSynthetic() {
        lock.lock()
        let on = foreground && wanted[.acceleration] != nil
        let o = orientation
        lock.unlock()
        if on { emit(.acceleration, Self.gravity(o)) }
    }
#else
    private func schedule() {}
#endif
}

#if os(iOS)
/// An altimeter started only for its permission's prompt
private final class AltimeterProbe: @unchecked Sendable {
    let once = ResumeOnce<Void>()
    private let altimeter = CMAltimeter()
    private let queue = OperationQueue()

    func start() {
        altimeter.startRelativeAltitudeUpdates(to: queue) { [once] _, _ in once.resume(()) }
    }

    func stop() {
        altimeter.stopRelativeAltitudeUpdates()
        once.resume(())
    }
}
#endif
