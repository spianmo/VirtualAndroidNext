// SPDX-License-Identifier: GPL-2.0-or-later
//
// "clipboard" as EmulatorClipboardMonitor (API 33+) uses it: le32 length
// and UTF-8 text both ways, the host text on connect, no echoes.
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
    std::unique_ptr<FakePipe> clip()
    {
        auto p = std::make_unique<FakePipe>(core);
        if (!p->open("pipe:clipboard")) return nullptr;
        return p;
    }
    van::devices::goldfish::PipeCore core;
    RecordingHost host;
    Services services;
};

std::vector<std::string> messages(FakePipe& p)
{
    std::vector<std::string> out;
    protocol::Le32MessageParser parser(1u << 30);
    const std::string all = p.read_all();
    parser.feed(reinterpret_cast<const uint8_t*>(all.data()), all.size(), [&](std::string_view m) { out.emplace_back(m); });
    return out;
}

}  // namespace

TEST(guest_to_host)
{
    Rig rig;
    auto p = rig.clip();
    REQUIRE(p);
    CHECK(messages(*p).empty());  // no host text yet
    p->write(protocol::le32_message("h\xc3\xa9llo"));
    p->write_split(protocol::le32_message("second"), 3);
    p->write(protocol::le32_message("second"));  // unchanged: not repeated
    p->write(protocol::le32_message(""));        // cleared
    const std::vector<std::string> expected = {"h\xc3\xa9llo", "second", ""};
    CHECK(rig.host.get(&RecordingHost::clipboard) == expected);
}

TEST(host_to_guest_on_connect_and_on_change)
{
    Rig rig;
    rig.services.clipboard_from_host("first");
    auto p = rig.clip();
    REQUIRE(p);
    CHECK(messages(*p) == std::vector<std::string>{"first"});
    van_services_clipboard_from_host(rig.services.handle(), "second", 6);
    rig.services.clipboard_from_host("second");  // unchanged
    CHECK(messages(*p) == std::vector<std::string>{"second"});
    van_services_clipboard_from_host(rig.services.handle(), nullptr, 0);
    CHECK(messages(*p) == std::vector<std::string>{""});
}

TEST(no_echoes_either_way)
{
    Rig rig;
    auto p = rig.clip();
    REQUIRE(p);
    rig.services.clipboard_from_host("from host");
    CHECK(messages(*p) == std::vector<std::string>{"from host"});
    // The guest sets its clip and its monitor sends it back: not to the host.
    p->write(protocol::le32_message("from host"));
    CHECK(rig.host.get(&RecordingHost::clipboard).empty());
    // The guest copies; the host app mirrors it into its pasteboard and
    // reports the change: not sent back to the guest.
    p->write(protocol::le32_message("from guest"));
    rig.services.clipboard_from_host("from guest");
    CHECK(messages(*p).empty());
    CHECK(rig.host.get(&RecordingHost::clipboard) == std::vector<std::string>{"from guest"});
}

TEST(host_text_delivered)
{
    Rig rig;
    CHECK(!rig.services.clipboard_delivered());  // no monitor
    auto p = rig.clip();
    REQUIRE(p);
    CHECK(rig.services.clipboard_delivered());  // nothing queued
    rig.services.clipboard_from_host("\xe4\xbd\xa0\xe5\xa5\xbd");
    CHECK(!rig.services.clipboard_delivered());  // not read yet
    CHECK(messages(*p) == std::vector<std::string>{"\xe4\xbd\xa0\xe5\xa5\xbd"});
    CHECK(rig.services.clipboard_delivered());  // the monitor read it
    p.reset();
    CHECK(!rig.services.clipboard_delivered());
}

TEST(host_text_again_after_a_guest_copy)
{
    // the host sets T, the guest copies X, the host sets T again (a paste of
    // the same text): the guest gets T again
    Rig rig;
    auto p = rig.clip();
    REQUIRE(p);
    rig.services.clipboard_from_host("T");
    CHECK(messages(*p) == std::vector<std::string>{"T"});
    p->write(protocol::le32_message("T"));  // the guest took it
    rig.services.clipboard_from_host("T");
    CHECK(messages(*p).empty());  // it has it
    p->write(protocol::le32_message("X"));
    rig.services.clipboard_from_host("T");
    CHECK(messages(*p) == std::vector<std::string>{"T"});
    CHECK(rig.host.get(&RecordingHost::clipboard) == std::vector<std::string>{"X"});
}

TEST(oversized_guest_text_is_dropped)
{
    Rig rig;
    auto p = rig.clip();
    REQUIRE(p);
    const size_t big = (16u << 20) + 1;
    std::string header;
    protocol::put_le32(header, static_cast<uint32_t>(big));
    p->write(header);
    const std::string chunk(1u << 20, 'x');
    for (size_t sent = 0; sent < big; sent += chunk.size()) {
        p->write(std::string_view(chunk).substr(0, std::min(chunk.size(), big - sent)));
    }
    p->write(protocol::le32_message("after"));
    CHECK(rig.host.get(&RecordingHost::clipboard) == std::vector<std::string>{"after"});
}

TEST(connections_are_bounded)
{
    Rig rig;
    std::vector<std::unique_ptr<FakePipe>> pipes;
    for (int i = 0; i < 4; i++) {
        pipes.push_back(rig.clip());
        CHECK(pipes.back() != nullptr);
    }
    CHECK(rig.clip() == nullptr);
    pipes.pop_back();
    CHECK(rig.clip() != nullptr);
}
