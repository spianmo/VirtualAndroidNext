// SPDX-License-Identifier: GPL-2.0-only
//
// goldfish_pipe, protocol version 2: ported from the previous VirtualAndroid
// project's hw/android/goldfish_pipe.c, itself ported from the Android
// emulator's hw/misc/goldfish_pipe.c (Copyright (c) 2011-2016 The Android
// Open Source Project, 2014 Linaro, 2015 Intel; GPL-2.0). Guest driver:
// goldfish_pipe.c ("google,android-pipe", PIPE_DRIVER_VERSION 4; misc device
// goldfish_pipe on API 28-33, goldfish_pipe_dprctd on 34+).
//
//  - Probe: the driver writes its version to VERSION, then reads the device
//    version (2); that read resets every pipe (the guest rebooted).
//  - One shared page holds open_command_params {u64 command_buffer_ptr;
//    u32 rw_params_max_count} (OPEN_BUFFER) and the signalled-pipes array of
//    {u32 id; u32 flags} (SIGNAL_BUFFER, SIGNAL_BUFFER_COUNT entries).
//  - Each pipe has a command page {s32 cmd, id, status, reserved; rw_params}.
//    The driver writes the pipe id to CMD; status and consumed_size come back
//    in the page.
//  - Host wakes queue up; the level IRQ stays asserted until GET_SIGNALLED
//    has returned all of them.
// Data buffers are guest-physical ranges; each must lie in one GuestMemory
// region (guest pages merged by the driver are physically contiguous).
#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <vector>

#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/guest_memory.h"
#include "van/devices/irq.h"
#include "van/devices/mmio.h"

namespace van::devices::goldfish {

namespace pipe_reg {
inline constexpr uint32_t kCmd = 0;
inline constexpr uint32_t kSignalBufferHigh = 4;
inline constexpr uint32_t kSignalBuffer = 8;
inline constexpr uint32_t kSignalBufferCount = 12;
inline constexpr uint32_t kOpenBufferHigh = 20;
inline constexpr uint32_t kOpenBuffer = 24;
inline constexpr uint32_t kVersion = 36;
inline constexpr uint32_t kGetSignalled = 48;
}  // namespace pipe_reg

namespace pipe_cmd {
inline constexpr int32_t kOpen = 1;
inline constexpr int32_t kClose = 2;
inline constexpr int32_t kPoll = 3;
inline constexpr int32_t kWrite = 4;
inline constexpr int32_t kWakeOnWrite = 5;
inline constexpr int32_t kRead = 6;
inline constexpr int32_t kWakeOnRead = 7;
inline constexpr int32_t kWakeOnDoneIo = 8;
inline constexpr int32_t kDmaHostMap = 9;
inline constexpr int32_t kDmaHostUnmap = 10;
inline constexpr int32_t kCall = 11;
}  // namespace pipe_cmd

// Command page layout (struct goldfish_pipe_command).
namespace pipe_cmdbuf {
inline constexpr uint32_t kCmd = 0;
inline constexpr uint32_t kId = 4;
inline constexpr uint32_t kStatus = 8;
inline constexpr uint32_t kRwCount = 16;
inline constexpr uint32_t kRwConsumed = 20;
inline constexpr uint32_t kRwPtrs = 24;
constexpr uint32_t rw_sizes(uint32_t max) { return kRwPtrs + 8 * max; }
constexpr uint32_t rw_read_index(uint32_t max) { return kRwPtrs + 12 * max; }
inline constexpr uint32_t kDmaPaddr = 16;
inline constexpr uint32_t kDmaSize = 24;
}  // namespace pipe_cmdbuf

inline constexpr uint32_t kPipeDeviceVersion = 2;
inline constexpr uint32_t kPipeWindowSize = 0x2000;
inline constexpr uint32_t kPipeCommandBufferSize = 4096;
inline constexpr uint32_t kPipeMaxRwParams = (kPipeCommandBufferSize - pipe_cmdbuf::kRwPtrs - 4) / 12;
inline constexpr uint32_t kPipeMaxSignalled = 512;
inline constexpr uint32_t kPipeMaxId = 1u << 16;

class GoldfishPipe final : public MmioDevice {
public:
    // `core` must outlive the device (default: PipeCore::global()).
    GoldfishPipe(const GuestMemory& memory, IrqLine irq, PipeCore& core);
    GoldfishPipe(const GuestMemory& memory, IrqLine irq)
        : GoldfishPipe(memory, irq, PipeCore::global()) {}
    ~GoldfishPipe() override;

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // Device reset: every pipe closes (reason Reboot).
    void reset();
    // Closes every pipe (services get close()); for teardown.
    void close_all();

    size_t open_pipes() const;
    uint32_t driver_version() const;

private:
    class HwPipe;

    void signal_wake(HwPipe& pipe, unsigned flags);
    void close_from_host(HwPipe& pipe);
    void open_or_close(uint32_t id);
    void run_command(HwPipe& pipe);
    void do_rw(HwPipe& pipe, int32_t cmd);
    uint32_t get_signalled();
    void free_pipe(HwPipe& pipe, PipeCloseReason reason);
    void close_all_locked(PipeCloseReason reason);
    void set_status(const HwPipe& pipe, int32_t status) const;

    const GuestMemory& memory_;
    IrqLine irq_;
    PipeCore& core_;

    // All state below is protected by the pipe lock (core_.lock()).
    uint32_t driver_version_ = 0;
    uint64_t signal_buffer_addr_ = 0;
    uint32_t signal_buffer_count_ = 0;
    uint64_t open_buffer_addr_ = 0;
    std::vector<std::unique_ptr<HwPipe>> pipes_;  // indexed by id
    std::list<HwPipe*> signalled_;
    std::vector<AndroidPipeBuffer> buffers_;
    std::vector<HostRange> ranges_;
    std::vector<uint64_t> ptrs_;
    std::vector<uint32_t> sizes_;
};

}  // namespace van::devices::goldfish
