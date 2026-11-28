// SPDX-License-Identifier: GPL-2.0-only
//
// goldfish_pipe v2: ported from the previous VirtualAndroid project's
// hw/android/goldfish_pipe.c (ported from the Android emulator's
// hw/misc/goldfish_pipe.c, Copyright (c) 2011-2016 The Android Open Source
// Project, 2014 Linaro, 2015 Intel; GPL-2.0).
#include "van/devices/goldfish/pipe.h"

#include <algorithm>
#include <cinttypes>

#include "van/devices/log.h"

namespace van::devices::goldfish {

class GoldfishPipe::HwPipe final : public PipeHw {
public:
    HwPipe(GoldfishPipe& dev, uint32_t id, uint64_t command_buffer, uint32_t max_count)
        : PipeHw(dev.core_), dev(dev), id(id), command_buffer(command_buffer), rw_params_max_count(max_count)
    {
    }
    ~HwPipe() = default;

    void signal_wake(unsigned flags) override { dev.signal_wake(*this, flags); }
    void close_from_host() override { dev.close_from_host(*this); }

    GoldfishPipe& dev;
    uint32_t id;
    uint64_t command_buffer;
    uint32_t rw_params_max_count;
    bool closed = false;     // closed by the host
    uint8_t wanted = 0;      // PIPE_WAKE_* the guest waits for
    uint8_t signalled = 0;   // PIPE_WAKE_* not yet reported to the guest
    bool on_list = false;
    std::list<HwPipe*>::iterator list_pos;
    std::unique_ptr<PipeConnection> conn;
};

GoldfishPipe::GoldfishPipe(const GuestMemory& memory, IrqLine irq, PipeCore& core)
    : memory_(memory), irq_(irq), core_(core)
{
    buffers_.reserve(kPipeMaxRwParams);
    ptrs_.resize(kPipeMaxRwParams);
    sizes_.resize(kPipeMaxRwParams);
}

GoldfishPipe::~GoldfishPipe() { close_all(); }

void GoldfishPipe::set_status(const HwPipe& pipe, int32_t status) const
{
    memory_.store<int32_t>(pipe.command_buffer + pipe_cmdbuf::kStatus, status);
}

// ---- wake list (pipe lock held) ----

void GoldfishPipe::signal_wake(HwPipe& pipe, unsigned flags)
{
    pipe.signalled |= static_cast<uint8_t>(flags);
    pipe.wanted &= static_cast<uint8_t>(~flags);
    if (!pipe.on_list) {
        pipe.list_pos = signalled_.insert(signalled_.end(), &pipe);
        pipe.on_list = true;
    }
    irq_.raise();
}

void GoldfishPipe::close_from_host(HwPipe& pipe)
{
    if (!pipe.closed) {
        pipe.closed = true;
        signal_wake(pipe, PIPE_WAKE_CLOSED);
    }
}

// ---- pipe lifetime ----

void GoldfishPipe::free_pipe(HwPipe& pipe, PipeCloseReason reason)
{
    std::unique_ptr<HwPipe> owned = std::move(pipes_[pipe.id]);
    // The service may still signal or close the pipe from its close().
    owned->conn->close(reason);
    if (owned->on_list) {
        signalled_.erase(owned->list_pos);
        owned->on_list = false;
    }
    if (signalled_.empty()) irq_.lower();
}

void GoldfishPipe::close_all_locked(PipeCloseReason reason)
{
    for (auto& p : pipes_) {
        if (p) free_pipe(*p, reason);
    }
    pipes_.clear();
    signalled_.clear();
    irq_.lower();
}

void GoldfishPipe::open_or_close(uint32_t id)
{
    using namespace pipe_cmdbuf;
    if (!open_buffer_addr_) {
        log(LogLevel::GuestError, "goldfish_pipe", "open before the open buffer was set");
        return;
    }
    uint64_t cmdbuf = 0;
    uint32_t max_count = 0;
    int32_t cmd = 0;
    int32_t cmd_id = -1;
    if (!memory_.load(open_buffer_addr_, cmdbuf) || !memory_.load(open_buffer_addr_ + 8, max_count) ||
        !memory_.load(cmdbuf + kCmd, cmd) || !memory_.load(cmdbuf + kId, cmd_id)) {
        log(LogLevel::GuestError, "goldfish_pipe", "open buffers unmapped");
        return;
    }
    if (cmd_id != static_cast<int32_t>(id) || max_count < 1 || max_count > kPipeMaxRwParams ||
        !memory_.host_pointer(cmdbuf, kPipeCommandBufferSize, true)) {
        memory_.store<int32_t>(cmdbuf + kStatus, PIPE_ERROR_INVAL);
        return;
    }
    if (cmd == pipe_cmd::kClose) {
        memory_.store<int32_t>(cmdbuf + kStatus, 0);  // closing a closed pipe is fine
        return;
    }
    if (cmd != pipe_cmd::kOpen) {
        memory_.store<int32_t>(cmdbuf + kStatus, PIPE_ERROR_INVAL);
        return;
    }
    if (id >= kPipeMaxId) {
        memory_.store<int32_t>(cmdbuf + kStatus, PIPE_ERROR_NOMEM);
        return;
    }
    if (id >= pipes_.size()) {
        const size_t grown = std::max<size_t>({size_t{id} + 1, size_t{64}, pipes_.size() * 2});
        pipes_.resize(std::min<size_t>(grown, kPipeMaxId));
    }
    auto pipe = std::make_unique<HwPipe>(*this, id, cmdbuf, max_count);
    pipe->conn = std::make_unique<PipeConnection>(core_, *pipe);
    pipes_[id] = std::move(pipe);
    memory_.store<int32_t>(cmdbuf + kStatus, 0);
}

// ---- commands ----

void GoldfishPipe::do_rw(HwPipe& pipe, int32_t cmd)
{
    using namespace pipe_cmdbuf;
    const bool will_modify = cmd != pipe_cmd::kWrite;
    const bool is_call = cmd == pipe_cmd::kCall;
    const uint64_t cb = pipe.command_buffer;
    const uint32_t max = pipe.rw_params_max_count;
    int32_t status = 0;
    int32_t consumed = 0;

    memory_.store<int32_t>(cb + kRwConsumed, 0);
    uint32_t count = 0;
    memory_.load(cb + kRwCount, count);
    count = std::min(count, max);
    if (!count) {
        set_status(pipe, PIPE_ERROR_INVAL);
        return;
    }
    memory_.read(cb + kRwPtrs, ptrs_.data(), count * sizeof(uint64_t));
    memory_.read(cb + rw_sizes(max), sizes_.data(), count * sizeof(uint32_t));

    uint32_t read_index;
    if (is_call) {
        read_index = 0;
        memory_.load(cb + rw_read_index(max), read_index);
        read_index = std::min(read_index, count);
    } else {
        read_index = will_modify ? 0 : count;
    }

    // The buffers to send [0, read_index) and to receive into the rest, each
    // part looked up at once (a transfer is up to a page per buffer; pages
    // whose host memory is contiguous become one buffer).
    ranges_.clear();
    size_t bad = memory_.host_buffers(ptrs_.data(), sizes_.data(), read_index, will_modify, ranges_);
    const size_t send_ranges = ranges_.size();
    if (bad == read_index) {
        bad = memory_.host_buffers(ptrs_.data() + read_index, sizes_.data() + read_index, count - read_index,
                                   will_modify, ranges_);
        bad = bad == count - read_index ? count : read_index + bad;
    }
    if (bad != count) {
        log(LogLevel::GuestError, "goldfish_pipe", "bad buffer 0x%" PRIx64 "+%u", ptrs_[bad], sizes_[bad]);
        memory_.store<int32_t>(cb + kRwConsumed, 0);
        set_status(pipe, PIPE_ERROR_INVAL);
        return;
    }
    buffers_.clear();
    for (const HostRange& r : ranges_) buffers_.push_back(AndroidPipeBuffer{r.data, r.size});

    if (send_ranges) {
        status = pipe.conn->send(buffers_.data(), static_cast<int>(send_ranges));
        if (status > 0) consumed += status;
    }
    if (status >= 0 && send_ranges < buffers_.size()) {
        status = pipe.conn->recv(buffers_.data() + send_ranges, static_cast<int>(buffers_.size() - send_ranges));
        if (status > 0) consumed += status;
    }
    if (is_call) {
        status = consumed > 0 ? 0 : status;
    } else {
        consumed = status < 0 ? 0 : status;
    }
    memory_.store<int32_t>(cb + kRwConsumed, consumed);
    set_status(pipe, status);
}

void GoldfishPipe::run_command(HwPipe& pipe)
{
    int32_t cmd = 0;
    memory_.load(pipe.command_buffer + pipe_cmdbuf::kCmd, cmd);
    if (pipe.closed && cmd != pipe_cmd::kClose) {
        set_status(pipe, PIPE_ERROR_IO);
        return;
    }
    switch (cmd) {
    case pipe_cmd::kClose:
        set_status(pipe, 0);
        free_pipe(pipe, PipeCloseReason::Graceful);  // destroys `pipe`
        break;
    case pipe_cmd::kPoll:
        set_status(pipe, static_cast<int32_t>(pipe.conn->poll()));
        break;
    case pipe_cmd::kRead:
    case pipe_cmd::kWrite:
    case pipe_cmd::kCall:
        do_rw(pipe, cmd);
        break;
    case pipe_cmd::kWakeOnRead:
    case pipe_cmd::kWakeOnWrite: {
        const uint8_t flag = cmd == pipe_cmd::kWakeOnRead ? PIPE_WAKE_READ : PIPE_WAKE_WRITE;
        set_status(pipe, 0);
        if (!(pipe.wanted & flag)) {
            pipe.wanted |= flag;
            pipe.conn->wake_on(pipe.wanted);
        }
        break;
    }
    case pipe_cmd::kDmaHostMap:
    case pipe_cmd::kDmaHostUnmap:
        // Goldfish DMA regions are only used by the GL encoder when the
        // renderer advertises GL DMA, which it does not: accept.
        set_status(pipe, 0);
        break;
    default:
        log(LogLevel::GuestError, "goldfish_pipe", "unknown command %d", cmd);
        set_status(pipe, PIPE_ERROR_INVAL);
        break;
    }
}

uint32_t GoldfishPipe::get_signalled()
{
    const uint32_t max = std::min(signal_buffer_count_, kPipeMaxSignalled);
    uint32_t count = 0;
    while (count < max && !signalled_.empty()) {
        HwPipe* pipe = signalled_.front();
        signalled_.pop_front();
        pipe->on_list = false;
        const uint32_t entry[2] = {pipe->id, pipe->signalled};
        pipe->signalled = 0;
        if (!memory_.write(signal_buffer_addr_ + 8 * uint64_t{count}, entry, sizeof(entry))) {
            log(LogLevel::GuestError, "goldfish_pipe", "signal buffer unmapped");
        }
        count++;
    }
    if (signalled_.empty()) irq_.lower();
    return count;
}

// ---- MMIO ----

uint64_t GoldfishPipe::mmio_read(uint64_t offset, unsigned size)
{
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_pipe", "read 0x%" PRIx64 " size %u", offset, size);
        return 0;
    }
    PipeLockGuard guard(core_);
    switch (offset) {
    case pipe_reg::kVersion:
        // Issued at probe: drop stale pipes of a previous boot.
        close_all_locked(PipeCloseReason::Reboot);
        signal_buffer_addr_ = 0;
        signal_buffer_count_ = 0;
        open_buffer_addr_ = 0;
        if (driver_version_ < 3) {
            log(LogLevel::Warning, "goldfish_pipe", "guest driver version %u has no v2 support",
                driver_version_);
        }
        return kPipeDeviceVersion;
    case pipe_reg::kGetSignalled:
        return get_signalled();
    default:
        log(LogLevel::GuestError, "goldfish_pipe", "read of unknown register 0x%" PRIx64, offset);
        return 0;
    }
}

