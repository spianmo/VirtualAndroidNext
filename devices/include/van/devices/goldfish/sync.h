// SPDX-License-Identifier: GPL-2.0-only
//
// goldfish_sync: ported from the previous VirtualAndroid project's
// hw/android/goldfish_sync.c, itself ported from the Android emulator's
// hw/misc/goldfish_sync.c (Copyright (C) 2016 The Android Open Source
// Project, GPL-2.0), with android-emu's command queue folded in. Protocol of
// the guest driver goldfish_sync.c (common-modules/virtual-device,
// "google,goldfish-sync", /dev/goldfish_sync).
//
// Host -> guest: the host queues commands; the IRQ handler reads
// BATCH_COMMAND until the device writes command 0 into the batch buffer,
// and runs them later in a work item; CREATE_* replies come back through a
// write of BATCH_COMMAND. Guest -> host: TRIGGER_HOST_WAIT through
// BATCH_GUESTCOMMAND.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <mutex>

#include "van/devices/clock.h"
#include "van/devices/guest_memory.h"
#include "van/devices/irq.h"
#include "van/devices/mmio.h"

namespace van::devices::goldfish {

namespace sync_reg {
inline constexpr uint32_t kBatchCommand = 0x00;
inline constexpr uint32_t kBatchGuestCommand = 0x04;
inline constexpr uint32_t kBatchCommandAddr = 0x08;
inline constexpr uint32_t kBatchCommandAddrHigh = 0x0c;
inline constexpr uint32_t kBatchGuestCommandAddr = 0x10;
inline constexpr uint32_t kBatchGuestCommandAddrHigh = 0x14;
inline constexpr uint32_t kInit = 0x18;
}  // namespace sync_reg

namespace sync_cmd {
inline constexpr uint32_t kSyncReady = 0;
inline constexpr uint32_t kCreateSyncTimeline = 1;
inline constexpr uint32_t kCreateSyncFence = 2;
inline constexpr uint32_t kSyncTimelineInc = 3;
inline constexpr uint32_t kDestroySyncTimeline = 4;
inline constexpr uint32_t kTriggerHostWait = 5;
}  // namespace sync_cmd

inline constexpr uint32_t kSyncWindowSize = 0x2000;
// struct goldfish_sync_hostcmd {u64 handle; u64 hostcmd_handle; u32 cmd; u32 time_arg}
inline constexpr uint32_t kSyncHostCmdSize = 24;
// struct goldfish_sync_guestcmd {u64 host_command; u64 glsync; u64 thread; u64 timeline}
inline constexpr uint32_t kSyncGuestCmdSize = 32;
// The guest driver's to_do[] array. Its IRQ handler appends every command it
// reads and only the work item it schedules empties the array, so more
// commands between two work-item runs overflow it (devices/README.md, kernel
// requirements).
inline constexpr uint32_t kSyncGuestMaxCommands = 32;

class GoldfishSync final : public MmioDevice {
public:
    using TriggerWaitFn = std::function<void(uint64_t glsync, uint64_t thread, uint64_t timeline)>;

    struct Options {
        // Pacing, with a scheduler: at most kSyncGuestMaxCommands commands
        // reach the guest per reraise_delay_ns window, counted from the end
        // of each interrupt (the guest's command-0 read, after which its work
        // item runs). Further commands wait with the line lowered, and the
        // line is raised again when the window allows. The device cannot see
        // the work item drain to_do[], so this bounds the array only if the
        // work item runs within reraise_delay_ns; the guarantee is the guest
        // driver's (README, kernel requirements). Without a scheduler there
        // is no pacing and the line stays asserted while commands are queued
        // (the emulator's behaviour).
        Scheduler* scheduler = nullptr;
        uint64_t reraise_delay_ns = kNsPerMs;
        // Bound of create_timeline() / create_fence().
        uint64_t reply_timeout_ns = 5 * kNsPerSec;
    };

    GoldfishSync(const GuestMemory& memory, IrqLine irq, Options options);
    GoldfishSync(const GuestMemory& memory, IrqLine irq) : GoldfishSync(memory, irq, Options{}) {}
    ~GoldfishSync() override;

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // ---- host API (signatures as the renderer's sync_* engine ops) ----
    // True once the guest driver probed the device (wrote INIT).
    bool guest_ready() const;
    // Guest timeline handle, or 0. Blocks for the guest's reply, so it must
    // not run on a vCPU thread nor on the scheduler's thread, whose timer
    // may have to raise the line again before the guest can reply (it
    // refuses inside this device's handlers and on a scheduler thread that
    // Scheduler::on_scheduler_thread() reports).
    uint64_t create_timeline();
    // Fence fd allocated in the guest's worker, or -1. Blocks like
    // create_timeline().
    int create_fence(uint64_t timeline, uint32_t point);
    // Any thread; only queues.
    void timeline_inc(uint64_t timeline, uint32_t count);
    void destroy_timeline(uint64_t timeline);
    // Handler of guest TRIGGER_HOST_WAIT, called on the vCPU thread without
    // the device lock; it must not block. Without a handler the fence is
    // signalled at once (timeline_inc(timeline, 1)).
    void register_trigger_wait(TriggerWaitFn fn);

    void reset();
    size_t pending_commands() const;

private:
    struct HostCmd {
        uint64_t handle = 0;
        uint64_t hostcmd_handle = 0;
        uint32_t cmd = 0;
        uint32_t time_arg = 0;
    };
    struct Waiter {
        uint64_t id = 0;
        uint64_t result = 0;
        bool done = false;
        bool failed = false;  // reset or re-probe: no reply will come
    };

    // Commands delivered by one interrupt that ended at end_ns.
    struct Delivery {
        uint64_t end_ns = 0;
        uint32_t count = 0;
    };

    bool send(uint32_t cmd, uint64_t handle, uint32_t time_arg, uint64_t hostcmd_handle);
    bool send_and_wait(uint32_t cmd, uint64_t handle, uint32_t time_arg, uint64_t& result);
    uint64_t read_batch_command_locked();
    bool window_full_locked();
    void end_interrupt_locked();
    void reset_pacing_locked();
    void receive_reply_locked();
    void clear_locked();
    void reraise();

    const GuestMemory& memory_;
    IrqLine irq_;
    Options options_;

    mutable std::mutex mutex_;
    std::condition_variable reply_cv_;
    uint64_t batch_cmd_addr_ = 0;
    uint64_t batch_guestcmd_addr_ = 0;
    bool guest_ready_ = false;
    std::deque<HostCmd> pending_;
    std::list<Waiter*> waiters_;
    uint64_t next_waiter_id_ = 0;
    // Pacing state (only with a scheduler): commands delivered by the
    // interrupt being drained, and by the interrupts that ended within the
    // last reraise_delay_ns (oldest first) with their sum.
    uint32_t irq_delivered_ = 0;
    std::deque<Delivery> recent_;
    uint32_t recent_total_ = 0;
    bool paused_ = false;  // window full: line lowered until reraise()
    TriggerWaitFn trigger_wait_;

    Timer reraise_timer_;  // last: destroyed first
};

}  // namespace van::devices::goldfish
