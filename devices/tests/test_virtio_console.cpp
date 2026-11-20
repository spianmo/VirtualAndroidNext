// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-console with MULTIPORT, driven as Linux's
// drivers/char/virtio_console.c drives it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/console.h"
#include "van/devices/virtio/mmio_transport.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using van_test::VirtioDriver;

namespace {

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
    GuestConsole(MmioDevice& dev, FakeGuest& g, uint32_t max_ports) : d(dev, g), g_(g), max_ports_(max_ports) {}

    bool probe(bool multiport = true)
    {
        const uint64_t want = feature_bit(kFeatureRingEventIdx) | (multiport ? feature_bit(console::kFeatureMultiport) : 0);
        const unsigned nq = multiport ? (max_ports_ + 1) * 2 : 2;
        if (!d.probe(want, std::vector<uint16_t>(nq, 32))) return false;
        multiport_ = (d.features & feature_bit(console::kFeatureMultiport)) != 0;
        if (multiport_) {
            for (int i = 0; i < 8; i++) post_in(console::kControlIn, 4096);
            send_control(console::kBadId, console::kDeviceReady, 1);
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
        d.submit(console::kControlOut, {{msg, 8, false}});
        uint32_t i, l;
        while (d.queues[console::kControlOut]->get_used(i, l)) {
        }
    }

    // control_work_handler() until the device stops talking.
    void run_control()
    {
        for (int round = 0; round < 64; round++) {
            uint32_t id, len;
            bool any = false;
            while (d.queues[console::kControlIn]->get_used(id, len)) {
                any = true;
                const uint64_t buf = in_bufs_[console::kControlIn][id];
                in_bufs_[console::kControlIn].erase(id);
                Control c{g_.get<uint32_t>(buf), g_.get<uint16_t>(buf + 4), g_.get<uint16_t>(buf + 6),
                          std::string(reinterpret_cast<char*>(g_.host(buf + 8)), len > 8 ? len - 8 : 0)};
                log.push_back(c);
                post_in(console::kControlIn, 4096, buf);
                handle(c);
            }
            if (!any) return;
        }
    }

    void handle(const Control& c)
    {
        switch (c.event) {
        case console::kPortAdd:
            fill_port(c.id);
            send_control(c.id, console::kPortReady, 1);
            break;
        case console::kConsolePort:
            hvc.push_back(c.id);  // init_port_console(): hvc_alloc in this order
            guest_open[c.id] = true;
            send_control(c.id, console::kPortOpen, 1);
            break;
        case console::kPortName:
            names[c.id] = c.extra;
            break;
        case console::kPortOpen:
            host_connected[c.id] = c.value != 0;
            break;
        case console::kPortRemove:
            removed.push_back(c.id);
            break;
        case console::kResize:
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
        for (int i = 0; i < 4; i++) post_in(console::in_queue(id), 256);
    }

    // port_fops_open()/release().
    void open_port(uint32_t id, bool open)
    {
        guest_open[id] = open;
        send_control(id, console::kPortOpen, open ? 1 : 0);
        run_control();
    }

    std::string read_port(uint32_t id)
    {
        std::string s;
        uint32_t i, len;
        const unsigned q = console::in_queue(id);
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
        d.submit(console::out_queue(id), {{buf, static_cast<uint32_t>(s.size()), false}});
    }

    unsigned reclaim(uint32_t id)
    {
        unsigned n = 0;
        uint32_t i, l;
        while (d.queues[console::out_queue(id)]->get_used(i, l)) n++;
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

class PortRecorder final : public ConsolePortHandler {
public:
    size_t on_data(ConsolePort&, const uint8_t* data, size_t len) override
    {
        const size_t n = std::min(len, take);
        data_.append(reinterpret_cast<const char*>(data), n);
        return n;
    }
    void on_guest_open(ConsolePort&, bool open) override { opens.push_back(open); }
    void on_writable(ConsolePort&) override { writable++; }
    size_t take = SIZE_MAX;
    std::string data_;
    std::vector<bool> opens;
    int writable = 0;
};

struct Rig {
    FakeGuest guest{8 << 20};
    IrqController irqs;
    VirtioConsole console;
    VirtioMmioTransport transport;
    GuestConsole g;
    explicit Rig(VirtioConsole::Options o)
        : console(std::move(o)), transport(guest.memory, IrqLine(&irqs, 97), &console),
          g(transport, guest, options_max(console))
    {
    }
    static uint32_t options_max(const VirtioConsole& c) { return c.num_queues() / 2 - 1; }
};

VirtioConsole::Options stock(int api, uint32_t max_ports = 8)
{
    VirtioConsole::Options o;
    o.max_ports = max_ports;
    o.ports = VirtioConsole::stock_ports(api);
    return o;
}

}  // namespace

TEST(stock_port_sets)
{
    CHECK(VirtioConsole::stock_ports(30).empty());
    const auto p33 = VirtioConsole::stock_ports(33);
    REQUIRE(p33.size() == 3);
    CHECK(p33[0].id == 0 && p33[0].console && p33[0].name.empty());
    CHECK(p33[1].id == 1 && p33[1].console && p33[1].name.empty());
    CHECK(p33[2].id == 2 && !p33[2].console && p33[2].name == "bluetooth");
    const auto p37 = VirtioConsole::stock_ports(37);
    REQUIRE(p37.size() == 4);
    CHECK(p37[2].id == 2 && p37[2].console && p37[2].name == "uwb");
    CHECK(p37[3].id == 3 && !p37[3].console && p37[3].name == "bluetooth");
    // The default device has QEMU's 31 ports: 64 queues.
    VirtioConsole c;
    CHECK_EQ(c.num_queues(), 64u);
    CHECK_EQ(c.device_id(), kDeviceIdConsole);
    CHECK(c.device_features() & feature_bit(console::kFeatureMultiport));
    CHECK(!(c.device_features() & feature_bit(console::kFeatureSize)));
}

TEST(multiport_handshake_gives_the_stock_hvc_and_names)
{
    Rig rig(stock(37));
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 4, 4), 8u);  // max_nr_ports
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    CHECK(rig.console.driver_ready());
    // PORT_ADD for every port, in id order, first.
    std::vector<uint32_t> adds;
    for (const Control& c : rig.g.log) {
        if (c.event == console::kPortAdd) adds.push_back(c.id);
    }
    CHECK(adds == std::vector<uint32_t>({0, 1, 2, 3}));
    // hvc0 = port 0, hvc1 = port 1 (logcat), hvc2 = port 2 (uwb).
    CHECK(rig.g.hvc == std::vector<uint32_t>({0, 1, 2}));
    CHECK_STR(rig.g.names[2], "uwb");
    CHECK_STR(rig.g.names[3], "bluetooth");
    CHECK(rig.g.names.count(0) == 0 && rig.g.names.count(1) == 0);
    for (uint32_t id = 0; id < 4; id++) {
        CHECK(rig.g.host_connected[id]);
        CHECK(rig.console.port(id)->ready());
    }
    // Per port: CONSOLE_PORT, PORT_NAME, PORT_OPEN, as QEMU sends them.
    std::vector<uint16_t> port2;
    for (const Control& c : rig.g.log) {
        if (c.id == 2) port2.push_back(c.event);
    }
    CHECK(port2 == std::vector<uint16_t>({console::kPortAdd, console::kConsolePort, console::kPortName,
                                          console::kPortOpen}));
    // Console ports are open on the guest side (hvc), generic ones not yet.
    CHECK(rig.console.port(0)->guest_open());
    CHECK(rig.console.port(2)->guest_open());
    CHECK(!rig.console.port(3)->guest_open());
    CHECK(rig.console.find_port("bluetooth") == rig.console.port(3));
}

TEST(host_data_waits_for_the_guest_to_open_the_port)
{
    VirtioConsole::Options o = stock(33);
    o.port_buffer = 16;
    Rig rig(o);
    ConsolePort* bt = rig.console.port(2);
    auto rec = std::make_shared<PortRecorder>();
    bt->set_handler(rec);
    CHECK_EQ(bt->write("stale"), 5u);  // before the driver: dropped by its reset
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    CHECK_EQ(bt->buffered_out(), 0u);
    CHECK_EQ(bt->write("early"), 5u);
    CHECK_STR(rig.g.read_port(2), "");  // the guest has not opened it
    CHECK_EQ(bt->write("0123456789abcdef"), 11u);  // the buffer is full
    rig.g.open_port(2, true);
    CHECK(rec->opens == std::vector<bool>({true}));
    CHECK_STR(rig.g.read_port(2), "early0123456789a");  // 256-byte buffers, 4 of them
    CHECK_EQ(rec->writable, 1);
    CHECK_EQ(bt->buffered_out(), 0u);
    CHECK_EQ(bt->write("more"), 4u);
    CHECK_STR(rig.g.read_port(2), "more");
    rig.g.open_port(2, false);
    CHECK(rec->opens == std::vector<bool>({true, false}));
    bt->write("held");
    CHECK_STR(rig.g.read_port(2), "");
    // The console port flows as soon as CONSOLE_PORT opened it.
    rig.console.port(0)->write("Linux version 6.");
    CHECK_STR(rig.g.read_port(0), "Linux version 6.");
}

TEST(guest_writes_and_backpressure)
{
    Rig rig(stock(33));
    auto bt = std::make_shared<PortRecorder>();
    rig.console.port(2)->set_handler(bt);  // "bluetooth", a generic port
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    rig.g.open_port(2, true);
    rig.g.write_port(2, "hci0");
    CHECK_STR(bt->data_, "hci0");
    CHECK_EQ(rig.g.reclaim(2), 1u);
    // The host takes 4 bytes at a time: the guest's buffer stays with the
    // device until it is consumed (the guest's write blocks: outvq_full).
    bt->take = 4;
    rig.g.write_port(2, "abcdefghij");
    rig.g.write_port(2, "KLMN");
    CHECK_STR(bt->data_.substr(4), "abcd");
    CHECK_EQ(rig.g.reclaim(2), 0u);
    rig.console.port(2)->resume_read();
    CHECK_STR(bt->data_.substr(4), "abcdefgh");
    bt->take = SIZE_MAX;
    rig.console.port(2)->resume_read();
    CHECK_STR(bt->data_.substr(4), "abcdefghijKLMN");
    CHECK_EQ(rig.g.reclaim(2), 2u);
    // No handler: guest output is dropped (QEMU's null chardev).
    rig.g.write_port(0, "boot log");
    CHECK_EQ(rig.g.reclaim(0), 1u);
}

TEST(console_ports_return_guest_buffers_at_once)
{
    // hvc writes (put_chars) spin with interrupts off until the device
    // returns the buffer: a slow host must never hold it.
    VirtioConsole::Options o = stock(33);
    o.port_buffer = 16;
    Rig rig(o);
    auto logcat = std::make_shared<PortRecorder>();
    rig.console.port(1)->set_handler(logcat);  // hvc1: logcat -f /dev/hvc1
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    logcat->take = 4;
    rig.g.write_port(1, "abcdefghij");
    CHECK_EQ(rig.g.reclaim(1), 1u);
    rig.g.write_port(1, "KLMN");
    CHECK_EQ(rig.g.reclaim(1), 1u);
    CHECK_STR(logcat->data_, "abcd");  // the rest waits for resume_read()
    rig.console.port(1)->resume_read();
    CHECK_STR(logcat->data_, "abcdefgh");
    logcat->take = SIZE_MAX;
    rig.console.port(1)->resume_read();
    CHECK_STR(logcat->data_, "abcdefghijKLMN");
    // Beyond port_buffer (16) the guest's output is dropped, not held.
    logcat->take = 0;
    rig.g.write_port(1, "0123456789");
    rig.g.write_port(1, "ABCDEFGHIJ");
    CHECK_EQ(rig.g.reclaim(1), 2u);
    CHECK_EQ(rig.console.port(1)->dropped_guest_bytes(), 4u);
    logcat->take = SIZE_MAX;
    rig.console.port(1)->resume_read();
    CHECK_STR(logcat->data_.substr(14), "0123456789ABCDEF");
    CHECK_EQ(rig.console.port(1)->dropped_guest_bytes(), 4u);
}

namespace {

// Removes its own port from inside a callback (the API allows it).
class SelfRemover final : public ConsolePortHandler {
public:
    explicit SelfRemover(VirtioConsole& c) : console_(c) {}
    size_t on_data(ConsolePort& port, const uint8_t* data, size_t len) override
    {
        data_.append(reinterpret_cast<const char*>(data), len / 2);
        if (remove_on_data) console_.remove_port(port.id());
        if (readd) console_.add_port(ConsolePortConfig{port.id(), "again", false, true, 0, 0});
        return len / 2;  // took half before hanging up
    }
    void on_guest_open(ConsolePort& port, bool open) override
    {
        opens.push_back(open);
        if (open && remove_on_open) console_.remove_port(port.id());
    }
    VirtioConsole& console_;
    bool remove_on_data = false;
    bool remove_on_open = false;
    bool readd = false;
    std::string data_;
    std::vector<bool> opens;
};

}  // namespace

TEST(ports_removed_from_their_own_callbacks)
{
    Rig rig(stock(37));
    auto bt = std::make_shared<SelfRemover>(rig.console);
    bt->remove_on_data = true;
    bt->readd = true;  // and a new port takes the id at once
    auto uwb = std::make_shared<SelfRemover>(rig.console);
    uwb->remove_on_data = true;
    auto hvc1 = std::make_shared<SelfRemover>(rig.console);
    hvc1->remove_on_open = true;
    rig.console.port(3)->set_handler(bt);    // "bluetooth", generic
    rig.console.port(2)->set_handler(uwb);   // "uwb", a console port
    rig.console.port(1)->set_handler(hvc1);  // hvc1: removed when it opens
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    // hvc1 opened (CONSOLE_PORT) and its handler removed it right away.
    CHECK(hvc1->opens == std::vector<bool>({true, false}));
    CHECK(rig.console.port(1) == nullptr);
    rig.g.open_port(3, true);
    rig.g.write_port(3, "hci-packet");
    CHECK_STR(bt->data_, "hci-p");
    CHECK_EQ(rig.g.reclaim(3), 1u);  // the held buffer went back
    CHECK(bt->opens == std::vector<bool>({true, false}));
    ConsolePort* again = rig.console.port(3);
    REQUIRE(again != nullptr);
    CHECK_STR(again->name(), "again");
    rig.g.write_port(2, "uwb-frame");
    CHECK_STR(uwb->data_, "uwb-");
    CHECK_EQ(rig.g.reclaim(2), 1u);
    CHECK(rig.console.port(2) == nullptr);
    rig.g.run_control();
    CHECK(rig.g.removed == std::vector<uint32_t>({1, 3, 2}));
    // Guest output for a removed port comes back unread.
    rig.g.write_port(2, "late");
    CHECK_EQ(rig.g.reclaim(2), 1u);
    CHECK_STR(uwb->data_, "uwb-");
}

TEST(host_open_races_with_set_host_open)
{
    // Getters read under the transport lock (ThreadSanitizer checks this).
    Rig rig(stock(37));
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    ConsolePort* bt = rig.console.port(3);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int i = 0; i < 2000; i++) bt->set_host_open((i & 1) != 0);
        stop = true;
    });
    unsigned open = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
        open += bt->host_open() ? 1 : 0;
        open += bt->guest_open() ? 1 : 0;
    }
    writer.join();
    CHECK(stop.load());
    CHECK(bt->host_open());  // the last call opened it
    (void)open;
}

