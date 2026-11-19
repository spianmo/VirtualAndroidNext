// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <chrono>
#include <thread>

#include "check.h"
#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/pl031.h"

using namespace van::devices;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 2;

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{0};
};

struct Rig {
    ManualClock clock;
    IrqController irqs;
    Pl031 rtc;
    explicit Rig(int64_t utc = 1'700'000'000) : rtc(clock, IrqLine(&irqs, kLine), Pl031::Options{nullptr, utc})
    {
        irqs.configure(kLine, IrqTrigger::Level);
        irqs.unmask(kLine);
    }
    uint32_t r(uint32_t off) { return static_cast<uint32_t>(rtc.mmio_read(off, 4)); }
    void w(uint32_t off, uint32_t v) { rtc.mmio_write(off, 4, v); }
};

}  // namespace

TEST(amba_identification)
{
    Rig rig;
    // amba_read_periphid(): PeriphID at size-0x20, PrimeCell ID at size-0x10.
    uint32_t pid = 0, cid = 0;
    for (int i = 0; i < 4; i++) {
        pid |= (rig.r(0xfe0 + 4 * static_cast<uint32_t>(i)) & 0xff) << (8 * i);
        cid |= (rig.r(0xff0 + 4 * static_cast<uint32_t>(i)) & 0xff) << (8 * i);
    }
    CHECK_EQ(cid, 0xb105f00du);
    CHECK_EQ(pid & 0x000fffff, 0x00041031u);  // rtc-pl031 match {0x00041031, 0x000fffff}
}

TEST(counter_runs_with_the_clock)
{
    Rig rig;
    CHECK_EQ(rig.r(pl031_reg::kCr) & 1, 1u);
    CHECK_EQ(rig.r(pl031_reg::kDr), 1'700'000'000u);
    rig.clock.now = 2'500'000'000;  // 2.5 s
    CHECK_EQ(rig.r(pl031_reg::kDr), 1'700'000'002u);
    rig.w(pl031_reg::kLr, 1000);
    CHECK_EQ(rig.r(pl031_reg::kDr), 1000u);
    CHECK_EQ(rig.r(pl031_reg::kLr), 1000u);
    rig.clock.now += 1'000'000'000;
    CHECK_EQ(rig.r(pl031_reg::kDr), 1001u);
    rig.w(pl031_reg::kCr, 0);  // cannot stop once started
    CHECK_EQ(rig.r(pl031_reg::kCr), 1u);
    rig.rtc.set_seconds(42);
    CHECK_EQ(rig.rtc.seconds(), 42u);
}

TEST(match_interrupt_as_rtc_pl031_uses_it)
{
    Rig rig(100);
    // pl031_set_alarm(): MR, then alarm_irq_enable(): ICR, IMSC.
    rig.w(pl031_reg::kMr, 103);
    rig.w(pl031_reg::kIcr, kPl031InterruptAlarm);
    rig.w(pl031_reg::kImsc, kPl031InterruptAlarm);
    CHECK_EQ(rig.r(pl031_reg::kImsc), 1u);
    rig.clock.now = 2'999'999'999;
    CHECK_EQ(rig.r(pl031_reg::kRis), 0u);
    CHECK(!rig.irqs.pending(kLine));
    rig.clock.now = 3'000'000'000;
    CHECK_EQ(rig.r(pl031_reg::kRis), 1u);
    CHECK_EQ(rig.r(pl031_reg::kMis), 1u);
    CHECK(rig.irqs.pending(kLine));
    // pl031_interrupt(): MIS, then ICR.
    rig.w(pl031_reg::kIcr, kPl031InterruptAlarm);
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.r(pl031_reg::kMr), 103u);
}

TEST(masked_alarm_is_raw_only)
{
    Rig rig(10);
    rig.w(pl031_reg::kMr, 10);  // equal now: fires at once
    CHECK_EQ(rig.r(pl031_reg::kRis), 1u);
    CHECK_EQ(rig.r(pl031_reg::kMis), 0u);
    CHECK(!rig.irqs.pending(kLine));
    rig.w(pl031_reg::kImsc, 1);
    CHECK(rig.irqs.pending(kLine));
    rig.rtc.reset();
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.r(pl031_reg::kImsc), 0u);
}

TEST(alarm_fires_from_the_scheduler)
{
    HostClock clock;
    EventLoop loop(clock);
    IrqController irqs;
    irqs.unmask(kLine);
    Pl031 rtc(clock, IrqLine(&irqs, kLine), Pl031::Options{&loop, 0});
    rtc.mmio_write(pl031_reg::kImsc, 4, 1);
    const uint32_t now = static_cast<uint32_t>(rtc.mmio_read(pl031_reg::kDr, 4));
    rtc.mmio_write(pl031_reg::kMr, 4, now + 1);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!irqs.pending(kLine) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(irqs.pending(kLine));  // without any register read
}
