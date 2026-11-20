// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-net driven as Linux's drivers/net/virtio_net.c drives it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/net.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using van_test::VirtioDriver;

namespace {

std::vector<uint8_t> frame_of(size_t len, uint8_t seed)
{
    std::vector<uint8_t> f(len);
    for (size_t i = 0; i < len; i++) f[i] = static_cast<uint8_t>(seed + i * 13);
    return f;
}

class GuestNet {
public:
    GuestNet(MmioDevice& dev, FakeGuest& g) : d(dev, g), g_(g) {}

    bool probe(bool mergeable = true)
    {
        uint64_t want = feature_bit(net::kFeatureMac) | feature_bit(net::kFeatureStatus) |
                        feature_bit(kFeatureRingEventIdx);
        if (mergeable) want |= feature_bit(net::kFeatureMrgRxbuf);
        return d.probe(want, {256, 256});
    }

    void post_rx(unsigned n, uint32_t size)
    {
        for (unsigned i = 0; i < n; i++) {
            const uint64_t buf = g_.alloc(size, 64);
            van_test::DriverQueue& q = *d.queues[net::kQueueRx];
            const uint16_t head = q.add({{buf, size, true}});
            rx_[head] = buf;
            const uint16_t old = q.publish(head);
            if (q.needs_kick(old)) d.kick(net::kQueueRx);
        }
    }

    // receive_mergeable()/receive_small(): frames reassembled from used buffers.
    std::vector<std::vector<uint8_t>> receive(std::vector<uint16_t>* num_buffers = nullptr,
                                              std::vector<uint32_t>* lens = nullptr)
    {
        std::vector<std::vector<uint8_t>> out;
        uint32_t id, len;
        unsigned remaining = 0;
        std::vector<uint8_t> cur;
        while (d.queues[net::kQueueRx]->get_used(id, len)) {
            const uint64_t buf = rx_[id];
            rx_.erase(id);
            if (lens) lens->push_back(len);
            if (remaining == 0) {
                if (len < net::kHeaderSize) continue;  // a length error: dropped
                const uint16_t n = g_.get<uint16_t>(buf + 10);
                if (num_buffers) num_buffers->push_back(n);
                remaining = n;
                cur.assign(g_.host(buf) + net::kHeaderSize, g_.host(buf) + len);
            } else {
                cur.insert(cur.end(), g_.host(buf), g_.host(buf) + len);
            }
            if (--remaining == 0) out.push_back(cur);
        }
        return out;
    }

    // start_xmit(): header and frame, in one or several descriptors.
    void send(const std::vector<uint8_t>& frame, unsigned pieces = 1, uint8_t gso = 0)
    {
        const uint64_t hdr = g_.alloc(net::kHeaderSize);
        std::memset(g_.host(hdr), 0, net::kHeaderSize);
        g_.host(hdr)[1] = gso;
        std::vector<van_test::Buf> bufs{{hdr, net::kHeaderSize, false}};
        const size_t per = (frame.size() + pieces - 1) / pieces;
        for (size_t off = 0; off < frame.size(); off += per) {
            const size_t n = std::min(per, frame.size() - off);
            const uint64_t b = g_.alloc(n);
            std::memcpy(g_.host(b), frame.data() + off, n);
            bufs.push_back({b, static_cast<uint32_t>(n), false});
        }
        d.submit(net::kQueueTx, bufs);
        uint32_t id, len;
        while (d.queues[net::kQueueTx]->get_used(id, len)) {
        }
    }

    VirtioDriver d;

private:
    FakeGuest& g_;
    std::map<uint32_t, uint64_t> rx_;
};

}  // namespace

