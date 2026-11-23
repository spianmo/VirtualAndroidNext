// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host peripherals of the in-process guest (van/vm.h, van_vm_host;
// runtime/README.md, Host bridges), as pure functions and a buffer: the
// host's struct checked and copied by its size, a battery for the board,
// the checks of a push, and a camera's latest frame (the host writes it,
// the guest's camera reads it). Used by libvan_vm and by the Android
// extension; no platform code, so it is tested on every host.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "van/devices/goldfish/battery.h"
#include "van/vm.h"

namespace van::runtime::vm {

// The least size a caller may pass: version 1's structs
inline constexpr uint64_t kHostSizeV1 = sizeof(van_vm_host);
inline constexpr uint64_t kBatterySizeV1 = sizeof(van_vm_battery);
// Values of one sensor event at most (rgbc light's four)
inline constexpr uint32_t kMaxSensorValues = 4;

// host as this runtime's van_vm_host: its first size bytes, the rest 0
// (fields of a later version than the caller's). False with the reason
// for another version, a size below version 1's, a sensor bit past the
// last sensor, more than VAN_VM_MAX_CAMERAS cameras, a listed camera with
// a facing other than 0 or 1, an orientation other than 0, 90, 180 or 270,
// no size, or a size that is odd, 0 or above VAN_VM_CAMERA_MAX_DIM on a
// side, audio bits past the microphone's or a network other than 0 or 1.
bool copy_host(const van_vm_host& host, van_vm_host* out, std::string* why);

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
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    int64_t timestamp_ns_ = 0;
    std::vector<uint8_t> nv21_;
    Counts counts_;
};

// The bytes of a width x height NV21 frame
inline size_t nv21_size(uint32_t width, uint32_t height) { return size_t{width} * height * 3 / 2; }

}  // namespace van::runtime::vm
