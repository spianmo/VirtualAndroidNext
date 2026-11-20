// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-vsock stream protocol, ported from the previous VirtualAndroid
// project's hw/android/services/va_vsock.c onto the device-model transport.
#include "van/devices/virtio/vsock.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdlib>
#include <cstring>

#include "van/devices/clock.h"
#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

template <typename T>
void put_le(uint8_t* p, T v)
{
    std::memcpy(p, &v, sizeof(T));  // little-endian host
}

template <typename T>
T get_le(const uint8_t* p)
{
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

constexpr const char* kLog = "virtio-vsock";

}  // namespace

namespace vsock {

void Header::encode(uint8_t out[kHeaderSize]) const
{
    put_le(out + 0, src_cid);
    put_le(out + 8, dst_cid);
    put_le(out + 16, src_port);
    put_le(out + 20, dst_port);
    put_le(out + 24, len);
    put_le(out + 28, type);
    put_le(out + 30, op);
    put_le(out + 32, flags);
    put_le(out + 36, buf_alloc);
    put_le(out + 40, fwd_cnt);
}

Header Header::decode(const uint8_t in[kHeaderSize])
{
    Header h;
    h.src_cid = get_le<uint64_t>(in + 0);
    h.dst_cid = get_le<uint64_t>(in + 8);
    h.src_port = get_le<uint32_t>(in + 16);
    h.dst_port = get_le<uint32_t>(in + 20);
    h.len = get_le<uint32_t>(in + 24);
    h.type = get_le<uint16_t>(in + 28);
    h.op = get_le<uint16_t>(in + 30);
    h.flags = get_le<uint32_t>(in + 32);
    h.buf_alloc = get_le<uint32_t>(in + 36);
    h.fwd_cnt = get_le<uint32_t>(in + 40);
    return h;
}

}  // namespace vsock

const char* vsock_close_reason_name(VsockCloseReason reason)
{
    switch (reason) {
    case VsockCloseReason::Local:
        return "local";
    case VsockCloseReason::Reset:
        return "reset";
    case VsockCloseReason::PeerClosed:
        return "peer-closed";
    case VsockCloseReason::Refused:
        return "refused";
    case VsockCloseReason::TransportReset:
        return "transport-reset";
    case VsockCloseReason::ProtocolError:
        return "protocol-error";
    }
    return "?";
}

// ---------------------------------------------------------------------------
// VsockStream: every call goes through the device under the transport lock.

VsockStream::State VsockStream::state() const
{
    State st = State::Closed;
    device_.locked([&](VirtioTransport&) { st = state_; });
    return st;
}

size_t VsockStream::write(const void* data, size_t len)
{
    size_t n = 0;
    device_.locked([&](VirtioTransport& t) {
        n = device_.stream_write(t, *this, static_cast<const uint8_t*>(data), len);
    });
    return n;
}

size_t VsockStream::write_space()
{
    size_t n = 0;
    device_.locked([&](VirtioTransport& t) {
        if (state_ == State::Established && t.driver_ok() && !(local_shutdown_ & vsock::kShutdownSend) &&
            !(peer_shutdown_ & vsock::kShutdownRcv)) {
            n = VirtioVsock::stream_space(*this);
            if (!n) device_.stream_blocked(t, *this);
        }
    });
    return n;
}

void VsockStream::shutdown(uint32_t flags)
{
    device_.locked([&](VirtioTransport& t) {
        if (state_ != State::Established) return;
        const uint32_t added = flags & vsock::kShutdownBoth & ~local_shutdown_;
        if (!added) return;
        local_shutdown_ |= added;
        if (local_shutdown_ == vsock::kShutdownBoth) {
            device_.stream_close(t, *this, VsockCloseReason::Local, vsock::kOpShutdown, vsock::kShutdownBoth);
            return;
        }
        device_.send_control(*this, vsock::kOpShutdown, local_shutdown_);
        device_.flush_rx(t);
    });
}