TEST(identity_mac_and_link)
{
    FakeGuest g;
    IrqController irqs;
    VirtioNet nul;  // the null backend: link down, frames dropped
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &nul);
    GuestNet gn(t, g);
    CHECK_EQ(gn.d.r(mmio_reg::kDeviceId), kDeviceIdNet);
    const uint64_t f = gn.d.device_features();
    CHECK(f & feature_bit(net::kFeatureMac));
    CHECK(f & feature_bit(net::kFeatureStatus));
    CHECK(f & feature_bit(net::kFeatureMrgRxbuf));
    CHECK(!(f & feature_bit(net::kFeatureMtu)));
    CHECK(!(f & 1));  // no VIRTIO_NET_F_CSUM
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 0, 1), 0x52u);
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 5, 1), 0x56u);
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 6, 2), 0u);  // link down
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 8, 2), 1u);  // one queue pair
    REQUIRE(gn.probe());
    gn.post_rx(8, 1536);
    gn.send(frame_of(60, 1));
    CHECK_EQ(nul.stats().tx_frames, 1u);
    CHECK(gn.receive().empty());

    // MAC and MTU from the configuration.
    LoopbackNetBackend loop;
    VirtioNet::Config c;
    c.mac = {0x02, 0x15, 0xb2, 0x00, 0x00, 0x01};
    c.mtu = 1500;
    VirtioNet withmtu(&loop, c);
    VirtioMmioTransport t2(g.memory, IrqLine(&irqs, 91), &withmtu);
    CHECK_EQ(t2.mmio_read(mmio_reg::kConfig + 0, 4), 0x00b21502u);
    CHECK_EQ(t2.mmio_read(mmio_reg::kConfig + 6, 2), net::kStatusLinkUp);
    CHECK_EQ(t2.mmio_read(mmio_reg::kConfig + 10, 2), 1500u);
    VirtioDriver d2(t2, g);
    CHECK(d2.device_features() & feature_bit(net::kFeatureMtu));
}

TEST(loopback_tx_and_rx_with_mergeable_buffers)
{
    FakeGuest g;
    IrqController irqs;
    LoopbackNetBackend loop;
    VirtioNet net(&loop);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    GuestNet gn(t, g);
    REQUIRE(gn.probe());
    gn.post_rx(16, 1536);
    const auto f1 = frame_of(60, 1), f2 = frame_of(1514, 2);
    gn.send(f1);
    gn.send(f2, 3);  // header + three pieces
    REQUIRE(loop.sent().size() == 2);
    CHECK(loop.sent()[0] == f1);
    CHECK(loop.sent()[1] == f2);
    std::vector<uint16_t> nb;
    const auto got = gn.receive(&nb);
    REQUIRE(got.size() == 2);
    CHECK(got[0] == f1);
    CHECK(got[1] == f2);
    CHECK(nb == std::vector<uint16_t>({1, 1}));
    CHECK_EQ(net.stats().rx_frames, 2u);
    CHECK_EQ(net.stats().tx_frames, 2u);
}

TEST(one_frame_across_merged_buffers)
{
    FakeGuest g;
    IrqController irqs;
    LoopbackNetBackend loop;
    VirtioNet net(&loop);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    GuestNet gn(t, g);
    REQUIRE(gn.probe());
    gn.post_rx(3, 256);
    const auto f = frame_of(1000, 9);
    CHECK(loop.inject(f));  // needs 4 buffers of 256: waits
    CHECK(gn.receive().empty());
    gn.post_rx(4, 256);
    std::vector<uint16_t> nb;
    std::vector<uint32_t> lens;
    const auto got = gn.receive(&nb, &lens);
    REQUIRE(got.size() == 1);
    CHECK(got[0] == f);
    CHECK(nb == std::vector<uint16_t>({4}));
    CHECK(lens == std::vector<uint32_t>({256, 256, 256, 244}));
    // The fourth buffer's tail was not used: the next frame starts in the 5th.
    CHECK(loop.inject(frame_of(100, 3)));
    nb.clear();
    const auto next = gn.receive(&nb);
    REQUIRE(next.size() == 1);
    CHECK(next[0] == frame_of(100, 3));
    CHECK(nb == std::vector<uint16_t>({1}));
}

TEST(small_buffers_without_mrg_rxbuf)
{
    FakeGuest g;
    IrqController irqs;
    LoopbackNetBackend loop;
    VirtioNet net(&loop);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    GuestNet gn(t, g);
    REQUIRE(gn.probe(false));
    CHECK(!(gn.d.features & feature_bit(net::kFeatureMrgRxbuf)));
    gn.post_rx(2, 12 + 1518);  // GOOD_PACKET_LEN buffers
    CHECK(loop.inject(frame_of(1514, 4)));
    std::vector<uint16_t> nb;
    auto got = gn.receive(&nb);
    REQUIRE(got.size() == 1);
    CHECK(got[0] == frame_of(1514, 4));
    CHECK(nb == std::vector<uint16_t>({1}));  // num_buffers is 1 with VERSION_1
    gn.post_rx(1, 100);
    CHECK(loop.inject(frame_of(1514, 5)));  // the 1530-byte buffer is next: fits
    got = gn.receive();
    CHECK_EQ(got.size(), 1u);
    CHECK(loop.inject(frame_of(200, 6)));  // only the 100-byte buffer: dropped
    std::vector<uint32_t> lens;
    got = gn.receive(nullptr, &lens);
    CHECK(got.empty());
    CHECK(lens == std::vector<uint32_t>({0}));
    CHECK_EQ(net.stats().rx_dropped, 1u);
}

