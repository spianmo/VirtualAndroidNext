// SPDX-License-Identifier: GPL-2.0-or-later
//
// AndroidPipe core, ported from the previous VirtualAndroid project's
// hw/android/android_pipe.c (registry, connector, streams, built-in "zero"
// and "pingpong" services).
#include "van/devices/goldfish/pipe_core.h"

#include <algorithm>
#include <cstring>

#include "van/devices/log.h"

namespace van::devices::goldfish {
namespace {

// ---- built-in test services (as in the emulator) ----

void* zero_init(void* hwpipe, void*, const char*) { return hwpipe; }
void zero_close(void*) {}

int zero_send(void*, const AndroidPipeBuffer* bufs, int count)
{
    int total = 0;
    for (int i = 0; i < count; i++) total += static_cast<int>(bufs[i].size);
    return total;
}

int zero_recv(void*, AndroidPipeBuffer* bufs, int count)
{
    int total = 0;
    for (int i = 0; i < count; i++) {
        std::memset(bufs[i].data, 0, bufs[i].size);
        total += static_cast<int>(bufs[i].size);
    }
    return total;
}

unsigned zero_poll(void*) { return PIPE_POLL_IN | PIPE_POLL_OUT; }

void zero_wake_on(void* pipe, int flags)
{
    android_pipe_host_signal_wake(pipe, static_cast<unsigned>(flags) & (PIPE_WAKE_READ | PIPE_WAKE_WRITE));
}

struct PingPong {
    void* hwpipe = nullptr;
    std::vector<uint8_t> data;
    int wake_flags = 0;
};

void* pingpong_init(void* hwpipe, void*, const char*)
{
    auto* p = new PingPong;
    p->hwpipe = hwpipe;
    return p;
}

void pingpong_close(void* pipe) { delete static_cast<PingPong*>(pipe); }

int pingpong_send(void* pipe, const AndroidPipeBuffer* bufs, int count)
{
    auto* p = static_cast<PingPong*>(pipe);
    int total = 0;
    for (int i = 0; i < count; i++) {
        p->data.insert(p->data.end(), bufs[i].data, bufs[i].data + bufs[i].size);
        total += static_cast<int>(bufs[i].size);
    }
    if (total && (p->wake_flags & PIPE_WAKE_READ)) {
        p->wake_flags &= ~PIPE_WAKE_READ;
        android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_READ);
    }
    return total;
}

int pingpong_recv(void* pipe, AndroidPipeBuffer* bufs, int count)
{
    auto* p = static_cast<PingPong*>(pipe);
    int total = 0;
    for (int i = 0; i < count && !p->data.empty(); i++) {
        const size_t n = std::min(bufs[i].size, p->data.size());
        std::memcpy(bufs[i].data, p->data.data(), n);
        p->data.erase(p->data.begin(), p->data.begin() + static_cast<long>(n));
        total += static_cast<int>(n);
    }
    return total ? total : PIPE_ERROR_AGAIN;
}

unsigned pingpong_poll(void* pipe)
{
    auto* p = static_cast<PingPong*>(pipe);
    return PIPE_POLL_OUT | (p->data.empty() ? 0u : unsigned{PIPE_POLL_IN});
}

void pingpong_wake_on(void* pipe, int flags)
{
    auto* p = static_cast<PingPong*>(pipe);
    if ((flags & PIPE_WAKE_READ) && !p->data.empty()) {
        android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_READ);
        flags &= ~PIPE_WAKE_READ;
    }
    if (flags & PIPE_WAKE_WRITE) {
        android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_WRITE);
        flags &= ~PIPE_WAKE_WRITE;
    }
    p->wake_flags |= flags;
}

void pingpong_save(void* pipe, AndroidPipeStream* s)
{
    auto* p = static_cast<PingPong*>(pipe);
    android_pipe_stream_put_be32(s, static_cast<uint32_t>(p->data.size()));
    android_pipe_stream_put_buffer(s, p->data.data(), p->data.size());
}

void* pingpong_load(void* hwpipe, void* opaque, const char* args, AndroidPipeStream* s)
{
    auto* p = static_cast<PingPong*>(pingpong_init(hwpipe, opaque, args));
    const uint32_t len = android_pipe_stream_get_be32(s);
    p->data.resize(std::min<size_t>(len, s->data.size() - std::min(s->pos, s->data.size())));
    android_pipe_stream_get_buffer(s, p->data.data(), p->data.size());
    return p;
}

constexpr AndroidPipeFuncs kZeroFuncs = {
    zero_init, zero_close, zero_send, zero_recv, zero_poll, zero_wake_on, nullptr, nullptr,
};