void VsockStream::close()
{
    device_.locked([&](VirtioTransport& t) {
        device_.stream_close(t, *this, VsockCloseReason::Local, vsock::kOpShutdown, vsock::kShutdownBoth);
    });
}

void VsockStream::reset()
{
    device_.locked([&](VirtioTransport& t) {
        device_.stream_close(t, *this, VsockCloseReason::Local, vsock::kOpRst, 0);
    });
}

void VsockStream::resume_read()
{
    device_.locked([&](VirtioTransport& t) {
        if (state_ != State::Established) return;
        paused_ = false;
        device_.stream_deliver(t, *this);
    });
}

size_t VsockStream::buffered() const
{
    size_t n = 0;
    device_.locked([&](VirtioTransport&) { n = rx_.size() - rx_off_; });
    return n;
}

void VsockStream::notify()
{
    notify_pending_.store(true, std::memory_order_release);
    device_.notify_requested_.store(true, std::memory_order_release);
    device_.post_notify();
}

// ---------------------------------------------------------------------------
// VirtioVsock

VirtioVsock::VirtioVsock(Options options) : options_(options), guest_cid_(options.guest_cid)
{
    if (options_.queue_size == 0) options_.queue_size = 128;
    if (options_.buf_alloc == 0) options_.buf_alloc = vsock::kDefaultBufAlloc;
    if (options_.max_queued_packets < 2) options_.max_queued_packets = 2;
}

VirtioVsock::~VirtioVsock()
{
    {
        // Under task_mutex_: post_notify() either counted its task before
        // this or sees unbinding_ and posts nothing.
        std::unique_lock lock(task_mutex_);
        unbinding_.store(true);
        if (!task_cv_.wait_for(lock, std::chrono::seconds(10), [this] { return tasks_in_flight_ == 0; })) {
            log(LogLevel::Error, kLog, "notification tasks still pending 10 s into destruction");
            std::abort();
        }
    }
    // No transport any more: close what is left so that handlers (and the
    // services behind them) see on_closed.
    close_all(VsockCloseReason::TransportReset);
}

void VirtioVsock::bind(VirtioHost* host)
{
    if (host) {
        unbinding_.store(false);
        link_.bind(host);
        return;
    }
    // The transport is going away: queued tasks become no-ops, running ones
    // finish against the still-alive transport.
    {
        std::unique_lock lock(task_mutex_);
        unbinding_.store(true);
        if (!task_cv_.wait_for(lock, std::chrono::seconds(10), [this] { return tasks_in_flight_ == 0; })) {
            log(LogLevel::Error, kLog, "notification tasks still pending 10 s into unbind");
            std::abort();
        }
    }
    link_.bind(nullptr);
}

bool VirtioVsock::locked(const std::function<void(VirtioTransport&)>& fn) const
{
    auto* self = const_cast<VirtioVsock*>(this);
    return link_.run([&](VirtioTransport& t) {
        self->depth_++;
        fn(t);
        if (self->depth_ == 1) self->process_notifications(t);
        self->depth_--;
    });
}

uint16_t VirtioVsock::queue_max_size(unsigned index) const
{
    return index == vsock::kQueueEvent ? 16 : options_.queue_size;
}

void VirtioVsock::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    uint8_t space[vsock::kConfigSize];
    put_le(space, guest_cid_.load());
    std::memcpy(dst, space + offset, len);
}

void VirtioVsock::listen(uint32_t host_port, VsockAcceptFn accept)
{
    std::lock_guard lock(listeners_mutex_);
    if (accept) {
        listeners_[host_port] = std::move(accept);
    } else {
        listeners_.erase(host_port);
    }
}

void VirtioVsock::unlisten(uint32_t host_port)
{
    std::lock_guard lock(listeners_mutex_);
    listeners_.erase(host_port);
}

bool VirtioVsock::listening(uint32_t host_port) const
{
    std::lock_guard lock(listeners_mutex_);
    return listeners_.count(host_port) != 0;
}