TEST(rx_queue_limits_link_changes_and_malformed_tx)
{
    FakeGuest g;
    IrqController irqs;
    LoopbackNetBackend loop;
    loop.echo = false;
    VirtioNet::Config c;
    c.max_rx_frames = 2;
    VirtioNet net(&loop, c);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    GuestNet gn(t, g);
    CHECK(!loop.inject(frame_of(60, 1)));  // no driver: dropped
    REQUIRE(gn.probe());
    CHECK(loop.inject(frame_of(60, 1)));
    CHECK(loop.inject(frame_of(60, 2)));
    CHECK(!loop.inject(frame_of(60, 3)));  // two frames wait at most
    gn.post_rx(4, 1536);
    const auto got = gn.receive();
    REQUIRE(got.size() == 2);
    CHECK(got[1] == frame_of(60, 2));
    // Link down: config interrupt, status 0, frames dropped.
    gn.d.interrupt();
    net.set_link(false);
    CHECK(gn.d.interrupt() & kInterruptConfig);
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 6, 2), 0u);
    CHECK(!loop.inject(frame_of(60, 4)));
    net.set_link(true);
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 6, 2), net::kStatusLinkUp);
    CHECK(loop.inject(frame_of(60, 5)));
    CHECK_EQ(gn.receive().size(), 1u);
    // GSO was not offered: such a frame is dropped.
    gn.send(frame_of(100, 7), 1, 1 /* VIRTIO_NET_HDR_GSO_TCPV4 */);
    CHECK_EQ(net.stats().tx_dropped, 1u);
    CHECK(loop.sent().empty());
    // A driver reset drops waiting frames and held buffers.
    gn.d.w(mmio_reg::kStatus, 0);
    CHECK(!loop.inject(frame_of(60, 8)));
}

TEST(frames_from_a_host_thread)
{
    FakeGuest g(16 << 20);
    IrqController irqs;
    LoopbackNetBackend loop;
    loop.echo = false;
    VirtioNet::Config c;
    c.max_rx_frames = 4096;
    VirtioNet net(&loop, c);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    GuestNet gn(t, g);
    REQUIRE(gn.probe());
    gn.post_rx(256, 1536);
    constexpr int kFrames = 2000;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::thread host([&] {
        for (int i = 0; i < kFrames; i++) {
            std::vector<uint8_t> f = frame_of(64, 0);
            std::memcpy(f.data(), &i, sizeof(i));
            while (!loop.inject(f)) {
                if (std::chrono::steady_clock::now() > deadline) return;  // the check below fails
                std::this_thread::yield();
            }
        }
    });
    std::vector<int> seen;
    while (seen.size() < kFrames && std::chrono::steady_clock::now() < deadline) {
        for (const auto& f : gn.receive()) {
            int v;
            std::memcpy(&v, f.data(), sizeof(v));
            seen.push_back(v);
            gn.post_rx(1, 1536);
        }
    }
    host.join();
    REQUIRE(seen.size() == size_t{kFrames});
    for (int i = 0; i < kFrames; i++) CHECK_EQ(seen[static_cast<size_t>(i)], i);
}

TEST(host_getters_race_with_host_events)
{
    // The getters read under the transport lock while other host threads
    // change the state under it (ThreadSanitizer checks this case).
    FakeGuest g(4 << 20);
    IrqController irqs;
    LoopbackNetBackend loop;
    loop.echo = false;
    VirtioNet net(&loop);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    GuestNet gn(t, g);
    REQUIRE(gn.probe());
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int i = 0; i < 2000; i++) {
            net.set_link((i & 1) != 0);
            loop.inject(frame_of(60, static_cast<uint8_t>(i)));
        }
        stop = true;
    });
    uint64_t dropped = 0;
    unsigned ups = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
        ups += net.link_up() ? 1 : 0;
        dropped = std::max(dropped, net.stats().rx_dropped);
    }
    writer.join();
    CHECK(stop.load());
    // No rx buffers were posted: every frame was dropped (link down) or
    // waits (link up, at most max_rx_frames, dropped by the next link down).
    const VirtioNet::Stats st = net.stats();
    CHECK(st.rx_dropped >= dropped);
    CHECK_EQ(st.rx_frames, 0u);
    (void)ups;
}
