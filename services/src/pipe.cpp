// SPDX-License-Identifier: GPL-2.0-or-later
//
// The AndroidPipeFuncs behind every service, the per-pipe output queue and
// wake bookkeeping (the previous project's svc_fifo.c and the plumbing its
// services shared), and the shared context.
#include <algorithm>
#include <cstring>

#include "internal.h"

namespace van::services {

// ---- ByteFifo ----

void ByteFifo::push(const void* p, size_t n)
{
    if (!n) return;
    if (head_ && head_ >= data_.size() / 2) {
        data_.erase(data_.begin(), data_.begin() + static_cast<std::ptrdiff_t>(head_));
        head_ = 0;
    }
    const auto* b = static_cast<const uint8_t*>(p);
    data_.insert(data_.end(), b, b + n);
}

size_t ByteFifo::pop(void* dst, size_t n)
{
    n = std::min(n, size());
    if (n) std::memcpy(dst, data_.data() + head_, n);
    head_ += n;
    if (head_ == data_.size()) clear();
    return n;
}

// ---- Context ----

Context::Context(dev::goldfish::PipeCore& core_, const VanServicesHost* host_, Config config_,
                 dev::Scheduler* scheduler_)
    : core(core_), config(std::move(config_)), scheduler(scheduler_)
{
    if (host_ && host_->abi_version == VAN_SERVICES_HOST_ABI_VERSION) {
        host = *host_;
    } else if (host_) {
        log(LogLevel::Error, "services", "host ABI version %u, expected %u: using the null host",
            host_->abi_version, VAN_SERVICES_HOST_ABI_VERSION);
    }
    if (scheduler) {
        clock = &scheduler->clock();
    } else {
        own_clock = std::make_unique<dev::HostClock>();
        clock = own_clock.get();
    }
}

void Context::guest_event(VanGuestEvent event)
{
    switch (event) {
    case VAN_GUEST_EVENT_BOOT_PROPERTIES:
        status.boots++;
        status.heartbeats = 0;
        status.boot_completed = false;
        break;
    case VAN_GUEST_EVENT_HEARTBEAT:
        status.heartbeats++;
        break;
    case VAN_GUEST_EVENT_BOOT_COMPLETED:
        if (status.boot_completed) return;  // once per boot
        status.boot_completed = true;
        break;
    case VAN_GUEST_EVENT_CLIPBOARD_CONNECTED:
        break;
    }
    if (host.guest_event) host.guest_event(host.opaque, event);
}

// ---- PipeInstance ----

PipeInstance::PipeInstance(Context& ctx, void* hwpipe, size_t max_pending)
    : ctx_(ctx), hwpipe_(hwpipe), max_pending_(max_pending)
{
    ctx_.live++;
}

PipeInstance::~PipeInstance() { ctx_.live--; }

int PipeInstance::send(const AndroidPipeBuffer* buffers, int count)
{
    if (host_closed_) return PIPE_ERROR_IO;
    busy_++;
    size_t total = 0;
    for (int i = 0; i < count; i++) {
        if (!buffers[i].size) continue;
        if (!host_closed_) on_data(buffers[i].data, buffers[i].size);
        total += buffers[i].size;
    }
    if (--busy_ == 0 && close_pending_) {
        close_pending_ = false;
        android_pipe_host_close(hwpipe_);
    }
    return static_cast<int>(std::min<size_t>(total, 0x7fffffff));
}

int PipeInstance::recv(AndroidPipeBuffer* buffers, int count)
{
    size_t total = 0;
    for (int i = 0; i < count; i++) {
        const size_t n = out_.pop(buffers[i].data, buffers[i].size);
        total += n;
        if (n < buffers[i].size) break;
    }
    if (!total) return host_closed_ ? PIPE_ERROR_IO : PIPE_ERROR_AGAIN;
    return static_cast<int>(total);
}

unsigned PipeInstance::poll() const
{
    unsigned r = out_.empty() ? 0u : unsigned{PIPE_POLL_IN};
    r |= host_closed_ ? unsigned{PIPE_POLL_HUP} : unsigned{PIPE_POLL_OUT};
    return r;
}

void PipeInstance::wake_on(int flags)
{
    wanted_ |= static_cast<unsigned>(flags);
    unsigned now = 0;
    if ((flags & PIPE_WAKE_READ) && !out_.empty()) now |= PIPE_WAKE_READ;
    if (flags & PIPE_WAKE_WRITE) now |= PIPE_WAKE_WRITE;  // writes never block
    if ((flags & PIPE_WAKE_CLOSED) && host_closed_) now |= PIPE_WAKE_CLOSED;
    if (now) {
        wanted_ &= ~now;
        android_pipe_host_signal_wake(hwpipe_, now);
    }
}

bool PipeInstance::queue(std::string_view bytes)
{
    if (host_closed_ || bytes.empty()) return false;
    if (out_.size() + bytes.size() > max_pending_) {
        if (!overflow_logged_) {
            log(LogLevel::Warning, "services", "the guest is not reading a pipe: dropping output");
            overflow_logged_ = true;
        }
        return false;
    }
    out_.push(bytes.data(), bytes.size());
    if (wanted_ & PIPE_WAKE_READ) {
        wanted_ &= ~unsigned{PIPE_WAKE_READ};
        android_pipe_host_signal_wake(hwpipe_, PIPE_WAKE_READ);
    }
    return true;
}

void PipeInstance::close_from_host()
{
    if (host_closed_) return;
    host_closed_ = true;
    if (busy_) {
        close_pending_ = true;
        return;
    }
    android_pipe_host_close(hwpipe_);
}

// ---- AndroidPipeFuncs ----

namespace {

void* pipe_init(void* hwpipe, void* opaque, const char* args)
{
    auto* service = static_cast<PipeService*>(opaque);
    return service ? service->open(hwpipe, args) : nullptr;
}

void pipe_close(void* pipe) { delete static_cast<PipeInstance*>(pipe); }

int pipe_send(void* pipe, const AndroidPipeBuffer* buffers, int count)
{
    return static_cast<PipeInstance*>(pipe)->send(buffers, count);
}

int pipe_recv(void* pipe, AndroidPipeBuffer* buffers, int count)
{
    return static_cast<PipeInstance*>(pipe)->recv(buffers, count);
}

unsigned pipe_poll(void* pipe) { return static_cast<PipeInstance*>(pipe)->poll(); }

void pipe_wake_on(void* pipe, int flags) { static_cast<PipeInstance*>(pipe)->wake_on(flags); }

}  // namespace

// No snapshot hooks: a restored guest pipe is closed and the guest reopens.
const AndroidPipeFuncs kPipeFuncs = {
    pipe_init, pipe_close, pipe_send, pipe_recv, pipe_poll, pipe_wake_on, nullptr, nullptr,
};

}  // namespace van::services
