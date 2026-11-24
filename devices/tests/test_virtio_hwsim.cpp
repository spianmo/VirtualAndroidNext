// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio mac80211_hwsim with its access point, driven as Linux's
// mac80211_hwsim.c drives it (support/hwsim_guest.h): one generic netlink
// message per tx buffer (HWSIM_CMD_FRAME from the radio, with its flags,
// rates and cookie), rx buffers of a netlink page each, and every message
// the device answers checked as the driver parses it (NL_VALIDATE_STRICT
// against its policy); the station's frames as mac80211 builds them.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/net.h"
#include "van/devices/virtio/wifi_hwsim.h"
#include "hwsim_guest.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using namespace van_test::wifi;

namespace {

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{0};
};

// Runs due callbacks on the calling thread when the test moves the clock
class ManualScheduler final : public Scheduler {
public:
    const Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t deadline_ns, TimerCallback fn) override
    {
        std::lock_guard lock(mutex_);
        const uint64_t id = next_++;
        timers_[id] = {deadline_ns, std::move(fn)};
        return id;
    }
    bool cancel(uint64_t id) override
    {
        std::lock_guard lock(mutex_);
        return timers_.erase(id) != 0;
    }
    void advance(uint64_t ns)
    {
        clock_.now += ns;
        for (;;) {
            TimerCallback fn;
            {
                std::lock_guard lock(mutex_);
                auto due = timers_.end();
                for (auto it = timers_.begin(); it != timers_.end(); ++it) {
                    if (it->second.first <= clock_.now && (due == timers_.end() || it->second.first < due->second.first)) {
                        due = it;
                    }
                }
                if (due == timers_.end()) return;
                fn = std::move(due->second.second);
                timers_.erase(due);
            }
            fn();
        }
    }
    size_t pending() const
    {
        std::lock_guard lock(mutex_);
        return timers_.size();
    }

private:
    ManualClock clock_;
    mutable std::mutex mutex_;
    std::map<uint64_t, std::pair<uint64_t, TimerCallback>> timers_;
    uint64_t next_ = 1;
};

struct Rig {
    FakeGuest g{8 << 20};
    IrqController irqs;
    LoopbackNetBackend uplink;
    ManualScheduler sched;
    std::vector<std::pair<bool, MacAddress>> events;
    VirtioWifi dev;
    VirtioMmioTransport t;
    GuestRadio radio{t, g};

    explicit Rig(VirtioWifi::Config c = {})
        : dev(&uplink, &sched, with_events(std::move(c))), t(g.memory, IrqLine(&irqs, 70), &dev)
    {
        uplink.echo = false;
    }
    VirtioWifi::Config with_events(VirtioWifi::Config c)
    {
        c.on_station = [this](bool joined, const MacAddress& s) { events.emplace_back(joined, s); };
        return c;
    }

    bool associate() { return radio.associate(); }
};

}  // namespace

TEST(identity)
{
    Rig rig;
    CHECK_EQ(rig.radio.d.r(mmio_reg::kDeviceId), kDeviceIdMac80211Hwsim);
    // mac80211_hwsim asks for no feature: VERSION_1 and the ring's only
    CHECK_EQ(rig.radio.d.device_features() & ~(feature_bit(kFeatureVersion1) | feature_bit(kFeatureRingIndirectDesc) |
                                              feature_bit(kFeatureRingEventIdx)),
             uint64_t{0});
    REQUIRE(rig.radio.probe());
    rig.radio.d.w(mmio_reg::kQueueSel, hwsim::kQueueRx);
    CHECK_EQ(rig.radio.d.r(mmio_reg::kQueueNumMax), 256u);
    CHECK_EQ(rig.dev.frequency_mhz(), kFreq);
    CHECK(rig.radio.receive().empty());
}