void GoldfishPipe::mmio_write(uint64_t offset, unsigned size, uint64_t value)
{
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_pipe", "write 0x%" PRIx64 " size %u", offset, size);
        return;
    }
    const auto v = static_cast<uint32_t>(value);
    PipeLockGuard guard(core_);
    switch (offset) {
    case pipe_reg::kCmd:
        if (v < pipes_.size() && pipes_[v]) {
            run_command(*pipes_[v]);
        } else {
            open_or_close(v);
        }
        break;
    case pipe_reg::kSignalBufferHigh:
        signal_buffer_addr_ = (signal_buffer_addr_ & 0xffffffffu) | (uint64_t{v} << 32);
        break;
    case pipe_reg::kSignalBuffer:
        signal_buffer_addr_ = (signal_buffer_addr_ & ~uint64_t{0xffffffff}) | v;
        break;
    case pipe_reg::kSignalBufferCount:
        signal_buffer_count_ = v;
        break;
    case pipe_reg::kOpenBufferHigh:
        open_buffer_addr_ = (open_buffer_addr_ & 0xffffffffu) | (uint64_t{v} << 32);
        break;
    case pipe_reg::kOpenBuffer:
        open_buffer_addr_ = (open_buffer_addr_ & ~uint64_t{0xffffffff}) | v;
        break;
    case pipe_reg::kVersion:
        driver_version_ = v;
        break;
    default:
        log(LogLevel::GuestError, "goldfish_pipe", "write of unknown register 0x%" PRIx64, offset);
        break;
    }
}

void GoldfishPipe::reset()
{
    PipeLockGuard guard(core_);
    close_all_locked(PipeCloseReason::Reboot);
    signal_buffer_addr_ = 0;
    signal_buffer_count_ = 0;
    open_buffer_addr_ = 0;
    driver_version_ = 0;
}

void GoldfishPipe::close_all()
{
    PipeLockGuard guard(core_);
    close_all_locked(PipeCloseReason::Reboot);
}

size_t GoldfishPipe::open_pipes() const
{
    PipeLockGuard guard(core_);
    size_t n = 0;
    for (const auto& p : pipes_) n += p != nullptr;
    return n;
}

uint32_t GoldfishPipe::driver_version() const
{
    PipeLockGuard guard(core_);
    return driver_version_;
}

}  // namespace van::devices::goldfish
