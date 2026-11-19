// SPDX-License-Identifier: GPL-2.0-or-later
#include "check.h"
#include "fake_guest.h"
#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::Buf;
using van_test::DriverQueue;
using van_test::FakeGuest;

namespace {

constexpr uint64_t kIndirect = feature_bit(kFeatureRingIndirectDesc);
constexpr uint64_t kEventIdx = feature_bit(kFeatureRingEventIdx);

SplitVirtqueue device_side(FakeGuest& g, const DriverQueue& q, uint64_t features)
{
    return SplitVirtqueue(g.memory, q.size(), q.desc, q.avail, q.used, features);
}

}  // namespace

TEST(need_event_matches_linux)
{
    // vring_need_event(event, new, old) from include/uapi/linux/virtio_ring.h.
    CHECK(vring_need_event(0, 1, 0));
    CHECK(!vring_need_event(1, 1, 0));
    CHECK(vring_need_event(4, 6, 3));
    CHECK(!vring_need_event(7, 6, 3));
    CHECK(vring_need_event(0xffff, 0, 0xfffe));  // wraps
}

TEST(rejects_bad_rings)
{
    FakeGuest g;
    CHECK(!SplitVirtqueue(g.memory, 0, 0x40000000, 0x40001000, 0x40002000, 0).valid());
    CHECK(!SplitVirtqueue(g.memory, 8, 0x40000008, 0x40001000, 0x40002000, 0).valid());
    CHECK(!SplitVirtqueue(g.memory, 8, 0x40000000, 0x40001000, 0x40002002, 0).valid());
    CHECK(!SplitVirtqueue(g.memory, 256, 0x40000000, 0x40001000, 0x80000000, 0).valid());
    SplitVirtqueue ok(g.memory, 8, 0x40000000, 0x40001000, 0x40002000, 0);
    CHECK(ok.valid());
}

TEST(chain_with_readable_then_writable_segments)
{
    FakeGuest g;
    DriverQueue q(g, 16, false);
    SplitVirtqueue dev = device_side(g, q, 0);
    REQUIRE(dev.valid());
    const uint64_t hdr = g.alloc(16), data = g.alloc(1024), status = g.alloc(1);
    for (int i = 0; i < 16; i++) g.put<uint8_t>(hdr + static_cast<uint64_t>(i), static_cast<uint8_t>(i));
    const uint16_t head = q.add({{hdr, 16, false}, {data, 1024, true}, {status, 1, true}});
    q.publish(head);

    DescriptorChain c;
    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    CHECK_EQ(c.head, head);
    CHECK_EQ(c.segments.size(), 3u);
    CHECK_EQ(c.readable_bytes, 16u);
    CHECK_EQ(c.writable_bytes, 1025u);
    uint8_t buf[16];
    CHECK_EQ(c.read(g.memory, 4, buf, 8), 8u);
    CHECK_EQ(buf[0], 4u);
    const uint8_t s = 0x7f;
    CHECK_EQ(c.write(g.memory, 1024, &s, 1), 1u);  // last writable byte = status
    CHECK_EQ(g.get<uint8_t>(status), 0x7fu);
    std::vector<HostRange> r;
    CHECK(c.host_ranges(g.memory, true, 0, 1024, r));
    CHECK_EQ(r.size(), 1u);
    CHECK(!c.host_ranges(g.memory, true, 0, 2000, r));

    CHECK(dev.pop(c) == SplitVirtqueue::Pop::Empty);
    dev.push(head, 1025);
    CHECK(dev.should_interrupt());
    uint32_t id, len;
    REQUIRE(q.get_used(id, len));
    CHECK_EQ(id, head);
    CHECK_EQ(len, 1025u);
    CHECK_EQ(q.free_count(), 16u);
}

TEST(indirect_tables)
{
    FakeGuest g;
    DriverQueue q(g, 8, false);
    const uint64_t a = g.alloc(64), b = g.alloc(64);
    const uint16_t head = q.add({{a, 64, false}, {b, 64, true}}, true);
    q.publish(head);
    {
        SplitVirtqueue dev = device_side(g, q, 0);  // not negotiated
        DescriptorChain c;
        CHECK(dev.pop(c) == SplitVirtqueue::Pop::Error);
        CHECK(!dev.valid());
    }
    SplitVirtqueue dev = device_side(g, q, kIndirect);
    DescriptorChain c;
    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    CHECK_EQ(c.segments.size(), 2u);
    CHECK_EQ(c.readable_bytes, 64u);
    CHECK_EQ(c.writable_bytes, 64u);
    CHECK_EQ(c.segments[1].gpa, b);
}

