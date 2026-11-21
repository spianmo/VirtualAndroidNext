// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the guest runs on a vCPU (the kernel's vcpu_hint(), van/kernel_bridge.h:
// the task's nice value, scheduling policy and cpuset class) as the
// scheduling class of the vCPU's carrier thread: on Darwin its QoS class
// (kernel_host_darwin.cpp), which also decides between performance and
// efficiency cores. One vCPU runs every guest task, so the class follows
// the task that runs.
#pragma once

#include <cstdint>

#include "van/kernel_bridge.h"

namespace van::runtime::kernel {

// Darwin's QoS classes, highest first
enum class VcpuQos : int { UserInteractive, UserInitiated, Default, Utility, Background };

constexpr const char* vcpu_qos_name(VcpuQos q)
{
    switch (q) {
    case VcpuQos::UserInteractive: return "user-interactive";
    case VcpuQos::UserInitiated: return "user-initiated";
    case VcpuQos::Default: return "default";
    case VcpuQos::Utility: return "utility";
    case VcpuQos::Background: return "background";
    }
    return "?";
}

// The class for a hint:
// - nothing to run (the idle task): user-initiated, so that the interrupt
//   that wakes the vCPU is handled without delay;
// - a real-time policy: user-interactive;
// - SCHED_IDLE or nice 19: background;
// - the background, system-background and restricted cpusets: utility
//   (user-initiated for nice -4 and below: audio, display);
// - nice -4 and below (Android's display and audio priorities):
//   user-interactive;
// - top-app: user-interactive up to nice 0, user-initiated to nice 9;
// - nice 10 and above: utility;
// - foreground, or a negative nice value: user-initiated;
// - everything else (nice 0 to 9 outside those cpusets, kernel threads):
//   default.
constexpr VcpuQos vcpu_qos_for_hint(uint64_t hint)
{
    if (hint & VAN_BRIDGE_HINT_IDLE) return VcpuQos::UserInitiated;
    const int nice = static_cast<int>(hint & VAN_BRIDGE_HINT_NICE_MASK) - 20;
    const uint64_t policy = (hint & VAN_BRIDGE_HINT_POLICY_MASK) >> VAN_BRIDGE_HINT_POLICY_SHIFT;
    const uint64_t cpuset = (hint & VAN_BRIDGE_HINT_CPUSET_MASK) >> VAN_BRIDGE_HINT_CPUSET_SHIFT;
    if (policy == VAN_BRIDGE_HINT_POLICY_RT) return VcpuQos::UserInteractive;
    if (policy == VAN_BRIDGE_HINT_POLICY_IDLE || nice >= 19) return VcpuQos::Background;
    if (cpuset == VAN_BRIDGE_HINT_CPUSET_BACKGROUND || cpuset == VAN_BRIDGE_HINT_CPUSET_SYSTEM_BACKGROUND ||
        cpuset == VAN_BRIDGE_HINT_CPUSET_RESTRICTED)
        return nice <= -4 ? VcpuQos::UserInitiated : VcpuQos::Utility;
    if (nice <= -4) return VcpuQos::UserInteractive;
    if (cpuset == VAN_BRIDGE_HINT_CPUSET_TOP_APP)
        return nice <= 0 ? VcpuQos::UserInteractive : nice < 10 ? VcpuQos::UserInitiated : VcpuQos::Utility;
    if (nice >= 10) return VcpuQos::Utility;
    if (cpuset == VAN_BRIDGE_HINT_CPUSET_FOREGROUND || nice < 0) return VcpuQos::UserInitiated;
    return VcpuQos::Default;
}

// A hint as the kernel makes it (for tests and logs)
constexpr uint64_t vcpu_hint(int nice, uint64_t policy, uint64_t cpuset, bool kthread = false)
{
    return (static_cast<uint64_t>(nice + 20) & VAN_BRIDGE_HINT_NICE_MASK) |
           (policy << VAN_BRIDGE_HINT_POLICY_SHIFT) | (cpuset << VAN_BRIDGE_HINT_CPUSET_SHIFT) |
           (kthread ? VAN_BRIDGE_HINT_KTHREAD : 0);
}

}  // namespace van::runtime::kernel
