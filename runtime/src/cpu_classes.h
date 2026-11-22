// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host's performance cores from what Linux tells of each online CPU
// (kernel_host_linux.cpp's performance_cores(), van_kernel_host_default_vcpus()):
// its scheduler capacity (cpu_capacity; absent on symmetric systems) and
// its core type (the implementer and part number of MIDR_EL1, from
// regs/identification/midr_el1; absent on some kernels). The performance
// cores are the CPUs of the type of the CPU with the highest capacity
// (cores of one type report capacities a few percent apart); without
// core types, the CPUs within a tenth of that capacity; without
// capacities, every CPU. Header-only, so that tests run it on synthetic
// lists on every host.
#pragma once

#include <cstdint>
#include <vector>

namespace van::runtime::kernel {

struct CpuDesc {
    int64_t capacity = -1;  // -1: unknown
    int64_t midr = -1;      // -1: unknown
};

// MIDR_EL1's implementer (bits 31:24) and part number (bits 15:4)
constexpr uint64_t midr_core_type(uint64_t midr) { return midr & 0xff00fff0ull; }

inline unsigned performance_cores_of(const std::vector<CpuDesc>& cpus)
{
    if (cpus.empty()) return 1;
    bool capacities = true, types = true;
    size_t top = 0;
    for (size_t i = 0; i < cpus.size(); i++) {
        capacities = capacities && cpus[i].capacity >= 0;
        types = types && cpus[i].midr >= 0;
        if (cpus[i].capacity > cpus[top].capacity) top = i;
    }
    if (!capacities) return static_cast<unsigned>(cpus.size());
    unsigned n = 0;
    for (const CpuDesc& c : cpus) {
        if (types) n += midr_core_type(static_cast<uint64_t>(c.midr)) ==
                        midr_core_type(static_cast<uint64_t>(cpus[top].midr));
        else n += c.capacity * 10 >= cpus[top].capacity * 9;
    }
    return n ? n : 1;
}

}  // namespace van::runtime::kernel
