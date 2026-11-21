// SPDX-License-Identifier: GPL-2.0-or-later
//
// Wire formats of the pipe services, from the previous VirtualAndroid
// project's qemud.c (framing), misc_pipe.c and clipboard.c (le32 messages),
// sensors.c (reports) and gps.c (NMEA).
#include "van/services/protocol.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace van::services::protocol {

// ---- qemud framing ----

std::string qemud_frame(std::string_view payload)
{
    if (payload.size() > kQemudMaxHostFrame) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(4 + payload.size());
    const size_t n = payload.size();
    out.push_back(kHex[(n >> 12) & 0xf]);
    out.push_back(kHex[(n >> 8) & 0xf]);
    out.push_back(kHex[(n >> 4) & 0xf]);
    out.push_back(kHex[n & 0xf]);
    out.append(payload);
    return out;
}

namespace {

int hex_value(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The frame length, or -1 for a corrupt header.
long frame_length(const uint8_t h[4])
{
    if (h[0] & 0x80) {
        const uint32_t v = ((uint32_t{h[0]} << 24) | (uint32_t{h[1]} << 16) | (uint32_t{h[2]} << 8) | h[3]) &
                           0x7fffffffu;
        return v > kQemudMaxGuestFrame ? -1 : static_cast<long>(v);
    }
    long v = 0;
    for (int i = 0; i < 4; i++) {
        const int d = hex_value(h[i]);
        if (d < 0) return -1;
        v = (v << 4) | d;
    }
    return v;
}

}  // namespace

unsigned QemudFrameParser::feed(const uint8_t* data, size_t len, const FrameFn& on_frame)
{
    unsigned corrupt = 0;
    while (len > 0) {
        if (!in_payload_) {
            const size_t n = std::min(len, 4 - header_len_);
            std::memcpy(header_ + header_len_, data, n);
            header_len_ += n;
            data += n;
            len -= n;
            if (header_len_ < 4) break;
            header_len_ = 0;
            const long size = frame_length(header_);
            if (size < 0) {
                corrupt++;
                continue;
            }
            if (size == 0) continue;
            size_ = static_cast<size_t>(size);
            payload_.clear();
            payload_.reserve(size_);
            in_payload_ = true;
        }
        const size_t n = std::min(len, size_ - payload_.size());
        payload_.append(reinterpret_cast<const char*>(data), n);
        data += n;
        len -= n;
        if (payload_.size() == size_) {
            in_payload_ = false;
            std::string frame = std::move(payload_);
            payload_.clear();
            if (!on_frame(std::string_view(frame))) break;
        }
    }
    return corrupt;
}

void QemudFrameParser::reset()
{
    header_len_ = 0;
    in_payload_ = false;
    size_ = 0;
    payload_.clear();
}

// ---- le32 messages ----

void put_le32(std::string& out, uint32_t v)
{
    for (int i = 0; i < 4; i++) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint32_t get_le32(const uint8_t* p)
{
    return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
}

std::string le32_message(std::string_view payload)
{
    std::string out;
    out.reserve(4 + payload.size());
    put_le32(out, static_cast<uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

void Le32MessageParser::feed(const uint8_t* data, size_t len, const MessageFn& on_message)
{
    // An empty message completes in the iteration that read its header.
    while (len > 0) {
        if (!in_payload_) {
            const size_t n = std::min(len, 4 - header_len_);
            std::memcpy(header_ + header_len_, data, n);
            header_len_ += n;
            data += n;
            len -= n;
            if (header_len_ < 4) break;
            header_len_ = 0;
            size_ = get_le32(header_);
            have_ = 0;
            discarding_ = size_ > max_;
            if (discarding_) dropped_++;
            payload_.clear();
            if (!discarding_) payload_.reserve(size_);
            in_payload_ = true;
        }
        const size_t n = std::min(len, size_ - have_);
        if (!discarding_) payload_.append(reinterpret_cast<const char*>(data), n);
        have_ += n;
        data += n;
        len -= n;
        if (have_ == size_) {
            in_payload_ = false;
            if (!discarding_) {
                std::string message = std::move(payload_);
                payload_.clear();
                on_message(std::string_view(message));
            }
        }
    }
}

// ---- multidisplay ----

std::string display_add_message(uint32_t id, uint32_t width, uint32_t height, uint32_t dpi,
                                uint32_t flags)
{
    std::string body(1, static_cast<char>(kDisplayAdd));
    for (uint32_t v : {id, width, height, dpi, flags}) put_le32(body, v);
    return le32_message(body);
}

std::string display_del_message(uint32_t id)
{
    std::string body(1, static_cast<char>(kDisplayDel));
    put_le32(body, id);
    return le32_message(body);
}

std::string display_guest_message(uint8_t command, const std::vector<uint32_t>& data)
{
    std::string body(1, static_cast<char>(command));
    for (uint32_t v : data) put_le32(body, v);
    return le32_message(body);
}

// ---- sensors ----

namespace {

// kQemuSensorName[] of the guest's sensor_list.cpp; report prefixes as its
// parseQemuSensorEventLocked() expects them.
constexpr SensorDesc kSensors[VAN_SENSOR_COUNT] = {
    {"acceleration", "acceleration", 3, VAN_SENSOR_ACCELERATION_UNCALIBRATED},
    {"gyroscope", "gyroscope", 3, VAN_SENSOR_GYROSCOPE_UNCALIBRATED},
    {"magnetic-field", "magnetic", 3, VAN_SENSOR_MAGNETIC_FIELD_UNCALIBRATED},
    {"orientation", "orientation", 3, -1},
    {"temperature", "temperature", 1, -1},
    {"proximity", "proximity", 1, -1},
    {"light", "light", 1, -1},
    {"pressure", "pressure", 1, -1},
    {"humidity", "humidity", 1, -1},
    {"magnetic-field-uncalibrated", "magnetic-uncalibrated", 3, -1},
    {"gyroscope-uncalibrated", "gyroscope-uncalibrated", 3, -1},
    {"hinge-angle0", "hinge-angle0", 1, -1},
    {"hinge-angle1", "hinge-angle1", 1, -1},
    {"hinge-angle2", "hinge-angle2", 1, -1},
    {"heart-rate", "heart-rate", 1, -1},
    {"rgbc-light", "rgbc-light", 4, -1},
    {"wrist-tilt", "wrist-tilt", 1, -1},
    {"acceleration-uncalibrated", "acceleration-uncalibrated", 3, -1},
    {"heading", "heading", 1, -1},
    {"low-latency-off-body-detect", "low-latency-off-body-detect", 1, -1},
};

}  // namespace

const SensorDesc& sensor_desc(VanSensor sensor)
{
    const int i = static_cast<int>(sensor);
    return kSensors[i >= 0 && i < VAN_SENSOR_COUNT ? i : 0];
}

int sensor_from_name(std::string_view name)
{
    for (int i = 0; i < VAN_SENSOR_COUNT; i++) {
        if (name == kSensors[i].name) return i;
    }
    return -1;
}

std::string sensor_report(VanSensor sensor, const float* values, long measurement_id)
{
    const SensorDesc& d = sensor_desc(sensor);
    std::string out = d.event;
    char buf[48];
    for (int i = 0; i < d.values; i++) {
        std::snprintf(buf, sizeof(buf), ":%g", static_cast<double>(values[i]));
        out += buf;
    }
    std::snprintf(buf, sizeof(buf), ":%ld", measurement_id);
    out += buf;
    for (char& c : out) {
        if (c == ',') c = '.';  // a locale with a decimal comma
    }
    return out;
}

// ---- gps ----

unsigned nmea_checksum(std::string_view sentence)
{
    unsigned x = 0;
    size_t i = (!sentence.empty() && sentence[0] == '$') ? 1 : 0;
    for (; i < sentence.size() && sentence[i] != '*'; i++) x ^= static_cast<unsigned char>(sentence[i]);
    return x & 0xff;
}

namespace {

// Degrees -> "DDMM.MMMM" (2 degree digits for latitude, 3 for longitude).
std::string format_dmm(double deg, int degree_digits)
{
    const long long t = std::llround(std::fabs(deg) * 60.0 * 10000.0);  // 1e-4 minutes
    const long long d = t / 600000;
    const long long rem = t % 600000;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%0*lld%02lld.%04lld", degree_digits, d, rem / 10000, rem % 10000);
    return buf;
}

std::string finish_sentence(const std::string& s)
{
    char cs[8];
    std::snprintf(cs, sizeof(cs), "*%02X\r\n", nmea_checksum(s));
    return s + cs;
}

}  // namespace

bool format_nmea(const VanLocation& loc, int64_t unix_ms, std::string& gga, std::string& rmc)
{
    if (!std::isfinite(loc.latitude_deg) || !std::isfinite(loc.longitude_deg) ||
        std::fabs(loc.latitude_deg) > 90.0 || std::fabs(loc.longitude_deg) > 180.0) {
        return false;
    }
    const std::time_t secs = static_cast<std::time_t>(unix_ms / 1000);
    std::tm tm{};
    gmtime_r(&secs, &tm);

    const std::string lat = format_dmm(loc.latitude_deg, 2);
    const std::string lon = format_dmm(loc.longitude_deg, 3);
    const char ns = loc.latitude_deg < 0 ? 'S' : 'N';
    const char ew = loc.longitude_deg < 0 ? 'W' : 'E';
    const double alt = std::isfinite(loc.altitude_m) ? loc.altitude_m : 0.0;
    const double knots = (std::isfinite(loc.speed_mps) && loc.speed_mps > 0) ? loc.speed_mps / 0.514444 : 0.0;
    const double course =
        (std::isfinite(loc.bearing_deg) && loc.bearing_deg >= 0) ? std::fmod(loc.bearing_deg, 360.0) : 0.0;
    const double hdop = (std::isfinite(loc.horizontal_accuracy_m) && loc.horizontal_accuracy_m > 0)
                            ? loc.horizontal_accuracy_m / 5.0
                            : 1.0;

    // %.1f with '.' whatever the locale.
    auto num = [](double v) {
        char b[48];
        std::snprintf(b, sizeof(b), "%.1f", v);
        for (char* p = b; *p; p++) {
            if (*p == ',') *p = '.';
        }
        return std::string(b);
    };
    char hms[40];
    std::snprintf(hms, sizeof(hms), "%02d%02d%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    char dmy[40];
    std::snprintf(dmy, sizeof(dmy), "%02d%02d%02d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year % 100);

    gga = finish_sentence("$GPGGA," + std::string(hms) + "," + lat + "," + ns + "," + lon + "," + ew +
                          ",1,08," + num(hdop) + "," + num(alt) + ",M,0.0,M,,");
    rmc = finish_sentence("$GPRMC," + std::string(hms) + ",A," + lat + "," + ns + "," + lon + "," + ew + "," +
                          num(knots) + "," + num(course) + "," + dmy + ",0.0,E");
    return true;
}

// ---- camera ----

std::string camera_reply(bool ok, std::string_view data)
{
    char size[16];
    const size_t payload = 3 + data.size();
    std::snprintf(size, sizeof(size), "%08x", static_cast<unsigned>(payload));
    std::string out(size, 8);
    if (data.empty()) {
        out.append(ok ? "ok" : "ko", 2);
        out.push_back('\0');
    } else {
        out.append(ok ? "ok:" : "ko:", 3);
        out.append(data);
    }
    return out;
}

bool camera_param(std::string_view params, std::string_view key, std::string_view& value)
{
    size_t pos = 0;
    while (pos < params.size()) {
        while (pos < params.size() && params[pos] == ' ') pos++;
        const size_t end = std::min(params.find(' ', pos), params.size());
        const std::string_view token = params.substr(pos, end - pos);
        if (token.size() > key.size() && token.substr(0, key.size()) == key && token[key.size()] == '=') {
            value = token.substr(key.size() + 1);
            return true;
        }
        pos = end;
    }
    return false;
}

}  // namespace van::services::protocol
