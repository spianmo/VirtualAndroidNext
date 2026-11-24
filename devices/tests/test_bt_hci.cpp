// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth controller (bluetooth/hci_controller.h): its table and
// Supported Commands; the HCI traffic of the API 37 guest's kernel and
// stack (data/bt-api37-enable.txt: hci0's setup, the stack's enable, three
// discoveries) replayed on a manual clock, every reply as the stack took
// it (LE_Rand's random bytes and the bitmap, which no longer lists LE
// Channel Sounding, aside); every command of the table answered with its
// reply kind and size, unknown ones with Unknown HCI Command; inquiries
// ending after their length, pages after the page timeout, the cancels;
// H4 framing and data packets; flow control (one command at a time, a
// transport that takes few bytes, the output limit), the transport's
// opens and closes; a writer that calls the controller again; the
// controller as the host end of a virtio-console port; teardown while
// another thread sends commands and timers fire.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "check.h"
#include "console_guest.h"
#include "fake_guest.h"
#include "van/devices/bluetooth/hci_controller.h"
#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/console.h"
#include "van/devices/virtio/mmio_transport.h"

using namespace van::devices;
using namespace van::devices::bluetooth;
using Bytes = std::vector<uint8_t>;

namespace {

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{0};
};

// Runs due callbacks on the caller's thread when advanced
class ManualScheduler final : public Scheduler {
public:
    const Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t deadline_ns, TimerCallback fn) override
    {
        std::lock_guard lock(mu_);
        const uint64_t id = next_++;
        timers_[{deadline_ns, id}] = std::move(fn);
        return id;
    }
    bool cancel(uint64_t id) override
    {
        std::lock_guard lock(mu_);
        for (auto it = timers_.begin(); it != timers_.end(); ++it) {
            if (it->first.second == id) {
                timers_.erase(it);
                return true;
            }
        }
        return false;
    }
    // Moves the clock to t, running each callback due by then at its
    // deadline, in order
    void advance_to(uint64_t t)
    {
        for (;;) {
            TimerCallback fn;
            {
                std::lock_guard lock(mu_);
                if (timers_.empty() || timers_.begin()->first.first > t) break;
                clock_.now = std::max(clock_.now.load(), timers_.begin()->first.first);
                fn = std::move(timers_.begin()->second);
                timers_.erase(timers_.begin());
            }
            fn();
        }
        clock_.now = std::max(clock_.now.load(), t);
    }
    void advance(uint64_t ns) { advance_to(clock_.now + ns); }
    size_t pending() const
    {
        std::lock_guard lock(mu_);
        return timers_.size();
    }

private:
    ManualClock clock_;
    mutable std::mutex mu_;
    std::map<std::pair<uint64_t, uint64_t>, TimerCallback> timers_;
    uint64_t next_ = 1;
};

class CountingEntropy final : public virtio::EntropySource {
public:
    bool fill(uint8_t* data, size_t len) override
    {
        for (size_t i = 0; i < len; i++) data[i] = next++;
        return true;
    }
    uint8_t next = 1;
};

struct Event {
    uint8_t code;
    Bytes params;
};

// The host's side: what the controller wrote, split into events
struct Host {
    Bytes wire;
    size_t taken = 0;
    // whole events since the last call
    std::vector<Event> events()
    {
        std::vector<Event> out;
        while (wire.size() - taken >= 3) {
            const uint8_t* p = wire.data() + taken;
            if (p[0] != h4::kEvent || wire.size() - taken < 3u + p[2]) break;
            out.push_back(Event{p[1], Bytes(p + 3, p + 3 + p[2])});
            taken += 3u + p[2];
        }
        return out;
    }
};

