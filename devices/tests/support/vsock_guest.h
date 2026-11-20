// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest side of virtio-vsock as Linux's net/vmw_vsock/virtio_transport.c
// drives it: rx buffers of one writable descriptor each (refilled after use),
// eight 4-byte event buffers, tx packets as a header descriptor plus a
// payload descriptor, event index negotiated. It also checks the host's
// credit flow control: per connection, the RW payload received never exceeds
// the buf_alloc + fwd_cnt this guest advertised on it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "fake_guest.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "virtio_driver.h"

namespace van_test {

namespace vs = van::devices::virtio::vsock;

struct VsockPacket {
    vs::Header h;
    std::vector<uint8_t> data;
    std::string text() const { return std::string(data.begin(), data.end()); }
};

class GuestVsock {
public:
    static constexpr uint32_t kRxBufSize = 4096 - 320;  // SKB_WITH_OVERHEAD(4 KiB), roughly

    GuestVsock(van::devices::MmioDevice& dev, FakeGuest& guest, uint64_t cid = vs::kDefaultGuestCid)
        : driver(dev, guest), guest_(guest), cid(cid)
    {
    }

    // virtio_vsock_probe(): queues, then rx and event buffers.
    bool probe(unsigned rx_buffers = 64, uint32_t rx_size = kRxBufSize, uint16_t queue_size = 128)
    {
        if (!driver.probe(vd::feature_bit(vd::kFeatureRingEventIdx), {queue_size, queue_size, 8})) return false;
        rx_size_ = rx_size;
        fill_rx(rx_buffers);
        for (int i = 0; i < 8; i++) {
            const uint64_t ev = guest_.alloc(4, 4);
            post(vs::kQueueEvent, ev, 4);
        }
        return true;
    }

    void fill_rx(unsigned n)
    {
        for (unsigned i = 0; i < n; i++) {
            const uint64_t buf = guest_.alloc(rx_size_, 8);
            post(vs::kQueueRx, buf, rx_size_);
        }
    }

    // One tx packet; returns after the device has (synchronously) used it.
    void send(vs::Header h, const void* data = nullptr, uint32_t len = 0)
    {
        h.len = len;
        if (!h.src_cid) h.src_cid = cid;
        if (!h.dst_cid) h.dst_cid = vs::kHostCid;
        if (!h.type) h.type = vs::kTypeStream;
        advertise(h);
        uint8_t raw[vs::kHeaderSize];
        h.encode(raw);
        const uint64_t hdr = scratch(vs::kHeaderSize);
        std::memcpy(guest_.host(hdr), raw, sizeof(raw));
        std::vector<Buf> bufs{{hdr, vs::kHeaderSize, false}};
        if (len) {
            const uint64_t pay = scratch(len);
            std::memcpy(guest_.host(pay), data, len);
            bufs.push_back({pay, len, false});
        }
        driver.submit(vs::kQueueTx, bufs);
        reap_tx();
    }

    // A packet of this guest port to a host port with the guest's credit.
    vs::Header to_host(uint32_t guest_port, uint32_t host_port, uint16_t op, uint32_t flags = 0)
    {
        vs::Header h;
        h.src_port = guest_port;
        h.dst_port = host_port;
        h.op = op;
        h.flags = flags;
        h.buf_alloc = buf_alloc;
        h.fwd_cnt = fwd_cnt;
        return h;
    }

    void send_rw(uint32_t guest_port, uint32_t host_port, const std::string& s)
    {
        send(to_host(guest_port, host_port, vs::kOpRw), s.data(), static_cast<uint32_t>(s.size()));
    }

    unsigned reap_tx()
    {
        unsigned n = 0;
        uint32_t id, len;
        while (driver.queues[vs::kQueueTx]->get_used(id, len)) n++;
        return n;
    }

    // virtio_transport_rx_work(): used rx buffers, each refilled.
    std::vector<VsockPacket> receive(bool refill = true)
    {
        std::vector<VsockPacket> out;
        uint32_t id, len;
        while (driver.queues[vs::kQueueRx]->get_used(id, len)) {
            const uint64_t buf = buffers_[vs::kQueueRx][id];
            buffers_[vs::kQueueRx].erase(id);
            if (len >= vs::kHeaderSize) {
                VsockPacket p;
                p.h = vs::Header::decode(guest_.host(buf));
                const uint32_t n = std::min<uint32_t>(p.h.len, len - vs::kHeaderSize);
                p.data.assign(guest_.host(buf) + vs::kHeaderSize, guest_.host(buf) + vs::kHeaderSize + n);
                account(p);
                out.push_back(std::move(p));
            }
            if (refill) post(vs::kQueueRx, buf, rx_size_);
        }
        for (const VsockPacket& p : out) inbox.push_back(p);
        return out;
    }

