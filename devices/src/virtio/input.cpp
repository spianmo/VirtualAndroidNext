// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/input.h"

#include <algorithm>
#include <cstring>

#include "van/devices/log.h"
#include "van/devices/virtio/split_queue.h"

namespace van::devices::virtio {
namespace {

constexpr const char* kLog = "virtio-input";

template <typename T>
void put_le(uint8_t* p, T v)
{
    std::memcpy(p, &v, sizeof(T));
}

std::vector<uint8_t> bitmap(const std::vector<uint16_t>& codes)
{
    std::vector<uint8_t> bits;
    for (uint16_t c : codes) {
        if (c / 8u >= 128) continue;  // beyond the 128-byte config field
        if (bits.size() <= c / 8u) bits.resize(c / 8u + 1);
        bits[c / 8u] |= static_cast<uint8_t>(1u << (c % 8u));
    }
    if (bits.empty()) bits.resize(1);  // the type is present without codes
    return bits;
}

}  // namespace

// ---------------------------------------------------------------------------
// VirtioInput

VirtioInput::VirtioInput(InputDeviceConfig config) : config_(std::move(config))
{
    if (config_.queue_size == 0) config_.queue_size = 64;
    if (config_.name.size() > 63) config_.name.resize(63);  // virtio_input's name[64]
    if (config_.serial.size() > 63) config_.serial.resize(63);
}

uint16_t VirtioInput::queue_max_size(unsigned index) const
{
    (void)index;
    return config_.queue_size;
}

bool VirtioInput::supports(uint16_t type, uint16_t code) const
{
    if (type == input::kEvSyn) return true;
    auto it = config_.events.find(type);
    if (it == config_.events.end()) return false;
    if (type == input::kEvAbs) return config_.abs.count(code) != 0;
    return std::find(it->second.begin(), it->second.end(), code) != it->second.end();
}

std::vector<uint8_t> VirtioInput::selection() const
{
    std::vector<uint8_t> out;
    switch (select_) {
    case input::kCfgIdName:
        if (subsel_ == 0) out.assign(config_.name.begin(), config_.name.end());
        break;
    case input::kCfgIdSerial:
        if (subsel_ == 0) out.assign(config_.serial.begin(), config_.serial.end());
        break;
    case input::kCfgIdDevids:
        if (subsel_ == 0) {
            out.resize(8);
            put_le<uint16_t>(out.data(), config_.bustype);
            put_le<uint16_t>(out.data() + 2, config_.vendor);
            put_le<uint16_t>(out.data() + 4, config_.product);
            put_le<uint16_t>(out.data() + 6, config_.version);
        }
        break;
    case input::kCfgPropBits:
        if (subsel_ == 0 && !config_.props.empty()) out = bitmap(config_.props);
        break;
    case input::kCfgEvBits: {
        auto it = config_.events.find(subsel_);
        if (it != config_.events.end()) out = bitmap(it->second);
        break;
    }
    case input::kCfgAbsInfo: {
        auto it = config_.abs.find(subsel_);
        if (it != config_.abs.end()) {
            out.resize(20);
            put_le<int32_t>(out.data(), it->second.min);
            put_le<int32_t>(out.data() + 4, it->second.max);
            put_le<int32_t>(out.data() + 8, it->second.fuzz);
            put_le<int32_t>(out.data() + 12, it->second.flat);
            put_le<int32_t>(out.data() + 16, it->second.res);
        }
        break;
    }
    default:
        break;
    }
    if (out.size() > 128) out.resize(128);
    return out;
}

void VirtioInput::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    uint8_t space[input::kConfigSize] = {};
    space[0] = select_;
    space[1] = subsel_;
    const std::vector<uint8_t> payload = selection();
    space[2] = static_cast<uint8_t>(payload.size());
    if (!payload.empty()) std::memcpy(space + input::kConfigPayload, payload.data(), payload.size());
    std::memcpy(dst, space + offset, len);
}

void VirtioInput::write_config(uint32_t offset, const uint8_t* src, uint32_t len)
{
    // Only select (offset 0) and subsel (offset 1) are writable.
    for (uint32_t i = 0; i < len; i++) {
        if (offset + i == 0) select_ = src[i];
        if (offset + i == 1) subsel_ = src[i];
    }
}

void VirtioInput::set_status_handler(std::function<void(const InputEvent&)> handler)
{
    if (!locked([&](VirtioTransport&) { status_handler_ = std::move(handler); })) {
        status_handler_ = std::move(handler);
    }
}

