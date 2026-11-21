// SPDX-License-Identifier: GPL-2.0-or-later
//
// QemuMiscPipe as the API 37 qemu-props drives it: le32 length (with the
// NUL) and the message, then it reads le32 length and that many bytes.
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fake_pipe.h"
#include "recording_host.h"
#include "van/services/services.h"

using namespace van::services;
using van_test::FakePipe;
using van_test::RecordingHost;

namespace {

struct Rig {
    Rig() : services(core, &host.host, {}, nullptr) { REQUIRE(services.install(kTransportVsock)); }
    std::unique_ptr<FakePipe> misc()
    {
        auto p = std::make_unique<FakePipe>(core);
        REQUIRE(p->open("pipe:QemuMiscPipe"));
        return p;
    }
    van::devices::goldfish::PipeCore core;
    RecordingHost host;
    Services services;
};

// qemu-props' sendMessage(): the length including the NUL, then the string.
void send_message(FakePipe& p, const char* message)
{
    const std::string m(message, std::strlen(message) + 1);
    p.write(protocol::le32_message(m).substr(0, 4));
    p.write(m);
}

std::string reply(FakePipe& p)
{
    std::string all = p.read_all();
    if (all.size() < 4) return "<short>";
    const uint32_t n = protocol::get_le32(reinterpret_cast<const uint8_t*>(all.data()));
    if (all.size() != 4 + n) return "<size>";
    return all.substr(4);
}

}  // namespace

TEST(heartbeats_and_bootcomplete)
{
    Rig rig;
    auto p = rig.misc();
    for (int i = 0; i < 3; i++) {
        send_message(*p, "heartbeat");
        CHECK_STR(reply(*p), std::string("OK\0", 3));
    }
    CHECK_EQ(rig.services.guest_status().heartbeats, 3u);
    CHECK(!rig.services.guest_status().boot_completed);
    // qemu-props-bootcomplete: a new pipe, one message, a reply, close.
    {
        auto q = rig.misc();
        send_message(*q, "bootcomplete");
        CHECK_STR(reply(*q), std::string("OK\0", 3));
    }
    {
        auto q = rig.misc();
        send_message(*q, "bootcomplete");  // once per boot
        CHECK_STR(reply(*q), std::string("OK\0", 3));
    }
    CHECK(rig.services.guest_status().boot_completed);
    const std::vector<VanGuestEvent> expected = {VAN_GUEST_EVENT_HEARTBEAT, VAN_GUEST_EVENT_HEARTBEAT,
                                                 VAN_GUEST_EVENT_HEARTBEAT, VAN_GUEST_EVENT_BOOT_COMPLETED};
    CHECK(rig.host.get(&RecordingHost::events) == expected);
}

TEST(a_new_boot_resets_the_state)
{
    Rig rig;
    {
        auto q = rig.misc();
        send_message(*q, "bootcomplete");
        reply(*q);
    }
    FakePipe bp(rig.core);
    REQUIRE(bp.open("pipe:qemud:boot-properties"));
    bp.write(protocol::qemud_frame("list"));
    bp.read_all();
    const GuestStatus s = rig.services.guest_status();
    CHECK(!s.boot_completed);
    CHECK_EQ(s.boots, 1u);
    auto q = rig.misc();
    send_message(*q, "bootcomplete");
    reply(*q);
    CHECK(rig.services.guest_status().boot_completed);
    const auto events = rig.host.get(&RecordingHost::events);
    REQUIRE(events.size() == 3);
    CHECK_EQ(events[2], VAN_GUEST_EVENT_BOOT_COMPLETED);
}

TEST(get_random_unknown_and_split_messages)
{
    Rig rig;
    auto p = rig.misc();
    send_message(*p, "get_random=8");
    CHECK_STR(reply(*p), "\x40\x41\x42\x43\x44\x45\x46\x47");
    send_message(*p, "get_random=0");
    CHECK_STR(reply(*p), std::string("KO\0", 3));
    send_message(*p, "restartvm");
    CHECK_STR(reply(*p), std::string("KO\0", 3));
    // Two messages in one write, then one byte at a time.
    const std::string two = protocol::le32_message(std::string("heartbeat\0", 10)) +
                            protocol::le32_message(std::string("heartbeat\0", 10));
    CHECK_EQ(p->write(two), static_cast<int>(two.size()));
    CHECK_EQ(p->write_split(two, 1), static_cast<int>(two.size()));
    const std::string all = p->read_all();
    CHECK_EQ(all.size(), 4u * 7);
    CHECK_EQ(rig.services.guest_status().heartbeats, 4u);
}