uint64_t VirtioVsock::guest_cid() const { return guest_cid_.load(); }

size_t VirtioVsock::connection_count() const
{
    size_t n = 0;
    if (!locked([&](VirtioTransport&) { n = streams_.size(); })) n = streams_.size();
    return n;
}

VirtioVsock::Stats VirtioVsock::stats() const
{
    Stats s;
    if (!locked([&](VirtioTransport&) { s = stats_; })) s = stats_;
    return s;
}

std::shared_ptr<VsockStream> VirtioVsock::find(uint32_t host_port, uint32_t guest_port) const
{
    auto it = streams_.find(Key{host_port, guest_port});
    return it == streams_.end() ? nullptr : it->second;
}

// ---- notifications ----

void VirtioVsock::post_notify()
{
    if (!options_.executor) return;
    if (task_posted_.exchange(true)) return;
    // Counts the task until the executor runs or destroys it.
    struct Token {
        VirtioVsock* device;
        explicit Token(VirtioVsock* d) : device(d) {}  // counted by post_notify()
        ~Token()
        {
            device->task_posted_.store(false);
            std::lock_guard lock(device->task_mutex_);
            if (--device->tasks_in_flight_ == 0) device->task_cv_.notify_all();
        }
        Token(const Token&) = delete;
        Token& operator=(const Token&) = delete;
    };
    std::shared_ptr<Token> token;
    {
        // The check and the count under one lock: an unbind or destruction
        // that sets unbinding_ either waits for this task or stops it here.
        std::lock_guard lock(task_mutex_);
        if (unbinding_.load()) {
            task_posted_.store(false);
            return;
        }
        tasks_in_flight_++;
        token = std::make_shared<Token>(this);
    }
    // Outside task_mutex_: a stopped executor destroys the task (and the
    // token, which takes the lock) inside post().
    options_.executor->post([this, token] {
        task_posted_.store(false);
        if (unbinding_.load()) return;
        locked([](VirtioTransport&) {});  // locked() delivers the notifications
    });
}

void VirtioVsock::process_notifications(VirtioTransport& t)
{
    (void)t;
    for (int round = 0; round < 16; round++) {
        if (!notify_requested_.exchange(false)) return;
        std::vector<std::shared_ptr<VsockStream>> due;
        for (auto& [key, s] : streams_) {
            if (s->notify_pending_.exchange(false)) due.push_back(s);
        }
        for (auto& s : due) {
            if (s->state_ == VsockStream::State::Closed) continue;
            std::shared_ptr<VsockStreamHandler> h = s->handler_;
            if (h) h->on_notify(*s);
        }
    }
    if (notify_requested_.load()) post_notify();  // a busy stream: continue later
}

// ---- device callbacks ----

void VirtioVsock::activate(VirtioTransport& t)
{
    depth_++;
    flush_rx(t);
    flush_event(t);
    if (depth_ == 1) process_notifications(t);
    depth_--;
}

void VirtioVsock::queue_notify(VirtioTransport& t, unsigned index)
{
    depth_++;
    switch (index) {
    case vsock::kQueueRx:
        flush_rx(t);
        if (tx_blocked_) {
            tx_blocked_ = false;
            handle_tx(t);
        }
        break;
    case vsock::kQueueTx:
        handle_tx(t);
        break;
    case vsock::kQueueEvent:
        flush_event(t);
        break;
    default:
        break;
    }
    if (depth_ == 1) process_notifications(t);
    depth_--;
}

void VirtioVsock::reset()
{
    close_all(VsockCloseReason::TransportReset);
    outbox_.clear();
    event_pending_ = false;
    tx_blocked_ = false;
}

