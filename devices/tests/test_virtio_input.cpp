// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-input driven as Linux's drivers/virtio/virtio_input.c drives it.
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/input.h"
#include "van/devices/virtio/mmio_transport.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using van_test::VirtioDriver;
namespace in = van::devices::virtio::input;

namespace {

// What virtinput_probe() learns, and the event stream input_event() sees.
class GuestInput {
public:
    GuestInput(VirtioMmioTransport& t, FakeGuest& g) : t_(t), d(t, g), g_(g) {}

    uint8_t select(uint8_t sel, uint8_t sub)
    {
        t_.mmio_write(mmio_reg::kConfig + 0, 1, sel);  // virtio_cwrite_le(select)
        t_.mmio_write(mmio_reg::kConfig + 1, 1, sub);
        return static_cast<uint8_t>(t_.mmio_read(mmio_reg::kConfig + 2, 1));
    }
    std::string bytes(size_t n)
    {
        std::string s;
        for (size_t i = 0; i < n; i++) s.push_back(static_cast<char>(t_.mmio_read(mmio_reg::kConfig + 8 + i, 1)));
        return s;
    }
    std::set<unsigned> bits(uint8_t sel, uint8_t sub)
    {
        std::set<unsigned> out;
        const uint8_t n = select(sel, sub);
        const std::string b = bytes(n);
        for (unsigned i = 0; i < n * 8u; i++) {
            if (static_cast<uint8_t>(b[i / 8]) & (1u << (i % 8))) out.insert(i);
        }
        return out;
    }

    bool probe()
    {
        if (!d.probe(feature_bit(kFeatureRingEventIdx), {64, 64})) return false;
        name = bytes(std::min<uint8_t>(select(in::kCfgIdName, 0), 64));
        serial = bytes(std::min<uint8_t>(select(in::kCfgIdSerial, 0), 64));
        if (select(in::kCfgIdDevids, 0) >= 8) {
            bustype = static_cast<uint16_t>(t_.mmio_read(mmio_reg::kConfig + 8, 2));
            vendor = static_cast<uint16_t>(t_.mmio_read(mmio_reg::kConfig + 10, 2));
            product = static_cast<uint16_t>(t_.mmio_read(mmio_reg::kConfig + 12, 2));
            version = static_cast<uint16_t>(t_.mmio_read(mmio_reg::kConfig + 14, 2));
        }
        props = bits(in::kCfgPropBits, 0);
        rep = select(in::kCfgEvBits, in::kEvRep) != 0;
        for (uint16_t type :
             {in::kEvKey, in::kEvRel, in::kEvAbs, in::kEvMsc, in::kEvSw, in::kEvLed, in::kEvSnd, in::kEvFf}) {
            std::set<unsigned> b = bits(in::kCfgEvBits, static_cast<uint8_t>(type));
            if (!b.empty()) ev[type] = b;
        }
        for (unsigned axis : ev[in::kEvAbs]) {
            if (select(in::kCfgAbsInfo, static_cast<uint8_t>(axis)) < 20) continue;
            InputAbsInfo a;
            a.min = static_cast<int32_t>(t_.mmio_read(mmio_reg::kConfig + 8, 4));
            a.max = static_cast<int32_t>(t_.mmio_read(mmio_reg::kConfig + 12, 4));
            a.fuzz = static_cast<int32_t>(t_.mmio_read(mmio_reg::kConfig + 16, 4));
            a.flat = static_cast<int32_t>(t_.mmio_read(mmio_reg::kConfig + 20, 4));
            a.res = static_cast<int32_t>(t_.mmio_read(mmio_reg::kConfig + 24, 4));
            abs[axis] = a;
        }
        // virtinput_fill_evt(): min(vring size, 64) buffers.
        for (int i = 0; i < 64; i++) post_event_buffer(g_.alloc(8, 8));
        return true;
    }

    void post_event_buffer(uint64_t buf)
    {
        van_test::DriverQueue& q = *d.queues[in::kQueueEvent];
        const uint16_t head = q.add({{buf, 8, true}});
        bufs_[head] = buf;
        const uint16_t old = q.publish(head);
        if (q.needs_kick(old)) d.kick(in::kQueueEvent);
    }

