// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the host gives a virtual device: the vCPU choices of the System
// sheet (1 to the host's cores, at most 8; the runtime's default) and the
// guest RAM sizes, each marked by what the runtime would start it with from
// the memory the process may use now (the runtime's rule and input,
// runtime/src/instance.h fit_guest_ram() on os_proc_available_memory() at
// van_vm_start()).
import Foundation
#if os(iOS)
import os
#endif

struct DeviceResources: Equatable, Sendable {
    /// How a guest RAM size fares under the host's memory limit
    enum MemoryLevel: Equatable, Sendable {
        /// fits with room to spare
        case normal
        /// fits, with less than `warningMarginMiB` beside it: a busy guest
        /// may bring the app near the limit
        case warning
        /// does not fit: the runtime starts the guest with less
        /// (`fittedRam`), or refuses to start it (0)
        case danger
    }

    /// The most vCPUs the System sheet offers
    static let maxVcpus = 8
    /// The runtime's room beside guest RAM under a memory limit (the
    /// renderer, the engine's translation cache, the host) and the least
    /// RAM it starts a guest with (runtime/src/instance.h kGuestRamMarginMiB,
    /// kMinGuestRamMiB)
    static let runtimeMarginMiB: UInt64 = 1536
    static let runtimeMinimumMiB: UInt64 = 1024
    /// Sizes that fit with less than this beside them are marked `warning`:
    /// the renderer and the engine beside the guest's pages took 0.8-1 GiB
    /// at 4 vCPUs on an iPhone 17 Pro Max (boot footprints of 2.0-2.2 GiB,
    /// docs/optimization-history.md), which leaves little of the margin
    static let warningMarginMiB: UInt64 = 512
    /// The memory slider's sizes: 2 to 8 GiB in 512 MiB steps
    static let ramSteps: [UInt64] = Array(stride(from: UInt64(2048), through: 8192, by: 512))

    /// The host's processor cores (ProcessInfo.activeProcessorCount)
    var cores: Int
    /// What the process may still use now (os_proc_available_memory()),
    /// MiB: what a start from here sees; nil without a limit (the
    /// Simulator, macOS)
    var availableMiB: UInt64?

    /// The System sheet's vCPU choices
    var vcpuRange: ClosedRange<Int> { 1...max(1, min(cores, Self.maxVcpus)) }

    /// The runtime's default (van_kernel_host_default_vcpus(): 4 where the
    /// host has at least 4 cores, else 1)
    var defaultVcpus: Int { cores >= 4 ? 4 : 1 }

    /// The vCPUs a device setting starts with (0: the default)
    func vcpus(_ setting: UInt32) -> Int {
        setting == 0 ? defaultVcpus : Int(setting)
    }

    /// The most guest RAM a start from here keeps as asked (the available
    /// memory less the runtime's margin); 0 when the runtime would refuse
    /// any start; nil without a limit
    var mostMiB: UInt64? {
        guard let availableMiB else { return nil }
        guard availableMiB >= Self.runtimeMarginMiB + Self.runtimeMinimumMiB else { return 0 }
        return availableMiB - Self.runtimeMarginMiB
    }

    /// The guest RAM the runtime starts a guest of `mib` with
    /// (fit_guest_ram()): `mib` when it fits, else the most in 256 MiB
    /// steps; 0: it refuses to start
    func fittedRam(_ mib: UInt64) -> UInt64 {
        guard let most = mostMiB else { return mib }
        guard most > 0 else { return 0 }
        if mib <= most { return mib }
        let fit = most & ~UInt64(255)
        return fit < Self.runtimeMinimumMiB ? 0 : fit
    }

    func memoryLevel(_ mib: UInt64) -> MemoryLevel {
        guard let most = mostMiB else { return .normal }
        if fittedRam(mib) != mib { return .danger }
        return mib + Self.warningMarginMiB > most ? .warning : .normal
    }

    /// This process's host
    static func current() -> DeviceResources {
        DeviceResources(cores: ProcessInfo.processInfo.activeProcessorCount, availableMiB: currentAvailableMiB())
    }

    private static func currentAvailableMiB() -> UInt64? {
#if os(iOS) && !targetEnvironment(simulator)
        let available = UInt64(os_proc_available_memory())
        return available > 0 ? available >> 20 : nil
#else
        return nil
#endif
    }
}
