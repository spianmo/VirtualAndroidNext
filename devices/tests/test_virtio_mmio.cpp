// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "virtio_driver.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::Buf;
using van_test::FakeGuest;
using van_test::VirtioDriver;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 59;

// Echoes: copies the readable part into the writable part.
class EchoDevice final : public VirtioDevice {
public:
    uint32_t device_id() const override { return 0x2a; }
    uint64_t device_features() const override { return feature_bit(3) | feature_bit(40); }
    unsigned num_queues() const override { return 2; }
    uint16_t queue_max_size(unsigned) const override { return 64; }
    uint32_t config_size() const override { return 12; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override
    {
        std::memcpy(dst, config + offset, len);
    }
    void write_config(uint32_t offset, const uint8_t* src, uint32_t len) override
    {
        std::memcpy(config + offset, src, len);
    }
    bool accept_features(uint64_t f) override
    {
        accepted = f;
        return !(f & feature_bit(40)) || allow_40;
    }
    void activate(VirtioTransport&) override { activated++; }
    void reset() override { resets++; }
    void queue_notify(VirtioTransport& t, unsigned index) override
    {
        notifies++;
        DescriptorChain c;
        for (;;) {
            SplitVirtqueue* q = t.queue(index);
            if (!q) return;
            auto r = q->pop(c);
            if (r == SplitVirtqueue::Pop::Empty) break;
            if (r == SplitVirtqueue::Pop::Error) {
                t.device_error(q->error().c_str());
                return;
            }
            std::vector<uint8_t> data(c.readable_bytes);
            c.read(t.memory(), 0, data.data(), data.size());
            const size_t n = c.write(t.memory(), 0, data.data(), std::min<uint64_t>(data.size(), c.writable_bytes));
            q->push(c.head, static_cast<uint32_t>(n));
            t.notify_used(index);
        }
    }

    uint8_t config[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    uint64_t accepted = 0;
    bool allow_40 = true;
    int activated = 0;
    int resets = 0;
    int notifies = 0;
};

struct Rig {
    FakeGuest guest;
    IrqController irqs;
    EchoDevice dev;
    VirtioMmioTransport transport;
    VirtioDriver driver;
    explicit Rig(VirtioMmioTransport::Options o = {})
        : transport(guest.memory, IrqLine(&irqs, kLine), &dev, o), driver(transport, guest)
    {
        irqs.configure(kLine, o.trigger);
        irqs.unmask(kLine);
    }
};

}  // namespace

TEST(identification_registers)
{
    Rig rig;
    CHECK_EQ(rig.driver.r(mmio_reg::kMagicValue), 0x74726976u);
    CHECK_EQ(rig.driver.r(mmio_reg::kVersion), 2u);
    CHECK_EQ(rig.driver.r(mmio_reg::kDeviceId), 0x2au);
    CHECK_EQ(rig.driver.r(mmio_reg::kVendorId), kQemuVendorId);
    const uint64_t f = rig.driver.device_features();
    CHECK(f & feature_bit(kFeatureVersion1));
    CHECK(f & feature_bit(kFeatureRingIndirectDesc));
    CHECK(f & feature_bit(kFeatureRingEventIdx));
    CHECK(f & feature_bit(3));
    CHECK(f & feature_bit(40));
    rig.driver.w(mmio_reg::kDeviceFeaturesSel, 2);
    CHECK_EQ(rig.driver.r(mmio_reg::kDeviceFeatures), 0u);
    // No shared memory regions: length reads as ~0.
    rig.driver.w(mmio_reg::kShmSel, 0);
    CHECK_EQ(rig.driver.r(mmio_reg::kShmLenLow), 0xffffffffu);
    CHECK_EQ(rig.driver.r(mmio_reg::kShmLenHigh), 0xffffffffu);
}

TEST(empty_slot_probes_as_id_zero)
{
    FakeGuest g;
    IrqController irqs;
    VirtioMmioTransport empty(g.memory, IrqLine(&irqs, kLine), nullptr);
    CHECK_EQ(empty.mmio_read(mmio_reg::kMagicValue, 4), 0x74726976u);
    CHECK_EQ(empty.mmio_read(mmio_reg::kVersion, 4), 2u);
    CHECK_EQ(empty.mmio_read(mmio_reg::kDeviceId, 4), 0u);
    empty.mmio_write(mmio_reg::kStatus, 4, 1);
    CHECK_EQ(empty.status(), 0u);
    CHECK_EQ(empty.mmio_read(mmio_reg::kConfig, 4), 0u);
    VirtioDriver d(empty, g);
    CHECK(!d.probe(0, {}));
}

TEST(linux_probe_sequence_and_echo)
{
    Rig rig;
    REQUIRE(rig.driver.probe(feature_bit(3) | feature_bit(kFeatureRingEventIdx), {64, 16}));
    CHECK_EQ(rig.dev.activated, 1);
    CHECK_EQ(rig.dev.accepted, feature_bit(3) | feature_bit(kFeatureRingEventIdx) | feature_bit(kFeatureVersion1));
    CHECK_EQ(rig.transport.status(), kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk | kStatusDriverOk);

    const uint64_t in = rig.guest.alloc(32), out = rig.guest.alloc(32);
    for (int i = 0; i < 32; i++) rig.guest.put<uint8_t>(in + static_cast<uint64_t>(i), static_cast<uint8_t>(0xa0 + i));
    rig.driver.submit(1, {{in, 32, false}, {out, 32, true}});
    CHECK_EQ(rig.dev.notifies, 1);
    uint32_t id, len;
    REQUIRE(rig.driver.queues[1]->get_used(id, len));
    CHECK_EQ(len, 32u);
    CHECK_EQ(rig.guest.get<uint8_t>(out + 31), 0xa0u + 31);
    // Edge line: the vring interrupt pulsed it.
    CHECK(rig.irqs.pending(kLine));
    CHECK_EQ(rig.driver.interrupt(), kInterruptVring);
    CHECK_EQ(rig.transport.interrupt_status(), 0u);
    rig.irqs.ack(kLine);
    CHECK(!rig.irqs.pending(kLine));
}

TEST(config_space_widths_and_generation)
{
    Rig rig;
    REQUIRE(rig.driver.probe(0, {8, 8}));
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 0, 1), 1u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 2, 2), 0x0403u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 4, 4), 0x08070605u);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 4, 8), 0x0c0b0a0908070605ull);
    CHECK_EQ(rig.transport.mmio_read(mmio_reg::kConfig + 10, 4), 0u);  // past the end
    rig.transport.mmio_write(mmio_reg::kConfig + 8, 2, 0xbeef);
    CHECK_EQ(rig.dev.config[8], 0xefu);
    CHECK_EQ(rig.dev.config[9], 0xbeu);
    const uint32_t gen = rig.driver.r(mmio_reg::kConfigGeneration);
    rig.transport.run_locked([](VirtioTransport& t) { t.notify_config(); });
    CHECK_EQ(rig.driver.r(mmio_reg::kConfigGeneration), gen + 1);
    CHECK_EQ(rig.driver.interrupt(), kInterruptConfig);
}