    // virtinput_recv_events(): input_event() each, then requeue.
    std::vector<InputEvent> events(bool requeue = true)
    {
        std::vector<InputEvent> out;
        uint32_t id, len;
        while (d.queues[in::kQueueEvent]->get_used(id, len)) {
            const uint64_t buf = bufs_[id];
            bufs_.erase(id);
            if (len == 8) out.push_back({g_.get<uint16_t>(buf), g_.get<uint16_t>(buf + 2), g_.get<int32_t>(buf + 4)});
            if (requeue) post_event_buffer(buf);
        }
        return out;
    }

    // virtinput_send_status().
    void status(uint16_t type, uint16_t code, int32_t value)
    {
        const uint64_t buf = g_.alloc(8, 8);
        g_.put<uint16_t>(buf, type);
        g_.put<uint16_t>(buf + 2, code);
        g_.put<int32_t>(buf + 4, value);
        d.submit(in::kQueueStatus, {{buf, 8, false}});
        uint32_t i, l;
        while (d.queues[in::kQueueStatus]->get_used(i, l)) {
        }
    }

private:
    VirtioMmioTransport& t_;

public:
    VirtioDriver d;
    std::string name, serial;
    uint16_t bustype = 0, vendor = 0, product = 0, version = 0;
    std::set<unsigned> props;
    bool rep = false;
    std::map<uint16_t, std::set<unsigned>> ev;
    std::map<unsigned, InputAbsInfo> abs;

private:
    FakeGuest& g_;
    std::map<uint32_t, uint64_t> bufs_;
};

InputEvent E(uint16_t type, uint16_t code, int32_t value) { return InputEvent{type, code, value}; }
const InputEvent kSyn{in::kEvSyn, in::kSynReport, 0};

}  // namespace

TEST(touchscreen_config_matches_the_idc_contract)
{
    FakeGuest g;
    IrqController irqs;
    VirtioTouchscreen::Options o;
    o.serial = "display0";
    VirtioTouchscreen ts(o);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &ts);
    GuestInput gi(t, g);
    CHECK_EQ(gi.d.r(mmio_reg::kDeviceId), kDeviceIdInput);
    REQUIRE(gi.probe());
    CHECK_STR(gi.name, "virtio_input_multi_touch_1");  // /vendor/usr/idc/virtio_input_multi_touch_1.idc
    CHECK_STR(gi.serial, "display0");
    CHECK_EQ(gi.bustype, in::kBusVirtual);
    CHECK_EQ(gi.vendor, 0x0627u);
    CHECK_EQ(gi.product, 0x0003u);
    CHECK_EQ(gi.version, 1u);
    CHECK(gi.props == std::set<unsigned>({in::kInputPropDirect}));
    CHECK(!gi.rep);
    CHECK(gi.ev[in::kEvKey] == std::set<unsigned>({in::kBtnTouch}));
    CHECK(gi.ev[in::kEvAbs] == std::set<unsigned>({in::kAbsMtSlot, in::kAbsMtPositionX, in::kAbsMtPositionY,
                                                   in::kAbsMtTrackingId, in::kAbsMtPressure}));
    CHECK(gi.ev.count(in::kEvRel) == 0 && gi.ev.count(in::kEvLed) == 0);
    CHECK_EQ(gi.abs[in::kAbsMtSlot].max, 9);  // input_mt_init_slots(10)
    CHECK_EQ(gi.abs[in::kAbsMtPositionX].max, 0x7fff);
    CHECK_EQ(gi.abs[in::kAbsMtPositionY].max, 0x7fff);
    CHECK_EQ(gi.abs[in::kAbsMtTrackingId].max, 0xffff);
    CHECK_EQ(gi.abs[in::kAbsMtPressure].max, 0x400);
    // Unknown selections have size 0; subsel != 0 on the ID items too.
    CHECK_EQ(gi.select(0x7f, 0), 0u);
    CHECK_EQ(gi.select(in::kCfgIdName, 1), 0u);
    CHECK_EQ(gi.select(in::kCfgAbsInfo, 0x00), 0u);  // ABS_X is not offered
    // The other displays' screens.
    VirtioTouchscreen::Options o11;
    o11.index = 11;
    CHECK_STR(VirtioTouchscreen(o11).config().name, "virtio_input_multi_touch_11");
}

