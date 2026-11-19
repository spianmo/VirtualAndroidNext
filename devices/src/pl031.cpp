// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/pl031.h"

#include <cinttypes>

#include "van/devices/log.h"

namespace van::devices {

Pl031::Pl031(const Clock& clock, IrqLine irq, Options options)
    : clock_(clock), irq_(irq), options_(options), timer_(options.scheduler, [this] { on_timer(); })
{
    const uint64_t now = clock_.now_ns();
    load_locked(static_cast<uint32_t>(options_.utc_seconds_at_zero + static_cast<int64_t>(now / kNsPerSec)),
                now);
}

Pl031::~Pl031() { timer_.cancel(); }

uint32_t Pl031::counter_locked(uint64_t now) const
{
    return base_seconds_ + static_cast<uint32_t>((now - base_ns_) / kNsPerSec);
}

void Pl031::load_locked(uint32_t seconds, uint64_t now)
{
    base_seconds_ = seconds;
    base_ns_ = now;
}

void Pl031::update_irq_locked() { irq_.set_level((raw_ & mask_) != 0); }

// The match interrupt fires when the counter reaches the match value. Sets
// alarm_deadline_ to the clock time of that tick, or fires at once when the
// counter already equals the match value.
void Pl031::rearm_locked(uint64_t now)
{
    const uint32_t delta = match_ - counter_locked(now);
    if (delta == 0) {
        alarm_deadline_ = 0;
        timer_.disarm();
        raw_ |= kPl031InterruptAlarm;
        update_irq_locked();
        return;
    }
    const uint64_t elapsed = (now - base_ns_) / kNsPerSec;
    alarm_deadline_ = base_ns_ + (elapsed + delta) * kNsPerSec;
    timer_.arm_at(alarm_deadline_);
}

void Pl031::check_alarm_locked(uint64_t now)
{
    if (alarm_deadline_ && now >= alarm_deadline_) {
        alarm_deadline_ = 0;
        raw_ |= kPl031InterruptAlarm;
        update_irq_locked();
    }
}

void Pl031::on_timer()
{
    std::lock_guard lock(mutex_);
    check_alarm_locked(clock_.now_ns());
}

uint64_t Pl031::mmio_read(uint64_t offset, unsigned size)
{
    using namespace pl031_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "pl031", "read 0x%" PRIx64 " size %u", offset, size);
        return 0;
    }
    std::lock_guard lock(mutex_);
    const uint64_t now = clock_.now_ns();
    check_alarm_locked(now);
    if (offset >= kPeriphId0 && offset < kPeriphId0 + 0x20) {
        return kPl031Id[(offset - kPeriphId0) / 4];
    }
    switch (offset) {
    case kDr:
        return counter_locked(now);
    case kMr:
        return match_;
    case kLr:
        return load_;
    case kCr:
        return control_;
    case kImsc:
        return mask_;
    case kRis:
        return raw_;
    case kMis:
        return raw_ & mask_;
    default:
        log(LogLevel::GuestError, "pl031", "read of register 0x%" PRIx64, offset);
        return 0;
    }
}

void Pl031::mmio_write(uint64_t offset, unsigned size, uint64_t value)
{
    using namespace pl031_reg;
    if (size != 4) {
        log(LogLevel::GuestError, "pl031", "write 0x%" PRIx64 " size %u", offset, size);
        return;
    }
    const auto v = static_cast<uint32_t>(value);
    std::lock_guard lock(mutex_);
    const uint64_t now = clock_.now_ns();
    check_alarm_locked(now);
    switch (offset) {
    case kMr:
        match_ = v;
        rearm_locked(now);
        break;
    case kLr:
        load_ = v;
        load_locked(v, now);
        rearm_locked(now);
        break;
    case kCr:
        control_ |= v & 1;  // once started, only a reset stops the RTC
        break;
    case kImsc:
        mask_ = v & kPl031InterruptAlarm;
        update_irq_locked();
        break;
    case kIcr:
        raw_ &= ~v;
        update_irq_locked();
        break;
    default:
        log(LogLevel::GuestError, "pl031", "write of register 0x%" PRIx64, offset);
        break;
    }
}

void Pl031::set_seconds(uint32_t seconds)
{
    std::lock_guard lock(mutex_);
    const uint64_t now = clock_.now_ns();
    load_locked(seconds, now);
    if (alarm_deadline_) rearm_locked(now);
}

uint32_t Pl031::seconds() const
{
    std::lock_guard lock(mutex_);
    return counter_locked(clock_.now_ns());
}

void Pl031::reset()
{
    std::lock_guard lock(mutex_);
    match_ = 0;
    load_ = 0;
    control_ = 1;
    mask_ = 0;
    raw_ = 0;
    alarm_deadline_ = 0;
    timer_.disarm();
    update_irq_locked();
}

}  // namespace van::devices