TEST(features_ok_is_refused_for_bad_sets)
{
    {
        Rig rig;
        rig.dev.allow_40 = false;
        CHECK(!rig.driver.probe(feature_bit(40), {8, 8}));
        CHECK(!(rig.transport.status() & kStatusFeaturesOk));
    }
    {
        // Without VERSION_1 a modern transport rejects the driver.
        Rig rig;
        rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver);
        rig.driver.w(mmio_reg::kDriverFeaturesSel, 0);
        rig.driver.w(mmio_reg::kDriverFeatures, 1u << 3);
        rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk);
        CHECK(!(rig.transport.status() & kStatusFeaturesOk));
    }
    {
        // Features the device never offered.
        Rig rig;
        rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver);
        rig.driver.w(mmio_reg::kDriverFeaturesSel, 1);
        rig.driver.w(mmio_reg::kDriverFeatures, 1u | (1u << 20));
        rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk);
        CHECK(!(rig.transport.status() & kStatusFeaturesOk));
    }
}

TEST(queue_registers)
{
    Rig rig;
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver);
    rig.driver.w(mmio_reg::kDriverFeaturesSel, 1);
    rig.driver.w(mmio_reg::kDriverFeatures, 1);
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk);
    rig.driver.w(mmio_reg::kQueueSel, 5);  // no such queue
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueNumMax), 0u);
    rig.driver.w(mmio_reg::kQueueSel, 0);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueNumMax), 64u);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 0u);
    // A ring outside guest memory: the device needs a reset.
    rig.driver.w(mmio_reg::kQueueNum, 8);
    rig.driver.w(mmio_reg::kQueueDescLow, 0x1000);
    rig.driver.w(mmio_reg::kQueueReady, 1);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 0u);
    CHECK(rig.transport.status() & kStatusNeedsReset);
    // The driver cannot clear NEEDS_RESET except by resetting.
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge);
    CHECK(rig.transport.status() & kStatusNeedsReset);
    rig.driver.w(mmio_reg::kStatus, 0);
    CHECK_EQ(rig.transport.status(), 0u);
}

