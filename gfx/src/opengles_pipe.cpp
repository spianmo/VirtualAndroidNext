// SPDX-License-Identifier: GPL-2.0-or-later
//
// The "opengles" service: the guest's QemuPipeStream (HostConnection) on a
// gfxstream RenderChannel. Guest writes go to the channel as one buffer per
// sendBuffers() call; replies come back in the chunks the render thread
// committed, and a partly consumed chunk waits for the next recvBuffers().
// Nothing blocks: a full or empty channel answers PIPE_ERROR_AGAIN, and the
// guest's wakeOn() becomes setWantedEvents(), whose event arrives on the
// render thread (with the channel's lock held) and reaches the guest through
// the waker.
#include <algorithm>
#include <cstring>

#include "renderer.h"

namespace van::gfx {

namespace {

using gfxstream::RenderChannel;
using ChannelState = RenderChannel::State;
using IoResult = RenderChannel::IoResult;

constexpr unsigned kCanRead = static_cast<unsigned>(ChannelState::CanRead);
constexpr unsigned kCanWrite = static_cast<unsigned>(ChannelState::CanWrite);
constexpr unsigned kStopped = static_cast<unsigned>(ChannelState::Stopped);
// Empty reply chunks tolerated in one recvBuffers() before it gives up.
constexpr int kMaxEmptyChunks = 64;

struct OpenglesPipe {
    ServiceContext* ctx;
    void* hwpipe;
    std::shared_ptr<RenderChannel> channel;
    RenderChannel::Buffer pending;  // reply bytes not yet given to the guest
    size_t pending_off = 0;

    bool has_pending() const { return pending_off < pending.size(); }
};

unsigned state_of(const RenderChannel& channel) { return static_cast<unsigned>(channel.state()); }

// From the render thread (channel lock held), from inside
// setWantedEvents()/setEventCallback() on the guest's thread, or from the
// renderer's stop helper (stopFromHost()).
void on_channel_event(Waker* waker, void* hwpipe, ChannelState events)
{
    const unsigned e = static_cast<unsigned>(events);
    unsigned wake = 0;
    if (e & kCanRead) wake |= PIPE_WAKE_READ;
    if (e & kCanWrite) wake |= PIPE_WAKE_WRITE;
    waker->wake(hwpipe, wake);
    if (e & kStopped) waker->close_from_host(hwpipe);
}

void* opengles_init(void* hwpipe, void* opaque, const char*)
{
    CallbackScope scope;
    auto* svc = static_cast<OpenglesService*>(opaque);
    if (!svc->ctx->accepting.load()) return nullptr;
    Waker* waker = svc->ctx->waker;
    std::shared_ptr<RenderChannel> channel = svc->renderer->create_channel(
        [waker, hwpipe](ChannelState events) { on_channel_event(waker, hwpipe, events); });
    if (!channel) {
        gfx_log(VAN_GFX_LOG_ERROR, "opengles: no render channel");
        return nullptr;
    }
    auto* p = new OpenglesPipe{svc->ctx, hwpipe, std::move(channel), {}, 0};
    svc->ctx->opengles_pipes.fetch_add(1);
    return p;
}

void opengles_close(void* pipe)
{
    CallbackScope scope;
    auto* p = static_cast<OpenglesPipe*>(pipe);
    // After stop() the channel calls no callback any more; then nothing
    // queued for this pipe may reach the transport.
    p->channel->stop();
    p->ctx->waker->forget(p->hwpipe);
    p->ctx->opengles_pipes.fetch_sub(1);
    delete p;
}

int opengles_send(void* pipe, const AndroidPipeBuffer* bufs, int count)
{
    CallbackScope scope;
    auto* p = static_cast<OpenglesPipe*>(pipe);
    size_t total = 0;
    for (int i = 0; i < count; i++) total += bufs[i].size;
    if (!total) return 0;
    if (total > (size_t{1} << 30)) return PIPE_ERROR_INVAL;
    RenderChannel::Buffer buffer;
    buffer.resize_noinit(total);
    size_t off = 0;
    for (int i = 0; i < count; i++) {
        if (!bufs[i].size) continue;
        std::memcpy(buffer.data() + off, bufs[i].data, bufs[i].size);
        off += bufs[i].size;
    }
    switch (p->channel->tryWrite(std::move(buffer))) {
    case IoResult::Ok:
        return static_cast<int>(total);
    case IoResult::TryAgain:
        return PIPE_ERROR_AGAIN;
    default:
        return PIPE_ERROR_IO;
    }
}

int opengles_recv(void* pipe, AndroidPipeBuffer* bufs, int count)
{
    CallbackScope scope;
    auto* p = static_cast<OpenglesPipe*>(pipe);
    size_t total = 0;
    int empty_chunks = 0;
    for (int i = 0; i < count; i++) {
        size_t off = 0;
        while (off < bufs[i].size) {
            if (!p->has_pending()) {
                p->pending.clear();
                p->pending_off = 0;
                const IoResult r = p->channel->tryRead(&p->pending);
                if (r != IoResult::Ok || (p->pending.empty() && ++empty_chunks > kMaxEmptyChunks)) {
                    if (total) return static_cast<int>(total);
                    return r == IoResult::Error ? PIPE_ERROR_IO : PIPE_ERROR_AGAIN;
                }
                continue;
            }
            const size_t n = std::min(bufs[i].size - off, p->pending.size() - p->pending_off);
            std::memcpy(bufs[i].data + off, p->pending.data() + p->pending_off, n);
            off += n;
            p->pending_off += n;
            total += n;
            if (total >= (size_t{1} << 30)) return static_cast<int>(total);
        }
    }
    return static_cast<int>(total);
}

unsigned opengles_poll(void* pipe)
{
    auto* p = static_cast<OpenglesPipe*>(pipe);
    const unsigned s = state_of(*p->channel);
    unsigned r = 0;
    if (p->has_pending() || (s & kCanRead)) r |= PIPE_POLL_IN;
    if (s & kCanWrite) r |= PIPE_POLL_OUT;
    if (s & kStopped) r |= PIPE_POLL_HUP;
    return r;
}

void opengles_wake_on(void* pipe, int flags)
{
    CallbackScope scope;
    auto* p = static_cast<OpenglesPipe*>(pipe);
    const unsigned s = state_of(*p->channel);
    unsigned now = 0;
    unsigned wanted = 0;
    if (flags & PIPE_WAKE_READ) {
        if (p->has_pending() || (s & kCanRead)) {
            now |= PIPE_WAKE_READ;
        } else {
            wanted |= kCanRead;
        }
    }
    if (flags & PIPE_WAKE_WRITE) {
        if (s & kCanWrite) {
            now |= PIPE_WAKE_WRITE;
        } else {
            wanted |= kCanWrite;
        }
    }
    p->ctx->waker->wake(p->hwpipe, now);
    if (s & kStopped) {
        p->ctx->waker->close_from_host(p->hwpipe);
    } else if (wanted) {
        // Fires the event at once (on this thread) if it became true since
        // the state was read.
        p->channel->setWantedEvents(static_cast<ChannelState>(wanted));
    }
}

}  // namespace

const AndroidPipeFuncs& opengles_pipe_funcs()
{
    static const AndroidPipeFuncs funcs = {
        opengles_init, opengles_close, opengles_send, opengles_recv,
        opengles_poll, opengles_wake_on, nullptr,     nullptr,
    };
    return funcs;
}

}  // namespace van::gfx
