// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/uwb/uci_controller.h"

#include <algorithm>
#include <initializer_list>

namespace van::devices::uwb {

namespace {

constexpr uint8_t kMtData = 0;
constexpr uint8_t kMtCommand = 1;
constexpr uint8_t kMtResponse = 2;
constexpr uint8_t kMtNotification = 3;

constexpr uint8_t kGidCore = 0x0;
constexpr uint8_t kGidAndroid = 0xc;
constexpr uint8_t kOidReset = 0x0;
constexpr uint8_t kOidDeviceStatus = 0x1;
constexpr uint8_t kOidGetDeviceInfo = 0x2;
constexpr uint8_t kOidGetCapsInfo = 0x3;
constexpr uint8_t kOidSetConfig = 0x4;
constexpr uint8_t kOidGetConfig = 0x5;
constexpr uint8_t kOidSetCountryCode = 0x1;
constexpr uint8_t kDeviceStateReady = 0x01;

void control(std::string& out, uint8_t mt, uint8_t gid, uint8_t oid, std::initializer_list<uint8_t> payload)
{
    out += static_cast<char>(mt << 5 | gid);
    out += static_cast<char>(oid);
    out += '\0';
    out += static_cast<char>(payload.size());
    for (uint8_t b : payload) out += static_cast<char>(b);
}

}  // namespace

void UciController::restart_framing()
{
    have_ = 0;
    payload_ = 0;
    in_packet_ = false;
}

void UciController::receive(const uint8_t* data, size_t len, std::string& out)
{
    size_t i = 0;
    while (i < len) {
        if (!in_packet_) {
            header_[have_++] = data[i++];
            if (have_ < sizeof(header_)) continue;
            const uint8_t mt = header_[0] >> 5;
            payload_ = mt == kMtData ? size_t{header_[2]} | size_t{header_[3]} << 8 : size_t{header_[3]};
            in_packet_ = true;
        }
        // the payload is not needed: no command this controller answers
        // depends on it
        const size_t n = std::min(payload_, len - i);
        i += n;
        payload_ -= n;
        if (payload_ > 0) break;
        const uint8_t mt = header_[0] >> 5;
        const bool last_segment = (header_[0] & 0x10) == 0;
        if (mt == kMtCommand && last_segment) command(header_[0] & 0x0f, header_[1] & 0x3f, out);
        restart_framing();
    }
}

void UciController::command(uint8_t gid, uint8_t oid, std::string& out)
{
    commands_++;
    if (gid == kGidCore) {
        switch (oid) {
        case kOidReset:
            resets_++;
            control(out, kMtResponse, gid, oid, {kStatusOk});
            control(out, kMtNotification, kGidCore, kOidDeviceStatus, {kDeviceStateReady});
            return;
        case kOidGetDeviceInfo:
            control(out, kMtResponse, gid, oid, {kStatusOk, 0x02, 0x00, 0x01, 0x30, 0x01, 0x30, 0x01, 0x10, 0x00});
            return;
        case kOidGetCapsInfo:
        case kOidSetConfig:
        case kOidGetConfig:
            control(out, kMtResponse, gid, oid, {kStatusOk, 0x00});
            return;
        default:
            break;
        }
    } else if (gid == kGidAndroid && oid == kOidSetCountryCode) {
        control(out, kMtResponse, gid, oid, {kStatusOk});
        return;
    }
    rejected_++;
    control(out, kMtResponse, gid, oid, {kStatusRejected});
}

}  // namespace van::devices::uwb
