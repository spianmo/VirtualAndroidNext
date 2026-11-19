// SPDX-License-Identifier: GPL-2.0-or-later
#include "check.h"
#include "fake_guest.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/net_placeholder.h"
#include "van/devices/virtio/rng.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using van_test::VirtioDriver;

namespace {

class CountingSource final : public EntropySource {
public:
    bool fill(uint8_t* data, size_t len) override
    {
        for (size_t i = 0; i < len; i++) data[i] = next++;
        return true;
    }
    uint8_t next = 1;
};

}  // namespace

TEST(rng_fills_every_writable_buffer)
{
    FakeGuest g;
    IrqController irqs;
    CountingSource source;
    VirtioRng rng(&source);
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 89), &rng);
    VirtioDriver d(t, g);
    REQUIRE(d.probe(feature_bit(kFeatureRingEventIdx), {64}));
    CHECK_EQ(d.r(mmio_reg::kDeviceId), kDeviceIdEntropy);
    const uint64_t a = g.alloc(16), b = g.alloc(48);
    d.submit(0, {{a, 16, true}, {b, 48, true}});
    uint32_t id, len;
    REQUIRE(d.queues[0]->get_used(id, len));
    CHECK_EQ(len, 64u);
    CHECK_EQ(g.get<uint8_t>(a), 1u);
    CHECK_EQ(g.get<uint8_t>(b + 47), 64u);
}

TEST(system_entropy_source_produces_bytes)
{
    SystemEntropySource s;
    uint8_t buf[600] = {};
    REQUIRE(s.fill(buf, sizeof(buf)));
    int nonzero = 0;
    for (uint8_t v : buf) nonzero += v != 0;
    CHECK(nonzero > 500);
}

TEST(net_placeholder_identity_config_and_tx_drop)
{
    FakeGuest g;
    IrqController irqs;
    VirtioNetPlaceholder net;
    VirtioMmioTransport t(g.memory, IrqLine(&irqs, 90), &net);
    VirtioDriver d(t, g);
    CHECK_EQ(d.r(mmio_reg::kDeviceId), kDeviceIdNet);
    const uint64_t f = d.device_features();
    CHECK(f & feature_bit(net::kFeatureMac));
    CHECK(f & feature_bit(net::kFeatureStatus));
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 0, 1), 0x52u);
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 5, 1), 0x56u);
    CHECK_EQ(t.mmio_read(mmio_reg::kConfig + 6, 2), 0u);  // link down
    REQUIRE(d.probe(f, {256, 256}));
    const uint64_t rx = g.alloc(1526), tx = g.alloc(64);
    d.submit(0, {{rx, 1526, true}});
    uint32_t id, len;
    CHECK(!d.queues[0]->get_used(id, len));  // nothing ever arrives
    d.submit(1, {{tx, 64, false}});
    REQUIRE(d.queues[1]->get_used(id, len));
    CHECK_EQ(len, 0u);
    CHECK_EQ(net.dropped_frames(), 1u);
}