TEST(touch_frames_are_type_b_multitouch)
{
    FakeGuest g;
    IrqController irqs;
    VirtioTouchscreen ts;
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &ts);
    GuestInput gi(t, g);
    CHECK(!ts.touch(TouchPoint{0, true, 1, 1, 0}));  // no driver yet: nothing queued
    REQUIRE(gi.probe());
    // First finger down: SLOT, new TRACKING_ID, X, Y, PRESSURE, BTN_TOUCH, SYN.
    REQUIRE(ts.touch(TouchPoint{0, true, 100, 200, 0}));
    CHECK(gi.events() == std::vector<InputEvent>({E(in::kEvAbs, in::kAbsMtSlot, 0), E(in::kEvAbs, in::kAbsMtTrackingId, 0),
                                                  E(in::kEvAbs, in::kAbsMtPositionX, 100),
                                                  E(in::kEvAbs, in::kAbsMtPositionY, 200),
                                                  E(in::kEvAbs, in::kAbsMtPressure, 0x400),
                                                  E(in::kEvKey, in::kBtnTouch, 1), kSyn}));
    CHECK_EQ(ts.fingers_down(), 1u);
    // Second finger and a move of the first in one frame: no BTN_TOUCH.
    const TouchPoint frame[] = {{0, true, 110, 210, 7}, {3, true, 40000, -5, 0}};
    REQUIRE(ts.touch(frame));
    CHECK(gi.events() == std::vector<InputEvent>({E(in::kEvAbs, in::kAbsMtSlot, 0),
                                                  E(in::kEvAbs, in::kAbsMtPositionX, 110),
                                                  E(in::kEvAbs, in::kAbsMtPositionY, 210),
                                                  E(in::kEvAbs, in::kAbsMtPressure, 7),
                                                  E(in::kEvAbs, in::kAbsMtSlot, 3),
                                                  E(in::kEvAbs, in::kAbsMtTrackingId, 1),
                                                  E(in::kEvAbs, in::kAbsMtPositionX, 0x7fff),  // clamped
                                                  E(in::kEvAbs, in::kAbsMtPositionY, 0),
                                                  E(in::kEvAbs, in::kAbsMtPressure, 0x400), kSyn}));
    CHECK_EQ(ts.fingers_down(), 2u);
    // Lifting a finger that is up, or a slot beyond the device: ignored.
    CHECK(!ts.touch(TouchPoint{5, false, 0, 0, 0}));
    CHECK(!ts.touch(TouchPoint{10, true, 0, 0, 0}));
    CHECK(gi.events().empty());
    // Lift both: TRACKING_ID -1 each, BTN_TOUCH 0 with the last.
    REQUIRE(ts.release_all());
    CHECK(gi.events() == std::vector<InputEvent>({E(in::kEvAbs, in::kAbsMtSlot, 0), E(in::kEvAbs, in::kAbsMtTrackingId, -1),
                                                  E(in::kEvAbs, in::kAbsMtSlot, 3), E(in::kEvAbs, in::kAbsMtTrackingId, -1),
                                                  E(in::kEvKey, in::kBtnTouch, 0), kSyn}));
    CHECK_EQ(ts.fingers_down(), 0u);
    // Tracking ids keep counting.
    REQUIRE(ts.touch(TouchPoint{1, true, 5, 5, 1}));
    const auto ev = gi.events();
    REQUIRE(ev.size() >= 2);
    CHECK(ev[1] == E(in::kEvAbs, in::kAbsMtTrackingId, 2));
}