void VirtioVsock::close_all(VsockCloseReason reason)
{
    std::map<Key, std::shared_ptr<VsockStream>> streams;
    streams.swap(streams_);
    for (auto& [key, s] : streams) {
        s->state_ = VsockStream::State::Closed;
        std::shared_ptr<VsockStreamHandler> h = std::move(s->handler_);
        if (!s->delivering_) {
            s->rx_.clear();
            s->rx_off_ = 0;
        }
        if (h) h->on_closed(*s, reason);
    }
}

void VirtioVsock::transport_reset(std::optional<uint64_t> new_guest_cid)
{
    const bool bound = locked([&](VirtioTransport& t) {
        close_all(VsockCloseReason::TransportReset);
        outbox_.clear();
        if (new_guest_cid) guest_cid_.store(*new_guest_cid);
        if (t.driver_ok()) {
            event_pending_ = true;
            flush_event(t);
        }
    });
    if (!bound && new_guest_cid) guest_cid_.store(*new_guest_cid);
}

std::shared_ptr<VsockStream> VirtioVsock::connect(uint32_t guest_port,
                                                  std::shared_ptr<VsockStreamHandler> handler)
{
    std::shared_ptr<VsockStream> out;
    if (!handler) return out;
    locked([&](VirtioTransport& t) {
        if (!t.driver_ok()) return;
        uint32_t port = 0;
        for (uint32_t tries = 0; tries < 1u << 16; tries++) {
            const uint32_t p = next_port_++;
            if (next_port_ == 0) next_port_ = vsock::kFirstEphemeralPort;
            if (streams_.count(Key{p, guest_port})) continue;
            if (listening(p)) continue;
            port = p;
            break;
        }
        if (!port) return;
        std::shared_ptr<VsockStream> s(new VsockStream(*this, port, guest_port));
        s->handler_ = std::move(handler);
        s->state_ = VsockStream::State::Connecting;
        streams_[Key{port, guest_port}] = s;
        send_control(*s, vsock::kOpRequest);
        flush_rx(t);
        out = s;
    });
    return out;
}

// ---- packets to the guest ----

vsock::Header VirtioVsock::stream_header(const VsockStream& s, uint16_t op) const
{
    vsock::Header h;
    h.src_cid = vsock::kHostCid;
    h.dst_cid = guest_cid_.load();
    h.src_port = s.host_port_;
    h.dst_port = s.guest_port_;
    h.type = vsock::kTypeStream;
    h.op = op;
    h.buf_alloc = options_.buf_alloc;
    h.fwd_cnt = s.fwd_cnt_;
    return h;
}

void VirtioVsock::queue_packet(const vsock::Header& h, std::vector<uint8_t> payload, bool connection)
{
    Packet p;
    p.header = h;
    p.payload = std::move(payload);
    p.connection = connection;
    outbox_.push_back(std::move(p));
}

void VirtioVsock::send_control(VsockStream& s, uint16_t op, uint32_t flags)
{
    vsock::Header h = stream_header(s, op);
    h.flags = flags;
    s.fwd_reported_ = s.fwd_cnt_;
    if (op == vsock::kOpRst) stats_.rst_sent++;
    queue_packet(h, {}, true);
}

void VirtioVsock::send_reply_rst(const vsock::Header& to)
{
    // From the address the guest used, so that its socket matches the RST.
    vsock::Header h;
    h.src_cid = to.dst_cid;
    h.dst_cid = to.src_cid;
    h.src_port = to.dst_port;
    h.dst_port = to.src_port;
    h.type = to.type;
    h.op = vsock::kOpRst;
    stats_.rst_sent++;
    queue_packet(h, {}, false);
}

