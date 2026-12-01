// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host peripherals of the in-process guest (van/vm.h, van_vm_host;
// runtime/README.md, Host bridges), as pure functions and a buffer: the
// host's struct checked and copied by its size, a battery for the board,
// the checks of a push, a camera's latest frame (the host writes it,
// the guest's camera reads it) and the guest's vibrator as the host's
// calls. Used by libvan_vm and by the Android
// extension; no platform code, so it is tested on every host.
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "van/devices/bluetooth/le.h"
#include "van/devices/goldfish/battery.h"
#include "van/devices/virtio/input.h"
#include "van/vm.h"

namespace van::runtime::vm {

// The least size a caller of each version may pass (index: the version):
// each version's struct ends before the field the next one adds (version
// 1's before vibrate, version 2's before fingerprint_request,
// kHostKeyboardVersion - 1's before keyboard, version 4's before
// bluetooth, version 5's before cellular, kHostCallsVersion - 1's before
// outgoing_calls, kHostNotificationsVersion - 1's before notifications,
// version 8's before native_certificate), the last one's is this runtime's
inline constexpr uint64_t kHostSizeV1 = offsetof(van_vm_host, vibrate);
inline constexpr uint64_t kHostSizeV2 = offsetof(van_vm_host, fingerprint_request);
inline constexpr uint64_t kHostSizeV3 = offsetof(van_vm_host, keyboard);
inline constexpr uint64_t kHostSizeV4 = offsetof(van_vm_host, bluetooth);
inline constexpr uint64_t kHostSizeV5 = offsetof(van_vm_host, cellular);
inline constexpr uint64_t kHostSizeV6 = offsetof(van_vm_host, outgoing_calls);
inline constexpr uint64_t kHostSizeV7 = offsetof(van_vm_host, notifications);
inline constexpr uint64_t kHostSizeV8 = offsetof(van_vm_host, native_certificate);
inline constexpr uint64_t kHostSizeV9 = sizeof(van_vm_host);
inline constexpr uint64_t kHostSizes[] = {0,           kHostSizeV1, kHostSizeV2, kHostSizeV3, kHostSizeV4,
                                          kHostSizeV5, kHostSizeV6, kHostSizeV7, kHostSizeV8, kHostSizeV9};
static_assert(std::size(kHostSizes) == VAN_VM_HOST_VERSION + 1, "a size for every version");
// The version whose struct adds keyboard (van/vm.h), which is its first
// field: a caller of the version before reads as VAN_VM_KEYBOARD_DEFAULT
inline constexpr uint32_t kHostKeyboardVersion = 4;
static_assert(kHostSizes[kHostKeyboardVersion - 1] == offsetof(van_vm_host, keyboard));
// The version whose struct adds bluetooth: a caller of the version before
// reads as 0 (no Bluetooth LE, the controller without a radio)
inline constexpr uint32_t kHostBluetoothVersion = 5;
static_assert(kHostSizes[kHostBluetoothVersion - 1] == offsetof(van_vm_host, bluetooth));
// The version whose struct adds cellular: a caller of an earlier one
// reads as 0 (no virtual SIM)
inline constexpr uint32_t kHostCellularVersion = 6;
static_assert(kHostSizes[kHostCellularVersion - 1] == offsetof(van_vm_host, cellular));
// The version whose struct adds outgoing_calls and call_handoff: a caller
// of an earlier one has simulated outgoing calls and no hand-off (an
// emergency call fails at once)
inline constexpr uint32_t kHostCallsVersion = 7;
static_assert(kHostSizes[kHostCallsVersion - 1] == offsetof(van_vm_host, outgoing_calls));
// The version that adds notifications and notification: a caller of an
// earlier one reads as VAN_VM_NOTIFICATIONS_DEFAULT without a callback
inline constexpr uint32_t kHostNotificationsVersion = 8;
static_assert(kHostSizes[kHostNotificationsVersion - 1] == offsetof(van_vm_host, notifications));
// The version that adds native code's identity (native_certificate,
// native_sign): a caller of an earlier one has none (packs signed ad hoc)
inline constexpr uint32_t kHostNativeVersion = 9;
static_assert(kHostSizes[kHostNativeVersion - 1] == offsetof(van_vm_host, native_certificate));
inline constexpr uint64_t kBtAdvertisementSizeV1 = sizeof(van_vm_bt_advertisement);
// A GATT database's attributes, at most (each takes a handle at least)
inline constexpr uint32_t kMaxBtAttributes = 0xffff;
inline constexpr uint64_t kBatterySizeV1 = sizeof(van_vm_battery);
// Values of one sensor event at most (rgbc light's four)
inline constexpr uint32_t kMaxSensorValues = 4;
// The sensors a host may feed: the guest's sensor HAL (API 37, the stock
// emulator's goldfish multihal) has none for rgbc light (15: an empty
// entry in its list, which a mask bit would make a sensor of type 0),
// heading (18) or off-body detect (19)
inline constexpr uint64_t kHostSensors =
    ((uint64_t{1} << VAN_VM_SENSOR_COUNT) - 1) &
    ~(uint64_t{1} << VAN_VM_SENSOR_RGBC_LIGHT | uint64_t{1} << VAN_VM_SENSOR_HEADING |
      uint64_t{1} << VAN_VM_SENSOR_LOW_LATENCY_OFFBODY_DETECT);

// host as this runtime's van_vm_host: its first size bytes, the rest 0
// (the fields of a later version than the caller's), the bytes past this
// runtime's struct not read. False with the reason for a version other
// than 1..VAN_VM_HOST_VERSION, a size below its version's, a sensor bit
// past the last sensor or of a sensor the guest's HAL lacks
// (kHostSensors), more than VAN_VM_MAX_CAMERAS cameras, a listed camera
// with a facing other than 0 or 1, an orientation other than 0, 90, 180
// or 270, no size, or a size that is odd, 0 or above VAN_VM_CAMERA_MAX_DIM
// on a side, audio bits past the microphone's, a network or cellular
// other than 0 or 1, outgoing_calls other than VAN_VM_OUTGOING_SIMULATED
// or _HOST (_HOST without call_handoff), a keyboard other than
// VAN_VM_KEYBOARD_DEFAULT, _HOST or _GUEST, a bluetooth other than 0 or 1
// (1 without all three of its callbacks), or notifications other than
// VAN_VM_NOTIFICATIONS_DEFAULT, _OFF or _ON (_ON without notification).
bool copy_host(const van_vm_host& host, van_vm_host* out, std::string* why);

// The host's Bluetooth LE pushes as the controller's (devices/bluetooth/
// le.h), copied: false (nothing written) for a size below version 1's, a
// peripheral id of 0, an RSSI or TX power outside -128..127, a name, UUID
// list, manufacturer or service data with a length but no bytes, or a UUID
// of a size other than 2, 4 or 16 (the name's bytes are taken as they are,
// at most 248)
bool to_advertisement(const van_vm_bt_advertisement& in, devices::bluetooth::Advertisement* out);
// false for more than kMaxBtAttributes, attributes but no array, a kind past
// VAN_VM_BT_DESCRIPTOR or a UUID of another size (not for an include); the
// database's order and ids are the controller's to check
bool to_database(const van_vm_bt_attribute* attributes, uint32_t count,
                 std::vector<devices::bluetooth::GattAttribute>* out);
// A reason as the controller's; false for another value
bool to_reason(int32_t reason, devices::bluetooth::LeReason* out);

// The host sensor that serves the guest's sensor id: the id itself when
// host_sensors (van_vm_host.sensors) has it, else, for an uncalibrated
// twin (9, 10, 17), its calibrated sensor (2, 1, 0) when the host feeds
// that one (whose events also set the twin); -1 for none
int32_t host_sensor_for(uint64_t host_sensors, int32_t id);
// A camera's size the host listed (up to the first 0x0)
bool camera_size_listed(const van_vm_camera& camera, uint32_t width, uint32_t height);

// battery as this runtime's van_vm_battery (its first size bytes, the rest
// 0); false below version 1's size
bool copy_battery(const van_vm_battery& battery, van_vm_battery* out);
// What the board's goldfish_battery reports for it: a percent below 0 is
// unknown (on external power, full), above 100 is 100; charging means on
// external power
devices::goldfish::BatteryState battery_state(const van_vm_battery& battery);

// A fix the guest's NMEA carries: finite, latitude -90..90, longitude
// -180..180
bool valid_location(const van_vm_location& fix);
// A sensor id below VAN_VM_SENSOR_COUNT, 1..kMaxSensorValues finite values
bool valid_sensor_event(int32_t sensor, const float* values, uint32_t count);

// A camera's latest frame (NV21, width x height of the guest's start).
// Any thread; each call holds the lock for at most one copy of a frame.
class LatestFrame {
public:
    struct Counts {
        uint64_t pushed = 0;   // frames the host wrote
        uint64_t dropped = 0;  // frames refused: not started, another size
        uint64_t read = 0;     // frames the guest read
        uint64_t fresh = 0;    // ... of them a frame it had not read before
    };

