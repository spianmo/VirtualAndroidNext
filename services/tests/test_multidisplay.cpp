// SPDX-License-Identifier: GPL-2.0-or-later
//
// "multidisplay" as MultiDisplayProvider's JNI uses it (R1 oracle: the stock
// host answers QUERY with "add id 0 width 1080 height 2340 dpi 440 flag 0").
#include <memory>
#include <string>
#include <utility>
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
    explicit Rig(Config c = {}) : services(core, &host.host, std::move(c), nullptr)
    {
        REQUIRE(services.install(kTransportVsock));
    }
    std::unique_ptr<FakePipe> md()
    {
        auto p = std::make_unique<FakePipe>(core);
        REQUIRE(p->open("pipe:multidisplay"));
        return p;
    }
    van::devices::goldfish::PipeCore core;
    RecordingHost host;
    Services services;
};

}  // namespace

TEST(query_announces_display_zero_as_the_stock_host)
{
    Rig rig;
    auto p = rig.md();
    CHECK(p->read_all().empty());
    p->write(protocol::display_guest_message(protocol::kDisplayQuery));
    CHECK(p->read_all() == protocol::display_add_message(0, 1080, 2340, 440, 0));
}

TEST(primary_display_from_the_profile)
{
    Config c;
    c.primary_display = {720, 1280, 320, 0};
    Rig rig(c);
    auto p = rig.md();
    p->write_split(protocol::display_guest_message(protocol::kDisplayQuery), 1);
    CHECK(p->read_all() == protocol::display_add_message(0, 720, 1280, 320, 0));
}

TEST(secondary_displays_add_and_remove)
{
    Rig rig;
    CHECK(rig.services.set_display(2, {1920, 1080, 160, 0}));
    CHECK(!rig.services.set_display(0, {1920, 1080, 160, 0}));
    CHECK(!rig.services.set_display(11, {1920, 1080, 160, 0}));
    CHECK(!rig.services.set_display(3, {1920, 0, 160, 0}));
    auto p = rig.md();
    p->write(protocol::display_guest_message(protocol::kDisplayQuery));
    CHECK(p->read_all() == protocol::display_add_message(0, 1080, 2340, 440, 0) +
                               protocol::display_add_message(2, 1920, 1080, 160, 0));
    CHECK_EQ(van_services_display_set(rig.services.handle(), 4, 800, 600, 120, 0x40), 0);
    CHECK(p->read_all() == protocol::display_add_message(4, 800, 600, 120, 0x40));
    CHECK_EQ(van_services_display_set(rig.services.handle(), 4, 0, 0, 0, 0), 0);
    CHECK(p->read_all() == protocol::display_del_message(4));
    CHECK_EQ(van_services_display_set(rig.services.handle(), 5, 0, 0, 0, 0), 0);  // nothing to remove
    CHECK(p->read_all().empty());
}

TEST(bind_reaches_the_host)
{
    Rig rig;
    auto p = rig.md();
    p->write(protocol::display_guest_message(protocol::kDisplayBind, {1, 0xabcd}));
    p->write(protocol::display_guest_message(0x77));  // unknown: ignored
    p->write(protocol::display_guest_message(protocol::kDisplayBind, {}));  // short: ignored
    CHECK(rig.host.get(&RecordingHost::binds) == (std::vector<std::pair<uint32_t, uint32_t>>{{1, 0xabcd}}));
    CHECK(p->read_all().empty());
}
