// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host end of the stock images' UWB HAL from API 36 on
// (android.hardware.uwb, uwb-service on /dev/hvc2, the console port "uwb"):
// a UCI controller that answers the core commands of the UWB stack's
// initialization, so the stack finds a chip that comes up (the adapter
// stays off for want of a valid country code, as on the stock emulator)
// instead of a timeout. Its own code; the packet layout is the UCI one the
// HAL frames by (AOSP hardware/interfaces uwb/aidl/default uwb_chip.rs,
// read for the protocol only):
//
//  - A packet is a 4-byte header and its payload: byte 0 MT (3 bits) |
//    PBF (1) | GID (4), byte 1 OID (6 bits), byte 3 the payload length
//    (control packets, MT 1..7); a data packet (MT 0) has a 16-bit
//    little-endian length in bytes 2 and 3.
//  - Commands (MT 1) get a response (MT 2, the command's GID and OID);
//    a command in segments (PBF 1) gets it after its last segment. Data
//    packets, responses and notifications from the guest are read and
//    ignored.
//  - CORE_DEVICE_RESET (GID 0, OID 0): the response 40 00 00 01 00, the
//    bytes the HAL waits for before it reports the chip open, then
//    CORE_DEVICE_STATUS_NTF READY (60 01 00 01 01).
//  - CORE_GET_DEVICE_INFO (OID 2): the stock emulator's answer (status OK,
//    the UCI, MAC, PHY and test versions 0x0002, 0x3001, 0x3001, 0x1001 as
//    little-endian 16-bit fields, no vendor data).
//  - CORE_GET_CAPS_INFO, CORE_SET_CONFIG and CORE_GET_CONFIG (OIDs 3, 4,
//    5): status OK with no TLV / parameter entries.
//  - The Android vendor group's SET_COUNTRY_CODE (GID 0xC, OID 1): status OK.
//  - Every other command: STATUS_REJECTED (0x01), the status alone (no
//    sessions, no ranging).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace van::devices::uwb {

class UciController {
public:
    static constexpr uint8_t kStatusOk = 0x00;
    static constexpr uint8_t kStatusRejected = 0x01;

    // Guest bytes in any split: appends the responses (and notifications)
    // of every command they complete to out.
    void receive(const uint8_t* data, size_t len, std::string& out);
    // Forgets a partial packet (the guest's HAL started again); counts stay.
    void restart_framing();

    uint64_t commands() const { return commands_; }
    uint64_t resets() const { return resets_; }
    // Commands answered STATUS_REJECTED.
    uint64_t rejected() const { return rejected_; }

private:
    void command(uint8_t gid, uint8_t oid, std::string& out);

    uint8_t header_[4] = {};
    size_t have_ = 0;     // header bytes so far
    size_t payload_ = 0;  // payload bytes still to read (and drop)
    bool in_packet_ = false;
    uint64_t commands_ = 0;
    uint64_t resets_ = 0;
    uint64_t rejected_ = 0;
};

}  // namespace van::devices::uwb
