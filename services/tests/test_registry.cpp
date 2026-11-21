// SPDX-License-Identifier: GPL-2.0-or-later
//
// The registry: which names each transport gets, one install per Services,
// the live-connection count, the stub left behind on destruction, the null
// host and the host ABI check.
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fake_pipe.h"
#include "recording_host.h"
#include "van/services/services.h"

using namespace van::services;
using van_test::FakePipe;
using van_test::qemud_frames;
using van_test::qemud_send;
using van_test::RecordingHost;

TEST(service_lists)
{
    std::vector<std::string> names;
    for (const ServiceInfo& s : pipe_services()) names.emplace_back(s.name);
    CHECK(names == (std::vector<std::string>{"qemud", "QemuMiscPipe", "clipboard", "multidisplay"}));
    std::vector<std::string> qemud;
    for (std::string_view s : qemud_services()) qemud.emplace_back(s);
    CHECK(qemud == (std::vector<std::string>{"boot-properties", "sensors", "gps", "camera", "fingerprintlisten",
                                             "hw-control"}));
    for (const ServiceInfo& s : pipe_services()) {
        CHECK(s.name != "opengles" && s.name != "GLProcessPipe" && s.name != "refcount");  // gfx's
    }
}

TEST(install_per_transport)
{
    {
        van::devices::goldfish::PipeCore core;
        Services s(core, nullptr, {}, nullptr);
        CHECK(s.install(kTransportVsock));  // tier 1
        CHECK(!s.install(kTransportVsock));
        CHECK(s.installed() == (std::vector<std::string>{"qemud", "QemuMiscPipe", "clipboard", "multidisplay"}));
        for (const char* n : {"qemud", "QemuMiscPipe", "clipboard", "multidisplay"}) CHECK(core.has_service(n));
    }
    {
        van::devices::goldfish::PipeCore core;
        Services s(core, nullptr, {}, nullptr);
        CHECK(s.install(kTransportGoldfishPipe));  // API 28-30: everything on the MMIO pipe
        CHECK(s.installed() == (std::vector<std::string>{"qemud", "QemuMiscPipe", "clipboard", "multidisplay"}));
    }
}

TEST(live_connections_and_the_stub_after_destruction)
{
    van::devices::goldfish::PipeCore core;  // outlives the services
    {
        Services s(core, nullptr, {}, nullptr);
        REQUIRE(s.install(kTransportVsock | kTransportGoldfishPipe));
        {
            FakePipe a(core), b(core);
            REQUIRE(a.open("pipe:qemud:sensors"));
            REQUIRE(b.open("pipe:clipboard"));
            CHECK_EQ(s.live_connections(), 2u);
            FakePipe c(core);
            CHECK(!c.open("pipe:qemud:nothing"));
            CHECK_EQ(s.live_connections(), 2u);
        }
        CHECK_EQ(s.live_connections(), 0u);
    }
    // The names stay registered, refusing every connection.
    CHECK(core.has_service("qemud"));
    FakePipe late(core);
    CHECK(!late.open("pipe:qemud:sensors"));
}

TEST(host_abi_mismatch_falls_back_to_the_null_host)
{
    van::devices::goldfish::PipeCore core;
    RecordingHost host;
    host.host.abi_version = VAN_SERVICES_HOST_ABI_VERSION + 1;
    {
        std::lock_guard lock(host.mu);
        host.sensor_mask = 1;
    }
    Services s(core, &host.host, {}, nullptr);
    REQUIRE(s.install(kTransportVsock));
    FakePipe p(core);
    REQUIRE(p.open("pipe:qemud:sensors"));
    qemud_send(p, "list-sensors");
    CHECK(qemud_frames(p.read_all()) == std::vector<std::string>{"133119"});  // not the host's 1
    CHECK_EQ(null_host()->abi_version, static_cast<uint32_t>(VAN_SERVICES_HOST_ABI_VERSION));
    CHECK(null_host()->guest_event == nullptr);
}

TEST(c_functions_with_a_null_handle)
{
    const float v = 1;
    van_services_sensor_event(nullptr, VAN_SENSOR_LIGHT, &v, 1);
    van_services_location_update(nullptr, nullptr);
    van_services_clipboard_from_host(nullptr, "x", 1);
    van_services_fingerprint_touch(nullptr, 1);
    CHECK_EQ(van_services_boot_property_set(nullptr, "a", "b"), -1);
    CHECK_EQ(van_services_display_set(nullptr, 1, 1, 1, 1, 0), -1);
}

TEST(two_services_objects_on_two_cores)
{
    // A runtime with separate cores per transport (graphics elsewhere).
    van::devices::goldfish::PipeCore vsock_core, mmio_core;
    Services a(vsock_core, nullptr, {}, nullptr);
    CHECK(a.install(kTransportVsock));
    FakePipe p(vsock_core), q(mmio_core);
    CHECK(p.open("pipe:clipboard"));
    CHECK(!q.open("pipe:clipboard"));  // nothing installed on the other core
    CHECK_EQ(a.live_connections(), 1u);
}