TEST(reset_clears_everything)
{
    Rig rig;
    REQUIRE(rig.driver.probe(feature_bit(3), {8, 8}));
    const uint64_t in = rig.guest.alloc(4), out = rig.guest.alloc(4);
    rig.driver.submit(0, {{in, 4, false}, {out, 4, true}});
    CHECK_EQ(rig.transport.interrupt_status(), kInterruptVring);
    const int resets = rig.dev.resets;  // the probe itself starts with a reset
    rig.driver.w(mmio_reg::kStatus, 0);
    CHECK_EQ(rig.dev.resets, resets + 1);
    CHECK_EQ(rig.transport.status(), 0u);
    CHECK_EQ(rig.transport.interrupt_status(), 0u);
    CHECK_EQ(rig.transport.driver_features(), 0u);
    rig.driver.w(mmio_reg::kQueueSel, 0);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 0u);
    // Notifications after reset are ignored.
    const int before = rig.dev.notifies;
    rig.driver.kick(0);
    CHECK_EQ(rig.dev.notifies, before);
    // And the driver can probe again.
    rig.driver.queues.clear();
    REQUIRE(rig.driver.probe(feature_bit(3), {8, 8}));
    CHECK_EQ(rig.dev.activated, 2);
}

TEST(driver_can_disable_a_queue)
{
    // vm_del_vqs(): QUEUE_SEL, QUEUE_READY = 0, and it must read back 0.
    Rig rig;
    REQUIRE(rig.driver.probe(0, {8, 8}));
    rig.driver.w(mmio_reg::kQueueSel, 1);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 1u);
    rig.driver.w(mmio_reg::kQueueReady, 0);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 0u);
    const int before = rig.dev.notifies;
    rig.driver.kick(1);
    CHECK_EQ(rig.dev.notifies, before);
    rig.driver.kick(7);  // no such queue
    CHECK_EQ(rig.dev.notifies, before);
}

TEST(malformed_chain_sets_needs_reset)
{
    Rig rig;
    REQUIRE(rig.driver.probe(0, {8, 8}));
    auto& q = *rig.driver.queues[0];
    q.write_raw_desc(0, rig.guest.alloc(8), 8, kDescFlagNext, 0);  // loops on itself
    q.publish(0);
    rig.driver.kick(0);
    CHECK(rig.transport.status() & kStatusNeedsReset);
    CHECK_EQ(rig.driver.interrupt(), kInterruptConfig);
    // run_locked does not run on a broken device.
    bool ran = false;
    CHECK(!rig.transport.run_locked([&](VirtioTransport&) { ran = true; }));
    CHECK(!ran);
}

TEST(level_trigger_follows_interrupt_status)
{
    VirtioMmioTransport::Options o;
    o.trigger = IrqTrigger::Level;
    Rig rig(o);
    REQUIRE(rig.driver.probe(0, {8, 8}));
    const uint64_t in = rig.guest.alloc(4), out = rig.guest.alloc(4);
    rig.driver.submit(0, {{in, 4, false}, {out, 4, true}});
    CHECK(rig.irqs.asserted(kLine));
    rig.driver.interrupt();
    CHECK(!rig.irqs.asserted(kLine));
}

TEST(executor_mode_runs_notifications_on_the_loop)
{
    HostClock clock;
    EventLoop loop(clock);
    VirtioMmioTransport::Options o;
    o.executor = &loop;
    Rig rig(o);
    REQUIRE(rig.driver.probe(0, {64, 8}));
    const uint64_t in = rig.guest.alloc(8), out = rig.guest.alloc(8);
    rig.guest.put<uint64_t>(in, 0x0123456789abcdefull);
    for (int i = 0; i < 20; i++) rig.driver.submit(0, {{in, 8, false}, {out, 8, true}});
    REQUIRE(rig.transport.wait_idle(5 * kNsPerSec));
    unsigned used = 0;
    uint32_t id, len;
    while (rig.driver.queues[0]->get_used(id, len)) used++;
    CHECK_EQ(used, 20u);
    CHECK_EQ(rig.guest.get<uint64_t>(out), 0x0123456789abcdefull);
}

