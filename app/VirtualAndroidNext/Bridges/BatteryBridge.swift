// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/BatteryBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: the
// state is pushed with van_vm_battery_set() (kept by the runtime for later
// runs) instead of being read by the engine; on macOS the power sources
// (IOKit) stand in for UIDevice.
//
// The host's battery -> the guest's goldfish battery: iOS's level and
// charging state (UIDevice battery monitoring and its notifications); an
// unknown state (the Simulator, a Mac without a battery) is pushed as
// unknown, which the guest shows as 100 % on external power.
import Foundation
#if os(iOS)
import UIKit
#else
import IOKit.ps
#endif

final class BatteryBridge: @unchecked Sendable {
    private let output: GuestSinkBox
    private let lock = NSLock()
    private var cached = GuestBattery.unknown
    private var pushes: UInt64 = 0
    // main thread
    private var started = false
    private var observers: [NSObjectProtocol] = []
#if os(macOS)
    /// The power sources' notification on the main run loop; its callback
    /// holds this bridge unretained, so it ends with the bridge (deinit)
    private(set) var source: CFRunLoopSource?
#endif

    init(output: GuestSinkBox) {
        self.output = output
    }

#if os(macOS)
    deinit {
        if let source { CFRunLoopSourceInvalidate(source) }
    }
#endif

    /// The state as the guest takes it, from a level (0..1, nil or below 0:
    /// unknown) and whether the device charges or is full on power
    static func state(level: Float?, charging: Bool, full: Bool, external: Bool) -> GuestBattery {
        guard let level, level >= 0 else { return .unknown }
        let percent = Int32(min(100, max(0, (level * 100).rounded())))
        return GuestBattery(percent: percent, charging: charging && !full, external: external || charging || full)
    }

    /// Monitoring on (main thread; again: the current state pushed once more,
    /// for a sink attached since)
    @MainActor
    func start() {
        if !started {
            started = true
#if os(iOS)
            UIDevice.current.isBatteryMonitoringEnabled = true
            let nc = NotificationCenter.default
            for name in [UIDevice.batteryLevelDidChangeNotification, UIDevice.batteryStateDidChangeNotification] {
                observers.append(nc.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                    MainActor.assumeIsolated { self?.refresh() }
                })
            }
#else
            let context = Unmanaged.passUnretained(self).toOpaque()
            if let s = IOPSNotificationCreateRunLoopSource({ context in
                guard let context else { return }
                let bridge = Unmanaged<BatteryBridge>.fromOpaque(context).takeUnretainedValue()
                MainActor.assumeIsolated { bridge.refresh() }
            }, context)?.takeRetainedValue() {
                CFRunLoopAddSource(CFRunLoopGetMain(), s, .defaultMode)
                source = s
            }
#endif
        }
        refresh()
    }

    /// The state last pushed
    var current: GuestBattery {
        lock.lock()
        defer { lock.unlock() }
        return cached
    }

    var status: String {
        let s = current
        if s.percent < 0 { return "battery unknown (the guest shows 100 % on external power)" }
        return "battery \(s.percent) %\(s.charging ? " charging" : s.external ? " on power" : "")"
    }

    @MainActor
    private func refresh() {
#if os(iOS)
        let device = UIDevice.current
        let state = device.batteryState
        let s = state == .unknown ? GuestBattery.unknown
            : Self.state(level: device.batteryLevel, charging: state == .charging, full: state == .full,
                         external: state == .charging || state == .full)
#else
        let s = Self.macState()
#endif
        lock.lock()
        cached = s
        pushes += 1
        lock.unlock()
        output.sink?.battery(s)
    }

#if os(macOS)
    /// The internal battery of the power sources, unknown without one
    private static func macState() -> GuestBattery {
        guard let info = IOPSCopyPowerSourcesInfo()?.takeRetainedValue(),
              let list = IOPSCopyPowerSourcesList(info)?.takeRetainedValue() as? [CFTypeRef] else { return .unknown }
        for ps in list {
            guard let d = IOPSGetPowerSourceDescription(info, ps)?.takeUnretainedValue() as? [String: Any],
                  (d[kIOPSTypeKey] as? String) == kIOPSInternalBatteryType,
                  let cur = d[kIOPSCurrentCapacityKey] as? Int, let max = d[kIOPSMaxCapacityKey] as? Int, max > 0
            else { continue }
            let charging = d[kIOPSIsChargingKey] as? Bool ?? false
            let ac = (d[kIOPSPowerSourceStateKey] as? String) == kIOPSACPowerValue
            let full = d[kIOPSIsChargedKey] as? Bool ?? false
            return state(level: Float(cur) / Float(max), charging: charging, full: full, external: ac)
        }
        return .unknown
    }
#endif
}