TEST(probe_request_gets_the_status_then_a_probe_response)
{
    Rig rig;
    REQUIRE(rig.radio.probe());
    const uint64_t cookie = rig.radio.send_frame(probe_request(""));
    auto msgs = rig.radio.receive();
    CHECK_EQ(rig.radio.malformed, 0u);
    REQUIRE(msgs.size() == 2);
    // TX_INFO first: the radio's address, the frame's flags with ACK, its
    // cookie and rates
    const Msg& info = msgs[0];
    CHECK_EQ(info.cmd, hwsim::kCmdTxInfoFrame);
    REQUIRE(info.has(hwsim::kAttrAddrTransmitter) && info.has(hwsim::kAttrFlags) && info.has(hwsim::kAttrCookie) &&
            info.has(hwsim::kAttrSignal) && info.has(hwsim::kAttrTxInfo));
    CHECK(std::memcmp(info.a.at(hwsim::kAttrAddrTransmitter).data(), kRadio, 6) == 0);
    CHECK_EQ(info.u32(hwsim::kAttrFlags), 1u | hwsim::kTxStatAck);
    CHECK_EQ(le64(info.a.at(hwsim::kAttrCookie).data()), cookie);
    CHECK_EQ(info.a.at(hwsim::kAttrTxInfo)[1], uint8_t{2});
    CHECK_EQ(static_cast<int32_t>(info.u32(hwsim::kAttrSignal)), -50);
    // then the probe response to the radio, on channel 6
    const Msg& fr = msgs[1];
    CHECK_EQ(fr.cmd, hwsim::kCmdFrame);
    REQUIRE(fr.has(hwsim::kAttrAddrReceiver) && fr.has(hwsim::kAttrFrame) && fr.has(hwsim::kAttrRxRate) &&
            fr.has(hwsim::kAttrSignal) && fr.has(hwsim::kAttrFreq));
    CHECK(std::memcmp(fr.a.at(hwsim::kAttrAddrReceiver).data(), kRadio, 6) == 0);
    CHECK_EQ(fr.u32(hwsim::kAttrFreq), kFreq);
    CHECK_EQ(fr.u32(hwsim::kAttrRxRate), 0u);
    const Bytes& f = fr.a.at(hwsim::kAttrFrame);
    REQUIRE(f.size() > 36);
    CHECK_EQ(f[0], uint8_t{5 << 4});  // probe response
    CHECK(std::memcmp(&f[4], kSta, 6) == 0);
    CHECK(std::memcmp(&f[10], kBssid, 6) == 0);
    CHECK(std::memcmp(&f[16], kBssid, 6) == 0);
    CHECK_EQ(le16(&f[24 + 8]), 100u);    // beacon interval, TU
    CHECK_EQ(le16(&f[24 + 10]) & 1, 1);  // ESS
    CHECK(find_ie(f, 36, 0) == Bytes({'A', 'n', 'd', 'r', 'o', 'i', 'd', 'W', 'i', 'f', 'i'}));
    CHECK(find_ie(f, 36, 3) == Bytes({6}));
    CHECK(find_ie(f, 36, 1).has_value() && find_ie(f, 36, 50).has_value());
    CHECK(!find_ie(f, 36, 5).has_value());  // a TIM only in beacons

    // Its own SSID: answered; another network's: not; another channel:
    // not acknowledged, not answered
    rig.radio.send_frame(probe_request("AndroidWifi"));
    CHECK_EQ(rig.radio.frames(rig.radio.receive()).size(), 1u);
    rig.radio.send_frame(probe_request("OtherNet"));
    msgs = rig.radio.receive();
    CHECK_EQ(msgs.size(), 1u);
    rig.radio.send_frame(probe_request(""), 2412);
    msgs = rig.radio.receive();
    REQUIRE(msgs.size() == 1);
    CHECK_EQ(msgs[0].cmd, hwsim::kCmdTxInfoFrame);
    CHECK_EQ(msgs[0].u32(hwsim::kAttrFlags) & hwsim::kTxStatAck, 0u);
    CHECK_EQ(rig.radio.malformed, 0u);
}