constexpr AndroidPipeFuncs kPingPongFuncs = {
    pingpong_init, pingpong_close, pingpong_send, pingpong_recv,
    pingpong_poll, pingpong_wake_on, pingpong_save, pingpong_load,
};

}  // namespace

// ---------------------------------------------------------------------------
// PipeCore

PipeCore::PipeCore()
{
    add_type("zero", nullptr, &kZeroFuncs);
    add_type("pingpong", nullptr, &kPingPongFuncs);
}

PipeCore& PipeCore::global()
{
    static PipeCore core;
    return core;
}

bool PipeCore::add_type(const char* name, void* opaque, const AndroidPipeFuncs* funcs)
{
    if (!name || !*name || !funcs || !funcs->init || !funcs->close || !funcs->sendBuffers ||
        !funcs->recvBuffers || !funcs->poll || !funcs->wakeOn) {
        log(LogLevel::Error, "android_pipe", "invalid service registration");
        return false;
    }
    std::lock_guard lock(registry_mutex_);
    for (auto& s : services_) {
        if (s->name == name) {
            log(LogLevel::Warning, "android_pipe", "service '%s' registered twice, replacing", name);
            s->opaque = opaque;
            s->funcs = *funcs;
            return true;
        }
    }
    if (services_.size() >= kMaxServices) {
        log(LogLevel::Error, "android_pipe", "too many services, dropping '%s'", name);
        return false;
    }
    auto s = std::make_unique<Service>();
    s->name = name;
    s->opaque = opaque;
    s->funcs = *funcs;
    services_.push_back(std::move(s));
    return true;
}

const PipeCore::Service* PipeCore::find(std::string_view name) const
{
    std::lock_guard lock(registry_mutex_);
    for (const auto& s : services_) {
        if (s->name == name) return s.get();
    }
    return nullptr;
}

bool PipeCore::has_service(std::string_view name) const { return find(name) != nullptr; }

void PipeCore::lock()
{
    const std::thread::id self = std::this_thread::get_id();
    if (owner_.load(std::memory_order_acquire) == self) {
        depth_++;
        return;
    }
    lock_.lock();
    owner_.store(self, std::memory_order_release);
    depth_ = 1;
}

bool PipeCore::try_lock_for(std::chrono::nanoseconds timeout)
{
    const std::thread::id self = std::this_thread::get_id();
    if (owner_.load(std::memory_order_acquire) == self) {
        depth_++;
        return true;
    }
    // Polled, so lock() and unlock() keep a plain mutex (the guest's pipe
    // traffic takes them all the time; this is the rare bounded path)
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!lock_.try_lock()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    owner_.store(self, std::memory_order_release);
    depth_ = 1;
    return true;
}

void PipeCore::unlock()
{
    if (--depth_ == 0) {
        owner_.store(std::thread::id{}, std::memory_order_release);
        lock_.unlock();
    }
}

bool PipeCore::held_by_current_thread() const
{
    return owner_.load(std::memory_order_acquire) == std::this_thread::get_id();
}

// ---------------------------------------------------------------------------
// PipeConnection

PipeConnection::~PipeConnection() { close(PipeCloseReason::Error); }

void PipeConnection::close(PipeCloseReason reason)
{
    (void)reason;
    if (funcs_ && service_pipe_) {
        const AndroidPipeFuncs* funcs = funcs_;
        void* pipe = service_pipe_;
        funcs_ = nullptr;
        service_pipe_ = nullptr;
        funcs->close(pipe);
    }
    closed_ = true;
}

int PipeConnection::connector_send(const AndroidPipeBuffer* buffers, int count)
{
    int consumed = 0;
    bool found_zero = false;
    for (int i = 0; i < count && !found_zero; i++) {
        for (size_t n = 0; n < buffers[i].size; n++) {
            const uint8_t byte = buffers[i].data[n];
            if (name_buffer_.size() >= PipeCore::kMaxConnectorName) {
                log(LogLevel::GuestError, "android_pipe", "connector name too long");
                closed_ = true;
                return PIPE_ERROR_INVAL;
            }
            name_buffer_.push_back(static_cast<char>(byte));
            consumed++;
            if (byte == 0) {
                found_zero = true;
                break;
            }
        }
    }
    if (!found_zero) {
        return consumed;
    }

    std::string_view name(name_buffer_.data());
    if (name.substr(0, 5) == "pipe:") name.remove_prefix(5);
    std::string_view args;
    bool has_args = false;
    if (const size_t colon = name.find(':'); colon != std::string_view::npos) {
        args = name.substr(colon + 1);
        name = name.substr(0, colon);
        has_args = !args.empty();
    }
    const std::string service_name(name);
    const std::string service_args(args);
    const PipeCore::Service* svc = core_.find(service_name);
    if (!svc) {
        log(LogLevel::Info, "android_pipe", "connect to unknown service '%s'", service_name.c_str());
        closed_ = true;
        return PIPE_ERROR_INVAL;
    }
    void* svc_pipe = svc->funcs.init(hw_.as_hwpipe(), svc->opaque,
                                     has_args ? service_args.c_str() : nullptr);
    if (!svc_pipe) {
        log(LogLevel::Info, "android_pipe", "service '%s' refused '%s'", service_name.c_str(),
            service_args.c_str());
        closed_ = true;
        return PIPE_ERROR_INVAL;
    }
    funcs_ = &svc->funcs;
    service_pipe_ = svc_pipe;
    service_name_ = service_name;
    args_ = service_args;
    name_buffer_.clear();
    return consumed;
}