TEST(malformed_chains_are_errors)
{
    FakeGuest g;
    // A loop: 0 -> 1 -> 0.
    {
        DriverQueue q(g, 4, false);
        q.write_raw_desc(0, g.alloc(8), 8, kDescFlagNext, 1);
        q.write_raw_desc(1, g.alloc(8), 8, kDescFlagNext, 0);
        q.publish(0);
        SplitVirtqueue dev = device_side(g, q, 0);
        DescriptorChain c;
        CHECK(dev.pop(c) == SplitVirtqueue::Pop::Error);
        CHECK_STR(dev.error(), "descriptor chain loops");
    }
    // next out of range.
    {
        DriverQueue q(g, 4, false);
        q.write_raw_desc(0, g.alloc(8), 8, kDescFlagNext, 9);
        q.publish(0);
        SplitVirtqueue dev = device_side(g, q, 0);
        DescriptorChain c;
        CHECK(dev.pop(c) == SplitVirtqueue::Pop::Error);
    }
    // readable after writable.
    {
        DriverQueue q(g, 4, false);
        q.write_raw_desc(0, g.alloc(8), 8, kDescFlagNext | kDescFlagWrite, 1);
        q.write_raw_desc(1, g.alloc(8), 8, 0, 0);
        q.publish(0);
        SplitVirtqueue dev = device_side(g, q, 0);
        DescriptorChain c;
        CHECK(dev.pop(c) == SplitVirtqueue::Pop::Error);
    }
    // nested indirect.
    {
        DriverQueue q(g, 4, false);
        const uint64_t table = g.alloc(16, 16);
        g.put<uint64_t>(table, g.alloc(16, 16));
        g.put<uint32_t>(table + 8, 16);
        g.put<uint16_t>(table + 12, kDescFlagIndirect);
        q.write_raw_desc(0, table, 16, kDescFlagIndirect, 0);
        q.publish(0);
        SplitVirtqueue dev = device_side(g, q, kIndirect);
        DescriptorChain c;
        CHECK(dev.pop(c) == SplitVirtqueue::Pop::Error);
        CHECK_STR(dev.error(), "nested indirect descriptor");
    }
}

TEST(avail_index_running_ahead_is_an_error)
{
    FakeGuest g;
    DriverQueue q(g, 4, false);
    g.put<uint16_t>(q.avail + 2, 9);
    SplitVirtqueue dev = device_side(g, q, 0);
    DescriptorChain c;
    CHECK(dev.pop(c) == SplitVirtqueue::Pop::Error);
}

TEST(no_interrupt_flag_without_event_idx)
{
    FakeGuest g;
    DriverQueue q(g, 4, false);
    SplitVirtqueue dev = device_side(g, q, 0);
    q.set_avail_flags(kAvailFlagNoInterrupt);
    const uint64_t buf = g.alloc(8);
    q.publish(q.add({{buf, 8, true}}));
    DescriptorChain c;
    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    dev.push(c.head, 0);
    CHECK(!dev.should_interrupt());
    q.set_avail_flags(0);
    q.publish(q.add({{buf, 8, true}}));
    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    dev.push(c.head, 0);
    CHECK(dev.should_interrupt());
}

TEST(event_idx_suppresses_interrupts_and_kicks)
{
    FakeGuest g;
    DriverQueue q(g, 8, true);
    SplitVirtqueue dev = device_side(g, q, kEventIdx);
    REQUIRE(dev.event_idx());
    const uint64_t buf = g.alloc(8);
    DescriptorChain c;

    // Empty pop arms avail_event = last_avail (0): the next buffer kicks.
    CHECK(dev.pop(c) == SplitVirtqueue::Pop::Empty);
    uint16_t old = q.publish(q.add({{buf, 8, true}}));
    CHECK(q.needs_kick(old));
    // The device has not caught up: a second buffer does not kick.
    old = q.publish(q.add({{buf, 8, true}}));
    CHECK(!q.needs_kick(old));

    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    CHECK(dev.pop(c) == SplitVirtqueue::Pop::Empty);

    // used_event = 0: the first used buffer interrupts.
    dev.push(0, 0);
    CHECK(dev.should_interrupt());
    // The driver has not consumed it (used_event still 0): no interrupt.
    dev.push(1, 0);
    CHECK(!dev.should_interrupt());
    uint32_t id, len;
    CHECK(q.get_used(id, len));
    CHECK(q.get_used(id, len));  // used_event = 2 now
    q.publish(q.add({{buf, 8, true}}));
    REQUIRE(dev.pop(c) == SplitVirtqueue::Pop::Chain);
    dev.push(c.head, 0);
    CHECK(dev.should_interrupt());
}

TEST(ring_indices_wrap)
{
    FakeGuest g;
    DriverQueue q(g, 4, false);
    SplitVirtqueue dev = device_side(g, q, 0);
    q.write_raw_desc(0, g.alloc(8), 8, kDescFlagWrite, 0);
    DescriptorChain c;
    bool ok = true;
    for (int i = 0; i < 70000 && ok; i++) {
        q.republish_raw(0);
        ok = dev.pop(c) == SplitVirtqueue::Pop::Chain && c.head == 0;
        dev.push(c.head, 8);
        uint32_t id = 1, len = 0;
        ok = ok && q.reap_raw(id, len) && id == 0 && len == 8;
    }
    CHECK(ok);
    CHECK_EQ(dev.used_idx(), static_cast<uint16_t>(70000));
    CHECK_EQ(dev.last_avail_idx(), static_cast<uint16_t>(70000));
}
