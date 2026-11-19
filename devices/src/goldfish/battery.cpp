// SPDX-License-Identifier: GPL-2.0-only
//
// goldfish_battery: ported from the previous VirtualAndroid project's
// hw/android/goldfish_battery.c (ported from the Android emulator's
// hw/misc/goldfish_battery.c, Copyright (C) 2007-2015 The Android Open
// Source Project, GPL-2.0).
#include "van/devices/goldfish/battery.h"

#include <algorithm>
#include <cinttypes>

#include "van/devices/log.h"

namespace van::devices::goldfish {

BatteryState battery_state_from_host(const HostBatteryInfo& info)
{
    BatteryState s;
    s.ac_online = info.ac_online;
    s.present = info.present;
    s.capacity_percent = static_cast<uint32_t>(std::clamp(info.capacity_percent, 0, 100));
    if (!info.present) {
        s.status = PowerSupplyStatus::Unknown;
        s.health = PowerSupplyHealth::Unknown;
    } else if (info.charging) {
        s.status = PowerSupplyStatus::Charging;
        s.health = PowerSupplyHealth::Good;
    } else if (info.ac_online) {
        s.status = s.capacity_percent >= 100 ? PowerSupplyStatus::Full : PowerSupplyStatus::NotCharging;
        s.health = PowerSupplyHealth::Good;
    } else {
        s.status = PowerSupplyStatus::Discharging;
        s.health = PowerSupplyHealth::Good;
    }
    s.voltage_uv = static_cast<uint32_t>(info.voltage_mv > 0 ? info.voltage_mv : 5000) * 1000;
    // Platforms without a battery thermometer report 0: keep 25.0 C.
    s.temp_decicelsius = info.temperature_decicelsius ? info.temperature_decicelsius : 250;
    s.voltage_max_uv = 5'000'000;
    s.current_max_ua = 5'000'000;
    s.current_now_ua = info.charging ? 900'000 : -300'000;
    s.current_avg_ua = s.current_now_ua;
    s.charge_full_uah = 3'000'000;
    s.charge_counter_uah = static_cast<uint32_t>(uint64_t{s.charge_full_uah} * s.capacity_percent / 100);
    s.cycle_count = 10;
    return s;
}

GoldfishBattery::GoldfishBattery(IrqLine irq, BatteryState initial) : irq_(irq), state_(initial) {}

void GoldfishBattery::update_irq_locked()
{
    irq_.set_level((int_status_ & int_enable_) != 0);
}

uint64_t GoldfishBattery::mmio_read(uint64_t offset, unsigned size)
{
    using namespace battery_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "goldfish_battery", "read 0x%" PRIx64 " size %u", offset, size);
        return 0;
    }
    std::lock_guard lock(mutex_);
    const BatteryState& s = state_;
    switch (offset) {
    case kIntStatus: {
        // Reading clears the pending bits the driver enabled.
        const uint32_t ret = int_status_ & int_enable_;
        if (ret) {
            int_status_ &= ~ret;
            update_irq_locked();
        }
        return ret;
    }
    case kIntEnable:
        return int_enable_;
    case kAcOnline:
        return s.ac_online;
    case kStatus:
        return static_cast<uint32_t>(s.status);
    case kHealth:
        return static_cast<uint32_t>(s.health);
    case kPresent:
        return s.present;
    case kCapacity:
        return s.capacity_percent;
    case kVoltage:
        return s.voltage_uv;
    case kTemp:
        return static_cast<uint32_t>(s.temp_decicelsius);
    case kChargeCounter:
        return s.charge_counter_uah;
    case kVoltageMax:
        return s.voltage_max_uv;
    case kCurrentMax:
        return s.current_max_ua;
    case kCurrentNow:
        return static_cast<uint32_t>(s.current_now_ua);
    case kCurrentAvg:
        return static_cast<uint32_t>(s.current_avg_ua);
    case kChargeFullUah:
        return s.charge_full_uah;
    case kCycleCount:
        return s.cycle_count;
    default:
        log(LogLevel::GuestError, "goldfish_battery", "read of unknown register 0x%" PRIx64, offset);
        return 0;
    }
}

void GoldfishBattery::mmio_write(uint64_t offset, unsigned size, uint64_t value)
{
    if (size != 4 || offset != battery_reg::kIntEnable) {
        log(LogLevel::GuestError, "goldfish_battery", "write 0x%" PRIx64 " size %u", offset, size);
        return;
    }
    std::lock_guard lock(mutex_);
    int_enable_ = static_cast<uint32_t>(value);
    update_irq_locked();
}

void GoldfishBattery::update(const BatteryState& n)
{
    std::lock_guard lock(mutex_);
    const BatteryState& o = state_;
    uint32_t changed = 0;
    if (n.ac_online != o.ac_online || n.voltage_max_uv != o.voltage_max_uv ||
        n.current_max_ua != o.current_max_ua) {
        changed |= kAcStatusChanged;
    }
    if (n.status != o.status || n.health != o.health || n.present != o.present ||
        n.capacity_percent != o.capacity_percent || n.voltage_uv != o.voltage_uv ||
        n.temp_decicelsius != o.temp_decicelsius || n.charge_counter_uah != o.charge_counter_uah ||
        n.current_now_ua != o.current_now_ua || n.current_avg_ua != o.current_avg_ua ||
        n.charge_full_uah != o.charge_full_uah || n.cycle_count != o.cycle_count) {
        changed |= kBatteryStatusChanged;
    }
    state_ = n;
    if (changed) {
        int_status_ |= changed;
        update_irq_locked();
    }
}

BatteryState GoldfishBattery::state() const
{
    std::lock_guard lock(mutex_);
    return state_;
}

void GoldfishBattery::reset()
{
    std::lock_guard lock(mutex_);
    int_status_ = 0;
    int_enable_ = 0;
    update_irq_locked();
}

uint32_t GoldfishBattery::int_status() const
{
    std::lock_guard lock(mutex_);
    return int_status_;
}

uint32_t GoldfishBattery::int_enable() const
{
    std::lock_guard lock(mutex_);
    return int_enable_;
}

}  // namespace van::devices::goldfish