void VirtioVsock::flush_rx(VirtioTransport& t)
{
    if (!t.driver_ok() || outbox_.empty()) return;
    SplitVirtqueue* q = t.queue(vsock::kQueueRx);
    if (!q) return;
    const GuestMemory& memory = t.memory();
    DescriptorChain chain;
    bool pushed = false;
    uint8_t hdr[vsock::kHeaderSize];
    while (!outbox_.empty()) {
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        if (chain.writable_bytes < vsock::kHeaderSize) {
            log(LogLevel::GuestError, kLog, "rx buffer of %" PRIu64 " bytes is too small", chain.writable_bytes);
            q->push(chain.head, 0);
            pushed = true;
            continue;
        }
        Packet& p = outbox_.front();
        const size_t remaining = p.payload.size() - p.offset;
        const size_t room = std::min<uint64_t>(chain.writable_bytes - vsock::kHeaderSize, vsock::kMaxPacketPayload);
        const size_t n = std::min(remaining, room);
        vsock::Header h = p.header;
        h.len = static_cast<uint32_t>(n);
        if (p.connection) {
            if (auto s = find(h.src_port, h.dst_port)) {
                h.fwd_cnt = s->fwd_cnt_;
                s->fwd_reported_ = s->fwd_cnt_;
            }
        }
        h.encode(hdr);
        bool ok = chain.write(memory, 0, hdr, sizeof(hdr)) == sizeof(hdr);
        if (ok && n) ok = chain.write(memory, vsock::kHeaderSize, p.payload.data() + p.offset, n) == n;
        q->push(chain.head, ok ? static_cast<uint32_t>(vsock::kHeaderSize + n) : 0);
        pushed = true;
        if (!ok) {
            log(LogLevel::GuestError, kLog, "rx buffer is not mapped");
            continue;  // the packet goes to the next buffer
        }
        stats_.rx_packets++;
        p.offset += n;
        if (p.offset >= p.payload.size()) outbox_.pop_front();
    }
    if (pushed) t.notify_used(vsock::kQueueRx);
}

void VirtioVsock::flush_event(VirtioTransport& t)
{
    if (!event_pending_ || !t.driver_ok()) return;
    SplitVirtqueue* q = t.queue(vsock::kQueueEvent);
    if (!q) return;
    DescriptorChain chain;
    while (event_pending_) {
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        uint8_t ev[4];
        put_le<uint32_t>(ev, vsock::kEventTransportReset);
        const bool ok = chain.writable_bytes >= sizeof(ev) &&
                        chain.write(t.memory(), 0, ev, sizeof(ev)) == sizeof(ev);
        q->push(chain.head, ok ? sizeof(ev) : 0);
        if (ok) event_pending_ = false;
    }
    t.notify_used(vsock::kQueueEvent);
}

// ---- packets from the guest ----

void VirtioVsock::handle_tx(VirtioTransport& t)
{
    const GuestMemory& memory = t.memory();
    DescriptorChain chain;
    for (;;) {
        if (!t.driver_ok()) return;
        if (outbox_.size() >= options_.max_queued_packets) {
            flush_rx(t);
            if (outbox_.size() >= options_.max_queued_packets) {
                tx_blocked_ = true;  // replies need rx buffers first
                break;
            }
        }
        SplitVirtqueue* q = t.queue(vsock::kQueueTx);
        if (!q) return;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        uint8_t raw[vsock::kHeaderSize];
        bool ok = chain.readable_bytes >= vsock::kHeaderSize &&
                  chain.read(memory, 0, raw, sizeof(raw)) == sizeof(raw);
        vsock::Header h;
        std::vector<uint8_t> payload;
        if (ok) {
            h = vsock::Header::decode(raw);
            const uint64_t available = chain.readable_bytes - vsock::kHeaderSize;
            if (h.len > available || h.len > vsock::kMaxPacketPayload) {
                log(LogLevel::GuestError, kLog, "packet length %u, %" PRIu64 " bytes present", h.len, available);
                ok = false;
            } else if (h.len) {
                payload.resize(h.len);
                ok = chain.read(memory, vsock::kHeaderSize, payload.data(), h.len) == h.len;
            }
        } else {
            log(LogLevel::GuestError, kLog, "tx buffer without a header");
        }
        q->push(chain.head, 0);
        t.notify_used(vsock::kQueueTx);
        if (!ok) {
            stats_.dropped++;
            continue;
        }
        stats_.tx_packets++;
        handle_packet(t, h, std::move(payload));
    }
    flush_rx(t);
}

