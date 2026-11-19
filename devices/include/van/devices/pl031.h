// SPDX-License-Identifier: GPL-2.0-or-later
//
// ARM PrimeCell PL031 real-time clock, from the PL031 Technical Reference
// Manual (ARM DDI 0224) and the register use of Linux's
// drivers/rtc/rtc-pl031.c (amba id 0x00041031). A 32-bit seconds counter
// with one match (alarm) interrupt; the counter runs on the Clock, so it
// stops while guest time stops.
#pragma once

#include <cstdint>
#include <mutex>

#include "van/devices/clock.h"
#include "van/devices/irq.h"
#include "van/devices/mmio.h"

namespace van::devices {

namespace pl031_reg {
inline constexpr uint32_t kDr = 0x00;    // data (counter), read-only
inline constexpr uint32_t kMr = 0x04;    // match
inline constexpr uint32_t kLr = 0x08;    // load
inline constexpr uint32_t kCr = 0x0c;    // control, bit 0 = start
inline constexpr uint32_t kImsc = 0x10;  // interrupt mask set/clear
inline constexpr uint32_t kRis = 0x14;   // raw interrupt status
inline constexpr uint32_t kMis = 0x18;   // masked interrupt status
inline constexpr uint32_t kIcr = 0x1c;   // interrupt clear
inline constexpr uint32_t kPeriphId0 = 0xfe0;
inline constexpr uint32_t kPCellId0 = 0xff0;
}  // namespace pl031_reg

inline constexpr uint32_t kPl031WindowSize = 0x1000;
inline constexpr uint32_t kPl031InterruptAlarm = 1;
// PeriphID0..3 and PCellID0..3 (amba id 0x00141031, cid 0xb105f00d).
inline constexpr uint8_t kPl031Id[8] = {0x31, 0x10, 0x14, 0x00, 0x0d, 0xf0, 0x05, 0xb1};

class Pl031 final : public MmioDevice {
public:
    struct Options {
        // Timer for the alarm. Without one the alarm is evaluated when the
        // guest reads a register (enough for tests, not for a real guest).
        Scheduler* scheduler = nullptr;
        // Wall-clock seconds (UTC) the counter shows at clock time zero.
        int64_t utc_seconds_at_zero = 0;
    };

    // `clock` must be the scheduler's clock when a scheduler is given.
    Pl031(const Clock& clock, IrqLine irq, Options options);
    ~Pl031() override;

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // Host resynchronization (after a restore): the counter shows `seconds`
    // now.
    void set_seconds(uint32_t seconds);
    uint32_t seconds() const;
    void reset();

private:
    uint32_t counter_locked(uint64_t now) const;
    void load_locked(uint32_t seconds, uint64_t now);
    void check_alarm_locked(uint64_t now);
    void rearm_locked(uint64_t now);
    void update_irq_locked();
    void on_timer();

    const Clock& clock_;
    IrqLine irq_;
    Options options_;

    mutable std::mutex mutex_;
    uint32_t base_seconds_ = 0;  // counter value at base_ns_
    uint64_t base_ns_ = 0;
    uint32_t match_ = 0;
    uint32_t load_ = 0;
    uint32_t control_ = 1;
    uint32_t mask_ = 0;
    uint32_t raw_ = 0;
    uint64_t alarm_deadline_ = 0;  // 0: none

    Timer timer_;  // last: destroyed first
};

}  // namespace van::devices
