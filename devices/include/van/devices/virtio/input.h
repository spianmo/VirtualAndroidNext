// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-input (virtio 1.x, section 5.8), the stock images' input path
// (virtio_input.ko; there is no goldfish_events driver on API 29+). The
// guest is Linux's drivers/virtio/virtio_input.c: it selects config items
// (ID_NAME, ID_SERIAL, ID_DEVIDS, PROP_BITS, EV_BITS per type, ABS_INFO per
// axis) to build the input_dev, fills the event queue with 8-byte buffers
// ({le16 type, le16 code, le32 value}) and sends LED/sound state on the
// status queue.
//
// Android matches devices to /vendor/usr/idc by name when no
// Vendor_<v>_Product_<p>.idc exists (the stock images have none for QEMU's
// vendor 0x0627):
//  - VirtioTouchscreen: "virtio_input_multi_touch_<N>" (N = 1 is the
//    default display, 2..11 the emulator's extra displays), INPUT_PROP_DIRECT,
//    BTN_TOUCH and the type-B multitouch axes ABS_MT_SLOT, ABS_MT_TRACKING_ID,
//    ABS_MT_POSITION_X/Y and ABS_MT_PRESSURE.
//  - VirtioKeyboard: "qwerty2" (qwerty2.idc -> keylayout qwerty2.kl), with
//    exactly the keys that layout maps. KEY_HOMEPAGE (172) is sent as
//    KEY_HOME (102), the only Home key the layout knows. It also has a
//    rumble force-feedback device (EV_FF FF_RUMBLE), Android's input-device
//    vibrator.
//
// Force feedback (our kernel's virtio_input, kernel/README.md): a device
// whose capabilities have EV_FF FF_RUMBLE plays the guest's rumble effects
// with its own timing. The driver sends a play as {EV_FF, FF_RUMBLE,
// strong << 16 | weak} and {EV_FF, <effect id>, <ms>} (ms > 0, or -1 until
// stopped) and a stop as {EV_FF, <effect id>, 0} on the status queue; the
// device reports each as an InputRumble.
//
// Events queue in a bounded FIFO until the driver has buffers; a frame that
// does not fit is dropped whole, and nothing is queued while the driver is
// not live. Linux's driver passes each used buffer's event to the input
// core (evdev's buffer) and then makes the buffer available again: an event
// is undelivered until then. Host calls take the transport lock
// (re-entrant).
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace input {
inline constexpr uint8_t kCfgUnset = 0x00;
inline constexpr uint8_t kCfgIdName = 0x01;
inline constexpr uint8_t kCfgIdSerial = 0x02;
inline constexpr uint8_t kCfgIdDevids = 0x03;
inline constexpr uint8_t kCfgPropBits = 0x10;
inline constexpr uint8_t kCfgEvBits = 0x11;
inline constexpr uint8_t kCfgAbsInfo = 0x12;

inline constexpr uint32_t kConfigSize = 136;  // select, subsel, size, reserved[5], u[128]
inline constexpr uint32_t kConfigPayload = 8;
inline constexpr unsigned kQueueEvent = 0;
inline constexpr unsigned kQueueStatus = 1;
inline constexpr uint32_t kEventSize = 8;

// include/uapi/linux/input-event-codes.h
inline constexpr uint16_t kEvSyn = 0x00;
inline constexpr uint16_t kEvKey = 0x01;
inline constexpr uint16_t kEvRel = 0x02;
inline constexpr uint16_t kEvAbs = 0x03;
inline constexpr uint16_t kEvMsc = 0x04;
inline constexpr uint16_t kEvSw = 0x05;
inline constexpr uint16_t kEvLed = 0x11;
inline constexpr uint16_t kEvSnd = 0x12;
inline constexpr uint16_t kEvRep = 0x14;
inline constexpr uint16_t kEvFf = 0x15;
inline constexpr uint16_t kFfRumble = 0x50;  // also the first code that is not an effect id
inline constexpr uint16_t kSynReport = 0;
inline constexpr uint16_t kBtnTouch = 0x14a;
inline constexpr uint16_t kAbsMtSlot = 0x2f;
inline constexpr uint16_t kAbsMtPositionX = 0x35;
inline constexpr uint16_t kAbsMtPositionY = 0x36;
inline constexpr uint16_t kAbsMtTrackingId = 0x39;
inline constexpr uint16_t kAbsMtPressure = 0x3a;
inline constexpr uint16_t kInputPropDirect = 0x01;
inline constexpr uint16_t kLedNumLock = 0x00;
inline constexpr uint16_t kLedCapsLock = 0x01;
inline constexpr uint16_t kLedScrollLock = 0x02;
inline constexpr uint16_t kKeyHome = 102;
inline constexpr uint16_t kKeyHomepage = 172;
inline constexpr uint16_t kBusVirtual = 0x06;
inline constexpr uint16_t kQemuVendor = 0x0627;  // QEMU's virtio-input vendor id
}  // namespace input