void VirtioVsock::stream_peer_update(VsockStream& s, const vsock::Header& h)
{
    s.peer_buf_alloc_ = h.buf_alloc;
    s.peer_fwd_cnt_ = h.fwd_cnt;
    s.credit_requested_ = false;
}

void VirtioVsock::handle_packet(VirtioTransport& t, const vsock::Header& h, std::vector<uint8_t> payload)
{
    if (h.src_cid != guest_cid_.load()) {
        // Not from our guest: vhost-vsock drops these too.
        log(LogLevel::GuestError, kLog, "packet from CID %" PRIu64 " (guest is %" PRIu64 ")", h.src_cid,
            guest_cid_.load());
        stats_.dropped++;
        return;
    }
    if (h.dst_cid != vsock::kHostCid || h.type != vsock::kTypeStream) {
        if (h.op != vsock::kOpRst) send_reply_rst(h);
        return;
    }
    std::shared_ptr<VsockStream> s = find(h.dst_port, h.src_port);
    if (!s) {
        if (h.op == vsock::kOpRequest) {
            handle_request(t, h);
        } else if (h.op != vsock::kOpRst) {
            send_reply_rst(h);
        }
        return;
    }
    stream_peer_update(*s, h);
    switch (h.op) {
    case vsock::kOpResponse:
        if (s->state_ == VsockStream::State::Connecting) {
            s->state_ = VsockStream::State::Established;
            std::shared_ptr<VsockStreamHandler> handler = s->handler_;
            if (handler) handler->on_connected(*s);
        }
        break;
    case vsock::kOpRst:
        stream_close(t, *s,
                     s->state_ == VsockStream::State::Connecting ? VsockCloseReason::Refused
                                                                 : VsockCloseReason::Reset,
                     0, 0);
        return;
    case vsock::kOpShutdown:
        if (s->state_ != VsockStream::State::Established) {
            stream_close(t, *s, VsockCloseReason::ProtocolError, vsock::kOpRst, 0);
            return;
        }
        s->peer_shutdown_ |= h.flags & vsock::kShutdownBoth;
        stream_deliver(t, *s);
        break;
    case vsock::kOpRw: {
        if (s->state_ != VsockStream::State::Established) {
            stream_close(t, *s, VsockCloseReason::ProtocolError, vsock::kOpRst, 0);
            return;
        }
        if (payload.empty()) break;
        const size_t pending = s->rx_.size() - s->rx_off_;
        if (pending + payload.size() > options_.buf_alloc) {
            log(LogLevel::GuestError, kLog, "guest port %u overran the credit (%zu + %zu > %u)", s->guest_port_,
                pending, payload.size(), options_.buf_alloc);
            stream_close(t, *s, VsockCloseReason::ProtocolError, vsock::kOpRst, 0);
            return;
        }
        s->rx_cnt_ += static_cast<uint32_t>(payload.size());
        if (s->local_shutdown_ & vsock::kShutdownRcv) {
            s->fwd_cnt_ += static_cast<uint32_t>(payload.size());  // the host takes no more: discard
            stream_maybe_credit_update(t, *s);
            break;
        }
        if (s->rx_off_ == s->rx_.size()) {
            s->rx_ = std::move(payload);
            s->rx_off_ = 0;
        } else {
            s->rx_.insert(s->rx_.end(), payload.begin(), payload.end());
        }
        stream_deliver(t, *s);
        break;
    }
    case vsock::kOpCreditRequest:
        if (s->state_ == VsockStream::State::Established) send_control(*s, vsock::kOpCreditUpdate);
        break;
    case vsock::kOpCreditUpdate:
        break;
    case vsock::kOpRequest:
        // A second REQUEST on a live connection.
        stream_close(t, *s, VsockCloseReason::ProtocolError, vsock::kOpRst, 0);
        return;
    default:
        break;
    }
    if (s->state_ == VsockStream::State::Established && s->want_writable_ && stream_space(*s) > 0) {
        s->want_writable_ = false;
        std::shared_ptr<VsockStreamHandler> handler = s->handler_;
        if (handler) handler->on_writable(*s);
    }
    flush_rx(t);
}