Bytes hex(const std::string& s)
{
    Bytes b;
    for (size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(static_cast<uint8_t>(std::stoul(s.substr(i, 2), nullptr, 16)));
    return b;
}

std::string hexs(const Bytes& b)
{
    std::string s;
    char buf[3];
    for (uint8_t v : b) {
        std::snprintf(buf, sizeof(buf), "%02x", v);
        s += buf;
    }
    return s;
}

Bytes command(uint16_t op, const Bytes& params = {})
{
    Bytes b = {h4::kCommand, static_cast<uint8_t>(op), static_cast<uint8_t>(op >> 8),
               static_cast<uint8_t>(params.size())};
    b.insert(b.end(), params.begin(), params.end());
    return b;
}

struct Rig {
    ManualScheduler sched;
    CountingEntropy entropy;
    Host host;
    std::unique_ptr<HciController> hci;
    explicit Rig(HciController::Options o = {})
    {
        if (!o.entropy) o.entropy = &entropy;
        hci = std::make_unique<HciController>(&sched, o);
        hci->set_output([this](const uint8_t* d, size_t n) {
            host.wire.insert(host.wire.end(), d, d + n);
            return n;
        });
        hci->transport_open(true);
    }
    std::vector<Event> send(uint16_t op, const Bytes& params = {})
    {
        const Bytes b = command(op, params);
        hci->receive(b.data(), b.size());
        return host.events();
    }
};

// Command Complete of op: its return parameters
bool complete(const Event& e, uint16_t op, Bytes* ret = nullptr)
{
    if (e.code != hci::kEvCommandComplete || e.params.size() < 4 || e.params[0] != 1) return false;
    if ((e.params[1] | e.params[2] << 8) != op) return false;
    if (ret) *ret = Bytes(e.params.begin() + 3, e.params.end());
    return true;
}

bool status(const Event& e, uint16_t op, uint8_t want)
{
    return e.code == hci::kEvCommandStatus && e.params.size() == 4 && e.params[0] == want && e.params[1] == 1 &&
           (e.params[2] | e.params[3] << 8) == op;
}

constexpr uint64_t kMs = kNsPerMs;
constexpr uint16_t kInquiry = 0x0401, kInquiryCancel = 0x0402, kCreateConnection = 0x0405,
                   kCreateConnectionCancel = 0x0408, kRemoteNameRequest = 0x0419, kRemoteNameRequestCancel = 0x041a,
                   kReset = 0x0c03, kReadPageTimeout = 0x0c17, kWritePageTimeout = 0x0c18,
                   kReadScanEnable = 0x0c19, kWriteScanEnable = 0x0c1a, kReadLocalVersion = 0x1001,
                   kReadLocalCommands = 0x1002, kReadBdAddr = 0x1009, kLeCreateConnection = 0x200d,
                   kLeCreateConnectionCancel = 0x200e, kLeRand = 0x2018;

const Bytes kPeer = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

// LE Channel Sounding's bits (Core 6.0) in the stack's table, which a
// Bluetooth 4.2 controller does not list
constexpr int kChannelSounding[] = {122, 123, 166, 167, 205, 206, 207, 233, 234, 241, 247, 290, 291, 292};

}  // namespace

TEST(table_sorted_and_whole)
{
    const auto table = hci_commands();
    CHECK(table.size() >= 250);
    std::map<int, uint16_t> indexes;
    for (size_t i = 0; i < table.size(); i++) {
        const HciCommandInfo& c = table[i];
        if (i) CHECK(table[i - 1].opcode < c.opcode);
        CHECK(c.opcode >> 10 >= 0x01 && c.opcode >> 10 <= 0x08);
        CHECK(c.name && *c.name);
        if (c.reply == HciReply::Complete) {
            CHECK(c.return_len >= 1 && c.return_len <= 252);
        } else {
            CHECK_EQ(c.return_len, 0u);
        }
        if (c.index >= 0) {
            CHECK(c.index % 10 < 8);
            CHECK(indexes.emplace(c.index, c.opcode).second);
        }
        CHECK(find_hci_command(c.opcode) == &c);
    }
    CHECK(find_hci_command(0xfd53) == nullptr);
    CHECK(find_hci_command(0x0000) == nullptr);
    CHECK(find_hci_command(0x0291) == nullptr);
    const HciCommandInfo* reset = find_hci_command(kReset);
    REQUIRE(reset);
    CHECK(reset->reply == HciReply::Complete && reset->return_len == 1 && reset->index == 57);
    CHECK_STR(reset->name, "RESET");
    CHECK(find_hci_command(kInquiry)->reply == HciReply::Status);
    CHECK_EQ(find_hci_command(0x0c14)->return_len, 249u);  // READ_LOCAL_NAME
    CHECK_EQ(find_hci_command(kReadLocalCommands)->return_len, 65u);
}

TEST(supported_commands_of_bluetooth_4_2)
{
    const auto bits = hci_supported_commands();
    auto has = [&](int i) { return (bits[static_cast<size_t>(i / 10)] >> (i % 10) & 1) != 0; };
    CHECK(has(0));    // INQUIRY
    CHECK(has(57));   // RESET
    CHECK(has(277));  // LE_RAND
    CHECK(has(283));  // LE_READ_SUPPORTED_STATES
    CHECK(has(222));  // SET_EVENT_MASK_PAGE_2
    for (int i : kChannelSounding) CHECK(!has(i));
    // LE Data Length's LE_READ_MAXIMUM_DATA_LENGTH (the LE feature is
    // offered), not LE privacy's 350..352
    CHECK(has(353));
    for (int i = 350; i < 353; i++) CHECK(!has(i));
    CHECK_EQ(bits[35], 1u << 3);
    for (size_t o = 36; o < bits.size(); o++) CHECK_EQ(bits[o], 0u);
    // every listed bit is a command of the table
    for (int i = 0; i < 360; i++) {
        if (!has(i)) continue;
        bool found = false;
        for (const auto& c : hci_commands()) found |= c.index == i;
        CHECK(found);
    }
    Rig rig;
    auto ev = rig.send(kReadLocalCommands);
    Bytes ret;
    REQUIRE(ev.size() == 1 && complete(ev[0], kReadLocalCommands, &ret));
    REQUIRE(ret.size() == 65);
    CHECK_EQ(ret[0], 0u);
    CHECK(std::equal(bits.begin(), bits.end(), ret.begin() + 1));
}