    // The guest started the camera at width x height (even, nonzero): the
    // host's frames of that size are taken from now on, none read yet;
    // the counts start again
    void start(uint32_t width, uint32_t height);
    // ... stopped: frames are dropped, the buffer freed
    void stop();
    bool started() const;
    // A host frame: copied when the camera is started at its size and len
    // holds it; false (dropped) otherwise
    bool push(const uint8_t* nv21, size_t len, uint32_t width, uint32_t height, int64_t timestamp_ns);
    // The latest frame into nv21, which holds len bytes, the started size's
    // frame; false (nothing written) before the first frame or for another len
    bool read(uint8_t* nv21, size_t len, int64_t* timestamp_ns);
    Counts counts() const;

private:
    mutable std::mutex mu_;
    bool started_ = false;
    bool have_ = false;
    bool unread_ = false;  // the frame came after the last read
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    int64_t timestamp_ns_ = 0;
    std::vector<uint8_t> nv21_;
    Counts counts_;
};

// The bytes of a width x height NV21 frame
inline size_t nv21_size(uint32_t width, uint32_t height) { return size_t{width} * height * 3 / 2; }

// The guest's vibrator (the keyboard's rumble, devices' InputRumble) as
// the host's van_vm_host.vibrate() calls. Not thread-safe: the caller
// serialises it.
class Vibrator {
public:
    struct Call {
        uint32_t duration_ms = 0;  // UINT32_MAX: until the next call
        uint32_t amplitude = 0;    // 1..255; 0 with duration 0: stop
    };

