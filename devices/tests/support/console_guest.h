// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest side of virtio-console with MULTIPORT, as Linux's
// drivers/char/virtio_console.c drives it: probe, control_work_handler(),
// add_port(), init_port_console(), port reads and writes.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fake_guest.h"
#include "van/devices/mmio.h"
#include "van/devices/virtio/console.h"
#include "virtio_driver.h"

namespace van_test {

namespace vc = van::devices::virtio::console;

struct Control {
    uint32_t id;
    uint16_t event;
    uint16_t value;
    std::string extra;
};

// The guest driver: probe, control_work_handler(), add_port(),
// init_port_console(), port reads and writes.
class GuestConsole {
public:
    GuestConsole(van::devices::MmioDevice& dev, FakeGuest& g, uint32_t max_ports)
        : d(dev, g), g_(g), max_ports_(max_ports)
    {
    }

    bool probe(bool multiport = true)
    {
        const uint64_t want = vd::feature_bit(vd::kFeatureRingEventIdx) |
                              (multiport ? vd::feature_bit(vc::kFeatureMultiport) : 0);
        const unsigned nq = multiport ? (max_ports_ + 1) * 2 : 2;
        if (!d.probe(want, std::vector<uint16_t>(nq, 32))) return false;
        multiport_ = (d.features & vd::feature_bit(vc::kFeatureMultiport)) != 0;
        if (multiport_) {
            for (int i = 0; i < 8; i++) post_in(vc::kControlIn, 4096);
            send_control(vc::kBadId, vc::kDeviceReady, 1);
        } else {
            fill_port(0);
        }
        return true;
    }

    void send_control(uint32_t id, uint16_t event, uint16_t value)
    {
        const uint64_t msg = g_.alloc(8);
        g_.put<uint32_t>(msg, id);
        g_.put<uint16_t>(msg + 4, event);
        g_.put<uint16_t>(msg + 6, value);
        d.submit(vc::kControlOut, {{msg, 8, false}});
        uint32_t i, l;
        while (d.queues[vc::kControlOut]->get_used(i, l)) {
        }
    }

    // control_work_handler() until the device stops talking.
    void run_control()
    {
        for (int round = 0; round < 64; round++) {
            uint32_t id, len;
            bool any = false;
            while (d.queues[vc::kControlIn]->get_used(id, len)) {
                any = true;
                const uint64_t buf = in_bufs_[vc::kControlIn][id];
                in_bufs_[vc::kControlIn].erase(id);
                Control c{g_.get<uint32_t>(buf), g_.get<uint16_t>(buf + 4), g_.get<uint16_t>(buf + 6),
                          std::string(reinterpret_cast<char*>(g_.host(buf + 8)), len > 8 ? len - 8 : 0)};
                log.push_back(c);
                post_in(vc::kControlIn, 4096, buf);
                handle(c);
            }
            if (!any) return;
        }
    }

    void handle(const Control& c)
    {
        switch (c.event) {
        case vc::kPortAdd:
            fill_port(c.id);
            send_control(c.id, vc::kPortReady, 1);
            break;
        case vc::kConsolePort:
            hvc.push_back(c.id);  // init_port_console(): hvc_alloc in this order
            guest_open[c.id] = true;
            send_control(c.id, vc::kPortOpen, 1);
            break;
        case vc::kPortName:
            names[c.id] = c.extra;
            break;
        case vc::kPortOpen:
            host_connected[c.id] = c.value != 0;
            break;
        case vc::kPortRemove:
            removed.push_back(c.id);
            break;
        case vc::kResize:
            if (c.extra.size() >= 4) {
                uint16_t cols, rows;
                std::memcpy(&cols, c.extra.data(), 2);
                std::memcpy(&rows, c.extra.data() + 2, 2);
                sizes[c.id] = {cols, rows};
            }
            break;
        default:
            break;
        }
    }

    void fill_port(uint32_t id)
    {
        for (int i = 0; i < 4; i++) post_in(vc::in_queue(id), 256);
    }

    // port_fops_open()/release().
    void open_port(uint32_t id, bool open)
    {
        guest_open[id] = open;
        send_control(id, vc::kPortOpen, open ? 1 : 0);
        run_control();
    }

    std::string read_port(uint32_t id)
    {
        std::string s;
        uint32_t i, len;
        const unsigned q = vc::in_queue(id);
        while (d.queues[q]->get_used(i, len)) {
            const uint64_t buf = in_bufs_[q][i];
            in_bufs_[q].erase(i);
            s.append(reinterpret_cast<char*>(g_.host(buf)), len);
            post_in(q, 256, buf);
        }
        return s;
    }

    // port_fops_write(): one buffer per write. Returns the descriptor head.
    void write_port(uint32_t id, const std::string& s)
    {
        const uint64_t buf = g_.alloc(s.size());
        std::memcpy(g_.host(buf), s.data(), s.size());
        d.submit(vc::out_queue(id), {{buf, static_cast<uint32_t>(s.size()), false}});
    }

    unsigned reclaim(uint32_t id)
    {
        unsigned n = 0;
        uint32_t i, l;
        while (d.queues[vc::out_queue(id)]->get_used(i, l)) n++;
        return n;
    }

    VirtioDriver d;
    std::vector<Control> log;
    std::vector<uint32_t> hvc;
    std::map<uint32_t, std::string> names;
    std::map<uint32_t, bool> host_connected;
    std::map<uint32_t, bool> guest_open;
    std::map<uint32_t, std::pair<uint16_t, uint16_t>> sizes;
    std::vector<uint32_t> removed;

private:
    void post_in(unsigned q, uint32_t size, uint64_t buf = 0)
    {
        if (!buf) buf = g_.alloc(size);
        van_test::DriverQueue& dq = *d.queues[q];
        const uint16_t head = dq.add({{buf, size, true}});
        in_bufs_[q][head] = buf;
        const uint16_t old = dq.publish(head);
        if (dq.needs_kick(old)) d.kick(q);
    }

    FakeGuest& g_;
    uint32_t max_ports_;
    bool multiport_ = false;
    std::map<unsigned, std::map<uint32_t, uint64_t>> in_bufs_;
};

}  // namespace van_test