void VirtioInput::set_rumble_handler(std::function<void(const InputRumble&)> handler)
{
    if (!locked([&](VirtioTransport&) { rumble_handler_ = std::move(handler); })) {
        rumble_handler_ = std::move(handler);
    }
}

void VirtioInput::rumble_status(const InputEvent& e)
{
    if (!supports(input::kEvFf, input::kFfRumble)) return;
    if (e.code == input::kFfRumble) {
        rumble_pending_ = true;
        rumble_magnitudes_ = static_cast<uint32_t>(e.value);
        return;
    }
    if (e.code > input::kFfRumble) return;  // FF_GAIN and the like: not advertised
    InputRumble r;
    r.effect = e.code;
    if (e.value != 0) {
        if (!rumble_pending_ || e.value < -1) {
            log(LogLevel::GuestError, kLog, "%s: rumble play of effect %u with %s", config_.name.c_str(), e.code,
                rumble_pending_ ? "a negative length" : "no magnitudes before it");
            rumble_pending_ = false;
            return;
        }
        r.play = true;
        r.duration_ms = e.value;
        r.strong = static_cast<uint16_t>(rumble_magnitudes_ >> 16);
        r.weak = static_cast<uint16_t>(rumble_magnitudes_ & 0xffff);
    }
    rumble_pending_ = false;
    if (rumble_handler_) {
        std::function<void(const InputRumble&)> h = rumble_handler_;
        h(r);
    }
}

size_t VirtioInput::queued_events() const
{
    size_t n = 0;
    if (!locked([&](VirtioTransport&) { n = fifo_.size(); })) n = fifo_.size();
    return n;
}

void VirtioInput::count_returns(VirtioTransport& t) const
{
    const SplitVirtqueue* q = t.driver_ok() ? t.queue(input::kQueueEvent) : nullptr;
    if (!q || !q->valid()) return;
    const uint16_t avail = q->avail_idx();
    const uint16_t added = static_cast<uint16_t>(avail - seen_avail_);
    seen_avail_ = avail;
    in_driver_ -= std::min<uint64_t>(in_driver_, added);
}

size_t VirtioInput::undelivered_events() const
{
    size_t n = 0;
    locked([&](VirtioTransport& t) {
        count_returns(t);
        n = fifo_.size() + static_cast<size_t>(in_driver_);
    });
    return n;
}

uint64_t VirtioInput::dropped_frames() const
{
    uint64_t n = 0;
    if (!locked([&](VirtioTransport&) { n = dropped_; })) n = dropped_;
    return n;
}

bool VirtioInput::send(std::span<const InputEvent> events)
{
    bool ok = false;
    locked([&](VirtioTransport& t) { ok = send_locked(t, events); });
    return ok;
}

bool VirtioInput::send_locked(VirtioTransport& t, std::span<const InputEvent> events)
{
    if (!t.driver_ok() || events.empty()) return false;
    for (const InputEvent& e : events) {
        if (!supports(e.type, e.code)) {
            log(LogLevel::Warning, kLog, "%s: event %u/%u is not in the device's capabilities",
                config_.name.c_str(), e.type, e.code);
            return false;
        }
    }
    const bool has_syn = events.back().type == input::kEvSyn && events.back().code == input::kSynReport;
    const size_t n = events.size() + (has_syn ? 0 : 1);
    if (fifo_.size() + n > config_.max_queued_events) {
        dropped_++;
        log(LogLevel::Warning, kLog, "%s: event queue full, frame dropped", config_.name.c_str());
        return false;
    }
    fifo_.insert(fifo_.end(), events.begin(), events.end());
    if (!has_syn) fifo_.push_back(InputEvent{input::kEvSyn, input::kSynReport, 0});
    flush_events(t);
    return true;
}

void VirtioInput::flush_events(VirtioTransport& t)
{
    if (!t.driver_ok() || fifo_.empty()) return;
    SplitVirtqueue* q = t.queue(input::kQueueEvent);
    if (!q) return;
    count_returns(t);
    DescriptorChain chain;
    bool pushed = false;
    while (!fifo_.empty()) {
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        uint8_t raw[input::kEventSize];
        const InputEvent& e = fifo_.front();
        put_le<uint16_t>(raw, e.type);
        put_le<uint16_t>(raw + 2, e.code);
        put_le<int32_t>(raw + 4, e.value);
        const bool ok = chain.writable_bytes >= sizeof(raw) &&
                        chain.write(t.memory(), 0, raw, sizeof(raw)) == sizeof(raw);
        q->push(chain.head, ok ? sizeof(raw) : 0);
        in_driver_++;
        pushed = true;
        if (ok) {
            fifo_.pop_front();
        } else {
            log(LogLevel::GuestError, kLog, "event buffer of %u bytes", static_cast<unsigned>(chain.writable_bytes));
        }
    }
    if (pushed) t.notify_used(input::kQueueEvent);
}

