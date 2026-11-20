// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-vsock driven as Linux's virtio_transport{,_common}.c drives it.
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "vsock_guest.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using van_test::GuestVsock;
using van_test::VsockPacket;
namespace vs = van::devices::virtio::vsock;

namespace {

// Records every callback; consumes `take` bytes per on_data (SIZE_MAX: all).
class Recorder final : public VsockStreamHandler {
public:
    void on_connected(VsockStream& s) override
    {
        connected++;
        stream = s.shared_from_this();
    }
    size_t on_data(VsockStream& s, const uint8_t* data, size_t len) override
    {
        const size_t n = std::min(len, take);
        received.append(reinterpret_cast<const char*>(data), n);
        if (echo) s.write(data, n);
        if (close_on_data) s.close();
        return n;
    }
    void on_writable(VsockStream&) override { writable++; }
    void on_shutdown(VsockStream&, uint32_t flags) override { shutdown_flags = flags; }
    void on_notify(VsockStream& s) override
    {
        notified++;
        if (!reply.empty()) {
            s.write(reply.data(), reply.size());
            reply.clear();
        }
    }
    void on_closed(VsockStream&, VsockCloseReason reason) override
    {
        closed++;
        close_reason = reason;
    }

    size_t take = SIZE_MAX;
    bool echo = false;
    bool close_on_data = false;
    std::string received;
    std::string reply;
    int connected = 0;
    int writable = 0;
    std::atomic<int> notified{0};
    int closed = 0;
    uint32_t shutdown_flags = 0;
    VsockCloseReason close_reason = VsockCloseReason::Local;
    std::shared_ptr<VsockStream> stream;
};

struct Rig {
    FakeGuest guest{16 << 20};
    IrqController irqs;
    VirtioVsock vsock;
    VirtioMmioTransport transport;
    GuestVsock g;
    explicit Rig(VirtioVsock::Options o = {})
        : vsock(o), transport(guest.memory, IrqLine(&irqs, 96), &vsock), g(transport, guest, o.guest_cid)
    {
    }
};

// Listens on `port` with a fresh Recorder per connection; `last` gets it.
void listen_recorder(VirtioVsock& v, uint32_t port, std::shared_ptr<Recorder>& last)
{
    v.listen(port, [&last](VsockStream&) {
        last = std::make_shared<Recorder>();
        return last;
    });
}

// Guest connect(): REQUEST, expects RESPONSE.
bool guest_connect(GuestVsock& g, uint32_t guest_port, uint32_t host_port)
{
    g.send(g.to_host(guest_port, host_port, vs::kOpRequest));
    VsockPacket p;
    return g.take(vs::kOpResponse, p) && p.h.src_port == host_port && p.h.dst_port == guest_port;
}

}  // namespace

TEST(identity_config_and_queues)
{
    VirtioVsock::Options o;
    o.guest_cid = 3;
    Rig rig(o);
    CHECK_EQ(rig.g.driver.r(mmio_reg::kDeviceId), kDeviceIdVsock);
    CHECK_EQ(rig.g.driver.device_features() & ~(feature_bit(kFeatureVersion1) | feature_bit(kFeatureRingIndirectDesc) |
                                               feature_bit(kFeatureRingEventIdx)),
             0u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig, 4), 3u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 4, 4), 0u);
    REQUIRE(rig.g.probe());
    CHECK(rig.transport.status() & kStatusDriverOk);
    CHECK_EQ(VirtioVsock().guest_cid(), 77u);  // the stock emulator's guest-cid
}