TEST(open_authentication_and_association)
{
    Rig rig;
    REQUIRE(rig.radio.probe());
    // association before authentication: deauthenticated (class 2)
    rig.radio.send_frame(assoc_request());
    auto f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 1);
    CHECK_EQ(f[0][0], uint8_t{12 << 4});
    CHECK_EQ(le16(&f[0][24]), 6u);
    // shared key / SAE: refused (status 13)
    rig.radio.send_frame(auth_request(3));
    f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 1);
    CHECK_EQ(le16(&f[0][24 + 4]), 13u);
    // open system: sequence 2, status 0
    rig.radio.send_frame(auth_request());
    f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 1);
    CHECK_EQ(f[0][0], uint8_t{11 << 4});
    CHECK_EQ(le16(&f[0][24]), 0u);
    CHECK_EQ(le16(&f[0][26]), 2u);
    CHECK_EQ(le16(&f[0][28]), 0u);
    CHECK(rig.events.empty());
    // association: status 0, AID 1, the rates
    rig.radio.send_frame(assoc_request());
    f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 1);
    CHECK_EQ(f[0][0], uint8_t{1 << 4});
    CHECK_EQ(le16(&f[0][24 + 2]), 0u);
    CHECK_EQ(le16(&f[0][24 + 4]), 0xc001u);
    CHECK(find_ie(f[0], 30, 1).has_value());
    REQUIRE(rig.events.size() == 1);
    CHECK(rig.events[0].first);
    CHECK(std::memcmp(rig.events[0].second.data(), kSta, 6) == 0);
    VirtioWifi::Stats s = rig.dev.stats();
    CHECK(s.associated);
    CHECK(std::memcmp(s.radio.data(), kRadio, 6) == 0);
    // deauthentication: the station left
    rig.radio.send_frame(mgmt(12, kBssid, kSta, kBssid));
    rig.radio.receive();
    REQUIRE(rig.events.size() == 2);
    CHECK(!rig.events[1].first);
    CHECK(!rig.dev.stats().associated);
    // an association request for another SSID after authentication: refused
    rig.radio.send_frame(auth_request());
    rig.radio.receive();
    rig.radio.send_frame(assoc_request("OtherNet"));
    f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 1);
    CHECK(le16(&f[0][24 + 2]) != 0);
    CHECK(!rig.dev.stats().associated);
    CHECK_EQ(rig.radio.malformed, 0u);
}

TEST(data_frames_both_ways)
{
    Rig rig;
    REQUIRE(rig.radio.probe());
    // data from a station that is not associated: deauthenticated (class 3)
    rig.radio.send_frame(data_frame(kGateway, 0x0800, Bytes(20, 1)));
    auto f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 1);
    CHECK_EQ(f[0][0], uint8_t{12 << 4});
    CHECK_EQ(le16(&f[0][24]), 7u);
    CHECK(rig.uplink.sent().empty());
    REQUIRE(rig.associate());

    // station -> uplink: Ethernet II with DA = addr3, SA = addr2
    Bytes payload(1500);
    for (size_t i = 0; i < payload.size(); i++) payload[i] = static_cast<uint8_t>(i * 7);
    rig.radio.send_frame(data_frame(kGateway, 0x0800, payload));
    rig.radio.send_frame(data_frame(kBroadcast, 0x0806, Bytes(28, 2), /*qos=*/true));
    auto msgs = rig.radio.receive();
    CHECK_EQ(msgs.size(), 2u);  // the two statuses, both acknowledged
    for (const Msg& m : msgs) CHECK(m.u32(hwsim::kAttrFlags) & hwsim::kTxStatAck);
    auto sent = rig.uplink.sent();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == ethernet(kGateway, kSta, 0x0800, payload));
    CHECK(sent[1] == ethernet(kBroadcast, kSta, 0x0806, Bytes(28, 2)));

    // uplink -> station: FromDS, addr1 = DA, addr2 = BSSID, addr3 = SA,
    // LLC/SNAP and the ethertype, at 54 Mb/s
    CHECK(rig.uplink.inject(ethernet(kSta, kGateway, 0x0800, payload)));
    CHECK(rig.uplink.inject(ethernet(kBroadcast, kGateway, 0x0806, Bytes(28, 3))));
    const uint8_t other[6] = {0x02, 0x99, 0, 0, 0, 1};
    CHECK(!rig.uplink.inject(ethernet(other, kGateway, 0x0800, payload)));  // not our station
    msgs = rig.radio.receive();
    REQUIRE(msgs.size() == 2);
    for (const Msg& m : msgs) CHECK_EQ(m.u32(hwsim::kAttrRxRate), uint32_t{hwsim::kRateIndex54M});
    f = rig.radio.frames(msgs);
    CHECK_EQ(f[0][0], uint8_t{2 << 2});
    CHECK_EQ(f[0][1], uint8_t{0x02});
    CHECK(std::memcmp(&f[0][4], kSta, 6) == 0);
    CHECK(std::memcmp(&f[0][10], kBssid, 6) == 0);
    CHECK(std::memcmp(&f[0][16], kGateway, 6) == 0);
    const uint8_t snap[8] = {0xaa, 0xaa, 0x03, 0, 0, 0, 0x08, 0x00};
    CHECK(std::memcmp(&f[0][24], snap, 8) == 0);
    CHECK(Bytes(f[0].begin() + 32, f[0].end()) == payload);
    CHECK(std::memcmp(&f[1][4], kBroadcast, 6) == 0);
    // larger than an 802.11 frame: dropped
    CHECK(!rig.uplink.inject(ethernet(kSta, kGateway, 0x0800, Bytes(2400, 0))));
    const VirtioWifi::Stats s = rig.dev.stats();
    CHECK_EQ(s.to_uplink, 2u);
    CHECK_EQ(s.from_uplink, 2u);
    CHECK_EQ(s.uplink_dropped, 2u);
    // the station leaves: uplink frames for it drop
    rig.radio.send_frame(mgmt(10, kBssid, kSta, kBssid));
    rig.radio.receive();
    CHECK(!rig.uplink.inject(ethernet(kSta, kGateway, 0x0800, payload)));
    CHECK_EQ(rig.radio.malformed, 0u);
}