TEST(events_wait_for_buffers_and_full_frames_drop_whole)
{
    FakeGuest g;
    IrqController irqs;
    InputDeviceConfig c = VirtioTouchscreen::make_config({});
    VirtioTouchscreen::Options o;
    VirtioTouchscreen ts(o);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &ts);
    GuestInput gi(t, g);
    REQUIRE(gi.probe());
    // Take buffers without returning them: 64 events fit.
    for (int i = 0; i < 20; i++) {
        REQUIRE(ts.touch(TouchPoint{0, true, i, i, 0}));
        gi.events(false);
    }
    const size_t queued = ts.queued_events();
    CHECK(queued > 0);
    // Returning buffers delivers the backlog in order.
    for (int i = 0; i < 64; i++) gi.post_event_buffer(g.alloc(8, 8));
    const auto later = gi.events();
    CHECK_EQ(later.size(), queued);
    CHECK_EQ(ts.queued_events(), 0u);
    CHECK(later.back() == kSyn);
    CHECK_EQ(ts.dropped_frames(), 0u);
    (void)c;
}

TEST(fifo_limit_drops_whole_frames)
{
    FakeGuest g;
    IrqController irqs;
    InputDeviceConfig c = VirtioKeyboard::make_config("qwerty2");
    c.max_queued_events = 5;
    c.queue_size = 1;
    VirtioInput dev(c);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &dev);
    VirtioDriver d(t, g);
    REQUIRE(d.probe(0, {1, 1}));  // one buffer only
    const InputEvent down[] = {E(in::kEvKey, 30, 1)};
    REQUIRE(dev.send(down));  // 2 events, none delivered (no buffers posted)
    REQUIRE(dev.send(down));  // 4 queued
    CHECK(!dev.send(down));   // 6 > 5: dropped whole
    CHECK_EQ(dev.queued_events(), 4u);
    CHECK_EQ(dev.dropped_frames(), 1u);
    const InputEvent foreign[] = {E(in::kEvKey, 0x110, 1)};  // BTN_LEFT: not a keyboard key
    CHECK(!dev.send(foreign));
}

TEST(events_undelivered_until_the_driver_makes_their_buffers_available)
{
    // virtio_input passes a used buffer's event on (input_event()) and then
    // makes the buffer available again: until then the event is undelivered
    FakeGuest g;
    IrqController irqs;
    VirtioKeyboard kb;
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &kb);
    GuestInput gi(t, g);
    CHECK_EQ(kb.undelivered_events(), 0u);  // not live
    REQUIRE(gi.probe());
    CHECK_EQ(kb.undelivered_events(), 0u);  // the driver's first buffers
    REQUIRE(kb.key(30, true));
    REQUIRE(kb.key(30, false));
    CHECK_EQ(kb.queued_events(), 0u);  // in the used ring
    CHECK_EQ(kb.undelivered_events(), 4u);
    // taken from the used ring, not made available again: undelivered
    CHECK_EQ(gi.events(false).size(), 4u);
    CHECK_EQ(kb.undelivered_events(), 4u);
    for (int i = 0; i < 3; i++) gi.post_event_buffer(g.alloc(8, 8));
    CHECK_EQ(kb.undelivered_events(), 1u);
    gi.post_event_buffer(g.alloc(8, 8));
    CHECK_EQ(kb.undelivered_events(), 0u);
    // passed on and made available at once (virtinput_recv_events())
    REQUIRE(kb.key(48, true));
    CHECK_EQ(kb.undelivered_events(), 2u);
    CHECK_EQ(gi.events().size(), 2u);
    CHECK_EQ(kb.undelivered_events(), 0u);
    // with no buffer: the FIFO's events are undelivered
    for (int i = 0; i < 40; i++) REQUIRE(kb.key(30, (i & 1) == 0));
    CHECK_EQ(kb.queued_events(), 80u - 64u);
    CHECK_EQ(kb.undelivered_events(), 80u);
    CHECK_EQ(gi.events().size(), 80u);  // requeued: the rest follows
    CHECK_EQ(kb.undelivered_events(), 0u);
    // a driver reset forgets them
    REQUIRE(kb.key(30, true));
    gi.d.w(mmio_reg::kStatus, 0);
    CHECK_EQ(kb.undelivered_events(), 0u);
}

