// SPDX-License-Identifier: GPL-2.0-only
//
// goldfish_sync: ported from the previous VirtualAndroid project's
// hw/android/goldfish_sync.c (ported from the Android emulator's
// hw/misc/goldfish_sync.c, Copyright (C) 2016 The Android Open Source
// Project, GPL-2.0, with android-emu's GoldfishSyncCommandQueue folded in).
#include "van/devices/goldfish/sync.h"

#include <chrono>
#include <cinttypes>
#include <cstring>

#include "van/devices/log.h"

namespace van::devices::goldfish {
namespace {

void set_low(uint64_t& r, uint64_t v) { r = (r & ~uint64_t{0xffffffff}) | static_cast<uint32_t>(v); }
void set_high(uint64_t& r, uint64_t v)
{
    r = (r & uint64_t{0xffffffff}) | (uint64_t{static_cast<uint32_t>(v)} << 32);
}

}  // namespace

GoldfishSync::GoldfishSync(const GuestMemory& memory, IrqLine irq, Options options)
    : memory_(memory), irq_(irq), options_(options), reraise_timer_(options.scheduler, [this] { reraise(); })
{
}

GoldfishSync::~GoldfishSync()
{
    reraise_timer_.cancel();
    std::lock_guard lock(mutex_);
    clear_locked();
}

// Expires deliveries older than the window; true if the guest may hold
// kSyncGuestMaxCommands commands already. Lock held.
bool GoldfishSync::window_full_locked()
{
    if (!options_.scheduler) {
        return false;
    }
    const uint64_t now = options_.scheduler->clock().now_ns();
    while (!recent_.empty() && now - recent_.front().end_ns >= options_.reraise_delay_ns) {
        recent_total_ -= recent_.front().count;
        recent_.pop_front();
    }
    return recent_total_ + irq_delivered_ >= kSyncGuestMaxCommands;
}

// The guest read command 0: its IRQ handler returns and schedules the work
// item that drains to_do[]. Lock held.
void GoldfishSync::end_interrupt_locked()
{
    if (options_.scheduler && irq_delivered_) {
        recent_.push_back(Delivery{options_.scheduler->clock().now_ns(), irq_delivered_});
        recent_total_ += irq_delivered_;
        irq_delivered_ = 0;
    }
}

void GoldfishSync::reset_pacing_locked()
{
    irq_delivered_ = 0;
    recent_.clear();
    recent_total_ = 0;
    paused_ = false;
    reraise_timer_.disarm();
}

// Delivers the next queued host command into the guest's batch buffer, or
// command 0 (and lowers the line) when there is none or the pacing window is
// full. Lock held.
uint64_t GoldfishSync::read_batch_command_locked()
{
    if (!batch_cmd_addr_) {
        return 0;
    }
    HostCmd cmd{};
    bool have = false;
    bool paused_now = false;
    if (!pending_.empty() && !paused_) {
        if (window_full_locked()) {
            paused_ = true;
            paused_now = true;
        } else {
            cmd = pending_.front();
            pending_.pop_front();
            have = true;
            if (options_.scheduler) irq_delivered_++;
        }
    }
    uint8_t out[kSyncHostCmdSize];
    std::memcpy(out, &cmd.handle, 8);
    std::memcpy(out + 8, &cmd.hostcmd_handle, 8);
    std::memcpy(out + 16, &cmd.cmd, 4);
    std::memcpy(out + 20, &cmd.time_arg, 4);
    if (!memory_.write(batch_cmd_addr_, out, sizeof(out))) {
        log(LogLevel::GuestError, "goldfish_sync", "batch command buffer 0x%" PRIx64 " unmapped",
            batch_cmd_addr_);
    }
    if (!have) {
        end_interrupt_locked();
        irq_.lower();
        if (paused_now) {
            // Raise the line again when the oldest delivery leaves the
            // window (a full window is never empty).
            if (recent_.empty()) {
                reraise_timer_.arm_after(options_.reraise_delay_ns);
            } else {
                reraise_timer_.arm_at(recent_.front().end_ns + options_.reraise_delay_ns);
            }
        }
    }
    return 0;
}

void GoldfishSync::receive_reply_locked()
{
    uint8_t in[kSyncHostCmdSize];
    if (!memory_.read(batch_cmd_addr_, in, sizeof(in))) {
        log(LogLevel::GuestError, "goldfish_sync", "reply buffer unmapped");
        return;
    }
    HostCmd reply;
    std::memcpy(&reply.handle, in, 8);
    std::memcpy(&reply.hostcmd_handle, in + 8, 8);
    std::memcpy(&reply.cmd, in + 16, 4);
    std::memcpy(&reply.time_arg, in + 20, 4);
    for (Waiter* w : waiters_) {
        if (w->id == reply.hostcmd_handle) {
            w->result = reply.handle;
            w->done = true;
            reply_cv_.notify_all();
            return;
        }
    }
    log(LogLevel::GuestError, "goldfish_sync", "reply to unknown host command %" PRIu64,
        reply.hostcmd_handle);
}

uint64_t GoldfishSync::mmio_read(uint64_t offset, unsigned size)
{
    using namespace sync_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_sync", "read 0x%" PRIx64 " size %u", offset, size);
        return 0;
    }
    std::lock_guard lock(mutex_);
    switch (offset) {
    case kBatchCommand:
        return read_batch_command_locked();
    case kBatchCommandAddr:
        return static_cast<uint32_t>(batch_cmd_addr_);
    case kBatchCommandAddrHigh:
        return static_cast<uint32_t>(batch_cmd_addr_ >> 32);
    case kBatchGuestCommandAddr:
        return static_cast<uint32_t>(batch_guestcmd_addr_);
    case kBatchGuestCommandAddrHigh:
        return static_cast<uint32_t>(batch_guestcmd_addr_ >> 32);
    default:
        log(LogLevel::GuestError, "goldfish_sync", "read of unknown register 0x%" PRIx64, offset);
        return 0;
    }
}