TEST(unknown_ports_are_refused_with_rst)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    // The guest's vsock_ping: port 5001 must fail.
    rig.g.send(rig.g.to_host(1024, vs::kPingPort, vs::kOpRequest));
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(p.h.src_cid, vs::kHostCid);
    CHECK_EQ(p.h.dst_cid, 77u);
    CHECK_EQ(p.h.src_port, vs::kPingPort);
    CHECK_EQ(p.h.dst_port, 1024u);
    CHECK_EQ(p.h.type, vs::kTypeStream);
    CHECK_EQ(p.h.len, 0u);
    // Data or a shutdown for no connection: RST; an RST: nothing.
    rig.g.send_rw(1025, 6000, "x");
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.dst_port == 1025);
    rig.g.send(rig.g.to_host(1026, 6000, vs::kOpRst));
    CHECK(rig.g.receive().empty());
    CHECK_EQ(rig.vsock.stats().refused, 1u);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(misaddressed_and_malformed_packets)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    // Not from the guest's CID: dropped, no reply.
    vs::Header h = rig.g.to_host(1024, 6000, vs::kOpRequest);
    h.src_cid = 5;
    rig.g.send(h);
    CHECK(rig.g.receive().empty());
    CHECK(!rec);
    // To a CID other than the host: RST from that CID, so the guest socket matches.
    h = rig.g.to_host(1024, 6000, vs::kOpRequest);
    h.dst_cid = 9;
    rig.g.send(h);
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(p.h.src_cid, 9u);
    // SEQPACKET is not offered: RST with the request's type.
    h = rig.g.to_host(1024, 6000, vs::kOpRequest);
    h.type = vs::kTypeSeqpacket;
    rig.g.send(h);
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(p.h.type, vs::kTypeSeqpacket);
    CHECK(!rec);
    // A header-only buffer that claims payload, and a short buffer: dropped.
    const uint64_t hdr = rig.guest.alloc(vs::kHeaderSize);
    h = rig.g.to_host(1024, 6000, vs::kOpRw);
    h.src_cid = 77;
    h.dst_cid = 2;
    h.type = vs::kTypeStream;
    h.len = 100;
    uint8_t raw[vs::kHeaderSize];
    h.encode(raw);
    std::memcpy(rig.guest.host(hdr), raw, sizeof(raw));
    rig.g.driver.submit(vs::kQueueTx, {{hdr, vs::kHeaderSize, false}});
    rig.g.driver.submit(vs::kQueueTx, {{hdr, 20, false}});
    CHECK_EQ(rig.g.reap_tx(), 2u);
    CHECK_EQ(rig.vsock.stats().dropped, 3u);
    CHECK(rig.g.receive().empty());
    CHECK(!(rig.transport.status() & kStatusNeedsReset));
}

TEST(listener_accepts_and_data_flows_both_ways)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    CHECK(rig.vsock.listening(6000));
    rig.g.send(rig.g.to_host(1030, 6000, vs::kOpRequest));
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpResponse, p));
    CHECK_EQ(p.h.buf_alloc, vs::kDefaultBufAlloc);
    CHECK_EQ(p.h.fwd_cnt, 0u);
    CHECK_EQ(p.h.src_port, 6000u);
    CHECK_EQ(p.h.dst_port, 1030u);
    REQUIRE(rec != nullptr);
    CHECK_EQ(rec->connected, 1);  // accepted streams hear on_connected too
    CHECK_EQ(rig.vsock.connection_count(), 1u);

    rig.g.send_rw(1030, 6000, "hello");
    CHECK_STR(rec->received, "hello");
    REQUIRE(rec->stream != nullptr);
    CHECK_EQ(rec->stream->write("world", 5), 5u);
    CHECK_STR(rig.g.take_data(6000, 1030), "world");
    // Every header carries the host's credit: 5 bytes consumed.
    rec->stream->write("!", 1);
    REQUIRE(!rig.g.inbox.empty() || !rig.g.receive().empty());
    CHECK_EQ(rig.g.inbox.back().h.fwd_cnt, 5u);
    CHECK_EQ(rig.g.inbox.back().h.buf_alloc, vs::kDefaultBufAlloc);
    CHECK_STR(rig.g.take_data(6000, 1030), "!");
    // A refusing acceptor gets RST.
    rig.vsock.listen(6001, [](VsockStream&) { return std::shared_ptr<VsockStreamHandler>(); });
    rig.g.send(rig.g.to_host(1031, 6001, vs::kOpRequest));
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.dst_port == 1031);
    rig.vsock.unlisten(6000);
    rig.g.send(rig.g.to_host(1032, 6000, vs::kOpRequest));
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.dst_port == 1032);
    CHECK_EQ(rig.vsock.connection_count(), 1u);
}

