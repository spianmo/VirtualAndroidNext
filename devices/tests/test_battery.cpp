// SPDX-License-Identifier: GPL-2.0-or-later
#include "check.h"
#include "van/devices/goldfish/battery.h"
#include "van/devices/irq.h"

using namespace van::devices;
using namespace van::devices::goldfish;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 17;

struct Rig {
    IrqController irqs;
    GoldfishBattery dev{IrqLine(&irqs, kLine)};
    Rig()
    {
        irqs.configure(kLine, IrqTrigger::Level);
        irqs.unmask(kLine);
    }
    uint32_t r(uint32_t off) { return static_cast<uint32_t>(dev.mmio_read(off, 4)); }
    // goldfish_battery_interrupt(): read INT_STATUS (clears), mask.
    uint32_t irq_handler() { return r(battery_reg::kIntStatus) & (kBatteryStatusChanged | kAcStatusChanged); }
};

}  // namespace

TEST(defaults_as_the_emulator)
{
    Rig rig;
    CHECK_EQ(rig.r(battery_reg::kAcOnline), 1u);
    CHECK_EQ(rig.r(battery_reg::kStatus), static_cast<uint32_t>(PowerSupplyStatus::Charging));
    CHECK_EQ(rig.r(battery_reg::kHealth), static_cast<uint32_t>(PowerSupplyHealth::Good));
    CHECK_EQ(rig.r(battery_reg::kPresent), 1u);
    CHECK_EQ(rig.r(battery_reg::kCapacity), 100u);
    CHECK_EQ(rig.r(battery_reg::kVoltage), 5'000'000u);
    CHECK_EQ(rig.r(battery_reg::kTemp), 250u);
    CHECK_EQ(rig.r(battery_reg::kChargeCounter), 3'000'000u);
    CHECK_EQ(rig.r(battery_reg::kVoltageMax), 5'000'000u);
    CHECK_EQ(rig.r(battery_reg::kCurrentMax), 5'000'000u);
    CHECK_EQ(rig.r(battery_reg::kCurrentNow), 900'000u);
    CHECK_EQ(rig.r(battery_reg::kCurrentAvg), 900'000u);
    CHECK_EQ(rig.r(battery_reg::kChargeFullUah), 3'000'000u);
    CHECK_EQ(rig.r(battery_reg::kCycleCount), 10u);
    CHECK_EQ(rig.r(battery_reg::kIntStatus), 0u);
    CHECK_EQ(rig.r(0x3c), 0u);  // hole between CHARGE_FULL_UAH and CYCLE_COUNT
}

TEST(probe_enables_interrupts_and_changes_raise_them)
{
    Rig rig;
    // goldfish_battery_probe() ends with INT_ENABLE = BATTERY_INT_MASK.
    rig.dev.mmio_write(battery_reg::kIntEnable, 4, kBatteryStatusChanged | kAcStatusChanged);
    CHECK_EQ(rig.r(battery_reg::kIntEnable), 3u);
    CHECK(!rig.irqs.pending(kLine));

    BatteryState s = rig.dev.state();
    s.capacity_percent = 42;
    s.status = PowerSupplyStatus::Discharging;
    rig.dev.update(s);
    CHECK(rig.irqs.pending(kLine));
    CHECK_EQ(rig.irq_handler(), kBatteryStatusChanged);
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.r(battery_reg::kCapacity), 42u);
    CHECK_EQ(rig.r(battery_reg::kStatus), 2u);

    s.ac_online = false;
    rig.dev.update(s);
    CHECK_EQ(rig.irq_handler(), kAcStatusChanged);
    CHECK_EQ(rig.r(battery_reg::kAcOnline), 0u);

    s.current_now_ua = -300'000;
    s.temp_decicelsius = -15;
    rig.dev.update(s);
    CHECK_EQ(rig.r(battery_reg::kCurrentNow), static_cast<uint32_t>(-300'000));
    CHECK_EQ(rig.r(battery_reg::kTemp), static_cast<uint32_t>(-15));
    CHECK_EQ(rig.irq_handler(), kBatteryStatusChanged);

    rig.dev.update(s);  // no change: no interrupt
    CHECK(!rig.irqs.pending(kLine));
}

TEST(disabled_interrupts_stay_pending_until_enabled)
{
    Rig rig;
    BatteryState s = rig.dev.state();
    s.capacity_percent = 50;
    rig.dev.update(s);
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.dev.int_status(), kBatteryStatusChanged);
    CHECK_EQ(rig.r(battery_reg::kIntStatus), 0u);  // nothing enabled: nothing cleared
    rig.dev.mmio_write(battery_reg::kIntEnable, 4, kBatteryStatusChanged);
    CHECK(rig.irqs.pending(kLine));
    rig.dev.reset();
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.dev.int_enable(), 0u);
    CHECK_EQ(rig.r(battery_reg::kCapacity), 50u);  // state survives a reset
}

TEST(host_info_mapping)
{
    HostBatteryInfo info;
    info.ac_online = false;
    info.charging = false;
    info.capacity_percent = 130;
    info.voltage_mv = 0;
    info.temperature_decicelsius = 0;
    BatteryState s = battery_state_from_host(info);
    CHECK_EQ(s.capacity_percent, 100u);
    CHECK(s.status == PowerSupplyStatus::Discharging);
    CHECK_EQ(s.voltage_uv, 5'000'000u);
    CHECK_EQ(s.temp_decicelsius, 250);
    CHECK_EQ(s.current_now_ua, -300'000);
    info.ac_online = true;
    info.capacity_percent = 100;
    CHECK(battery_state_from_host(info).status == PowerSupplyStatus::Full);
    info.capacity_percent = 80;
    CHECK(battery_state_from_host(info).status == PowerSupplyStatus::NotCharging);
    CHECK_EQ(battery_state_from_host(info).charge_counter_uah, 2'400'000u);
    info.present = false;
    CHECK(battery_state_from_host(info).health == PowerSupplyHealth::Unknown);
}

TEST(wrong_access_sizes_are_ignored)
{
    Rig rig;
    CHECK_EQ(rig.dev.mmio_read(battery_reg::kCapacity, 2), 0u);
    rig.dev.mmio_write(battery_reg::kIntEnable, 1, 3);
    CHECK_EQ(rig.dev.int_enable(), 0u);
    rig.dev.mmio_write(battery_reg::kCapacity, 4, 1);  // read-only register
    CHECK_EQ(rig.r(battery_reg::kCapacity), 100u);
}
