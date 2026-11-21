// SPDX-License-Identifier: GPL-2.0-or-later
//
// The "GLProcessPipe" and "refcount" services (services.h). Protocols as the
// stock guest's libOpenglSystemCommon (ProcessPipe) and gralloc use them.
#include <algorithm>
#include <cstring>

#include "services.h"

namespace van::gfx {

namespace {

// ---- GLProcessPipe -----------------------------------------------------------

constexpr int32_t kProcessPipeConfirm = 100;

struct ProcessPipe {
    ServiceContext* ctx;
    void* hwpipe;
    uint64_t puid;
    uint8_t confirm[4] = {};
    size_t confirm_len = 0;
    size_t reply_sent = sizeof(uint64_t);  // < 8 while the puid reply is pending
    bool want_read = false;
};

bool reply_pending(const ProcessPipe& p) { return p.reply_sent < sizeof(uint64_t); }

void* process_init(void* hwpipe, void* opaque, const char*)
{
    CallbackScope scope;
    auto* ctx = static_cast<ServiceContext*>(opaque);
    if (!ctx->accepting.load()) return nullptr;
    auto* p = new ProcessPipe{ctx, hwpipe, ctx->next_puid.fetch_add(1) + 1};
    ctx->hooks->process_created(p->puid);
    ctx->process_pipes.fetch_add(1);
    return p;
}

void process_close(void* pipe)
{
    CallbackScope scope;
    auto* p = static_cast<ProcessPipe*>(pipe);
    p->ctx->waker->forget(p->hwpipe);
    p->ctx->hooks->process_destroyed(p->puid);
    p->ctx->process_pipes.fetch_sub(1);
    delete p;
}

int process_send(void* pipe, const AndroidPipeBuffer* bufs, int count)
{
    CallbackScope scope;
    auto* p = static_cast<ProcessPipe*>(pipe);
    size_t total = 0;
    for (int i = 0; i < count; i++) {
        for (size_t n = 0; n < bufs[i].size && p->confirm_len < sizeof(p->confirm); n++) {
            p->confirm[p->confirm_len++] = bufs[i].data[n];
            if (p->confirm_len == sizeof(p->confirm)) {
                int32_t code;
                std::memcpy(&code, p->confirm, sizeof(code));
                if (code != kProcessPipeConfirm) {
                    gfx_log(VAN_GFX_LOG_WARNING, "GLProcessPipe: confirm code %d, expected %d", code,
                        kProcessPipeConfirm);
                }
                p->reply_sent = 0;
                if (p->want_read) {
                    p->want_read = false;
                    p->ctx->waker->wake(p->hwpipe, PIPE_WAKE_READ);
                }
            }
        }
        // Bytes after the confirm code carry no meaning; they are consumed.
        total += bufs[i].size;
    }
    return static_cast<int>(std::min<size_t>(total, 1u << 30));
}

int process_recv(void* pipe, AndroidPipeBuffer* bufs, int count)
{
    CallbackScope scope;
    auto* p = static_cast<ProcessPipe*>(pipe);
    if (!reply_pending(*p)) return PIPE_ERROR_AGAIN;
    uint8_t reply[sizeof(uint64_t)];
    std::memcpy(reply, &p->puid, sizeof(reply));
    int total = 0;
    for (int i = 0; i < count && reply_pending(*p); i++) {
        const size_t n = std::min(bufs[i].size, sizeof(reply) - p->reply_sent);
        std::memcpy(bufs[i].data, reply + p->reply_sent, n);
        p->reply_sent += n;
        total += static_cast<int>(n);
    }
    return total;
}

unsigned process_poll(void* pipe)
{
    auto* p = static_cast<ProcessPipe*>(pipe);
    return PIPE_POLL_OUT | (reply_pending(*p) ? unsigned{PIPE_POLL_IN} : 0u);
}

void process_wake_on(void* pipe, int flags)
{
    CallbackScope scope;
    auto* p = static_cast<ProcessPipe*>(pipe);
    unsigned now = 0;
    if (flags & PIPE_WAKE_READ) {
        if (reply_pending(*p)) {
            now |= PIPE_WAKE_READ;
        } else {
            p->want_read = true;
        }
    }
    if (flags & PIPE_WAKE_WRITE) now |= PIPE_WAKE_WRITE;
    p->ctx->waker->wake(p->hwpipe, now);
}

// ---- refcount ----------------------------------------------------------------

struct RefcountPipe {
    ServiceContext* ctx;
    void* hwpipe;
    uint8_t handle[4] = {};
    size_t have = 0;
};

void* refcount_init(void* hwpipe, void* opaque, const char*)
{
    CallbackScope scope;
    auto* ctx = static_cast<ServiceContext*>(opaque);
    if (!ctx->accepting.load()) return nullptr;
    auto* p = new RefcountPipe{ctx, hwpipe};
    ctx->refcount_pipes.fetch_add(1);
    return p;
}

void refcount_close(void* pipe)
{
    CallbackScope scope;
    auto* p = static_cast<RefcountPipe*>(pipe);
    p->ctx->waker->forget(p->hwpipe);
    if (p->have == sizeof(p->handle)) {
        uint32_t handle;
        std::memcpy(&handle, p->handle, sizeof(handle));
        if (handle) p->ctx->hooks->color_buffer_unreferenced(handle);
    }
    p->ctx->refcount_pipes.fetch_sub(1);
    delete p;
}

int refcount_send(void* pipe, const AndroidPipeBuffer* bufs, int count)
{
    CallbackScope scope;
    auto* p = static_cast<RefcountPipe*>(pipe);
    size_t total = 0;
    for (int i = 0; i < count; i++) {
        const size_t n = std::min(bufs[i].size, sizeof(p->handle) - p->have);
        std::memcpy(p->handle + p->have, bufs[i].data, n);
        p->have += n;
        total += bufs[i].size;
    }
    return static_cast<int>(std::min<size_t>(total, 1u << 30));
}

int refcount_recv(void*, AndroidPipeBuffer*, int)
{
    // The guest never reads this pipe.
    return PIPE_ERROR_IO;
}

unsigned refcount_poll(void*) { return PIPE_POLL_OUT; }

void refcount_wake_on(void* pipe, int flags)
{
    CallbackScope scope;
    auto* p = static_cast<RefcountPipe*>(pipe);
    if (flags & PIPE_WAKE_WRITE) p->ctx->waker->wake(p->hwpipe, PIPE_WAKE_WRITE);
}

}  // namespace

const AndroidPipeFuncs& process_pipe_funcs()
{
    static const AndroidPipeFuncs funcs = {
        process_init, process_close, process_send, process_recv,
        process_poll, process_wake_on, nullptr,      nullptr,
    };
    return funcs;
}

const AndroidPipeFuncs& refcount_pipe_funcs()
{
    static const AndroidPipeFuncs funcs = {
        refcount_init, refcount_close, refcount_send, refcount_recv,
        refcount_poll, refcount_wake_on, nullptr,     nullptr,
    };
    return funcs;
}

}  // namespace van::gfx