void VirtioVsock::handle_request(VirtioTransport& t, const vsock::Header& h)
{
    VsockAcceptFn accept;
    {
        std::lock_guard lock(listeners_mutex_);
        auto it = listeners_.find(h.dst_port);
        if (it != listeners_.end()) accept = it->second;
    }
    if (!accept) {
        log(LogLevel::Debug, kLog, "guest port %u -> host port %u refused", h.src_port, h.dst_port);
        stats_.refused++;
        send_reply_rst(h);
        flush_rx(t);
        return;
    }
    const Key key{h.dst_port, h.src_port};
    std::shared_ptr<VsockStream> s(new VsockStream(*this, h.dst_port, h.src_port));
    s->peer_buf_alloc_ = h.buf_alloc;
    s->peer_fwd_cnt_ = h.fwd_cnt;
    s->state_ = VsockStream::State::Connecting;  // no I/O until RESPONSE is queued
    streams_[key] = s;
    std::shared_ptr<VsockStreamHandler> handler = accept(*s);
    auto it = streams_.find(key);
    if (!handler || it == streams_.end() || it->second != s || s->state_ != VsockStream::State::Connecting) {
        if (it != streams_.end() && it->second == s) streams_.erase(it);
        s->state_ = VsockStream::State::Closed;
        stats_.refused++;
        send_reply_rst(h);
        flush_rx(t);
        return;
    }
    s->handler_ = handler;
    s->state_ = VsockStream::State::Established;
    send_control(*s, vsock::kOpResponse);
    flush_rx(t);
    handler->on_connected(*s);
}

// ---- stream operations ----

size_t VirtioVsock::stream_space(const VsockStream& s)
{
    // Signed, as Linux: a peer that shrinks buf_alloc while bytes are in
    // flight leaves no space rather than a huge one.
    const int64_t space = int64_t{s.peer_buf_alloc_} - int64_t{static_cast<uint32_t>(s.tx_cnt_ - s.peer_fwd_cnt_)};
    return space > 0 ? static_cast<size_t>(space) : 0;
}

size_t VirtioVsock::stream_write(VirtioTransport& t, VsockStream& s, const uint8_t* data, size_t len)
{
    if (s.state_ != VsockStream::State::Established || !t.driver_ok() ||
        (s.local_shutdown_ & vsock::kShutdownSend) || (s.peer_shutdown_ & vsock::kShutdownRcv)) {
        return 0;
    }
    const size_t n = std::min(len, stream_space(s));
    for (size_t off = 0; off < n;) {
        const size_t chunk = std::min<size_t>(n - off, vsock::kMaxPacketPayload);
        vsock::Header h = stream_header(s, vsock::kOpRw);
        queue_packet(h, std::vector<uint8_t>(data + off, data + off + chunk), true);
        s.fwd_reported_ = s.fwd_cnt_;
        off += chunk;
    }
    s.tx_cnt_ += static_cast<uint32_t>(n);
    if (n < len) stream_blocked(t, s);
    flush_rx(t);
    return n;
}

void VirtioVsock::stream_blocked(VirtioTransport& t, VsockStream& s)
{
    s.want_writable_ = true;
    if (stream_space(s) == 0 && !s.credit_requested_) {
        send_control(s, vsock::kOpCreditRequest);
        s.credit_requested_ = true;
        flush_rx(t);
    }
}