TEST(keyboard_keys_leds_and_home)
{
    FakeGuest g;
    IrqController irqs;
    VirtioKeyboard kb;
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &kb);
    GuestInput gi(t, g);
    std::vector<InputEvent> status;
    kb.set_status_handler([&](const InputEvent& e) { status.push_back(e); });
    REQUIRE(gi.probe());
    CHECK_STR(gi.name, "qwerty2");  // /vendor/usr/idc/qwerty2.idc -> qwerty2.kl
    CHECK_EQ(gi.product, 0x0001u);
    CHECK(gi.props.empty());
    CHECK(!gi.rep);
    // Exactly the qwerty2.kl key set.
    const std::set<unsigned> want(VirtioKeyboard::stock_keys().begin(), VirtioKeyboard::stock_keys().end());
    CHECK(gi.ev[in::kEvKey] == want);
    CHECK_EQ(want.size(), VirtioKeyboard::stock_keys().size());  // no duplicates
    for (unsigned k : {102u, 158u, 116u, 115u, 114u, 580u, 30u, 28u, 57u}) CHECK(want.count(k));
    CHECK(!want.count(172));  // KEY_HOMEPAGE is not in the layout
    CHECK(gi.ev[in::kEvLed] == std::set<unsigned>({in::kLedNumLock, in::kLedCapsLock, in::kLedScrollLock}));
    CHECK(gi.ev[in::kEvFf] == std::set<unsigned>({in::kFfRumble}));  // the input-device vibrator
    REQUIRE(kb.key(158, true));
    REQUIRE(kb.key(158, false));
    CHECK(gi.events() == std::vector<InputEvent>({E(in::kEvKey, 158, 1), kSyn, E(in::kEvKey, 158, 0), kSyn}));
    // HOMEPAGE becomes HOME (the old project's rule).
    REQUIRE(kb.key(in::kKeyHomepage, true));
    CHECK(gi.events() == std::vector<InputEvent>({E(in::kEvKey, in::kKeyHome, 1), kSyn}));
    CHECK(!kb.key(0x110, true));  // not a key of the layout
    // LED state from the driver (input_inject_event -> virtinput_status).
    gi.status(in::kEvLed, in::kLedCapsLock, 1);
    CHECK_EQ(kb.leds(), 1u << in::kLedCapsLock);
    gi.status(in::kEvLed, in::kLedCapsLock, 0);
    CHECK_EQ(kb.leds(), 0u);
    REQUIRE(status.size() == 2);
    CHECK(status[0] == E(in::kEvLed, in::kLedCapsLock, 1));
    // A driver reset forgets the FIFO and the slots / LEDs.
    gi.status(in::kEvLed, in::kLedNumLock, 1);
    gi.d.w(mmio_reg::kStatus, 0);
    CHECK_EQ(kb.leds(), 0u);
    CHECK(!kb.key(30, true));  // not live
}