// The API 37 guest's traffic, as the stack took it, on a manual clock at
// the capture's times
TEST(android17_enable_and_discovery_replayed)
{
    std::ifstream in(VAN_BT_FIXTURE);
    REQUIRE(in);
    struct Line {
        uint64_t ms;
        bool cmd;
        uint16_t code;
        Bytes params;
    };
    std::vector<Line> lines;
    std::string text;
    while (std::getline(in, text)) {
        if (text.empty() || text[0] == '#') continue;
        std::istringstream ls(text);
        uint64_t ms;
        std::string kind, code, params;
        ls >> ms >> kind >> code >> params;
        lines.push_back(Line{ms, kind == "C", static_cast<uint16_t>(std::stoul(code, nullptr, 16)), hex(params)});
    }
    REQUIRE(lines.size() == 232);
    Rig rig;
    std::vector<Event> timed;  // the events the clock brought
    size_t commands = 0, inquiries_seen = 0, rand = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        const Line& l = lines[i];
        if (!l.cmd) {
            if (l.code == hci::kEvInquiryComplete) {
                // the controller's own: by the time the capture has it
                rig.sched.advance_to(l.ms * kMs);
                for (const Event& e : rig.host.events()) timed.push_back(e);
                REQUIRE(inquiries_seen < timed.size());
                CHECK_EQ(timed[inquiries_seen].code, l.code);
                CHECK_STR(hexs(timed[inquiries_seen].params), hexs(l.params));
                inquiries_seen++;
            }
            continue;
        }
        rig.sched.advance_to(l.ms * kMs);
        for (const Event& e : rig.host.events()) timed.push_back(e);
        const Bytes b = command(l.code, l.params);
        rig.hci->receive(b.data(), b.size());
        const std::vector<Event> got = rig.host.events();
        commands++;
        // the capture's events of this command (up to the next command),
        // the clock's aside
        std::vector<const Line*> want;
        for (size_t j = i + 1; j < lines.size() && !lines[j].cmd; j++) {
            if (lines[j].code != hci::kEvInquiryComplete) want.push_back(&lines[j]);
        }
        REQUIRE(got.size() == want.size());
        for (size_t k = 0; k < got.size(); k++) {
            CHECK_EQ(got[k].code, want[k]->code);
            Bytes expect = want[k]->params;
            if (l.code == kReadLocalCommands) {
                // the capture's bitmap less LE Channel Sounding, with LE
                // Read Maximum Data Length (353), which the earlier
                // controller left out
                for (int bit : kChannelSounding) expect[4 + bit / 10] &= static_cast<uint8_t>(~(1u << (bit % 10)));
                REQUIRE(expect.size() == 68u);
                CHECK_EQ(expect[4 + 35], 0u);
                expect[4 + 35] |= 1u << 3;
            }
            if (l.code == kLeRand) {
                // random: the length and the header only
                REQUIRE(got[k].params.size() == expect.size());
                CHECK(std::equal(expect.begin(), expect.begin() + 4, got[k].params.begin()));
                rand++;
                continue;
            }
            if (hexs(got[k].params) != hexs(expect)) {
                std::fprintf(stderr, "at %llu ms, command %04x\n", static_cast<unsigned long long>(l.ms), l.code);
            }
            CHECK_STR(hexs(got[k].params), hexs(expect));
        }
    }
    rig.sched.advance(60'000 * kMs);
    for (const Event& e : rig.host.events()) timed.push_back(e);
    CHECK_EQ(commands, 115u);
    CHECK_EQ(rand, 5u);
    // two inquiries ended by the clock, the third cancelled
    CHECK_EQ(inquiries_seen, 2u);
    CHECK_EQ(timed.size(), 2u);
    const auto st = rig.hci->stats();
    CHECK_EQ(st.commands, 115u);
    CHECK_EQ(st.unknown, 1u);
    CHECK_EQ(st.last_unknown, 0xfd53u);
    CHECK_EQ(st.resets, 3u);
    CHECK_EQ(st.inquiries, 3u);
    CHECK_EQ(st.inquiries_done, 2u);
    CHECK_EQ(st.dropped_events, 0u);
}

