// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-vsock (virtio 1.x, section 5.10), stream sockets only, with the
// host end of every connection in this process. The protocol logic follows
// the previous VirtualAndroid project's hw/android/services/va_vsock.c; the
// guest side is Linux's net/vmw_vsock/virtio_transport{,_common}.c.
//
// The guest (CID Options::guest_cid, 77 on the stock emulator) talks to the
// host, CID 2:
//  - guest -> host: REQUEST to a host port with a listener (listen()) is
//    answered with RESPONSE and becomes a VsockStream; every other port is
//    refused with RST (the stock images probe port 5001 and require it to
//    fail). The board serves AndroidPipe services on port 5000
//    (vsock_pipe.h).
//  - host -> guest: connect() sends REQUEST to a guest port (adbd listens on
//    5555) and reports RESPONSE or RST to the stream's handler.
//
// Flow control is the virtio-vsock credit scheme in both directions: the
// host writes at most the guest's buf_alloc minus the bytes in flight
// (tx_cnt - peer fwd_cnt) and asks for credit (CREDIT_REQUEST) when it has
// none; the guest may send at most Options::buf_alloc unconsumed bytes per
// connection (a guest that overruns it is reset). Bytes a handler does not
// take stay buffered (they keep counting against the guest's credit) until
// VsockStream::resume_read(); consumed bytes advance fwd_cnt, which goes back
// in every header and in a CREDIT_UPDATE once the guest's view of the free
// space drops below min(64 KiB, buf_alloc / 2), or when the guest asks.
//
// Threading: everything runs under the transport lock (re-entrant). Handler
// callbacks run there too, on the thread that drove the device (a vCPU in a
// queue notification, an executor task, or a host thread inside a host API
// call); they must not block and may call the stream API again.
// VsockStream::notify() is the only call that may be made with foreign
// locks held (it never takes the transport lock); without an executor its
// notification is delivered at the device's next activity.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "van/devices/event_loop.h"
#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace vsock {
inline constexpr uint64_t kHostCid = 2;
inline constexpr uint64_t kDefaultGuestCid = 77;  // the stock emulator's guest-cid
inline constexpr uint32_t kPipePort = 5000;       // AndroidPipe services ("pipe:<svc>")
inline constexpr uint32_t kPingPort = 5001;       // probed by the guest; must be refused
inline constexpr uint32_t kAdbGuestPort = 5555;   // adbd in the guest
inline constexpr uint32_t kFirstEphemeralPort = 49152;

inline constexpr uint32_t kHeaderSize = 44;  // struct virtio_vsock_hdr
inline constexpr uint32_t kConfigSize = 8;   // le64 guest_cid
inline constexpr uint32_t kMaxPacketPayload = 64 * 1024;  // VIRTIO_VSOCK_MAX_PKT_BUF_SIZE
inline constexpr uint32_t kDefaultBufAlloc = 256 * 1024;  // as Linux's default buffer size

inline constexpr unsigned kQueueRx = 0;
inline constexpr unsigned kQueueTx = 1;
inline constexpr unsigned kQueueEvent = 2;

inline constexpr uint16_t kTypeStream = 1;
inline constexpr uint16_t kTypeSeqpacket = 2;

inline constexpr uint16_t kOpInvalid = 0;
inline constexpr uint16_t kOpRequest = 1;
inline constexpr uint16_t kOpResponse = 2;
inline constexpr uint16_t kOpRst = 3;
inline constexpr uint16_t kOpShutdown = 4;
inline constexpr uint16_t kOpRw = 5;
inline constexpr uint16_t kOpCreditUpdate = 6;
inline constexpr uint16_t kOpCreditRequest = 7;

inline constexpr uint32_t kShutdownRcv = 1;
inline constexpr uint32_t kShutdownSend = 2;
inline constexpr uint32_t kShutdownBoth = kShutdownRcv | kShutdownSend;

inline constexpr uint32_t kEventTransportReset = 0;

// struct virtio_vsock_hdr, host byte order.
struct Header {
    uint64_t src_cid = 0;
    uint64_t dst_cid = 0;
    uint32_t src_port = 0;
    uint32_t dst_port = 0;
    uint32_t len = 0;
    uint16_t type = 0;
    uint16_t op = 0;
    uint32_t flags = 0;
    uint32_t buf_alloc = 0;
    uint32_t fwd_cnt = 0;

    void encode(uint8_t out[kHeaderSize]) const;
    static Header decode(const uint8_t in[kHeaderSize]);
};
}  // namespace vsock

enum class VsockCloseReason {
    Local,           // close() or reset() by the host
    Reset,           // the guest sent RST
    PeerClosed,      // the guest shut down both directions
    Refused,         // the guest answered a connect() with RST
    TransportReset,  // device reset by the driver, or transport_reset()
    ProtocolError,   // the guest broke the protocol (credit overrun, ...)
};

const char* vsock_close_reason_name(VsockCloseReason reason);