struct InputEvent {
    uint16_t type = 0;
    uint16_t code = 0;
    int32_t value = 0;
    bool operator==(const InputEvent&) const = default;
};

// A rumble effect the driver started (play) or stopped
struct InputRumble {
    bool play = false;
    uint16_t effect = 0;      // the driver's effect id
    int32_t duration_ms = 0;  // play: > 0, or -1 until stopped
    uint16_t strong = 0;      // play: the magnitudes, 0..0xffff
    uint16_t weak = 0;
    bool operator==(const InputRumble&) const = default;
};

struct InputAbsInfo {
    int32_t min = 0;
    int32_t max = 0;
    int32_t fuzz = 0;
    int32_t flat = 0;
    int32_t res = 0;
};

struct InputDeviceConfig {
    std::string name;
    std::string serial;
    uint16_t bustype = input::kBusVirtual;
    uint16_t vendor = input::kQemuVendor;
    uint16_t product = 0;
    uint16_t version = 1;
    std::vector<uint16_t> props;
    // EV type -> codes. A type with no codes is still advertised (size 1),
    // which is how EV_REP is reported.
    std::map<uint16_t, std::vector<uint16_t>> events;
    std::map<uint16_t, InputAbsInfo> abs;
    uint16_t queue_size = 64;
    size_t max_queued_events = 4096;
};

class VirtioInput : public VirtioDevice {
public:
    explicit VirtioInput(InputDeviceConfig config);