void GoldfishSync::mmio_write(uint64_t offset, unsigned size, uint64_t value)
{
    using namespace sync_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_sync", "write 0x%" PRIx64 " size %u", offset, size);
        return;
    }
    std::unique_lock lock(mutex_);
    switch (offset) {
    case kBatchCommand:
        if (batch_cmd_addr_) receive_reply_locked();
        break;
    case kBatchGuestCommand: {
        if (!batch_guestcmd_addr_) break;
        uint64_t cmd[4];
        if (!memory_.read(batch_guestcmd_addr_, cmd, sizeof(cmd))) {
            log(LogLevel::GuestError, "goldfish_sync", "guest command buffer unmapped");
            break;
        }
        if (cmd[0] != sync_cmd::kTriggerHostWait) {
            log(LogLevel::GuestError, "goldfish_sync", "guest command %" PRIu64, cmd[0]);
            break;
        }
        TriggerWaitFn fn = trigger_wait_;
        lock.unlock();
        if (fn) {
            fn(cmd[1], cmd[2], cmd[3]);
        } else {
            timeline_inc(cmd[3], 1);
        }
        break;
    }
    case kBatchCommandAddr:
        set_low(batch_cmd_addr_, value);
        break;
    case kBatchCommandAddrHigh:
        set_high(batch_cmd_addr_, value);
        break;
    case kBatchGuestCommandAddr:
        set_low(batch_guestcmd_addr_, value);
        break;
    case kBatchGuestCommandAddrHigh:
        set_high(batch_guestcmd_addr_, value);
        break;
    case kInit:
        clear_locked();
        reset_pacing_locked();
        irq_.lower();
        guest_ready_ = true;
        break;
    default:
        log(LogLevel::GuestError, "goldfish_sync", "write of unknown register 0x%" PRIx64, offset);
        break;
    }
}

