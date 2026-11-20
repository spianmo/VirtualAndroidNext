// SPDX-License-Identifier: GPL-2.0-or-later
//
// AndroidPipe over vsock, after the previous VirtualAndroid project's
// va_vsock.c pipe-port bridge.
#include "van/devices/virtio/vsock_pipe.h"

#include <algorithm>
#include <atomic>
#include <memory>

#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

using goldfish::PipeCloseReason;
using goldfish::PipeConnection;
using goldfish::PipeCore;
using goldfish::PipeHw;
using goldfish::PipeLockGuard;

class VsockPipe final : public VsockStreamHandler, public PipeHw {
public:
    explicit VsockPipe(PipeCore& core) : PipeHw(core), conn_(core, *this) {}
    ~VsockPipe()
    {
        PipeLockGuard guard(core());
        conn_.close(PipeCloseReason::Error);  // no-op after on_closed()
    }

    // PipeHw: the pipe lock is held, on any thread.
    void signal_wake(unsigned flags) override
    {
        wake_.fetch_or(flags);
        if (VsockStream* s = stream_.load()) s->notify();
    }
    void close_from_host() override
    {
        host_closed_.store(true);
        if (VsockStream* s = stream_.load()) s->notify();
    }

    // VsockStreamHandler: the transport lock is held.
    void on_connected(VsockStream& s) override { stream_.store(&s); }

    size_t on_data(VsockStream& s, const uint8_t* data, size_t len) override
    {
        PipeLockGuard guard(core());
        // As the goldfish_pipe guest driver does: offer the rest again after
        // a short count (the connector string is always one), until the
        // service takes nothing. Only a WRITE wake resumes the stream then.
        size_t done = 0;
        while (done < len) {
            AndroidPipeBuffer b{const_cast<uint8_t*>(data + done), len - done};
            const int r = conn_.send(&b, 1);
            if (r > 0) {
                done += std::min(static_cast<size_t>(r), len - done);
                continue;
            }
            if (r == 0 || r == PIPE_ERROR_AGAIN) {
                conn_.wake_on(PIPE_WAKE_WRITE);  // the rest waits in the stream
                break;
            }
            // Unknown service, refused connection or I/O error.
            log(LogLevel::Debug, "vsock-pipe", "guest port %u: pipe failed (%d)", s.guest_port(), r);
            s.reset();
            return done;
        }
        pump(s);
        return done;
    }

    void on_writable(VsockStream& s) override
    {
        PipeLockGuard guard(core());
        pump(s);
    }

    void on_notify(VsockStream& s) override
    {
        PipeLockGuard guard(core());
        const unsigned wake = wake_.exchange(0);
        if (wake & PIPE_WAKE_WRITE) s.resume_read();
        if (s.established()) pump(s);
    }

    void on_closed(VsockStream& s, VsockCloseReason reason) override
    {
        (void)s;
        PipeLockGuard guard(core());
        stream_.store(nullptr);
        conn_.close(reason == VsockCloseReason::TransportReset ? PipeCloseReason::Reboot
                                                                : PipeCloseReason::Graceful);
    }

private:
    bool hung_up() { return host_closed_.load() || (conn_.poll() & PIPE_POLL_HUP); }

    // Service -> guest within the guest's credit (pipe lock held).
    void pump(VsockStream& s)
    {
        if (conn_.service().empty()) {
            // Still reading "pipe:<name>\0", or force-closed before that.
            if (host_closed_.load()) s.reset();
            return;
        }
        uint8_t buf[16 * 1024];
        for (int i = 0; i < 1024; i++) {
            const size_t space = s.write_space();
            if (!space) return;  // on_writable resumes
            AndroidPipeBuffer b{buf, std::min(space, sizeof(buf))};
            const int r = conn_.recv(&b, 1);
            if (r > 0) {
                s.write(buf, static_cast<size_t>(r));
                continue;
            }
            if (r == PIPE_ERROR_AGAIN && !hung_up()) {
                conn_.wake_on(PIPE_WAKE_READ);
                return;
            }
            // Closed by the host and drained, or an error: end of stream.
            s.close();
            return;
        }
        s.notify();  // a long burst: continue later
    }

    PipeConnection conn_;
    std::atomic<VsockStream*> stream_{nullptr};
    std::atomic<unsigned> wake_{0};
    std::atomic<bool> host_closed_{false};
};

}  // namespace

VsockAcceptFn vsock_pipe_acceptor(PipeCore& core)
{
    return [&core](VsockStream&) -> std::shared_ptr<VsockStreamHandler> {
        return std::make_shared<VsockPipe>(core);
    };
}

}  // namespace van::devices::virtio