    // Used event buffers (event ids).
    std::vector<uint32_t> events()
    {
        std::vector<uint32_t> out;
        uint32_t id, len;
        while (driver.queues[vs::kQueueEvent]->get_used(id, len)) {
            const uint64_t buf = buffers_[vs::kQueueEvent][id];
            buffers_[vs::kQueueEvent].erase(id);
            if (len == 4) out.push_back(guest_.get<uint32_t>(buf));
            post(vs::kQueueEvent, buf, 4);
        }
        return out;
    }

    // All payload bytes of RW packets from `host_port` to `guest_port` in the inbox.
    std::string take_data(uint32_t host_port, uint32_t guest_port)
    {
        receive();
        std::string s;
        for (auto it = inbox.begin(); it != inbox.end();) {
            if (it->h.op == vs::kOpRw && it->h.src_port == host_port && it->h.dst_port == guest_port) {
                s += it->text();
                it = inbox.erase(it);
            } else {
                ++it;
            }
        }
        return s;
    }

    // The first inbox packet with `op` (removed), if any.
    bool take(uint16_t op, VsockPacket& out)
    {
        receive();
        for (auto it = inbox.begin(); it != inbox.end(); ++it) {
            if (it->h.op == op) {
                out = *it;
                inbox.erase(it);
                return true;
            }
        }
        return false;
    }

    // The most payload the host had in flight (received minus advertised
    // fwd_cnt) on the connection host_port <-> guest_port.
    uint64_t peak_in_flight(uint32_t host_port, uint32_t guest_port) const
    {
        auto it = credit_.find({host_port, guest_port});
        return it == credit_.end() ? 0 : it->second.peak;
    }

    VirtioDriver driver;
    std::deque<VsockPacket> inbox;
    uint32_t buf_alloc = 256 * 1024;  // what this guest advertises
    uint32_t fwd_cnt = 0;
    bool fresh_buffers = false;  // tx packets that the device may leave queued
    // RW packets beyond the credit this guest advertised (must stay 0).
    unsigned credit_overruns = 0;

private:
    struct Credit {
        uint64_t received = 0;   // RW payload from the host
        uint64_t fwd_cnt = 0;    // the highest advertised
        uint64_t buf_alloc = 0;  // the highest advertised
        uint64_t peak = 0;
    };

    // What the host may send on the packet's connection (guest -> host).
    void advertise(const vs::Header& h)
    {
        Credit& c = credit_[{h.dst_port, h.src_port}];
        if (h.op == vs::kOpRequest) c = Credit{};  // a new connection
        c.fwd_cnt = std::max<uint64_t>(c.fwd_cnt, h.fwd_cnt);
        c.buf_alloc = std::max<uint64_t>(c.buf_alloc, h.buf_alloc);
    }

    void account(const VsockPacket& p)
    {
        Credit& c = credit_[{p.h.src_port, p.h.dst_port}];
        if (p.h.op == vs::kOpRequest) c = Credit{};  // the host connects
        if (p.h.op != vs::kOpRw) return;
        c.received += p.data.size();
        const uint64_t in_flight = c.received > c.fwd_cnt ? c.received - c.fwd_cnt : 0;
        c.peak = std::max(c.peak, in_flight);
        if (in_flight > c.buf_alloc) credit_overruns++;
    }

    void post(unsigned q, uint64_t gpa, uint32_t len)
    {
        DriverQueue& dq = *driver.queues[q];
        const uint16_t head = dq.add({{gpa, len, true}});
        buffers_[q][head] = gpa;
        const uint16_t old = dq.publish(head);
        if (dq.needs_kick(old)) driver.kick(q);
    }

    // Reused tx scratch space: each packet is consumed before the next.
    uint64_t scratch(uint32_t len)
    {
        if (fresh_buffers) return guest_.alloc(len, 8);
        if (len > scratch_size_[scratch_turn_]) {
            scratch_[scratch_turn_] = guest_.alloc(len, 8);
            scratch_size_[scratch_turn_] = len;
        }
        const uint64_t gpa = scratch_[scratch_turn_];
        scratch_turn_ ^= 1;
        return gpa;
    }

    FakeGuest& guest_;
    uint64_t cid;
    uint32_t rx_size_ = kRxBufSize;
    std::map<unsigned, std::map<uint32_t, uint64_t>> buffers_;
    std::map<std::pair<uint32_t, uint32_t>, Credit> credit_;  // (host port, guest port)
    uint64_t scratch_[2] = {0, 0};
    uint32_t scratch_size_[2] = {0, 0};
    unsigned scratch_turn_ = 0;
};

}  // namespace van_test