TEST(host_writes_obey_the_guest_credit)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    rig.g.buf_alloc = 4096;
    REQUIRE(guest_connect(rig.g, 1040, 6000));
    VsockStream& s = *rec->stream;
    CHECK_EQ(s.write_space(), 4096u);
    std::string big(10000, 'a');
    for (size_t i = 0; i < big.size(); i++) big[i] = static_cast<char>('a' + i % 26);
    CHECK_EQ(s.write(big.data(), big.size()), 4096u);
    CHECK_EQ(s.write_space(), 0u);
    CHECK_EQ(s.write("x", 1), 0u);
    // Out of credit: the host asks once.
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpCreditRequest, p));
    CHECK(!rig.g.take(vs::kOpCreditRequest, p));
    CHECK_STR(rig.g.take_data(6000, 1040), big.substr(0, 4096));
    // The guest reads 3000 bytes and says so: room for 3000 more.
    rig.g.fwd_cnt = 3000;
    rig.g.send(rig.g.to_host(1040, 6000, vs::kOpCreditUpdate));
    CHECK_EQ(rec->writable, 1);
    CHECK_EQ(s.write_space(), 3000u);
    CHECK_EQ(s.write(big.data() + 4096, big.size() - 4096), 3000u);
    // The guest shrinks its buffer below the bytes in flight: no space
    // (and no wrap-around to a huge one).
    rig.g.buf_alloc = 1024;
    rig.g.send(rig.g.to_host(1040, 6000, vs::kOpCreditUpdate));
    CHECK_EQ(s.write_space(), 0u);
    rig.g.buf_alloc = 65536;
    rig.g.fwd_cnt = 7096;
    rig.g.send(rig.g.to_host(1040, 6000, vs::kOpCreditUpdate));
    CHECK_EQ(s.write_space(), 65536u);
    CHECK_EQ(s.write(big.data() + 7096, big.size() - 7096), big.size() - 7096);
    CHECK_STR(rig.g.take_data(6000, 1040), big.substr(4096));
    // The guest's own accounting agrees: never beyond the window.
    CHECK_EQ(rig.g.credit_overruns, 0u);
    CHECK_EQ(rig.g.peak_in_flight(6000, 1040), 4096u);
}

TEST(large_writes_split_across_rx_buffers)
{
    Rig rig;
    REQUIRE(rig.g.probe(64, 1024));
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1041, 6000));
    std::string big(100000, 0);
    for (size_t i = 0; i < big.size(); i++) big[i] = static_cast<char>(i * 7);
    CHECK_EQ(rec->stream->write(big.data(), big.size()), big.size());
    std::string got;
    for (int i = 0; i < 200 && got.size() < big.size(); i++) got += rig.g.take_data(6000, 1041);
    CHECK_EQ(got.size(), big.size());
    CHECK(got == big);
    for (const VsockPacket& p : rig.g.inbox) CHECK(p.h.len <= 1024 - vs::kHeaderSize);
}

