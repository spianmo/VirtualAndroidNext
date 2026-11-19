// SPDX-License-Identifier: GPL-2.0-only
//
// goldfish_battery: ported from the previous VirtualAndroid project's
// hw/android/goldfish_battery.c, itself ported from the Android emulator's
// hw/misc/goldfish_battery.c (Copyright (C) 2007-2015 The Android Open Source
// Project, GPL-2.0). Register layout as used by Linux's
// drivers/power/supply/goldfish_battery.c ("google,goldfish-battery"), which
// creates power_supply "ac" and "battery".
#pragma once

#include <cstdint>
#include <mutex>

#include "van/devices/irq.h"
#include "van/devices/mmio.h"

namespace van::devices::goldfish {

namespace battery_reg {
inline constexpr uint32_t kIntStatus = 0x00;  // read clears the enabled pending bits
inline constexpr uint32_t kIntEnable = 0x04;
inline constexpr uint32_t kAcOnline = 0x08;
inline constexpr uint32_t kStatus = 0x0c;
inline constexpr uint32_t kHealth = 0x10;
inline constexpr uint32_t kPresent = 0x14;
inline constexpr uint32_t kCapacity = 0x18;
inline constexpr uint32_t kVoltage = 0x1c;
inline constexpr uint32_t kTemp = 0x20;
inline constexpr uint32_t kChargeCounter = 0x24;
inline constexpr uint32_t kVoltageMax = 0x28;
inline constexpr uint32_t kCurrentMax = 0x2c;
inline constexpr uint32_t kCurrentNow = 0x30;
inline constexpr uint32_t kCurrentAvg = 0x34;
inline constexpr uint32_t kChargeFullUah = 0x38;
inline constexpr uint32_t kCycleCount = 0x40;
}  // namespace battery_reg

inline constexpr uint32_t kBatteryStatusChanged = 1u << 0;
inline constexpr uint32_t kAcStatusChanged = 1u << 1;
inline constexpr uint32_t kBatteryWindowSize = 0x1000;

// Linux enum power_supply_status / power_supply_health.
enum class PowerSupplyStatus : uint32_t { Unknown = 0, Charging = 1, Discharging = 2, NotCharging = 3, Full = 4 };
enum class PowerSupplyHealth : uint32_t { Unknown = 0, Good = 1, Overheat = 2, Dead = 3, OverVoltage = 4 };

// Exactly what the guest driver reads, in its units.
struct BatteryState {
    bool ac_online = true;
    PowerSupplyStatus status = PowerSupplyStatus::Charging;
    PowerSupplyHealth health = PowerSupplyHealth::Good;
    bool present = true;
    uint32_t capacity_percent = 100;
    uint32_t voltage_uv = 5'000'000;
    int32_t temp_decicelsius = 250;
    uint32_t charge_counter_uah = 3'000'000;
    uint32_t voltage_max_uv = 5'000'000;
    uint32_t current_max_ua = 5'000'000;
    int32_t current_now_ua = 900'000;
    int32_t current_avg_ua = 900'000;
    uint32_t charge_full_uah = 3'000'000;
    uint32_t cycle_count = 10;

    bool operator==(const BatteryState&) const = default;
};

// What a host platform knows about its battery (iOS UIDevice and friends).
struct HostBatteryInfo {
    bool ac_online = true;
    bool charging = true;
    bool present = true;
    int capacity_percent = 100;
    int voltage_mv = 5000;          // <= 0: unknown
    int temperature_decicelsius = 250;  // 0: unknown
};

// The register values the previous project derived from the host state.
BatteryState battery_state_from_host(const HostBatteryInfo& info);

class GoldfishBattery final : public MmioDevice {
public:
    explicit GoldfishBattery(IrqLine irq, BatteryState initial = {});

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // Host side, any thread: replaces the state and raises AC_STATUS_CHANGED
    // and/or BATTERY_STATUS_CHANGED for the fields that changed.
    void update(const BatteryState& state);
    BatteryState state() const;
    // Device reset: interrupts disabled and cleared, state kept.
    void reset();

    uint32_t int_status() const;
    uint32_t int_enable() const;

private:
    void update_irq_locked();

    IrqLine irq_;
    mutable std::mutex mutex_;
    BatteryState state_;
    uint32_t int_status_ = 0;
    uint32_t int_enable_ = 0;
};

}  // namespace van::devices::goldfish