TEST(queue_num_beyond_16_bits_is_refused)
{
    // 0x10020: the low 16 bits (32) are a valid size for this device (at
    // most 64); the full 32-bit value is what gets checked.
    Rig rig;
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver);
    rig.driver.w(mmio_reg::kDriverFeaturesSel, 1);
    rig.driver.w(mmio_reg::kDriverFeatures, 1);
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk);
    rig.driver.w(mmio_reg::kQueueSel, 0);
    const uint64_t ring = rig.guest.alloc(4096, 4096);
    rig.driver.w(mmio_reg::kQueueNum, 0x10020);
    rig.driver.w(mmio_reg::kQueueDescLow, static_cast<uint32_t>(ring));
    rig.driver.w(mmio_reg::kQueueDescHigh, static_cast<uint32_t>(ring >> 32));
    rig.driver.w(mmio_reg::kQueueDriverLow, static_cast<uint32_t>(ring + 1024));
    rig.driver.w(mmio_reg::kQueueDriverHigh, static_cast<uint32_t>((ring + 1024) >> 32));
    rig.driver.w(mmio_reg::kQueueDeviceLow, static_cast<uint32_t>(ring + 2048));
    rig.driver.w(mmio_reg::kQueueDeviceHigh, static_cast<uint32_t>((ring + 2048) >> 32));
    rig.driver.w(mmio_reg::kQueueReady, 1);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 0u);
    CHECK(rig.transport.status() & kStatusNeedsReset);
    // The same ring with the in-range size is accepted after a reset.
    rig.driver.w(mmio_reg::kStatus, 0);
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver);
    rig.driver.w(mmio_reg::kDriverFeaturesSel, 1);
    rig.driver.w(mmio_reg::kDriverFeatures, 1);
    rig.driver.w(mmio_reg::kStatus, kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk);
    rig.driver.w(mmio_reg::kQueueNum, 0x20);
    rig.driver.w(mmio_reg::kQueueDescLow, static_cast<uint32_t>(ring));
    rig.driver.w(mmio_reg::kQueueDescHigh, static_cast<uint32_t>(ring >> 32));
    rig.driver.w(mmio_reg::kQueueDriverLow, static_cast<uint32_t>(ring + 1024));
    rig.driver.w(mmio_reg::kQueueDriverHigh, static_cast<uint32_t>((ring + 1024) >> 32));
    rig.driver.w(mmio_reg::kQueueDeviceLow, static_cast<uint32_t>(ring + 2048));
    rig.driver.w(mmio_reg::kQueueDeviceHigh, static_cast<uint32_t>((ring + 2048) >> 32));
    rig.driver.w(mmio_reg::kQueueReady, 1);
    CHECK_EQ(rig.driver.r(mmio_reg::kQueueReady), 1u);
    CHECK(!(rig.transport.status() & kStatusNeedsReset));
}

namespace {

// Stores tasks and runs or drops them on request, like an executor that is
// stopped before the transport is destroyed.
class HoldingExecutor final : public Executor {
public:
    void post(std::function<void()> task) override
    {
        std::lock_guard lock(mutex);
        tasks.push_back(std::move(task));
    }
    size_t size()
    {
        std::lock_guard lock(mutex);
        return tasks.size();
    }
    void run_all()
    {
        std::vector<std::function<void()>> run;
        {
            std::lock_guard lock(mutex);
            run.swap(tasks);
        }
        for (auto& t : run) t();
    }
    void drop_all()
    {
        std::vector<std::function<void()>> dropped;
        {
            std::lock_guard lock(mutex);
            dropped.swap(tasks);
        }
    }
    std::mutex mutex;
    std::vector<std::function<void()>> tasks;
};

}  // namespace

TEST(executor_dropping_a_task_releases_it)
{
    HoldingExecutor executor;
    VirtioMmioTransport::Options o;
    o.executor = &executor;
    Rig rig(o);
    REQUIRE(rig.driver.probe(0, {64, 8}));
    const uint64_t in = rig.guest.alloc(8), out = rig.guest.alloc(8);
    rig.driver.submit(0, {{in, 8, false}, {out, 8, true}});
    rig.driver.submit(0, {{in, 8, false}, {out, 8, true}});
    CHECK_EQ(executor.size(), 1u);  // the second kick joins the pending task
    CHECK(!rig.transport.wait_idle(0));
    executor.drop_all();            // the executor stopped
    CHECK(rig.transport.wait_idle(0));
    CHECK_EQ(rig.dev.notifies, 0);
    // The next notification posts a new task, which sees every buffer.
    rig.driver.kick(0);
    CHECK_EQ(executor.size(), 1u);
    executor.run_all();
    CHECK(rig.transport.wait_idle(0));
    CHECK_EQ(rig.dev.notifies, 1);
    unsigned used = 0;
    uint32_t id, len;
    while (rig.driver.queues[0]->get_used(id, len)) used++;
    CHECK_EQ(used, 2u);
}

TEST(transport_outlives_a_stopped_event_loop_quickly)
{
    // A kick queued behind a long task, then the loop stops: the dropped
    // task releases its count, so destruction does not wait.
    HostClock clock;
    EventLoop loop(clock);
    VirtioMmioTransport::Options o;
    o.executor = &loop;
    auto rig = std::make_unique<Rig>(o);
    REQUIRE(rig->driver.probe(0, {64, 8}));
    std::atomic<bool> busy{false};
    loop.post([&] {
        busy = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!busy.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(busy.load());
    const uint64_t in = rig->guest.alloc(8), out = rig->guest.alloc(8);
    rig->driver.submit(0, {{in, 8, false}, {out, 8, true}});  // queued behind the task
    CHECK(!rig->transport.wait_idle(0));
    loop.stop();
    CHECK(rig->transport.wait_idle(0));
    CHECK_EQ(rig->dev.notifies, 0);
    const auto start = std::chrono::steady_clock::now();
    rig.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}
