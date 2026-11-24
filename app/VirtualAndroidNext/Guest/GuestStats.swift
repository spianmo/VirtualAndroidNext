// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's statistics (its settings sheet and the overlay on the
// display): the application's CPU use (the time of all its threads, live
// and ended, as a share of the device's cores) with a short history for a
// sparkline, its memory (phys_footprint against what iOS lets it use: the
// footprint plus os_proc_available_memory(); the Simulator and macOS have
// no such limit) and the guest's frames per second (the frames it
// posted). A sample is a few task_info() calls; the caller takes one a
// second while the numbers are shown, off the main thread. Foundation
// only, for the model tests.
import Foundation
#if os(iOS)
import os
#endif

/// The process at one moment
struct ProcessSample: Equatable, Sendable {
    /// Seconds on a monotonic clock
    var time: TimeInterval
    /// CPU seconds of every thread so far
    var cpu: TimeInterval
    /// Bytes: phys_footprint, and what the process may still use (0: no limit known)
    var footprint: UInt64
    var available: UInt64
    /// Frames the guest posted so far (its frame number)
    var frames: UInt64

    /// This process now; nil when task_info fails
    static func current(frames: UInt64) -> ProcessSample? {
        var basic = mach_task_basic_info()
        var count = mach_msg_type_number_t(MemoryLayout<mach_task_basic_info>.size / MemoryLayout<natural_t>.size)
        let kb = withUnsafeMutablePointer(to: &basic) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                task_info(mach_task_self_, task_flavor_t(MACH_TASK_BASIC_INFO), $0, &count)
            }
        }
        var threads = task_thread_times_info()
        var threadCount = mach_msg_type_number_t(MemoryLayout<task_thread_times_info>.size / MemoryLayout<natural_t>.size)
        let kt = withUnsafeMutablePointer(to: &threads) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(threadCount)) {
                task_info(mach_task_self_, task_flavor_t(TASK_THREAD_TIMES_INFO), $0, &threadCount)
            }
        }
        var vm = task_vm_info_data_t()
        var vmCount = mach_msg_type_number_t(MemoryLayout<task_vm_info_data_t>.size / MemoryLayout<natural_t>.size)
        let kv = withUnsafeMutablePointer(to: &vm) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(vmCount)) {
                task_info(mach_task_self_, task_flavor_t(TASK_VM_INFO), $0, &vmCount)
            }
        }
        guard kb == KERN_SUCCESS, kt == KERN_SUCCESS, kv == KERN_SUCCESS else { return nil }
        func seconds(_ t: time_value_t) -> TimeInterval { Double(t.seconds) + Double(t.microseconds) / 1e6 }
        // ended threads (the basic info) and live ones (the thread times)
        let cpu = seconds(basic.user_time) + seconds(basic.system_time) + seconds(threads.user_time)
            + seconds(threads.system_time)
        var available: UInt64 = 0
#if os(iOS) && !targetEnvironment(simulator)
        available = UInt64(os_proc_available_memory())
#endif
        return ProcessSample(time: ProcessInfo.processInfo.systemUptime, cpu: cpu, footprint: vm.phys_footprint,
                             available: available, frames: frames)
    }
}

/// The numbers shown, from the samples so far
struct GuestStats: Equatable, Sendable {
    /// Samples the sparkline shows (one a second)
    static let historyLength = 30

    /// The device's cores, the CPU share's whole
    var cores: Int
    /// CPU shares of all cores (0...1) between samples, oldest first
    private(set) var cpuHistory: [Double] = []
    private(set) var footprint: UInt64 = 0
    /// footprint + available; nil without a limit
    private(set) var limit: UInt64?
    /// Frames per second between the last two samples
    private(set) var fps: Double?
    private var last: ProcessSample?

    init(cores: Int = ProcessInfo.processInfo.activeProcessorCount) {
        self.cores = max(cores, 1)
    }

    var cpu: Double? { cpuHistory.last }

    /// The footprint's share of the limit (0...1), nil without a limit
    var memoryShare: Double? {
        guard let limit, limit > 0 else { return nil }
        return min(Double(footprint) / Double(limit), 1)
    }

    mutating func add(_ s: ProcessSample) {
        footprint = s.footprint
        limit = s.available > 0 ? s.footprint + s.available : nil
        if let l = last, s.time > l.time {
            let dt = s.time - l.time
            let share = max(s.cpu - l.cpu, 0) / dt / Double(cores)
            cpuHistory.append(min(share, 1))
            if cpuHistory.count > Self.historyLength { cpuHistory.removeFirst(cpuHistory.count - Self.historyLength) }
            // a new boot numbers its frames anew
            fps = s.frames >= l.frames ? Double(s.frames - l.frames) / dt : nil
        }
        last = s
    }

    // ---- the texts (the locale's numbers) ----

    /// "34%"
    static func percent(_ share: Double, locale: Locale = .current) -> String {
        share.formatted(.percent.precision(.fractionLength(0)).locale(locale))
    }

    /// "878 MB", "1.2 GB" (powers of 1024, as iOS shows memory)
    static func bytes(_ n: UInt64, locale: Locale = .current) -> String {
        let mib = Double(n) / 1_048_576
        if mib < 1024 {
            return "\(mib.formatted(.number.precision(.fractionLength(0)).grouping(.never).locale(locale))) MB"
        }
        return "\((mib / 1024).formatted(.number.precision(.fractionLength(1)).locale(locale))) GB"
    }

    /// The CPU share, "–" before the second sample
    func cpuText(locale: Locale = .current) -> String {
        cpu.map { Self.percent($0, locale: locale) } ?? "–"
    }

    /// "878 MB / 5.8 GB", or the footprint alone without a limit
    func memoryText(locale: Locale = .current) -> String {
        let used = Self.bytes(footprint, locale: locale)
        guard let limit else { return used }
        return "\(used) / \(Self.bytes(limit, locale: locale))"
    }

    /// Whole frames per second, nil before the second sample
    var framesPerSecond: Int? { fps.map { Int($0.rounded()) } }
}
