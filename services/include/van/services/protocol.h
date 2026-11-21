// SPDX-License-Identifier: GPL-2.0-or-later
//
// Wire formats of the pipe services, as pure functions (the services use
// them; unit tests check them on their own). After the previous
// VirtualAndroid project's qemud.c, misc_pipe.c, clipboard.c and gps.c.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "van/services/host.h"

namespace van::services::protocol {

// ---- qemud framing ----
//
// Every message of a framed qemud service is 4 lowercase hex digits of
// payload length and the payload (the guest's libqemud qemud_channel_send()
// and _recv()). The guest sends messages of 64 KiB and more with a binary
// header instead: the length big-endian with bit 31 set; it accepts only
// hex headers, so host messages are at most 0xffff bytes.

inline constexpr size_t kQemudMaxHostFrame = 0xffff;
inline constexpr size_t kQemudMaxGuestFrame = 1u << 20;

// "%04x" + payload. Payloads above kQemudMaxHostFrame return "".
std::string qemud_frame(std::string_view payload);

// Splits a guest byte stream into qemud frames.
class QemudFrameParser {
public:
    // Called per complete frame; the view stays valid during the call and
    // is followed by a NUL byte. Return false to stop (the rest of the
    // input is dropped).
    using FrameFn = std::function<bool(std::string_view)>;

    // Returns the number of corrupt headers (not hex, or a binary length
    // above kQemudMaxGuestFrame) skipped, as the Android emulator skips them.
    // Empty frames are ignored.
    unsigned feed(const uint8_t* data, size_t len, const FrameFn& on_frame);
    void reset();
    bool idle() const { return header_len_ == 0 && !in_payload_; }

private:
    uint8_t header_[4] = {};
    size_t header_len_ = 0;
    bool in_payload_ = false;
    size_t size_ = 0;
    std::string payload_;
};

// ---- little-endian length-prefixed messages ----
//
// QemuMiscPipe, clipboard and multidisplay: a 32-bit little-endian byte
// count, then that many bytes.

void put_le32(std::string& out, uint32_t v);
uint32_t get_le32(const uint8_t* p);
std::string le32_message(std::string_view payload);

class Le32MessageParser {
public:
    using MessageFn = std::function<void(std::string_view)>;
    // Messages above `max` bytes are consumed and dropped (counted).
    explicit Le32MessageParser(size_t max) : max_(max) {}
    void feed(const uint8_t* data, size_t len, const MessageFn& on_message);
    unsigned dropped() const { return dropped_; }

private:
    size_t max_;
    uint8_t header_[4] = {};
    size_t header_len_ = 0;
    bool in_payload_ = false;
    bool discarding_ = false;
    size_t size_ = 0;
    size_t have_ = 0;
    std::string payload_;
    unsigned dropped_ = 0;
};

// ---- multidisplay ----
//
// device/generic/goldfish MultiDisplayProvider (libemulator_multidisplay_jni):
// guest messages are le32(1 + n), command byte, n data bytes; host messages
// are le32(n), then n bytes whose first is the command.

inline constexpr uint8_t kDisplayAdd = 1;
inline constexpr uint8_t kDisplayDel = 2;
inline constexpr uint8_t kDisplayQuery = 3;
inline constexpr uint8_t kDisplayBind = 4;
inline constexpr uint8_t kDisplaySet = 0x10;

// ADD: id, width, height, dpi, flags as le32 each (21-byte body).
std::string display_add_message(uint32_t id, uint32_t width, uint32_t height, uint32_t dpi,
                                uint32_t flags);
// DEL: id (5-byte body).
std::string display_del_message(uint32_t id);
// A guest message: QUERY has no data, BIND has le32 id and color buffer.
std::string display_guest_message(uint8_t command, const std::vector<uint32_t>& data = {});

// ---- sensors ----

struct SensorDesc {
    const char* name;   // "set:<name>:<0|1>"
    const char* event;  // the report's prefix
    int values;         // numbers in a report
    int twin;           // the uncalibrated sensor that mirrors this one, or -1
};
const SensorDesc& sensor_desc(VanSensor sensor);
// -1 if unknown.
int sensor_from_name(std::string_view name);
// "<event>:<v0>[:<v1>...]:<measurement id>", values with %g, '.' as the
// decimal point whatever the locale.
std::string sensor_report(VanSensor sensor, const float* values, long measurement_id);

// ---- gps ----

// "$GPGGA,...*CS\r\n" and "$GPRMC,...*CS\r\n" for a fix at unix_ms (UTC),
// as the guest's GnssHwListener parses them. False for an invalid fix.
bool format_nmea(const VanLocation& location, int64_t unix_ms, std::string& gga,
                 std::string& rmc);
unsigned nmea_checksum(std::string_view sentence);  // XOR between '$' and '*'

// ---- camera ----

// "%08x" payload size, then "ok"/"ko" with a NUL (no data) or ':' and the
// data (camera-service query replies).
std::string camera_reply(bool ok, std::string_view data);
// The value of "<key>=" in a space-separated parameter list.
bool camera_param(std::string_view params, std::string_view key, std::string_view& value);

}  // namespace van::services::protocol