TEST(guest_data_is_buffered_until_the_host_consumes_it)
{
    VirtioVsock::Options o;
    o.buf_alloc = 8192;
    Rig rig(o);
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1042, 6000));
    rec->take = 0;  // backpressure
    rig.g.send_rw(1042, 6000, std::string(5000, 'q'));
    CHECK_EQ(rec->stream->buffered(), 5000u);
    CHECK(rec->received.empty());
    rig.g.send_rw(1042, 6000, std::string(3192, 'r'));  // exactly the window
    CHECK_EQ(rec->stream->buffered(), 8192u);
    CHECK_EQ(rec->closed, 0);
    // Nothing consumed: no credit update, and headers still say fwd_cnt 0.
    VsockPacket p;
    CHECK(!rig.g.take(vs::kOpCreditUpdate, p));
    // Consume half: the guest's view of the free space (0) is below the
    // threshold, so a CREDIT_UPDATE goes out.
    rec->take = 4096;
    rec->stream->resume_read();
    CHECK_EQ(rec->received.size(), 4096u);  // paused again after one short take
    REQUIRE(rig.g.take(vs::kOpCreditUpdate, p));
    CHECK_EQ(p.h.fwd_cnt, 4096u);
    CHECK_EQ(p.h.buf_alloc, 8192u);
    rec->take = SIZE_MAX;
    rec->stream->resume_read();
    CHECK_EQ(rec->received.size(), 8192u);
    CHECK_EQ(rec->stream->buffered(), 0u);
    // The guest still sees half the window free: no update yet ...
    CHECK(!rig.g.take(vs::kOpCreditUpdate, p));
    // ... until it uses that half.
    rig.g.send_rw(1042, 6000, std::string(4096, 's'));
    REQUIRE(rig.g.take(vs::kOpCreditUpdate, p));
    CHECK_EQ(p.h.fwd_cnt, 12288u);
}

TEST(guest_credit_overrun_resets_the_connection)
{
    VirtioVsock::Options o;
    o.buf_alloc = 8192;
    Rig rig(o);
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1043, 6000));
    rec->take = 0;
    rig.g.send_rw(1043, 6000, std::string(8192, 'q'));
    CHECK_EQ(rec->closed, 0);
    rig.g.send_rw(1043, 6000, "1");  // one byte beyond the window
    CHECK_EQ(rec->closed, 1);
    CHECK(rec->close_reason == VsockCloseReason::ProtocolError);
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(p.h.dst_port, 1043u);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(credit_updates_follow_linux_thresholds)
{
    VirtioVsock::Options o;
    o.buf_alloc = 65536;
    Rig rig(o);
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1044, 6000));
    VsockPacket p;
    // 20 KiB consumed: the guest still sees 44 KiB free (>= 32 KiB): quiet.
    rig.g.send_rw(1044, 6000, std::string(20 * 1024, 'a'));
    CHECK(!rig.g.take(vs::kOpCreditUpdate, p));
    // 20 KiB more: 24 KiB free in the guest's view: update with fwd 40 KiB.
    rig.g.send_rw(1044, 6000, std::string(20 * 1024, 'b'));
    REQUIRE(rig.g.take(vs::kOpCreditUpdate, p));
    CHECK_EQ(p.h.fwd_cnt, 40u * 1024);
    rig.g.send_rw(1044, 6000, std::string(10 * 1024, 'c'));
    CHECK(!rig.g.take(vs::kOpCreditUpdate, p));
    // The guest asks: the host answers whatever the level.
    rig.g.send(rig.g.to_host(1044, 6000, vs::kOpCreditRequest));
    REQUIRE(rig.g.take(vs::kOpCreditUpdate, p));
    CHECK_EQ(p.h.fwd_cnt, 50u * 1024);
}