    uint32_t device_id() const override { return kDeviceIdInput; }
    uint64_t device_features() const override { return 0; }
    unsigned num_queues() const override { return 2; }  // eventq, statusq
    uint16_t queue_max_size(unsigned index) const override;
    uint32_t config_size() const override { return input::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    void write_config(uint32_t offset, const uint8_t* src, uint32_t len) override;
    void activate(VirtioTransport& transport) override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;
    void reset() override;
    void bind(VirtioHost* host) override { link_.bind(host); }

    const InputDeviceConfig& config() const { return config_; }
    // Queues one frame: the events, then SYN_REPORT unless the frame ends
    // with one. False (nothing queued) if the driver is not live, an event
    // is not in the device's capabilities, or the FIFO is full.
    bool send(std::span<const InputEvent> events);
    // Driver -> device events (LEDs, sounds), under the transport lock.
    void set_status_handler(std::function<void(const InputEvent&)> handler);
    // The rumbles the driver plays and stops, for a device with EV_FF
    // FF_RUMBLE, under the transport lock (on the thread that serves the
    // status queue's notification: the transport's executor, or the
    // notifying vCPU without one); after the status handler's call for
    // the event that completes one. A play's effect id event without the
    // magnitudes before it is a guest error, dropped.
    void set_rumble_handler(std::function<void(const InputRumble&)> handler);
    size_t queued_events() const;
    // Events not passed on by the driver yet: queued, or in used buffers it
    // has not made available again
    size_t undelivered_events() const;
    uint64_t dropped_frames() const;
    bool supports(uint16_t type, uint16_t code) const;

protected:
    bool locked(const std::function<void(VirtioTransport&)>& fn) const { return link_.run(fn); }
    // With the transport lock held.
    bool send_locked(VirtioTransport& t, std::span<const InputEvent> events);
    virtual void reset_state() {}
    virtual void on_status(const InputEvent& event) { (void)event; }

private:
    // The payload of the current selection; size() is the config "size".
    std::vector<uint8_t> selection() const;
    void flush_events(VirtioTransport& t);
    void drain_status(VirtioTransport& t);
    // A status event of force feedback (EV_FF), with the transport lock
    void rumble_status(const InputEvent& e);
    // Takes the buffers the driver made available again since the last call
    // off the used ones it holds
    void count_returns(VirtioTransport& t) const;

    InputDeviceConfig config_;
    VirtioHostLink link_;
    // Under the transport lock.
    uint8_t select_ = 0;
    uint8_t subsel_ = 0;
    std::deque<InputEvent> fifo_;
    uint64_t dropped_ = 0;
    // used buffers the driver holds, and its available index last seen
    mutable uint64_t in_driver_ = 0;
    mutable uint16_t seen_avail_ = 0;
    std::function<void(const InputEvent&)> status_handler_;
    std::function<void(const InputRumble&)> rumble_handler_;
    // a play's magnitudes, until its effect id event (strong << 16 | weak)
    bool rumble_pending_ = false;
    uint32_t rumble_magnitudes_ = 0;
};

struct TouchPoint {
    uint32_t slot = 0;
    bool down = false;
    int32_t x = 0;  // device units, 0 .. x_max
    int32_t y = 0;
    int32_t pressure = 0;  // 0: pressure_max (Android treats pressure 0 as hovering)
};

class VirtioTouchscreen final : public VirtioInput {
public:
    struct Options {
        unsigned index = 1;  // virtio_input_multi_touch_<index>, 1..11
        unsigned slots = 10;
        int32_t x_max = 0x7fff;  // QEMU's INPUT_EVENT_ABS_MAX; Android scales to the display
        int32_t y_max = 0x7fff;
        int32_t pressure_max = 0x400;
        std::string serial;
    };

    static InputDeviceConfig make_config(const Options& options);

    VirtioTouchscreen() : VirtioTouchscreen(Options{}) {}
    explicit VirtioTouchscreen(Options options);

    // One frame of slot changes: SLOT, TRACKING_ID (new contact or -1),
    // POSITION_X/Y and PRESSURE per point, BTN_TOUCH when the first finger
    // lands or the last lifts, SYN_REPORT. Points up that are already up and
    // slots beyond the device's are ignored. False if nothing was sent.
    bool touch(std::span<const TouchPoint> points);
    bool touch(const TouchPoint& point) { return touch(std::span<const TouchPoint>(&point, 1)); }
    // Lifts every finger (focus loss, display change).
    bool release_all();
    unsigned fingers_down() const;
    const Options& options() const { return options_; }

private:
    void reset_state() override;

    struct Slot {
        bool down = false;
        int32_t tracking_id = -1;
    };
    Options options_;
    // Under the transport lock.
    std::vector<Slot> slot_state_;
    int32_t next_tracking_id_ = 0;
};

class VirtioKeyboard final : public VirtioInput {
public:
    // The keycodes /vendor/usr/keylayout/qwerty2.kl maps (API 33-37).
    static const std::vector<uint16_t>& stock_keys();
    static InputDeviceConfig make_config(std::string name);

    explicit VirtioKeyboard(std::string name = "qwerty2");

    // EV_KEY down/up and SYN_REPORT. False for keys outside the set.
    bool key(uint16_t code, bool down);
    // The LEDs the driver last set (EV_LED bits).
    uint32_t leds() const;

private:
    void reset_state() override;
    void on_status(const InputEvent& event) override;
    uint32_t leds_ = 0;  // under the transport lock
};

}  // namespace van::devices::virtio