// Force feedback as our kernel's virtio_input sends it: a play is the
// magnitudes, then the effect id with its length; a stop the effect id
// with 0
TEST(keyboard_rumble_plays_and_stops)
{
    FakeGuest g;
    IrqController irqs;
    VirtioKeyboard kb;
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &kb);
    GuestInput gi(t, g);
    std::vector<InputRumble> got;
    std::vector<InputEvent> status;
    kb.set_rumble_handler([&](const InputRumble& r) { got.push_back(r); });
    kb.set_status_handler([&](const InputEvent& e) { status.push_back(e); });
    REQUIRE(gi.probe());
    auto play = [&](uint16_t id, uint16_t strong, uint16_t weak, int32_t ms) {
        gi.status(in::kEvFf, in::kFfRumble, static_cast<int32_t>(uint32_t{strong} << 16 | weak));
        gi.status(in::kEvFf, id, ms);
    };
    play(0, 0xffff, 0x8000, 300);
    gi.status(in::kEvFf, 0, 0);
    play(3, 0, 0x1234, -1);  // until stopped
    CHECK(got == (std::vector<InputRumble>{{true, 0, 300, 0xffff, 0x8000}, {false, 0, 0, 0, 0},
                                           {true, 3, -1, 0, 0x1234}}));
    CHECK_EQ(status.size(), 5u);  // every event to the status handler as well
    got.clear();
    // an effect id without the magnitudes before it, and a length below -1:
    // guest errors, dropped
    gi.status(in::kEvFf, 1, 200);
    gi.status(in::kEvFf, in::kFfRumble, 0x10001);
    gi.status(in::kEvFf, 1, -5);
    gi.status(in::kEvFf, 1, 200);  // the magnitudes went with the bad play
    CHECK(got.empty());
    // the LEDs are unchanged by it
    gi.status(in::kEvLed, in::kLedCapsLock, 1);
    CHECK_EQ(kb.leds(), 1u << in::kLedCapsLock);
    // a device reset forgets a play's magnitudes
    gi.status(in::kEvFf, in::kFfRumble, 0x10001);
    kb.reset();
    gi.status(in::kEvFf, 2, 100);
    CHECK(got.empty());
    play(2, 1, 1, 100);
    CHECK(got == (std::vector<InputRumble>{{true, 2, 100, 1, 1}}));

    // a device without EV_FF: nothing
    VirtioTouchscreen ts;
    VirtioMmioTransport t2(g.memory, IrqLine(&irqs, 99), &ts);
    GuestInput gt(t2, g);
    int rumbles = 0;
    ts.set_rumble_handler([&](const InputRumble&) { rumbles++; });
    REQUIRE(gt.probe());
    CHECK(gt.ev.count(in::kEvFf) == 0);
    gt.status(in::kEvFf, in::kFfRumble, 0x10001);
    gt.status(in::kEvFf, 0, 100);
    CHECK_EQ(rumbles, 0);
}

// Android's EventHub on the keyboard's evdev, as our kernel passes it on:
// each vibration step uploads the device's one effect again (EVIOCSFF with
// the same id, the step's length and a << 8 on both channels) and plays
// it; an off step and a cancel write the effect's stop (only while it
// plays); the file's close erases it (a stop as well). Telecom's ring
// [0 ms off, 1000 ms at 255, 1000 ms off] repeating from the second step
// is a play of 1000 ms and its stop every 2 s, in order, each once
TEST(keyboard_rumble_android_sequences)
{
    FakeGuest g;
    IrqController irqs;
    VirtioKeyboard kb;
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 98), &kb);
    GuestInput gi(t, g);
    std::vector<InputRumble> got;
    kb.set_rumble_handler([&](const InputRumble& r) { got.push_back(r); });
    REQUIRE(gi.probe());
    // virtinput_ff_playback(): the magnitudes, then the id with the length
    // times the count (-1 for a length of 0: until stopped); a stop is 0
    auto play = [&](uint16_t id, uint8_t amplitude, int32_t ms) {
        const uint32_t m = uint32_t{amplitude} << 8;
        gi.status(in::kEvFf, in::kFfRumble, static_cast<int32_t>(m << 16 | m));
        gi.status(in::kEvFf, id, ms);
    };
    auto stop = [&](uint16_t id) { gi.status(in::kEvFf, id, 0); };
    for (int cycle = 0; cycle < 4; cycle++) {
        play(0, 255, 1000);
        stop(0);
    }
    const InputRumble on{true, 0, 1000, 0xff00, 0xff00}, off{false, 0, 0, 0, 0};
    CHECK(got == (std::vector<InputRumble>{on, off, on, off, on, off, on, off}));
    got.clear();
    // a new vibration mid-play (the missed call's notification: 350 ms),
    // the effect uploaded again while it plays, then the file's close
    play(0, 255, 1000);
    play(0, 255, 350);
    stop(0);
    stop(0);  // the erase at the close: a stop of the effect again
    CHECK(got == (std::vector<InputRumble>{on, {true, 0, 350, 0xff00, 0xff00}, off, off}));
    got.clear();
    // EventHub's length 0 (until stopped): the kernel's -1; a second
    // device's effect id
    play(1, 200, -1);
    stop(1);
    CHECK(got == (std::vector<InputRumble>{{true, 1, -1, 0xc800, 0xc800}, {false, 1, 0, 0, 0}}));
}