class VirtioVsock;
class VsockStream;

// Host-side callbacks of one connection (see the threading rules above).
class VsockStreamHandler {
public:
    virtual ~VsockStreamHandler() = default;
    // A connect() was accepted by the guest.
    virtual void on_connected(VsockStream& stream) { (void)stream; }
    // Guest bytes, in order. Returns how many were consumed (at most len);
    // the rest stays buffered and is offered again after resume_read().
    virtual size_t on_data(VsockStream& stream, const uint8_t* data, size_t len) = 0;
    // write_space() grew after a write() that was short.
    virtual void on_writable(VsockStream& stream) { (void)stream; }
    // The guest shut down kShutdownRcv and/or kShutdownSend (accumulated
    // flags), reported after every byte received before it was delivered.
    virtual void on_shutdown(VsockStream& stream, uint32_t peer_flags)
    {
        (void)stream;
        (void)peer_flags;
    }
    // Requested by VsockStream::notify().
    virtual void on_notify(VsockStream& stream) { (void)stream; }
    // The last callback; the connection is gone.
    virtual void on_closed(VsockStream& stream, VsockCloseReason reason)
    {
        (void)stream;
        (void)reason;
    }
};

// Called under the transport lock for a guest REQUEST to a listened port;
// returns the handler, or nullptr to refuse (RST).
using VsockAcceptFn = std::function<std::shared_ptr<VsockStreamHandler>(VsockStream& stream)>;

// The host end of one connection. Shared: the device holds it while the
// connection lives; afterwards every call fails harmlessly. A handler that
// keeps the stream beyond a callback takes shared_from_this() (the device
// drops its handler reference when the connection closes). Handles must not
// be used after the device is destroyed.
class VsockStream : public std::enable_shared_from_this<VsockStream> {
public:
    enum class State { Connecting, Established, Closed };

    VsockStream(const VsockStream&) = delete;
    VsockStream& operator=(const VsockStream&) = delete;

    uint32_t host_port() const { return host_port_; }
    uint32_t guest_port() const { return guest_port_; }
    State state() const;
    bool established() const { return state() == State::Established; }

    // Queues up to write_space() bytes for the guest and returns how many
    // were taken; a short write is backpressure (on_writable follows).
    // 0 if the stream is not established or either side shut that way.
    size_t write(const void* data, size_t len);
    // The guest's credit now; 0 also arms on_writable (and asks the guest
    // for credit) like a short write.
    size_t write_space();
    // Sends SHUTDOWN with the given kShutdown* flags (accumulated).
    void shutdown(uint32_t flags);
    // Graceful close: SHUTDOWN(both) after the queued data; on_closed(Local).
    void close();
    // Abortive close: RST; on_closed(Local).
    void reset();
    // Offers the buffered guest bytes to on_data again.
    void resume_read();
    // Bytes received from the guest and not consumed yet.
    size_t buffered() const;
    // Asks for on_notify() under the transport lock, soon. Any thread, any
    // locks held; never calls back synchronously. Uses the device executor.
    void notify();

private:
    friend class VirtioVsock;
    VsockStream(VirtioVsock& device, uint32_t host_port, uint32_t guest_port)
        : device_(device), host_port_(host_port), guest_port_(guest_port) {}

    VirtioVsock& device_;
    const uint32_t host_port_;
    const uint32_t guest_port_;

    // Under the transport lock.
    State state_ = State::Connecting;
    std::shared_ptr<VsockStreamHandler> handler_;
    uint32_t peer_buf_alloc_ = 0;
    uint32_t peer_fwd_cnt_ = 0;
    uint32_t tx_cnt_ = 0;        // payload bytes queued to the guest
    uint32_t rx_cnt_ = 0;        // payload bytes received from the guest
    uint32_t fwd_cnt_ = 0;       // received bytes the host consumed
    uint32_t fwd_reported_ = 0;  // fwd_cnt_ as last sent to the guest
    uint32_t peer_shutdown_ = 0;
    uint32_t local_shutdown_ = 0;
    uint32_t shutdown_reported_ = 0;
    bool want_writable_ = false;
    bool credit_requested_ = false;
    bool paused_ = false;      // on_data took less than offered
    bool delivering_ = false;  // inside the delivery loop
    std::vector<uint8_t> rx_;  // unconsumed guest bytes from rx_off_
    size_t rx_off_ = 0;

    std::atomic<bool> notify_pending_{false};
};

class VirtioVsock final : public VirtioDevice {
public:
    struct Options {
        uint64_t guest_cid = vsock::kDefaultGuestCid;
        uint16_t queue_size = 128;  // as QEMU's vhost-vsock
        uint32_t buf_alloc = vsock::kDefaultBufAlloc;
        // Runs VsockStream::notify() requests made outside the device.
        Executor* executor = nullptr;
        // Packets queued for the guest beyond which guest packets are left
        // in the tx ring until the rx ring drains (replies need room).
        size_t max_queued_packets = 1024;
    };

