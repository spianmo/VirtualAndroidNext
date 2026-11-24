// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/LocationBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: fixes go
// to van_vm_location_update() (unknown values NaN); the authorization is
// asked before the boot (GuestBridges.settle), never while the guest runs;
// updates pause in the background.
//
// Core Location -> the guest's GNSS (van_vm_location_update()). The guest's
// GNSS HAL turns the host's location on and off (location_enable); the
// manager lives on the main thread.
import CoreLocation
import Foundation

final class LocationBridge: NSObject, CLLocationManagerDelegate, @unchecked Sendable {
    private let output: GuestSinkBox
    // main thread
    private var manager: CLLocationManager?
    private var updating = false
    private var authorization: ResumeOnce<GuestPermission>?
    // lock: what the guest wants, and the fixes sent
    private let lock = NSLock()
    private var wanted = false
    private var foreground = true
    private var fixes: UInt64 = 0
    private var lastError: String?

    init(output: GuestSinkBox) {
        self.output = output
        super.init()
    }

    // ---- the guest's start and stop (the pipe services' thread: return at once) ----

    func setEnabled(_ on: Bool) {
        lock.lock()
        wanted = on
        lock.unlock()
        update()
    }

    /// The run ended: nothing stays on
    func stopAll() { setEnabled(false) }

    /// In the background no updates run; what the guest turned on comes back
    func setForeground(_ on: Bool) {
        lock.lock()
        foreground = on
        lock.unlock()
        update()
    }

    var isEnabled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return wanted
    }

    var status: String {
        lock.lock()
        defer { lock.unlock() }
        return "location \(wanted ? "on" : "off") fixes=\(fixes)\(lastError.map { " (\($0))" } ?? "")"
    }

    private func update() {
        DispatchQueue.main.async { [self] in
            lock.lock()
            let run = wanted && foreground
            lock.unlock()
            if run {
                // the authorization was settled before the boot: without it nothing runs
                let m = manager ?? makeManager()
                guard Self.permission(m.authorizationStatus) == .granted else { return }
                if !updating {
                    updating = true
                    m.startUpdatingLocation()
                }
            } else if updating {
                updating = false
                manager?.stopUpdatingLocation()
            }
        }
    }

    private func makeManager() -> CLLocationManager {
        let m = CLLocationManager()
        m.delegate = self
        m.desiredAccuracy = kCLLocationAccuracyBest
        m.distanceFilter = kCLDistanceFilterNone
#if os(iOS)
        m.pausesLocationUpdatesAutomatically = false
        m.activityType = .other
#endif
        manager = m
        return m
    }

    // ---- the authorization (main thread, before the boot) ----

    static func permission(_ s: CLAuthorizationStatus) -> GuestPermission {
        switch s {
        case .notDetermined: return .undecided
        case .authorizedAlways: return .granted
#if os(iOS)
        case .authorizedWhenInUse: return .granted
#endif
        default: return .denied
        }
    }

    @MainActor
    var permission: GuestPermission {
        Self.permission((manager ?? makeManager()).authorizationStatus)
    }

    /// Asks for When In Use (the system's prompt); the answer, or the state
    /// after `seconds` without one
    @MainActor
    func requestPermission(seconds: Double) async -> GuestPermission {
        let m = manager ?? makeManager()
        guard Self.permission(m.authorizationStatus) == .undecided else { return Self.permission(m.authorizationStatus) }
        let once = ResumeOnce<GuestPermission>()
        authorization = once
        let answer: GuestPermission? = await awaitBounded(seconds: seconds) { [self] in
            await withCheckedContinuation { k in
                once.arm(k)
                DispatchQueue.main.async { MainActor.assumeIsolated { self.askNow() } }
            }
        }
        authorization = nil
        once.resume(.undecided)
        return answer ?? Self.permission(m.authorizationStatus)
    }

    @MainActor
    private func askNow() {
        let m = manager ?? makeManager()
#if os(iOS)
        m.requestWhenInUseAuthorization()
#else
        m.requestAlwaysAuthorization()
#endif
    }

    // ---- the manager's delegate (main thread) ----

    func locationManagerDidChangeAuthorization(_ manager: CLLocationManager) {
        let p = Self.permission(manager.authorizationStatus)
        DispatchQueue.main.async { [self] in
            if p != .undecided { authorization?.resume(p) }
            if p == .granted { update() }
        }
    }

    func locationManager(_ manager: CLLocationManager, didUpdateLocations locations: [CLLocation]) {
        lock.lock()
        let run = wanted && foreground
        if run { fixes += UInt64(locations.count) }
        lastError = nil
        lock.unlock()
        guard run, let sink = output.sink else { return }
        for l in locations { sink.location(Self.fix(l)) }
    }

    func locationManager(_ manager: CLLocationManager, didFailWithError error: Error) {
        lock.lock()
        lastError = error.localizedDescription
        lock.unlock()
    }

    /// A Core Location fix as van_vm_location (NaN: unknown)
    static func fix(_ l: CLLocation) -> GuestLocationFix {
        var f = GuestLocationFix(latitude: l.coordinate.latitude, longitude: l.coordinate.longitude)
        f.altitude = l.verticalAccuracy >= 0 ? l.altitude : .nan
        f.speed = l.speed >= 0 ? l.speed : .nan
        f.bearing = l.course >= 0 ? l.course : .nan
        f.horizontalAccuracy = l.horizontalAccuracy > 0 ? l.horizontalAccuracy : .nan
        return f
    }
}