void GoldfishSync::clear_locked()
{
    pending_.clear();
    // Outstanding replies will never come: fail the waiters.
    for (Waiter* w : waiters_) {
        w->done = true;
        w->failed = true;
    }
    reply_cv_.notify_all();
}

void GoldfishSync::reraise()
{
    std::lock_guard lock(mutex_);
    if (!paused_) return;
    paused_ = false;
    if (!pending_.empty()) irq_.raise();
}

bool GoldfishSync::send(uint32_t cmd, uint64_t handle, uint32_t time_arg, uint64_t hostcmd_handle)
{
    std::lock_guard lock(mutex_);
    if (!guest_ready_) return false;
    pending_.push_back(HostCmd{handle, hostcmd_handle, cmd, time_arg});
    if (!paused_) irq_.raise();
    return true;
}

bool GoldfishSync::send_and_wait(uint32_t cmd, uint64_t handle, uint32_t time_arg, uint64_t& result)
{
    if (in_mmio_dispatch()) {
        log(LogLevel::Error, "goldfish_sync",
            "blocking host command %u on a vCPU thread; refusing to deadlock", cmd);
        return false;
    }
    // The reraise timer runs there: with the window full, the command
    // would wait for it.
    if (options_.scheduler && options_.scheduler->on_scheduler_thread()) {
        log(LogLevel::Error, "goldfish_sync",
            "blocking host command %u on the scheduler thread; refusing to deadlock", cmd);
        return false;
    }
    Waiter w;
    std::unique_lock lock(mutex_);
    if (!guest_ready_) return false;
    w.id = ++next_waiter_id_;
    waiters_.push_back(&w);
    pending_.push_back(HostCmd{handle, w.id, cmd, time_arg});
    if (!paused_) irq_.raise();
    const bool replied = reply_cv_.wait_for(lock, std::chrono::nanoseconds(options_.reply_timeout_ns),
                                            [&w] { return w.done; });
    waiters_.remove(&w);
    if (!replied) {
        log(LogLevel::Warning, "goldfish_sync", "no guest reply to host command %u", cmd);
        return false;
    }
    if (w.failed) return false;
    result = w.result;
    return true;
}

bool GoldfishSync::guest_ready() const
{
    std::lock_guard lock(mutex_);
    return guest_ready_;
}

uint64_t GoldfishSync::create_timeline()
{
    uint64_t result = 0;
    return send_and_wait(sync_cmd::kCreateSyncTimeline, 0, 0, result) ? result : 0;
}

int GoldfishSync::create_fence(uint64_t timeline, uint32_t point)
{
    uint64_t result = 0;
    if (!timeline || !send_and_wait(sync_cmd::kCreateSyncFence, timeline, point, result)) {
        return -1;
    }
    // The guest writes its int fd (-1 on failure) into the u64 handle.
    return static_cast<int32_t>(static_cast<uint32_t>(result));
}

void GoldfishSync::timeline_inc(uint64_t timeline, uint32_t count)
{
    if (timeline) send(sync_cmd::kSyncTimelineInc, timeline, count, 0);
}

void GoldfishSync::destroy_timeline(uint64_t timeline)
{
    if (timeline) send(sync_cmd::kDestroySyncTimeline, timeline, 0, 0);
}

void GoldfishSync::register_trigger_wait(TriggerWaitFn fn)
{
    std::lock_guard lock(mutex_);
    trigger_wait_ = std::move(fn);
}

void GoldfishSync::reset()
{
    std::lock_guard lock(mutex_);
    guest_ready_ = false;
    clear_locked();
    batch_cmd_addr_ = 0;
    batch_guestcmd_addr_ = 0;
    reset_pacing_locked();
    irq_.lower();
}

size_t GoldfishSync::pending_commands() const
{
    std::lock_guard lock(mutex_);
    return pending_.size();
}

}  // namespace van::devices::goldfish