TEST(beacons_every_interval_once_the_radio_is_known)
{
    Rig rig;
    rig.sched.advance(1'000'000'000);  // no driver yet: nothing armed
    CHECK_EQ(rig.sched.pending(), 0u);
    REQUIRE(rig.radio.probe());
    CHECK_EQ(rig.sched.pending(), 1u);
    rig.sched.advance(102'400'000);
    CHECK(rig.radio.receive().empty());  // the radio has not sent a frame: no address to beacon to
    rig.radio.send_frame(probe_request(""));
    rig.radio.receive();
    for (int i = 0; i < 5; i++) rig.sched.advance(102'400'000);
    auto f = rig.radio.frames(rig.radio.receive());
    REQUIRE(f.size() == 5);
    for (const Bytes& b : f) {
        CHECK_EQ(b[0], uint8_t{8 << 4});
        CHECK(std::memcmp(&b[4], kBroadcast, 6) == 0);
        CHECK(find_ie(b, 36, 5).has_value());  // TIM
    }
    // the timestamp follows the clock
    const uint64_t tsf0 = le64(&f[0][24]), tsf4 = le64(&f[4][24]);
    CHECK_EQ(tsf4 - tsf0, uint64_t{4 * 102'400});
    CHECK_EQ(rig.dev.stats().beacons, 5u);
    // a device reset stops them; a new driver starts them again
    rig.radio.d.w(mmio_reg::kStatus, 0);
    rig.sched.advance(1'000'000'000);
    CHECK_EQ(rig.dev.stats().beacons, 5u);
}

TEST(access_point_off_hears_nothing)
{
    VirtioWifi::Config c;
    c.access_point = false;
    Rig rig(c);
    REQUIRE(rig.radio.probe());
    rig.radio.send_frame(probe_request(""));
    rig.radio.send_frame(auth_request());
    auto msgs = rig.radio.receive();
    REQUIRE(msgs.size() == 2);
    for (const Msg& m : msgs) {
        CHECK_EQ(m.cmd, hwsim::kCmdTxInfoFrame);
        CHECK_EQ(m.u32(hwsim::kAttrFlags) & hwsim::kTxStatAck, 0u);
    }
    CHECK_EQ(rig.sched.pending(), 0u);
    rig.sched.advance(1'000'000'000);
    CHECK(rig.radio.receive().empty());
    CHECK(!rig.uplink.inject(ethernet(kBroadcast, kGateway, 0x0806, Bytes(28, 3))));
}

TEST(messages_wait_for_rx_buffers_then_drop)
{
    VirtioWifi::Config c;
    c.max_rx_messages = 4;
    Rig rig(c);
    REQUIRE(rig.radio.probe(/*rx_buffers=*/0));
    for (int i = 0; i < 3; i++) rig.radio.send_frame(probe_request(""));  // 6 messages for 4 places
    CHECK(rig.radio.receive().empty());
    CHECK_EQ(rig.dev.stats().rx_dropped, 2u);
    rig.radio.post_rx(8);
    auto msgs = rig.radio.receive();
    REQUIRE(msgs.size() == 4);
    CHECK_EQ(msgs[0].cmd, hwsim::kCmdTxInfoFrame);
    CHECK_EQ(msgs[1].cmd, hwsim::kCmdFrame);
    CHECK_EQ(rig.radio.malformed, 0u);
}

TEST(a_buffer_too_small_goes_back_empty)
{
    Rig rig;
    REQUIRE(rig.radio.probe(/*rx_buffers=*/0));
    rig.radio.post_rx(1, 32);
    rig.radio.send_frame(probe_request(""));  // the status drops; the response waits
    CHECK(rig.radio.receive().empty());
    CHECK_EQ(rig.radio.empty, 1u);
    CHECK_EQ(rig.dev.stats().rx_dropped, 1u);
    CHECK((rig.t.status() & kStatusNeedsReset) == 0);
    rig.radio.post_rx(1);
    auto msgs = rig.radio.receive();
    REQUIRE(msgs.size() == 1);
    CHECK_EQ(msgs[0].cmd, hwsim::kCmdFrame);
    CHECK_EQ(rig.radio.malformed, 0u);
}

TEST(malformed_messages_are_ignored)
{
    Rig rig;
    REQUIRE(rig.radio.probe());
    rig.radio.send(Bytes(8, 0));                              // shorter than the headers
    Bytes m = frame_message(probe_request(""), kFreq, 1);
    const uint32_t big = 9000;
    std::memcpy(m.data(), &big, 4);                           // nlmsg_len past the buffer
    rig.radio.send(m);
    Bytes no_cookie(16, 0);                                   // a frame without its cookie
    no_cookie.push_back(hwsim::kCmdFrame);
    no_cookie.push_back(1);
    put16(no_cookie, 0);
    nla(no_cookie, hwsim::kAttrAddrTransmitter, kRadio, 6);
    const Bytes pr = probe_request("");
    nla(no_cookie, hwsim::kAttrFrame, pr.data(), pr.size());
    const uint32_t len = static_cast<uint32_t>(no_cookie.size());
    std::memcpy(no_cookie.data(), &len, 4);
    rig.radio.send(no_cookie);
    Bytes add_mac(16, 0);                                     // HWSIM_CMD_ADD_MAC_ADDR: nothing to do
    add_mac.push_back(hwsim::kCmdAddMacAddr);
    add_mac.push_back(1);
    put16(add_mac, 0);
    nla(add_mac, hwsim::kAttrAddrTransmitter, kRadio, 6);
    nla(add_mac, hwsim::kAttrAddrReceiver, kSta, 6);
    const uint32_t alen = static_cast<uint32_t>(add_mac.size());
    std::memcpy(add_mac.data(), &alen, 4);
    rig.radio.send(add_mac);
    CHECK(rig.radio.receive().empty());
    const VirtioWifi::Stats s = rig.dev.stats();
    CHECK_EQ(s.tx_messages, 4u);
    CHECK_EQ(s.tx_malformed, 3u);
    CHECK((rig.t.status() & kStatusNeedsReset) == 0);
    // still answering
    rig.radio.send_frame(probe_request(""));
    CHECK_EQ(rig.radio.receive().size(), 2u);
}

TEST(reset_forgets_the_station)
{
    Rig rig;
    REQUIRE(rig.radio.probe());
    REQUIRE(rig.associate());
    rig.radio.d.w(mmio_reg::kStatus, 0);
    REQUIRE(rig.events.size() == 2);
    CHECK(!rig.events[1].first);
    CHECK(!rig.dev.stats().associated);
    GuestRadio again(rig.t, rig.g);
    REQUIRE(again.probe());
    again.send_frame(data_frame(kGateway, 0x0800, Bytes(20, 1)));
    auto f = again.frames(again.receive());
    REQUIRE(f.size() == 1);
    CHECK_EQ(f[0][0], uint8_t{12 << 4});  // the stale station is told to deauthenticate
}

// Host threads (the uplink's, the beacon timer's) while transports go:
// every call returns, nothing reaches a transport that is gone (TSan)
TEST(teardown_under_host_threads)
{
    HostClock clock;
    EventLoop loop(clock, "wifi-test");
    LoopbackNetBackend uplink;
    uplink.echo = true;  // the guest's frames come straight back to it
    VirtioWifi::Config c;
    c.beacon_interval_ns = 1'000'000;  // 1 ms
    VirtioWifi dev(&uplink, &loop, c);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> injected{0};
    std::thread net([&] {
        while (!stop.load()) {
            uplink.inject(ethernet(kSta, kGateway, 0x0800, Bytes(100, 5)));
            injected.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    });
    for (int round = 0; round < 30; round++) {
        FakeGuest g(4 << 20);
        IrqController irqs;
        auto t = std::make_unique<VirtioMmioTransport>(g.memory, IrqLine(&irqs, 70), &dev);
        GuestRadio radio(*t, g);
        REQUIRE(radio.probe());
        Bytes auth = auth_request(), assoc = assoc_request();
        radio.send_frame(auth);
        radio.send_frame(assoc);
        for (int i = 0; i < 20; i++) {
            radio.send_frame(data_frame(kGateway, 0x0800, Bytes(64, static_cast<uint8_t>(i))));
            radio.receive();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        t.reset();  // unbinds: no beacon or frame after this
    }
    stop.store(true);
    net.join();
    loop.stop();
    CHECK(injected.load() > 0);
    CHECK(dev.stats().beacons > 0);
}