TEST(guest_shutdown_and_close)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1050, 6000));
    rig.g.send_rw(1050, 6000, "last");
    rig.g.send(rig.g.to_host(1050, 6000, vs::kOpShutdown, vs::kShutdownSend));
    CHECK_STR(rec->received, "last");
    CHECK_EQ(rec->shutdown_flags, vs::kShutdownSend);
    CHECK_EQ(rec->closed, 0);
    // Host data still flows to a guest that only stopped sending.
    CHECK_EQ(rec->stream->write("bye", 3), 3u);
    CHECK_STR(rig.g.take_data(6000, 1050), "bye");
    // close(): SHUTDOWN(both), then the guest's socket closes and RSTs.
    rig.g.send(rig.g.to_host(1050, 6000, vs::kOpShutdown, vs::kShutdownBoth));
    CHECK_EQ(rec->shutdown_flags, vs::kShutdownBoth);
    CHECK_EQ(rec->closed, 1);
    CHECK(rec->close_reason == VsockCloseReason::PeerClosed);
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRst, p));  // what Linux waits for after its SHUTDOWN
    CHECK_EQ(p.h.dst_port, 1050u);

    // SHUTDOWN(both) while the host has not consumed everything: the RST
    // waits until the buffered bytes are taken.
    rec.reset();
    REQUIRE(guest_connect(rig.g, 1051, 6000));
    rec->take = 0;
    rig.g.send_rw(1051, 6000, "pending");
    rig.g.send(rig.g.to_host(1051, 6000, vs::kOpShutdown, vs::kShutdownBoth));
    CHECK_EQ(rec->closed, 0);
    CHECK(!rig.g.take(vs::kOpRst, p));
    rec->take = SIZE_MAX;
    rec->stream->resume_read();
    CHECK_STR(rec->received, "pending");
    CHECK_EQ(rec->closed, 1);
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.dst_port == 1051);

    // A guest RST on an established connection.
    rec.reset();
    REQUIRE(guest_connect(rig.g, 1052, 6000));
    rig.g.send(rig.g.to_host(1052, 6000, vs::kOpRst));
    CHECK_EQ(rec->closed, 1);
    CHECK(rec->close_reason == VsockCloseReason::Reset);
    CHECK(rig.g.receive().empty());  // no RST in reply to an RST
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(host_shutdown_close_and_reset)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1060, 6000));
    std::shared_ptr<Recorder> first = rec;
    VsockStream& s = *rec->stream;
    s.shutdown(vs::kShutdownSend);
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpShutdown, p));
    CHECK_EQ(p.h.flags, vs::kShutdownSend);
    CHECK_EQ(s.write("x", 1), 0u);  // no more sending
    rig.g.send_rw(1060, 6000, "still");
    CHECK_STR(first->received, "still");
    // Data queued before close() arrives before the SHUTDOWN.
    REQUIRE(guest_connect(rig.g, 1061, 6000));
    std::shared_ptr<Recorder> second = rec;
    second->stream->write("tail", 4);
    second->stream->close();
    CHECK_EQ(second->closed, 1);
    CHECK(second->close_reason == VsockCloseReason::Local);
    auto pkts = rig.g.receive();
    std::vector<uint16_t> ops;
    for (const auto& q : pkts) {
        if (q.h.dst_port == 1061) ops.push_back(q.h.op);
    }
    CHECK(ops == std::vector<uint16_t>({vs::kOpRw, vs::kOpShutdown}));
    CHECK_EQ(second->stream->write("x", 1), 0u);  // a closed handle fails harmlessly
    // The guest's RST after it closed: ignored (the connection is gone).
    rig.g.inbox.clear();
    rig.g.send(rig.g.to_host(1061, 6000, vs::kOpRst));
    CHECK(rig.g.receive().empty());
    first->stream->reset();
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.dst_port == 1060);
    CHECK_EQ(first->closed, 1);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(host_connects_to_guest_adbd)
{
    Rig rig;
    auto early = std::make_shared<Recorder>();
    CHECK(rig.vsock.connect(vs::kAdbGuestPort, early) == nullptr);  // no driver yet
    REQUIRE(rig.g.probe());
    auto rec = std::make_shared<Recorder>();
    std::shared_ptr<VsockStream> s = rig.vsock.connect(vs::kAdbGuestPort, rec);
    REQUIRE(s != nullptr);
    CHECK(s->state() == VsockStream::State::Connecting);
    CHECK_EQ(s->write("x", 1), 0u);
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRequest, p));
    CHECK_EQ(p.h.src_cid, 2u);
    CHECK_EQ(p.h.dst_cid, 77u);
    CHECK_EQ(p.h.src_port, vs::kFirstEphemeralPort);
    CHECK_EQ(p.h.dst_port, vs::kAdbGuestPort);
    CHECK_EQ(p.h.buf_alloc, vs::kDefaultBufAlloc);
    // adbd accepts (virtio_transport_recv_listen sends RESPONSE).
    vs::Header r = rig.g.to_host(vs::kAdbGuestPort, s->host_port(), vs::kOpResponse);
    rig.g.send(r);
    CHECK_EQ(rec->connected, 1);
    CHECK(s->established());
    CHECK_EQ(s->write("CNXN", 4), 4u);
    CHECK_STR(rig.g.take_data(s->host_port(), vs::kAdbGuestPort), "CNXN");
    rig.g.send_rw(vs::kAdbGuestPort, s->host_port(), "OKAY");
    CHECK_STR(rec->received, "OKAY");
    // adbd not listening yet: the guest answers RST.
    auto rec2 = std::make_shared<Recorder>();
    std::shared_ptr<VsockStream> s2 = rig.vsock.connect(vs::kAdbGuestPort, rec2);
    REQUIRE(s2 != nullptr);
    CHECK(s2->host_port() != s->host_port());
    rig.g.send(rig.g.to_host(vs::kAdbGuestPort, s2->host_port(), vs::kOpRst));
    CHECK_EQ(rec2->closed, 1);
    CHECK(rec2->close_reason == VsockCloseReason::Refused);
    CHECK(s2->state() == VsockStream::State::Closed);
    // Data before RESPONSE is a protocol error.
    auto rec3 = std::make_shared<Recorder>();
    std::shared_ptr<VsockStream> s3 = rig.vsock.connect(vs::kAdbGuestPort, rec3);
    REQUIRE(s3 != nullptr);
    rig.g.inbox.clear();
    rig.g.send_rw(vs::kAdbGuestPort, s3->host_port(), "early");
    CHECK(rec3->close_reason == VsockCloseReason::ProtocolError);
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.src_port == s3->host_port());
}