void VirtioVsock::stream_maybe_credit_update(VirtioTransport& t, VsockStream& s)
{
    if (s.state_ != VsockStream::State::Established || s.fwd_cnt_ == s.fwd_reported_) return;
    // What the guest believes is free in our window.
    const uint32_t in_flight = s.rx_cnt_ - s.fwd_reported_;
    const uint32_t free_view = in_flight >= options_.buf_alloc ? 0 : options_.buf_alloc - in_flight;
    const uint32_t threshold = std::min<uint32_t>(vsock::kMaxPacketPayload, options_.buf_alloc / 2);
    if (free_view < threshold) {
        send_control(s, vsock::kOpCreditUpdate);
        flush_rx(t);
    }
}

void VirtioVsock::stream_deliver(VirtioTransport& t, VsockStream& s)
{
    if (s.delivering_) return;  // a re-entrant resume_read(): the outer loop continues
    s.delivering_ = true;
    while (s.state_ == VsockStream::State::Established && !s.paused_ && s.rx_off_ < s.rx_.size()) {
        std::shared_ptr<VsockStreamHandler> h = s.handler_;
        const size_t available = s.rx_.size() - s.rx_off_;
        size_t n = h ? h->on_data(s, s.rx_.data() + s.rx_off_, available) : available;
        if (s.state_ != VsockStream::State::Established) break;
        n = std::min(n, available);
        s.rx_off_ += n;
        s.fwd_cnt_ += static_cast<uint32_t>(n);
        if (n < available) s.paused_ = true;
    }
    s.delivering_ = false;
    if (s.state_ == VsockStream::State::Closed) {
        s.rx_.clear();
        s.rx_off_ = 0;
        return;
    }
    if (s.rx_off_ == s.rx_.size()) {
        s.rx_.clear();
        s.rx_off_ = 0;
    } else if (s.rx_off_ >= 64 * 1024) {
        s.rx_.erase(s.rx_.begin(), s.rx_.begin() + static_cast<std::ptrdiff_t>(s.rx_off_));
        s.rx_off_ = 0;
    }
    stream_maybe_credit_update(t, s);
    if (s.state_ != VsockStream::State::Established || s.rx_off_ != s.rx_.size()) return;
    // Everything received so far was consumed: report the guest's shutdown.
    if (s.peer_shutdown_ & ~s.shutdown_reported_) {
        s.shutdown_reported_ = s.peer_shutdown_;
        std::shared_ptr<VsockStreamHandler> h = s.handler_;
        if (h) h->on_shutdown(s, s.peer_shutdown_);
        if (s.state_ != VsockStream::State::Established) return;
    }
    if (s.peer_shutdown_ == vsock::kShutdownBoth) {
        // The guest closed its socket and waits for our RST.
        stream_close(t, s, VsockCloseReason::PeerClosed, vsock::kOpRst, 0);
    }
}

void VirtioVsock::stream_close(VirtioTransport& t, VsockStream& s, VsockCloseReason reason, uint16_t send_op,
                               uint32_t send_flags)
{
    if (s.state_ == VsockStream::State::Closed) return;
    const bool was_live = s.state_ == VsockStream::State::Established ||
                          (s.state_ == VsockStream::State::Connecting && send_op == vsock::kOpRst);
    s.state_ = VsockStream::State::Closed;
    if (send_op && was_live && t.driver_ok()) {
        vsock::Header h = stream_header(s, send_op);
        h.flags = send_flags;
        if (send_op == vsock::kOpRst) stats_.rst_sent++;
        queue_packet(h, {}, false);
    }
    auto it = streams_.find(Key{s.host_port_, s.guest_port_});
    std::shared_ptr<VsockStream> keep;
    if (it != streams_.end() && it->second.get() == &s) {
        keep = it->second;
        streams_.erase(it);
    }
    std::shared_ptr<VsockStreamHandler> h = std::move(s.handler_);
    if (!s.delivering_) {
        s.rx_.clear();
        s.rx_off_ = 0;
    }
    flush_rx(t);
    if (h) h->on_closed(s, reason);
}

}  // namespace van::devices::virtio