int PipeConnection::send(const AndroidPipeBuffer* buffers, int count)
{
    if (funcs_) {
        return funcs_->sendBuffers(service_pipe_, buffers, count);
    }
    if (closed_) {
        return PIPE_ERROR_IO;
    }
    const int consumed = connector_send(buffers, count);
    if (consumed <= 0 || !funcs_) {
        return consumed;
    }
    // Forward whatever followed the NUL in the same write.
    std::vector<AndroidPipeBuffer> rest;
    size_t skip = static_cast<size_t>(consumed);
    for (int i = 0; i < count; i++) {
        if (skip >= buffers[i].size) {
            skip -= buffers[i].size;
            continue;
        }
        rest.push_back(AndroidPipeBuffer{buffers[i].data + skip, buffers[i].size - skip});
        skip = 0;
    }
    if (rest.empty()) {
        return consumed;
    }
    const int ret = funcs_->sendBuffers(service_pipe_, rest.data(), static_cast<int>(rest.size()));
    return ret > 0 ? consumed + ret : consumed;
}

int PipeConnection::recv(AndroidPipeBuffer* buffers, int count)
{
    if (funcs_) {
        return funcs_->recvBuffers(service_pipe_, buffers, count);
    }
    return PIPE_ERROR_IO;
}

unsigned PipeConnection::poll()
{
    if (funcs_) {
        return funcs_->poll(service_pipe_);
    }
    return closed_ ? unsigned{PIPE_POLL_HUP} : unsigned{PIPE_POLL_OUT};
}

void PipeConnection::wake_on(int flags)
{
    if (funcs_) {
        funcs_->wakeOn(service_pipe_, flags);
    }
}

}  // namespace van::devices::goldfish

// ---------------------------------------------------------------------------
// C ABI (android_pipe.h)

using van::devices::goldfish::PipeCore;
using van::devices::goldfish::PipeHw;
using van::devices::goldfish::PipeLockGuard;

extern "C" {

void android_pipe_add_type(const char* serviceName, void* serviceOpaque,
                           const AndroidPipeFuncs* pipeFuncs)
{
    PipeCore::global().add_type(serviceName, serviceOpaque, pipeFuncs);
}

void android_pipe_host_close(void* hwpipe)
{
    if (!hwpipe) return;
    PipeHw* hw = PipeHw::from_hwpipe(hwpipe);
    PipeLockGuard guard(hw->core());
    hw->close_from_host();
}

void android_pipe_host_signal_wake(void* hwpipe, unsigned flags)
{
    if (!hwpipe) return;
    PipeHw* hw = PipeHw::from_hwpipe(hwpipe);
    PipeLockGuard guard(hw->core());
    hw->signal_wake(flags);
}

void android_pipe_stream_put_be32(AndroidPipeStream* s, uint32_t v)
{
    const uint8_t be[4] = {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16),
                           static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    s->data.insert(s->data.end(), be, be + 4);
}

uint32_t android_pipe_stream_get_be32(AndroidPipeStream* s)
{
    uint8_t be[4] = {};
    if (android_pipe_stream_get_buffer(s, be, sizeof(be)) != sizeof(be)) {
        return 0;
    }
    return (uint32_t{be[0]} << 24) | (uint32_t{be[1]} << 16) | (uint32_t{be[2]} << 8) | be[3];
}

void android_pipe_stream_put_buffer(AndroidPipeStream* s, const void* buf, size_t len)
{
    const auto* p = static_cast<const uint8_t*>(buf);
    s->data.insert(s->data.end(), p, p + len);
}

size_t android_pipe_stream_get_buffer(AndroidPipeStream* s, void* buf, size_t len)
{
    const size_t avail = s->data.size() - std::min(s->pos, s->data.size());
    if (len > avail) {
        s->error = true;
        len = avail;
    }
    if (len) std::memcpy(buf, s->data.data() + s->pos, len);
    s->pos += len;
    return len;
}

}  // extern "C"