TEST(host_open_close_and_resize)
{
    VirtioConsole::Options o = stock(37);
    o.ports[3].host_open = false;  // bluetooth: no host side yet
    o.ports[0].cols = 80;
    o.ports[0].rows = 25;
    Rig rig(o);
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    CHECK(!rig.g.host_connected[3]);
    CHECK(rig.g.sizes[0] == std::make_pair(uint16_t{80}, uint16_t{25}));
    auto rec = std::make_shared<PortRecorder>();
    rig.console.port(3)->set_handler(rec);
    rig.g.write_port(3, "dropped");  // host side closed: QEMU drops it
    CHECK_EQ(rig.g.reclaim(3), 1u);
    CHECK(rec->data_.empty());
    rig.console.port(3)->set_host_open(true);
    rig.g.run_control();
    CHECK(rig.g.host_connected[3]);
    rig.g.write_port(3, "hci");
    CHECK_STR(rec->data_, "hci");
    rig.console.port(3)->set_host_open(false);
    rig.g.run_control();
    CHECK(!rig.g.host_connected[3]);
    rig.console.port(2)->resize(132, 43);
    rig.g.run_control();
    CHECK(rig.g.sizes[2] == std::make_pair(uint16_t{132}, uint16_t{43}));
    rig.console.port(3)->resize(1, 1);  // not a console: no RESIZE
    rig.g.run_control();
    CHECK(rig.g.sizes.count(3) == 0);
}