    // A rumble the guest played or stopped, at now_ms (a monotonic clock):
    // the call for the host, or none. A play: its duration (-1: until the
    // next call) at the larger magnitude's high byte, at least 1
    // (Android's 0..255 amplitude, which EventHub sends as a << 8, comes
    // back exactly), replacing any; a
    // play with both magnitudes 0 is a stop. A stop: only of the effect
    // that plays, before its end. While held, a play of one of the ring's
    // shapes is none (counted in held_plays()) and nothing plays; a play of
    // another shape plays and ends the hold (counted in replaced()).
    std::optional<Call> rumble(const devices::virtio::InputRumble& r, uint64_t now_ms);
    // A call's ring started (Telecom's start of its vibration, as read,
    // later than its first play): a hold ends, and the plays from
    // kRingLeadMs before now_ms on are the ring's at the next hold
    static constexpr uint64_t kRingLeadMs = 2000;
    void ring(uint64_t now_ms);
    // The guest's ring vibration ended (Telecom stopped it), which
    // Android's input stack never passes on to the input device's
    // vibrator (runtime/README.md, Host bridges: the ring's end). The
    // ring's shapes: the durations and amplitudes of the plays, of the
    // last kRecent, that started since kRingLeadMs before the ring's start
    // (ring()), or without one in the kRingShapesMs before now_ms, but the
    // latest of them (it may have started after Telecom's stop, as read);
    // the latest's alone where it is the only one (Telecom's ring: a play
    // every 2 s, each 1000 ms at 255). The latest of another shape is a
    // vibration that replaced the ring's loop in the guest already: no
    // hold (counted in replaced()), what plays plays on, none. Otherwise
    // held: the stop for a vibration not yet at its end, or none; from
    // now until release() a play of one of the ring's shapes is the loop,
    // which the guest still steps, and none; a play of any other shape is
    // a vibration that replaced the loop in the guest. No play: every play
    // is none. A hold while held changes nothing.
    static constexpr uint64_t kRingShapesMs = 6000;
    std::optional<Call> hold(uint64_t now_ms);
    // The guest's input-device vibrator took the vibration that replaced
    // the ring's: plays reach the host again
    void release() { held_ = false; }
    bool held() const { return held_; }
    // The plays dropped while held, since the start
    uint64_t held_plays() const { return held_plays_; }
    // The holds a play of another shape ended or made none, since the
    // start
    uint64_t replaced() const { return replaced_; }
    // The run ends: the stop for a vibration not yet at its end, or none;
    // nothing plays after it
    std::optional<Call> off(uint64_t now_ms);

private:
    static constexpr size_t kRecent = 16;
    // a play as the host got it, at its start
    struct Play {
        uint64_t at_ms = 0;
        Call call;
    };
    // one of the hold's ring shapes
    bool ring_shape(const Call& c) const;
    bool on_ = false;
    uint16_t effect_ = 0;
    uint64_t until_ms_ = 0;  // UINT64_MAX: until stopped
    bool held_ = false;
    uint64_t held_plays_ = 0;
    uint64_t replaced_ = 0;
    // the ring's start (ring()), until the next hold
    bool ringing_ = false;
    uint64_t ring_ms_ = 0;
    // the last kRecent plays (recent_[i % kRecent] the i-th), and the
    // hold's ring shapes
    Play recent_[kRecent];
    uint64_t plays_ = 0;
    Call shapes_[kRecent];
    size_t n_shapes_ = 0;
};

}  // namespace van::runtime::vm