void VirtioInput::drain_status(VirtioTransport& t)
{
    DescriptorChain chain;
    for (;;) {
        SplitVirtqueue* q = t.queue(input::kQueueStatus);
        if (!q) return;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) return;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        uint8_t raw[input::kEventSize];
        const bool ok = chain.readable_bytes >= sizeof(raw) &&
                        chain.read(t.memory(), 0, raw, sizeof(raw)) == sizeof(raw);
        q->push(chain.head, 0);
        t.notify_used(input::kQueueStatus);
        if (!ok) continue;
        InputEvent e;
        std::memcpy(&e.type, raw, 2);
        std::memcpy(&e.code, raw + 2, 2);
        std::memcpy(&e.value, raw + 4, 4);
        on_status(e);
        if (status_handler_) {
            std::function<void(const InputEvent&)> h = status_handler_;
            h(e);
        }
        if (e.type == input::kEvFf) rumble_status(e);
    }
}

void VirtioInput::activate(VirtioTransport& t) { flush_events(t); }

void VirtioInput::queue_notify(VirtioTransport& t, unsigned index)
{
    if (index == input::kQueueEvent) {
        flush_events(t);
    } else if (index == input::kQueueStatus) {
        drain_status(t);
    }
}

void VirtioInput::reset()
{
    fifo_.clear();
    in_driver_ = 0;
    seen_avail_ = 0;
    select_ = 0;
    subsel_ = 0;
    rumble_pending_ = false;
    rumble_magnitudes_ = 0;
    reset_state();
}

// ---------------------------------------------------------------------------
// VirtioTouchscreen

InputDeviceConfig VirtioTouchscreen::make_config(const Options& o)
{
    InputDeviceConfig c;
    c.name = "virtio_input_multi_touch_" + std::to_string(o.index);
    c.serial = o.serial;
    c.product = 0x0003;  // QEMU's virtio-multitouch
    c.props = {input::kInputPropDirect};
    c.events[input::kEvKey] = {input::kBtnTouch};
    c.events[input::kEvAbs] = {input::kAbsMtSlot, input::kAbsMtPositionX, input::kAbsMtPositionY,
                               input::kAbsMtTrackingId, input::kAbsMtPressure};
    const int32_t slots = static_cast<int32_t>(std::max(1u, o.slots));
    c.abs[input::kAbsMtSlot] = InputAbsInfo{0, slots - 1, 0, 0, 0};
    c.abs[input::kAbsMtTrackingId] = InputAbsInfo{0, 0xffff, 0, 0, 0};
    c.abs[input::kAbsMtPositionX] = InputAbsInfo{0, o.x_max, 0, 0, 0};
    c.abs[input::kAbsMtPositionY] = InputAbsInfo{0, o.y_max, 0, 0, 0};
    c.abs[input::kAbsMtPressure] = InputAbsInfo{0, o.pressure_max, 0, 0, 0};
    return c;
}

VirtioTouchscreen::VirtioTouchscreen(Options options)
    : VirtioInput(make_config(options)), options_(options), slot_state_(std::max(1u, options.slots))
{
}

void VirtioTouchscreen::reset_state()
{
    std::fill(slot_state_.begin(), slot_state_.end(), Slot{});
    next_tracking_id_ = 0;
}

