// SPDX-License-Identifier: GPL-2.0-or-later
//
// The UWB HAL's host controller (van/devices/uwb/uci_controller.h): the
// three commands of the UWB stack's initialization on API 37 and the other
// core commands, byte for byte; any other command rejected with its own
// GID and OID; the framing (any split, a segmented command, data packets
// with a 16-bit length, the guest's responses and notifications ignored,
// a restart mid-packet).
#include <string>
#include <vector>

#include "check.h"
#include "van/devices/uwb/uci_controller.h"

using van::devices::uwb::UciController;

namespace {

std::string bytes(std::initializer_list<int> b)
{
    std::string s;
    for (int v : b) s += static_cast<char>(v);
    return s;
}

std::string hexs(const std::string& s)
{
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        o += d[c >> 4];
        o += d[c & 15];
        o += ' ';
    }
    return o;
}

#define CHECK_BYTES(a, b) CHECK_STR(hexs(a), hexs(b))

std::string feed(UciController& u, const std::string& in)
{
    std::string out;
    u.receive(reinterpret_cast<const uint8_t*>(in.data()), in.size(), out);
    return out;
}

// The stack's initialization: CORE_DEVICE_RESET, CORE_GET_DEVICE_INFO and
// the Android SET_COUNTRY_CODE "00"
const std::string kInit = bytes({0x20, 0x00, 0x00, 0x01, 0x00}) + bytes({0x20, 0x02, 0x00, 0x00}) +
                          bytes({0x2c, 0x01, 0x00, 0x02, 0x30, 0x30});
const std::string kInitReplies =
    bytes({0x40, 0x00, 0x00, 0x01, 0x00}) + bytes({0x60, 0x01, 0x00, 0x01, 0x01}) +
    bytes({0x40, 0x02, 0x00, 0x0a, 0x00, 0x02, 0x00, 0x01, 0x30, 0x01, 0x30, 0x01, 0x10, 0x00}) +
    bytes({0x4c, 0x01, 0x00, 0x01, 0x00});

}  // namespace

TEST(initialization_whole_and_in_every_split)
{
    UciController u;
    CHECK_BYTES(feed(u, kInit), kInitReplies);
    CHECK_EQ(u.commands(), uint64_t{3});
    CHECK_EQ(u.resets(), uint64_t{1});
    CHECK_EQ(u.rejected(), uint64_t{0});
    for (size_t piece = 1; piece <= 7; piece++) {
        UciController v;
        std::string out;
        for (size_t i = 0; i < kInit.size(); i += piece) out += feed(v, kInit.substr(i, piece));
        CHECK_BYTES(out, kInitReplies);
    }
    // the HAL opens the chip again: another reset, the same two packets
    CHECK_BYTES(feed(u, bytes({0x20, 0x00, 0x00, 0x01, 0x00})),
                bytes({0x40, 0x00, 0x00, 0x01, 0x00, 0x60, 0x01, 0x00, 0x01, 0x01}));
    CHECK_EQ(u.resets(), uint64_t{2});
}

TEST(other_core_commands_and_rejections)
{
    UciController u;
    // CORE_GET_CAPS_INFO, CORE_SET_CONFIG (one parameter), CORE_GET_CONFIG
    CHECK_BYTES(feed(u, bytes({0x20, 0x03, 0x00, 0x00})), bytes({0x40, 0x03, 0x00, 0x02, 0x00, 0x00}));
    CHECK_BYTES(feed(u, bytes({0x20, 0x04, 0x00, 0x04, 0x01, 0x01, 0x01, 0x01})),
                bytes({0x40, 0x04, 0x00, 0x02, 0x00, 0x00}));
    CHECK_BYTES(feed(u, bytes({0x20, 0x05, 0x00, 0x02, 0x01, 0x01})), bytes({0x40, 0x05, 0x00, 0x02, 0x00, 0x00}));
    // SESSION_INIT (GID 1, OID 0), an unknown core OID, a vendor group:
    // STATUS_REJECTED with the command's GID and OID
    CHECK_BYTES(feed(u, bytes({0x21, 0x00, 0x00, 0x05, 0x01, 0x00, 0x00, 0x00, 0x00})),
                bytes({0x41, 0x00, 0x00, 0x01, 0x01}));
    CHECK_BYTES(feed(u, bytes({0x20, 0x3f, 0x00, 0x00})), bytes({0x40, 0x3f, 0x00, 0x01, 0x01}));
    CHECK_BYTES(feed(u, bytes({0x2e, 0x02, 0x00, 0x00})), bytes({0x4e, 0x02, 0x00, 0x01, 0x01}));
    // byte 1's two RFU bits are not part of the OID
    CHECK_BYTES(feed(u, bytes({0x20, 0xc2, 0x00, 0x00})).substr(0, 4), bytes({0x40, 0x02, 0x00, 0x0a}));
    CHECK_EQ(u.rejected(), uint64_t{3});
    CHECK_EQ(u.commands(), uint64_t{7});
}

TEST(framing_data_segments_and_restarts)
{
    UciController u;
    // a data packet (MT 0) of 0x0123 bytes that look like commands: ignored
    std::string data = bytes({0x00, 0x00, 0x23, 0x01});
    for (int i = 0; i < 0x123; i += 5) data += kInit.substr(0, 5);
    data.resize(4 + 0x123, '\x20');
    CHECK_BYTES(feed(u, data + kInit.substr(5, 4)),
                bytes({0x40, 0x02, 0x00, 0x0a, 0x00, 0x02, 0x00, 0x01, 0x30, 0x01, 0x30, 0x01, 0x10, 0x00}));
    // a response and a notification from the guest: ignored
    CHECK_BYTES(feed(u, bytes({0x40, 0x00, 0x00, 0x01, 0x00, 0x60, 0x01, 0x00, 0x01, 0x01})), "");
    // a command in two segments (PBF 1, then 0): one response, after the last
    CHECK_BYTES(feed(u, bytes({0x30, 0x04, 0x00, 0x02, 0x01, 0x01})), "");
    CHECK_BYTES(feed(u, bytes({0x20, 0x04, 0x00, 0x02, 0x01, 0x01})), bytes({0x40, 0x04, 0x00, 0x02, 0x00, 0x00}));
    // a restart mid-packet: the rest of the old packet would be a new header
    CHECK_BYTES(feed(u, bytes({0x20, 0x00})), "");
    u.restart_framing();
    CHECK_BYTES(feed(u, kInit.substr(5, 4)).substr(0, 2), bytes({0x40, 0x02}));
    u.restart_framing();
    CHECK_BYTES(feed(u, bytes({0x20, 0x04, 0x00, 0x08, 0x01})), "");  // payload short by 7
    u.restart_framing();
    CHECK_BYTES(feed(u, bytes({0x20, 0x00, 0x00, 0x01, 0x00})).substr(0, 5), bytes({0x40, 0x00, 0x00, 0x01, 0x00}));
    // garbage: whatever its headers say is skipped, and the stream stays framed
    // (0xff: MT 7 packets of 4 + 255 bytes)
    const std::string garbage(253 * 259, '\xff');
    CHECK_BYTES(feed(u, garbage), "");
    CHECK_BYTES(feed(u, kInit), kInitReplies);
}