TEST(reentrant_calls_from_callbacks)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1070, 6000));
    rec->echo = true;  // write() from inside on_data
    rig.g.send_rw(1070, 6000, "ping");
    CHECK_STR(rig.g.take_data(6000, 1070), "ping");
    rec->close_on_data = true;  // and close() from inside on_data
    rig.g.send_rw(1070, 6000, "bye");
    CHECK_EQ(rec->closed, 1);
    CHECK_STR(rig.g.take_data(6000, 1070), "bye");
    VsockPacket p;
    CHECK(rig.g.take(vs::kOpShutdown, p) && p.h.flags == vs::kShutdownBoth);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(replies_wait_for_rx_buffers)
{
    VirtioVsock::Options o;
    o.max_queued_packets = 4;
    Rig rig(o);
    REQUIRE(rig.g.probe(0));  // no rx buffers
    rig.g.fresh_buffers = true;
    for (uint32_t i = 0; i < 10; i++) {
        vs::Header h = rig.g.to_host(2000 + i, 7000, vs::kOpRequest);
        h.src_cid = 77;
        h.dst_cid = 2;
        h.type = vs::kTypeStream;
        uint8_t raw[vs::kHeaderSize];
        h.encode(raw);
        const uint64_t hdr = rig.guest.alloc(vs::kHeaderSize);
        std::memcpy(rig.guest.host(hdr), raw, sizeof(raw));
        rig.g.driver.submit(vs::kQueueTx, {{hdr, vs::kHeaderSize, false}});
    }
    // Four RSTs are queued; the other requests stay in the tx ring.
    CHECK_EQ(rig.g.reap_tx(), 4u);
    CHECK_EQ(rig.vsock.stats().refused, 4u);
    rig.g.fill_rx(32);  // the kick resumes tx processing
    for (int i = 0; i < 4; i++) rig.g.reap_tx();
    unsigned rsts = 0;
    for (const auto& p : rig.g.receive()) rsts += p.h.op == vs::kOpRst;
    rig.g.reap_tx();
    for (const auto& p : rig.g.receive()) rsts += p.h.op == vs::kOpRst;
    CHECK_EQ(rsts, 10u);
    CHECK_EQ(rig.vsock.stats().refused, 10u);
}

