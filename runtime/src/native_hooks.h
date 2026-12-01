// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the freestanding kernel's host (kernel_host.cpp) tells the in-process
// guest's native-code pipeline (native_code.h; README.md, Native code), as
// van_kernel_host_options.native. The host calls these on its own threads;
// every call is short and takes no lock the host holds.
#pragma once

#include <atomic>
#include <cstdint>

#include "van/engine.h"

namespace van::runtime::native {

// The run's frames: guest RAM [ram, ram + ram_size), and readable(), true
// when [page, page + 4096) may be read while the run lasts (RAM, the files
// area's mapped part)
struct Frames {
    const uint8_t* ram = nullptr;
    uint64_t ram_size = 0;
    bool (*readable)(const void* page) = nullptr;
};

class Hooks {
public:
    virtual ~Hooks() = default;

    // The run's engine exists (vCPU 0's thread, from the kernel's
    // engine_init, before any guest code runs): registers the units of the
    // packs loaded for this run. vcpus: the run's vCPU count.
    virtual void engine_created(van_engine* e, unsigned vcpus, const Frames& frames) = 0;

    // Whether the host maps the guest pc of each vCPU's IRQ and budget exits
    // to its frame and reports it (sample()); any thread
    bool sampling() const { return sampling_.load(std::memory_order_relaxed); }

    // An exit's guest pc: the frame (host page) of its page, the word in it
    // and the page's VAN_PROT_* (on vCPU cpu's thread between its runs)
    virtual void sample(unsigned cpu, const void* frame, uint32_t word, uint32_t prot) = 0;

    // vCPU cpu's counters of its runs so far, from its own thread every few
    // hundred samples: the region's entries (van_stats.rgn_enters), the
    // samples it took and the time it spent taking them (ns; the cost of
    // profiling on the guest's threads)
    virtual void vcpu_counters(unsigned cpu, uint64_t entries, uint64_t samples, uint64_t sampling_ns) = 0;

    // The guest wrote code (IC IVAU) in the frame (the engine's
    // code_invalidated hook: a vCPU's thread inside its run)
    virtual void code_written(const void* frame) = 0;

    // The kernel freed or wrote the frames [host, host + len) (a vCPU's
    // thread, the kernel's engine_invalidate_code)
    virtual void frames_changed(unsigned cpu, const void* host, uint64_t len) = 0;

    // Every carrier ended (the thread of van_kernel_host_run(), before the
    // device runtime and the window go): no frame is read and no unit is
    // registered from here on
    virtual void run_ending() = 0;

protected:
    std::atomic<bool> sampling_{false};
};

}  // namespace van::runtime::native