TEST(port_hotplug)
{
    Rig rig(stock(33));
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    CHECK(rig.console.add_port(ConsolePortConfig{2, "dup", false, true, 0, 0}) == nullptr);
    CHECK(rig.console.add_port(ConsolePortConfig{8, "beyond", false, true, 0, 0}) == nullptr);
    ConsolePort* gnss = rig.console.add_port(ConsolePortConfig{4, "gnss", false, true, 0, 0});
    REQUIRE(gnss != nullptr);
    rig.g.run_control();
    CHECK_STR(rig.g.names[4], "gnss");
    CHECK(gnss->ready());
    CHECK(rig.g.host_connected[4]);
    rig.g.open_port(4, true);
    gnss->write("$GPGGA");
    CHECK_STR(rig.g.read_port(4), "$GPGGA");
    // A buffer held for a slow host is returned on removal.
    auto rec = std::make_shared<PortRecorder>();
    rec->take = 0;
    gnss->set_handler(rec);
    rig.g.write_port(4, "fix");
    CHECK_EQ(rig.g.reclaim(4), 0u);
    CHECK(rig.console.remove_port(4));
    CHECK_EQ(rig.g.reclaim(4), 1u);
    rig.g.run_control();
    CHECK(rig.g.removed == std::vector<uint32_t>({4}));
    CHECK(rig.console.port(4) == nullptr);
    CHECK(!rig.console.remove_port(4));
}