    struct Stats {
        uint64_t rx_packets = 0;    // to the guest
        uint64_t tx_packets = 0;    // from the guest
        uint64_t rst_sent = 0;
        uint64_t dropped = 0;       // malformed or misaddressed guest packets
        uint64_t refused = 0;       // guest REQUESTs without a listener
    };

    VirtioVsock() : VirtioVsock(Options{}) {}
    explicit VirtioVsock(Options options);
    // Waits (10 s at most, then aborts) for posted notification tasks.
    ~VirtioVsock() override;

    uint32_t device_id() const override { return kDeviceIdVsock; }
    uint64_t device_features() const override { return 0; }  // stream only
    unsigned num_queues() const override { return 3; }      // rx, tx, event
    uint16_t queue_max_size(unsigned index) const override;
    uint32_t config_size() const override { return vsock::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    void activate(VirtioTransport& transport) override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;
    void reset() override;
    void bind(VirtioHost* host) override;

    // Accepts guest connections to `host_port` (replacing a listener).
    // Any thread, also before the transport exists.
    void listen(uint32_t host_port, VsockAcceptFn accept);
    void unlisten(uint32_t host_port);
    bool listening(uint32_t host_port) const;

    // Connects to a guest port from a fresh host port; the handler hears
    // on_connected or on_closed(Refused). nullptr if the driver is not live.
    std::shared_ptr<VsockStream> connect(uint32_t guest_port, std::shared_ptr<VsockStreamHandler> handler);

    // Host-side transport reset (the guest CID changed, the host lost its
    // connection state): every connection closes (TransportReset), and the
    // driver gets VIRTIO_VSOCK_EVENT_TRANSPORT_RESET, after which it rereads
    // the CID and resets its sockets.
    void transport_reset(std::optional<uint64_t> new_guest_cid = std::nullopt);

    uint64_t guest_cid() const;
    size_t connection_count() const;
    Stats stats() const;

private:
    friend class VsockStream;
    using Key = std::pair<uint32_t, uint32_t>;  // (host port, guest port)

    struct Packet {
        vsock::Header header;          // len is the payload size
        std::vector<uint8_t> payload;  // from `offset`
        size_t offset = 0;
        bool connection = false;  // refresh buf_alloc/fwd_cnt from the stream
    };

    // Runs fn under the transport lock (false if unbound), then delivers
    // pending notifications.
    bool locked(const std::function<void(VirtioTransport&)>& fn) const;

    void handle_tx(VirtioTransport& t);
    void handle_packet(VirtioTransport& t, const vsock::Header& h, std::vector<uint8_t> payload);
    void handle_request(VirtioTransport& t, const vsock::Header& h);
    void flush_rx(VirtioTransport& t);
    void flush_event(VirtioTransport& t);
    void queue_packet(const vsock::Header& h, std::vector<uint8_t> payload, bool connection);
    void send_reply_rst(const vsock::Header& to);
    void send_control(VsockStream& s, uint16_t op, uint32_t flags = 0);
    vsock::Header stream_header(const VsockStream& s, uint16_t op) const;
    void process_notifications(VirtioTransport& t);
    void post_notify();

    // Stream operations (transport lock held).
    size_t stream_write(VirtioTransport& t, VsockStream& s, const uint8_t* data, size_t len);
    static size_t stream_space(const VsockStream& s);
    void stream_deliver(VirtioTransport& t, VsockStream& s);
    void stream_maybe_credit_update(VirtioTransport& t, VsockStream& s);
    void stream_blocked(VirtioTransport& t, VsockStream& s);
    void stream_close(VirtioTransport& t, VsockStream& s, VsockCloseReason reason, uint16_t send_op,
                      uint32_t send_flags);
    void stream_peer_update(VsockStream& s, const vsock::Header& h);
    void close_all(VsockCloseReason reason);
    std::shared_ptr<VsockStream> find(uint32_t host_port, uint32_t guest_port) const;

    Options options_;
    VirtioHostLink link_;

    std::atomic<uint64_t> guest_cid_;
    // Under the transport lock.
    unsigned depth_ = 0;  // nesting of locked sections (notifications run at the outermost)
    std::map<Key, std::shared_ptr<VsockStream>> streams_;
    std::deque<Packet> outbox_;
    bool event_pending_ = false;
    bool tx_blocked_ = false;
    uint32_t next_port_ = vsock::kFirstEphemeralPort;
    Stats stats_;

    mutable std::mutex listeners_mutex_;  // leaf lock
    std::map<uint32_t, VsockAcceptFn> listeners_;

    // notify() requests: a pending flag and the executor task bookkeeping.
    std::atomic<bool> notify_requested_{false};
    std::atomic<bool> task_posted_{false};
    std::atomic<bool> unbinding_{false};
    mutable std::mutex task_mutex_;
    std::condition_variable task_cv_;
    unsigned tasks_in_flight_ = 0;
};

}  // namespace van::devices::virtio