TEST(every_table_command_answered)
{
    Rig rig;
    for (const HciCommandInfo& c : hci_commands()) {
        auto ev = rig.send(c.opcode);
        REQUIRE(ev.size() == 1);
        if (c.reply == HciReply::Status) {
            CHECK(ev[0].code == hci::kEvCommandStatus && ev[0].params.size() == 4);
            CHECK_EQ(ev[0].params[1], 1u);
            CHECK_EQ(ev[0].params[2] | ev[0].params[3] << 8, c.opcode);
            const bool modelled = c.opcode == kInquiry || c.opcode == kCreateConnection ||
                                  c.opcode == kRemoteNameRequest || c.opcode == kLeCreateConnection;
            CHECK_EQ(ev[0].params[0], modelled ? hci::kSuccess : hci::kUnknownConnection);
        } else {
            Bytes ret;
            CHECK(complete(ev[0], c.opcode, &ret));
            CHECK_EQ(ret.size(), c.return_len);
        }
        // the procedures it started end with the reset
        ev = rig.send(kReset);
        CHECK(ev.size() == 1 && complete(ev[0], kReset));
    }
    rig.sched.advance(60'000 * kMs);
    CHECK(rig.host.events().empty());
    CHECK_EQ(rig.hci->stats().unknown, 0u);
}

TEST(unknown_commands)
{
    Rig rig;
    for (uint16_t op : {uint16_t{0xfd53}, uint16_t{0xfc1e}, uint16_t{0x0291}, uint16_t{0x0c7f}, uint16_t{0x2fff},
                        uint16_t{0x0000}}) {
        auto ev = rig.send(op, {1, 2, 3});
        REQUIRE(ev.size() == 1);
        Bytes ret;
        CHECK(complete(ev[0], op, &ret));
        CHECK(ret == Bytes{hci::kUnknownCommand});
        CHECK_EQ(rig.hci->stats().last_unknown, op);
    }
    CHECK_EQ(rig.hci->stats().unknown, 6u);
    // the stack's vendor capabilities, byte for byte
    const Bytes b = command(0xfd53);
    rig.hci->receive(b.data(), b.size());
    CHECK_STR(hexs(Bytes(rig.host.wire.end() - 7, rig.host.wire.end())), "040e040153fd01");
}

TEST(identity)
{
    HciController::Options o;
    o.address = {1, 2, 3, 4, 5, 6};
    Rig rig(o);
    Bytes ret;
    auto ev = rig.send(kReadLocalVersion);
    REQUIRE(ev.size() == 1 && complete(ev[0], kReadLocalVersion, &ret));
    CHECK_STR(hexs(ret), "0008010008e0000100");
    ev = rig.send(kReadBdAddr);
    REQUIRE(ev.size() == 1 && complete(ev[0], kReadBdAddr, &ret));
    CHECK_STR(hexs(ret), "00010203040506");
    ev = rig.send(0x1004, {3});  // READ_LOCAL_EXTENDED_FEATURES beyond the last page
    REQUIRE(ev.size() == 1 && complete(ev[0], 0x1004, &ret));
    CHECK_EQ(ret[0], hci::kInvalidParameters);
    CHECK_EQ(ret.size(), 11u);
    ev = rig.send(kLeRand);
    REQUIRE(ev.size() == 1 && complete(ev[0], kLeRand, &ret));
    CHECK_STR(hexs(ret), "000102030405060708");
}

TEST(inquiry_ends_after_its_length)
{
    Rig rig;
    auto ev = rig.send(kInquiry, {0x33, 0x8b, 0x9e, 3, 0});
    REQUIRE(ev.size() == 1);
    CHECK(status(ev[0], kInquiry, hci::kSuccess));
    ev = rig.send(kInquiry, {0x33, 0x8b, 0x9e, 3, 0});  // one at a time
    REQUIRE(ev.size() == 1);
    CHECK(status(ev[0], kInquiry, hci::kCommandDisallowed));
    rig.sched.advance_to(3 * 1280 * kMs - 1);
    CHECK(rig.host.events().empty());
    rig.sched.advance_to(3 * 1280 * kMs);
    ev = rig.host.events();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].code == hci::kEvInquiryComplete && ev[0].params == Bytes{0});
    // length 0 counts as 1; a cancel ends it without the event
    ev = rig.send(kInquiry, {0x33, 0x8b, 0x9e, 0, 0});
    CHECK(ev.size() == 1 && status(ev[0], kInquiry, hci::kSuccess));
    rig.sched.advance(1000 * kMs);
    ev = rig.send(kInquiryCancel);
    REQUIRE(ev.size() == 1);
    CHECK(complete(ev[0], kInquiryCancel));
    rig.sched.advance(10'000 * kMs);
    CHECK(rig.host.events().empty());
    ev = rig.send(kInquiry, {0x33, 0x8b, 0x9e, 1, 0});
    CHECK(ev.size() == 1 && status(ev[0], kInquiry, hci::kSuccess));
    rig.sched.advance(1280 * kMs);
    CHECK_EQ(rig.host.events().size(), 1u);
    // a reset ends one too
    rig.send(kInquiry, {0x33, 0x8b, 0x9e, 2, 0});
    rig.send(kReset);
    rig.sched.advance(10'000 * kMs);
    CHECK(rig.host.events().empty());
    const auto st = rig.hci->stats();
    CHECK_EQ(st.inquiries, 4u);
    CHECK_EQ(st.inquiries_done, 2u);
}

TEST(pages_end_with_page_timeout)
{
    Rig rig;
    Bytes ret;
    auto ev = rig.send(kReadPageTimeout);
    REQUIRE(ev.size() == 1 && complete(ev[0], kReadPageTimeout, &ret));
    CHECK_STR(hexs(ret), "000020");  // 0x2000 slots: 5.12 s
    Bytes cc = kPeer;
    cc.insert(cc.end(), {0x18, 0xcc, 0x01, 0x00, 0x00, 0x00, 0x01});
    ev = rig.send(kCreateConnection, cc);
    REQUIRE(ev.size() == 1);
    CHECK(status(ev[0], kCreateConnection, hci::kSuccess));
    ev = rig.send(kCreateConnection, cc);
    CHECK(ev.size() == 1 && status(ev[0], kCreateConnection, hci::kCommandDisallowed));
    rig.sched.advance_to(5120 * kMs - 1);
    CHECK(rig.host.events().empty());
    rig.sched.advance_to(5120 * kMs);
    ev = rig.host.events();
    REQUIRE(ev.size() == 1);
    CHECK_EQ(ev[0].code, hci::kEvConnectionComplete);
    CHECK_STR(hexs(ev[0].params), "040000" + hexs(kPeer) + "0100");
    // the stack's page timeout
    ev = rig.send(kWritePageTimeout, {0x00, 0x08});
    CHECK(ev.size() == 1 && complete(ev[0], kWritePageTimeout, &ret) && ret == Bytes{0});
    ev = rig.send(kWritePageTimeout, {0x00, 0x00});
    CHECK(ev.size() == 1 && complete(ev[0], kWritePageTimeout, &ret) && ret == Bytes{hci::kInvalidParameters});
    ev = rig.send(kRemoteNameRequest, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01, 0x00, 0x00, 0x00});
    CHECK(ev.size() == 1 && status(ev[0], kRemoteNameRequest, hci::kSuccess));
    rig.sched.advance(1280 * kMs);
    ev = rig.host.events();
    REQUIRE(ev.size() == 1);
    CHECK_EQ(ev[0].code, hci::kEvRemoteNameRequestComplete);
    REQUIRE(ev[0].params.size() == 255);
    CHECK_EQ(ev[0].params[0], hci::kPageTimeout);
    CHECK(std::equal(kPeer.begin(), kPeer.end(), ev[0].params.begin() + 1));
    // cancels: the attempt ends as one to an unknown connection
    rig.send(kCreateConnection, cc);
    ev = rig.send(kCreateConnectionCancel, kPeer);
    REQUIRE(ev.size() == 2);
    CHECK(complete(ev[0], kCreateConnectionCancel, &ret));
    CHECK_STR(hexs(ret), "00" + hexs(kPeer));
    CHECK_EQ(ev[1].code, hci::kEvConnectionComplete);
    CHECK_EQ(ev[1].params[0], hci::kUnknownConnection);
    ev = rig.send(kCreateConnectionCancel, kPeer);  // nothing to cancel
    REQUIRE(ev.size() == 1 && complete(ev[0], kCreateConnectionCancel, &ret));
    CHECK_EQ(ret[0], hci::kUnknownConnection);
    rig.send(kRemoteNameRequest, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01, 0x00, 0x00, 0x00});
    ev = rig.send(kRemoteNameRequestCancel, kPeer);
    REQUIRE(ev.size() == 2);
    CHECK(complete(ev[0], kRemoteNameRequestCancel, &ret) && ret[0] == hci::kSuccess);
    CHECK(ev[1].code == hci::kEvRemoteNameRequestComplete && ev[1].params[0] == hci::kUnknownConnection);
    rig.sched.advance(60'000 * kMs);
    CHECK(rig.host.events().empty());
    // LE: pending until cancelled
    ev = rig.send(kLeCreateConnection, Bytes(25, 0));
    CHECK(ev.size() == 1 && status(ev[0], kLeCreateConnection, hci::kSuccess));
    ev = rig.send(kLeCreateConnection, Bytes(25, 0));
    CHECK(ev.size() == 1 && status(ev[0], kLeCreateConnection, hci::kCommandDisallowed));
    rig.sched.advance(60'000 * kMs);
    CHECK(rig.host.events().empty());
    ev = rig.send(kLeCreateConnectionCancel);
    REQUIRE(ev.size() == 2);
    CHECK(complete(ev[0], kLeCreateConnectionCancel, &ret) && ret == Bytes{0});
    CHECK_EQ(ev[1].code, hci::kEvLeMeta);
    REQUIRE(ev[1].params.size() == 19);
    CHECK(ev[1].params[0] == hci::kLeConnectionComplete && ev[1].params[1] == hci::kUnknownConnection);
    ev = rig.send(kLeCreateConnectionCancel);
    REQUIRE(ev.size() == 1 && complete(ev[0], kLeCreateConnectionCancel, &ret));
    CHECK_EQ(ret[0], hci::kCommandDisallowed);
    // a reset: back to 5.12 s, nothing pending
    rig.send(kCreateConnection, cc);
    rig.send(kReset);
    rig.sched.advance(60'000 * kMs);
    CHECK(rig.host.events().empty());
    ev = rig.send(kReadPageTimeout);
    REQUIRE(ev.size() == 1 && complete(ev[0], kReadPageTimeout, &ret));
    CHECK_STR(hexs(ret), "000020");
    CHECK_EQ(rig.hci->stats().pages, 5u);
}

TEST(h4_framing_and_data_packets)
{
    Rig rig;
    // two commands in one write, then one byte at a time
    Bytes b = command(kReset);
    const Bytes addr = command(kReadBdAddr);
    b.insert(b.end(), addr.begin(), addr.end());
    rig.hci->receive(b.data(), b.size());
    auto ev = rig.host.events();
    REQUIRE(ev.size() == 2);
    CHECK(complete(ev[0], kReset) && complete(ev[1], kReadBdAddr));
    const Bytes name = command(0x0c13, Bytes(248, 'x'));  // WRITE_LOCAL_NAME
    for (size_t i = 0; i < name.size(); i++) {
        rig.hci->receive(&name[i], 1);
        if (i + 1 < name.size()) CHECK(rig.host.events().empty());
    }
    ev = rig.host.events();
    CHECK(ev.size() == 1 && complete(ev[0], 0x0c13));
    // bytes that start no packet, then a command: dropped and counted
    const Bytes junk = {0x00, h4::kEvent, 0xff};
    rig.hci->receive(junk.data(), junk.size());
    CHECK(rig.host.events().empty());
    ev = rig.send(kReadScanEnable);
    CHECK(ev.size() == 1 && complete(ev[0], kReadScanEnable));
    CHECK_EQ(rig.hci->stats().dropped_bytes, 3u);
    // ACL (16-bit length), SCO (8-bit), ISO (14-bit): no connection, no event
    Bytes data = {h4::kAcl, 0x01, 0x20, 0x05, 0x00, 1, 2, 3, 4, 5, h4::kSco, 0x01, 0x00, 0x02, 9, 9,
                  h4::kIso, 0x01, 0x00, 0x03, 0xc0, 7, 7, 7};
    const Bytes after = command(kReadScanEnable);
    data.insert(data.end(), after.begin(), after.end());
    rig.hci->receive(data.data(), data.size());
    ev = rig.host.events();
    CHECK(ev.size() == 1 && complete(ev[0], kReadScanEnable));
    CHECK_EQ(rig.hci->stats().data_packets, 3u);
    // a command split over writes
    const Bytes cmd = command(kWriteScanEnable, {3});
    rig.hci->receive(cmd.data(), 2);
    CHECK(rig.host.events().empty());
    rig.hci->receive(cmd.data() + 2, cmd.size() - 2);
    CHECK_EQ(rig.host.events().size(), 1u);
    Bytes ret;
    ev = rig.send(kReadScanEnable);
    CHECK(ev.size() == 1 && complete(ev[0], kReadScanEnable, &ret) && ret == Bytes({0, 3}));
}

// Num_HCI_Command_Packets 1 everywhere; a transport that takes a few bytes
// at a time and then nothing until it has room again; the output limit
TEST(flow_control)
{
    Rig rig;
    size_t room = 0;
    int calls = 0;
    rig.hci->set_output([&](const uint8_t* d, size_t n) {
        calls++;
        const size_t k = std::min({n, room, size_t{7}});
        rig.host.wire.insert(rig.host.wire.end(), d, d + k);
        room -= k;
        return k;
    });
    for (int i = 0; i < 20; i++) {
        const Bytes b = command(kWriteScanEnable, {static_cast<uint8_t>(i & 3)});
        rig.hci->receive(b.data(), b.size());
    }
    const Bytes rd = command(kReadBdAddr);
    rig.hci->receive(rd.data(), rd.size());
    CHECK(rig.host.wire.empty());
    CHECK_EQ(rig.hci->pending_output(), 20u * 7 + 13);
    const int blocked_calls = calls;
    // blocked: more input writes nothing until writable()
    const Bytes rs = command(kReadScanEnable);
    rig.hci->receive(rs.data(), rs.size());
    CHECK_EQ(calls, blocked_calls);
    for (int round = 0; round < 100 && rig.hci->pending_output(); round++) {
        room = 5;
        rig.hci->writable();
    }
    CHECK_EQ(rig.hci->pending_output(), 0u);
    const auto ev = rig.host.events();
    REQUIRE(ev.size() == 22);
    for (int i = 0; i < 20; i++) CHECK(complete(ev[static_cast<size_t>(i)], kWriteScanEnable));
    CHECK(complete(ev[20], kReadBdAddr));
    Bytes ret;
    CHECK(complete(ev[21], kReadScanEnable, &ret) && ret == Bytes({0, 3}));
    CHECK_EQ(rig.host.taken, rig.host.wire.size());

    // the output limit: events beyond it are dropped, whole
    HciController::Options o;
    o.output_limit = 30;
    Rig small(o);
    small.hci->set_output([](const uint8_t*, size_t) { return size_t{0}; });
    for (int i = 0; i < 5; i++) small.send(kReset);  // 7 bytes each
    CHECK_EQ(small.hci->pending_output(), 28u);
    CHECK_EQ(small.hci->stats().dropped_events, 1u);
    small.hci->set_output([&](const uint8_t* d, size_t n) {
        small.host.wire.insert(small.host.wire.end(), d, d + n);
        return n;
    });
    small.hci->writable();
    CHECK_EQ(small.host.events().size(), 4u);
    CHECK_EQ(small.host.taken, small.host.wire.size());
}

// Opens and closes of the transport: new streams, a reset at each close
TEST(transport_opens_and_closes)
{
    ManualScheduler sched;
    HciController hci(&sched);
    Host host;
    hci.set_output([&](const uint8_t* d, size_t n) {
        host.wire.insert(host.wire.end(), d, d + n);
        return n;
    });
    // not open: nothing is written
    Bytes b = command(kReset);
    hci.receive(b.data(), b.size());
    CHECK(host.wire.empty());
    CHECK_EQ(hci.stats().dropped_events, 1u);
    hci.transport_open(true);
    b = command(kWriteScanEnable, {3});
    hci.receive(b.data(), b.size());
    CHECK_EQ(host.events().size(), 1u);
    // half a command, then the stack closes: the next stream starts clean
    b = command(kInquiry, {0x33, 0x8b, 0x9e, 1, 0});
    hci.receive(b.data(), 3);
    hci.transport_open(false);
    hci.transport_open(true);
    b = command(kReadScanEnable);
    hci.receive(b.data(), b.size());
    auto ev = host.events();
    Bytes ret;
    REQUIRE(ev.size() == 1);
    CHECK(complete(ev[0], kReadScanEnable, &ret) && ret == Bytes({0, 0}));  // reset by the close
    // an inquiry in progress ends with the close
    b = command(kInquiry, {0x33, 0x8b, 0x9e, 1, 0});
    hci.receive(b.data(), b.size());
    CHECK_EQ(host.events().size(), 1u);
    hci.transport_open(false);
    sched.advance(10'000 * kMs);
    CHECK(host.events().empty());
    CHECK_EQ(hci.stats().streams, 2u);
    // events queued for a closed stream do not reach the next one
    size_t room = 0;
    hci.set_output([&](const uint8_t* d, size_t n) {
        const size_t k = std::min(n, room);
        host.wire.insert(host.wire.end(), d, d + k);
        room -= k;
        return k;
    });
    hci.transport_open(true);
    b = command(kReadBdAddr);
    hci.receive(b.data(), b.size());
    CHECK(hci.pending_output() > 0);
    hci.transport_open(false);
    CHECK_EQ(hci.pending_output(), 0u);
    hci.transport_open(true);
    room = 1000;
    b = command(kReset);
    hci.receive(b.data(), b.size());
    ev = host.events();
    CHECK(ev.size() == 1 && complete(ev[0], kReset));
}

// A writer that calls the controller again, as a port's write() may call
// its handler's on_writable()
TEST(reentrant_writer)
{
    ManualScheduler sched;
    HciController hci(&sched);
    Host host;
    int depth = 0, max_depth = 0, writes = 0;
    hci.set_output([&](const uint8_t* d, size_t n) {
        depth++;
        max_depth = std::max(max_depth, depth);
        const size_t k = std::min<size_t>(n, 3);
        host.wire.insert(host.wire.end(), d, d + k);
        if (writes++ < 4) {
            const Bytes b = command(kReadScanEnable);
            hci.receive(b.data(), b.size());
        }
        if (k < n) hci.writable();  // room at once
        depth--;
        return k;
    });
    hci.transport_open(true);
    const Bytes b = command(kReset);
    hci.receive(b.data(), b.size());
    CHECK_EQ(max_depth, 1);  // one write at a time
    const auto ev = host.events();
    REQUIRE(ev.size() == 5);
    CHECK(complete(ev[0], kReset));
    for (size_t i = 1; i < 5; i++) CHECK(complete(ev[i], kReadScanEnable));
    CHECK_EQ(hci.pending_output(), 0u);
}

// The controller as the host end of the console port "bluetooth", driven by
// the guest's driver
TEST(through_the_console_port)
{
    class Port final : public virtio::ConsolePortHandler {
    public:
        explicit Port(HciController& h) : hci(h) {}
        size_t on_data(virtio::ConsolePort&, const uint8_t* d, size_t n) override
        {
            hci.receive(d, n);
            return n;
        }
        void on_guest_open(virtio::ConsolePort&, bool open) override { hci.transport_open(open); }
        void on_writable(virtio::ConsolePort&) override { hci.writable(); }
        HciController& hci;
    };
    van_test::FakeGuest guest(8 << 20);
    IrqController irqs;
    virtio::VirtioConsole::Options co;
    co.max_ports = 8;
    co.ports = virtio::VirtioConsole::stock_ports(37);
    co.port_buffer = 512;
    virtio::VirtioConsole console(co);
    virtio::VirtioMmioTransport transport(guest.memory, IrqLine(&irqs, 97), &console);
    van_test::GuestConsole g(transport, guest, 8);
    ManualScheduler sched;
    HciController hci(&sched);
    virtio::ConsolePort* port = console.find_port("bluetooth");
    REQUIRE(port && port->id() == 3);
    hci.set_output([port](const uint8_t* d, size_t n) { return port->write(d, n); });
    port->set_handler(std::make_shared<Port>(hci));
    REQUIRE(g.probe());
    g.run_control();
    CHECK(g.names[3] == "bluetooth");
    g.open_port(3, true);
    const Bytes reset = command(kReset);
    g.write_port(3, std::string(reset.begin(), reset.end()));
    CHECK_EQ(g.reclaim(3), 1u);
    std::string got = g.read_port(3);
    CHECK_STR(hexs(Bytes(got.begin(), got.end())), "040e0401030c00");
    // more than the guest's four buffers and the port's buffer hold: the
    // rest waits in the controller and follows the guest's reads, in order
    std::string cmds;
    for (int i = 0; i < 40; i++) {
        const Bytes b = command(0x0c14);  // READ_LOCAL_NAME: 255-byte events
        cmds.append(b.begin(), b.end());
    }
    g.write_port(3, cmds);
    std::string wire;
    for (int round = 0; round < 200 && wire.size() < 40u * 255; round++) wire += g.read_port(3);
    REQUIRE(wire.size() == 40u * 255);
    for (int i = 0; i < 40; i++) {
        const std::string e = wire.substr(static_cast<size_t>(i) * 255, 255);
        CHECK(e.compare(0, 6, std::string("\x04\x0e\xfc\x01\x14\x0c", 6)) == 0);
        CHECK(e.compare(7, 7, "Android") == 0);
    }
    CHECK_EQ(hci.pending_output(), 0u);
    // the guest closes: the next opener's stream starts with a reset controller
    const Bytes scan = command(kWriteScanEnable, {3});
    g.write_port(3, std::string(scan.begin(), scan.end()));
    got = g.read_port(3);
    g.open_port(3, false);
    g.open_port(3, true);
    const Bytes rd = command(kReadScanEnable);
    g.write_port(3, std::string(rd.begin(), rd.end()));
    got = g.read_port(3);
    CHECK_STR(hexs(Bytes(got.begin(), got.end())), "040e0501190c0000");
    CHECK_EQ(hci.stats().streams, 2u);
    hci.stop();
}

// stop() while another thread sends commands and the controller's timers
// fire on a real loop: nothing written after it returns
TEST(teardown_while_busy)
{
    HostClock clock;
    for (int run = 0; run < 3; run++) {
        EventLoop loop(clock, "bt-test");
        HciController hci(&loop);
        std::atomic<bool> stopped{false}, late{false};
        std::atomic<uint64_t> bytes{0};
        hci.set_output([&](const uint8_t*, size_t n) {
            if (stopped.load()) late = true;
            bytes += n;
            return n;
        });
        hci.transport_open(true);
        Bytes b = command(kWritePageTimeout, {0x01, 0x00});  // 625 us
        hci.receive(b.data(), b.size());
        b = command(kInquiry, {0x33, 0x8b, 0x9e, 1, 0});
        hci.receive(b.data(), b.size());
        std::atomic<bool> stop_sending{false};
        std::thread sender([&] {
            Bytes cc = command(kCreateConnection, {1, 2, 3, 4, 5, 6, 0x18, 0xcc, 1, 0, 0, 0, 1});
            Bytes rn = command(kRemoteNameRequest, {1, 2, 3, 4, 5, 6, 1, 0, 0, 0});
            Bytes cancel = command(kCreateConnectionCancel, {1, 2, 3, 4, 5, 6});
            for (int i = 0; !stop_sending.load(); i++) {
                const Bytes& x = i % 3 == 0 ? cc : i % 3 == 1 ? rn : cancel;
                hci.receive(x.data(), x.size());
                if (i % 50 == 0) std::this_thread::sleep_for(std::chrono::microseconds(300));
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        hci.stop();
        stopped = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        stop_sending = true;
        sender.join();
        hci.stop();  // idempotent
        CHECK(!late.load());
        CHECK(bytes.load() > 0);
        CHECK(hci.stats().pages > 0);
        loop.stop();
    }
}