bool VirtioTouchscreen::touch(std::span<const TouchPoint> points)
{
    bool ok = false;
    locked([&](VirtioTransport& t) {
        std::vector<Slot> slots = slot_state_;
        int32_t next_id = next_tracking_id_;
        auto count = [](const std::vector<Slot>& s) {
            return static_cast<unsigned>(std::count_if(s.begin(), s.end(), [](const Slot& x) { return x.down; }));
        };
        const unsigned before = count(slots);
        std::vector<InputEvent> ev;
        for (const TouchPoint& p : points) {
            if (p.slot >= slots.size()) continue;
            Slot& s = slots[p.slot];
            if (!p.down && !s.down) continue;
            ev.push_back({input::kEvAbs, input::kAbsMtSlot, static_cast<int32_t>(p.slot)});
            if (p.down) {
                if (!s.down) {
                    s.down = true;
                    s.tracking_id = next_id;
                    next_id = (next_id + 1) & 0xffff;
                    ev.push_back({input::kEvAbs, input::kAbsMtTrackingId, s.tracking_id});
                }
                ev.push_back({input::kEvAbs, input::kAbsMtPositionX, std::clamp(p.x, 0, options_.x_max)});
                ev.push_back({input::kEvAbs, input::kAbsMtPositionY, std::clamp(p.y, 0, options_.y_max)});
                const int32_t pressure = p.pressure > 0 ? std::min(p.pressure, options_.pressure_max)
                                                        : options_.pressure_max;
                ev.push_back({input::kEvAbs, input::kAbsMtPressure, pressure});
            } else {
                s.down = false;
                s.tracking_id = -1;
                ev.push_back({input::kEvAbs, input::kAbsMtTrackingId, -1});
            }
        }
        if (ev.empty()) return;
        const unsigned after = count(slots);
        if ((before == 0) != (after == 0)) ev.push_back({input::kEvKey, input::kBtnTouch, after > 0 ? 1 : 0});
        if (send_locked(t, ev)) {
            slot_state_ = std::move(slots);
            next_tracking_id_ = next_id;
            ok = true;
        }
    });
    return ok;
}

bool VirtioTouchscreen::release_all()
{
    std::vector<TouchPoint> up;
    for (uint32_t i = 0; i < options_.slots; i++) up.push_back(TouchPoint{i, false, 0, 0, 0});
    return touch(up);
}

unsigned VirtioTouchscreen::fingers_down() const
{
    unsigned n = 0;
    locked([&](VirtioTransport&) {
        for (const Slot& s : slot_state_) n += s.down;
    });
    return n;
}

// ---------------------------------------------------------------------------
// VirtioKeyboard

const std::vector<uint16_t>& VirtioKeyboard::stock_keys()
{
    // Every "key N" line of /vendor/usr/keylayout/qwerty2.kl (API 33-37).
    static const std::vector<uint16_t> keys = {
        399, 2,   3,   4,   5,   6,   7,   8,   9,   10,  11,  158, 230, 60,  107, 62,  229, 139, 59,
        127, 217, 228, 227, 231, 61,  232, 108, 103, 102, 105, 106, 115, 114, 116, 212, 16,  17,  18,
        19,  20,  21,  22,  23,  24,  25,  26,  27,  43,  30,  31,  32,  33,  34,  35,  36,  37,  38,
        39,  40,  14,  44,  45,  46,  47,  48,  49,  50,  51,  52,  53,  28,  56,  100, 42,  54,  29,
        97,  15,  57,  150, 155, 58,  12,  13,  215, 1,   68,  580, 160, 161, 163, 164, 165, 166, 167,
        168, 142, 581, 582, 583, 584, 585, 137, 133, 135, 111, 452, 453,
    };
    return keys;
}

InputDeviceConfig VirtioKeyboard::make_config(std::string name)
{
    InputDeviceConfig c;
    c.name = std::move(name);
    c.product = 0x0001;  // QEMU's virtio-keyboard
    c.events[input::kEvKey] = stock_keys();
    // No EV_REP: Android repeats keys itself.
    c.events[input::kEvLed] = {input::kLedNumLock, input::kLedCapsLock, input::kLedScrollLock};
    // Rumble force feedback: Android's input-device vibrator
    c.events[input::kEvFf] = {input::kFfRumble};
    return c;
}

VirtioKeyboard::VirtioKeyboard(std::string name) : VirtioInput(make_config(std::move(name))) {}

bool VirtioKeyboard::key(uint16_t code, bool down)
{
    if (code == input::kKeyHomepage) code = input::kKeyHome;  // qwerty2.kl knows only 102
    if (!supports(input::kEvKey, code)) return false;
    const InputEvent ev[] = {{input::kEvKey, code, down ? 1 : 0}};
    return send(ev);
}

void VirtioKeyboard::on_status(const InputEvent& e)
{
    if (e.type != input::kEvLed || e.code >= 32) return;
    if (e.value) {
        leds_ |= 1u << e.code;
    } else {
        leds_ &= ~(1u << e.code);
    }
}

uint32_t VirtioKeyboard::leds() const
{
    uint32_t v = 0;
    locked([&](VirtioTransport&) { v = leds_; });
    return v;
}

void VirtioKeyboard::reset_state() { leds_ = 0; }

}  // namespace van::devices::virtio