TEST(transport_reset_event_and_new_cid)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1080, 6000));
    rig.vsock.transport_reset(42);
    CHECK_EQ(rec->closed, 1);
    CHECK(rec->close_reason == VsockCloseReason::TransportReset);
    CHECK(rig.g.events() == std::vector<uint32_t>({vs::kEventTransportReset}));
    // virtio_vsock_event_handle() rereads the CID.
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig, 4), 42u);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
    // The old CID is no longer the guest's.
    rig.g.send(rig.g.to_host(1081, 6000, vs::kOpRequest));
    CHECK(rig.g.receive().empty());
    vs::Header h = rig.g.to_host(1081, 6000, vs::kOpRequest);
    h.src_cid = 42;
    rig.g.send(h);
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpResponse, p));
    CHECK_EQ(p.h.dst_cid, 42u);
}

TEST(driver_reset_closes_connections_and_keeps_listeners)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1090, 6000));
    rec->stream->write("lost", 4);  // no rx buffers taken yet? they are: drained
    rig.g.driver.w(mmio_reg::kStatus, 0);
    CHECK_EQ(rec->closed, 1);
    CHECK(rec->close_reason == VsockCloseReason::TransportReset);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
    // A fresh driver instance finds the listener again.
    GuestVsock g2(rig.transport, rig.guest);
    REQUIRE(g2.probe());
    rec.reset();
    REQUIRE(guest_connect(g2, 1091, 6000));
    REQUIRE(rec != nullptr);
}

TEST(notify_from_a_host_thread_runs_on_the_executor)
{
    HostClock clock;
    EventLoop loop(clock);
    VirtioVsock::Options o;
    o.executor = &loop;
    {
        Rig rig(o);
        REQUIRE(rig.g.probe());
        std::shared_ptr<Recorder> rec;
        listen_recorder(rig.vsock, 6000, rec);
        REQUIRE(guest_connect(rig.g, 1100, 6000));
        rec->reply = "from the host thread";
        std::shared_ptr<VsockStream> s = rec->stream;
        std::thread host([s] { s->notify(); });
        host.join();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (rec->notified.load() == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_EQ(rec->notified.load(), 1);
        // The guest side runs on this thread: read after the task finished.
        std::string got;
        while (got.empty() && std::chrono::steady_clock::now() < deadline) {
            rig.transport.run_host([&](VirtioTransport&) {});
            got = rig.g.take_data(6000, 1100);
        }
        CHECK_STR(got, "from the host thread");
        // Many notifications from many threads collapse, and the burst is
        // answered by at least one on_notify after it.
        const int before = rec->notified.load();
        std::vector<std::thread> threads;
        for (int i = 0; i < 8; i++) threads.emplace_back([s] {
            for (int j = 0; j < 100; j++) s->notify();
        });
        for (auto& t : threads) t.join();
        while (rec->notified.load() == before && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(rec->notified.load() > before);
        CHECK(rec->notified.load() <= before + 800);
        // None is lost: a notification right after the burst (tasks of the
        // burst may still be queued or running) gets its own on_notify.
        rig.transport.run_host([&](VirtioTransport&) { rec->reply = "after the burst"; });
        std::thread([s] { s->notify(); }).join();
        got.clear();
        const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (got.empty() && std::chrono::steady_clock::now() < deadline2) {
            rig.transport.run_host([&](VirtioTransport&) {});
            got = rig.g.take_data(6000, 1100);
            if (got.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_STR(got, "after the burst");
        // Destroying the transport (then the device) waits for queued tasks.
    }
    loop.stop();
}

TEST(notify_without_executor_waits_for_device_activity)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::shared_ptr<Recorder> rec;
    listen_recorder(rig.vsock, 6000, rec);
    REQUIRE(guest_connect(rig.g, 1110, 6000));
    rec->stream->notify();
    CHECK_EQ(rec->notified.load(), 0);
    rig.g.send(rig.g.to_host(1110, 6000, vs::kOpCreditUpdate));  // any activity
    CHECK_EQ(rec->notified.load(), 1);
}