TEST(reset_closes_ports_and_the_handshake_repeats)
{
    Rig rig(stock(33));
    auto rec = std::make_shared<PortRecorder>();
    rig.console.port(2)->set_handler(rec);
    REQUIRE(rig.g.probe());
    rig.g.run_control();
    rig.g.open_port(2, true);
    rig.g.d.w(mmio_reg::kStatus, 0);
    CHECK(rec->opens == std::vector<bool>({true, false}));
    CHECK(!rig.console.driver_ready());
    CHECK(!rig.console.port(2)->ready());
    GuestConsole g2(rig.transport, rig.guest, 8);
    REQUIRE(g2.probe());
    g2.run_control();
    CHECK(g2.hvc == std::vector<uint32_t>({0, 1}));
    CHECK_STR(g2.names[2], "bluetooth");
}

TEST(single_port_without_multiport)
{
    VirtioConsole::Options o;
    o.max_ports = 1;
    o.ports.push_back(ConsolePortConfig{0, "", true, true, 0, 0});
    Rig rig(o);
    auto rec = std::make_shared<PortRecorder>();
    rig.console.port(0)->set_handler(rec);
    REQUIRE(rig.g.probe(false));
    CHECK(!(rig.g.d.features & feature_bit(console::kFeatureMultiport)));
    rig.console.port(0)->write("console");
    CHECK_STR(rig.g.read_port(0), "console");
    rig.g.write_port(0, "typed");
    CHECK_STR(rec->data_, "typed");
}
