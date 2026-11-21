// SPDX-License-Identifier: GPL-2.0-or-later
//
// The wire formats on their own: qemud framing, le32 messages, multidisplay
// messages, sensor reports (strings of the stock emulator's R1 oracle trace),
// NMEA as the guest's GNSS HAL parses it, camera replies.
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "van/services/protocol.h"

using namespace van::services::protocol;

namespace {

std::vector<std::string> parse_all(QemudFrameParser& p, std::string_view bytes, unsigned* corrupt = nullptr)
{
    std::vector<std::string> out;
    const unsigned c = p.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), [&](std::string_view f) {
        CHECK_EQ(static_cast<int>(f.data()[f.size()]), 0);  // NUL after the frame
        out.emplace_back(f);
        return true;
    });
    if (corrupt) *corrupt = c;
    return out;
}

}  // namespace

TEST(qemud_frame_header_is_four_lowercase_hex_digits)
{
    CHECK_STR(qemud_frame("list"), "0004list");
    CHECK_STR(qemud_frame("list-sensors"), "000clist-sensors");
    CHECK_STR(qemud_frame(std::string(0x1a2f, 'x')).substr(0, 4), "1a2f");
    CHECK_STR(qemud_frame(std::string_view("", 1)), std::string("0001\0", 5));
    CHECK(qemud_frame(std::string(0x10000, 'x')).empty());  // the guest reads hex headers only
}

TEST(qemud_parser_byte_by_byte_and_in_one_go)
{
    const std::string stream = "0004list000bset:light:10003abc";
    QemudFrameParser p;
    std::vector<std::string> got;
    for (char c : stream) {
        for (auto& f : parse_all(p, std::string_view(&c, 1))) got.push_back(f);
    }
    REQUIRE(got.size() == 3);
    CHECK_STR(got[0], "list");
    CHECK_STR(got[1], "set:light:1");
    CHECK_STR(got[2], "abc");
    CHECK(p.idle());
    got = parse_all(p, stream);
    CHECK_EQ(got.size(), 3u);
}

TEST(qemud_parser_binary_header_of_large_guest_messages)
{
    // qemud_channel_send() of 64 KiB or more: big-endian length, bit 31 set.
    std::string big(0x10002, 'z');
    std::string stream = {static_cast<char>(0x80), 0x01, 0x00, 0x02};
    stream += big + "0002hi";
    QemudFrameParser p;
    const auto got = parse_all(p, stream);
    REQUIRE(got.size() == 2);
    CHECK_EQ(got[0].size(), big.size());
    CHECK_STR(got[1], "hi");
}

TEST(qemud_parser_skips_corrupt_and_oversized_headers)
{
    QemudFrameParser p;
    unsigned corrupt = 0;
    auto got = parse_all(p, "zz!!0002ok", &corrupt);
    CHECK_EQ(corrupt, 1u);
    REQUIRE(got.size() == 1);
    CHECK_STR(got[0], "ok");
    const std::string oversized = {static_cast<char>(0xff), static_cast<char>(0xff), static_cast<char>(0xff),
                                   static_cast<char>(0xff)};
    got = parse_all(p, oversized + "0001x", &corrupt);
    CHECK_EQ(corrupt, 1u);
    CHECK_EQ(got.size(), 1u);
    // Empty frames are ignored.
    got = parse_all(p, "00000003abc", &corrupt);
    REQUIRE(got.size() == 1);
    CHECK_STR(got[0], "abc");
}

TEST(qemud_parser_stops_when_asked)
{
    QemudFrameParser p;
    int n = 0;
    const std::string s = "0001a0001b";
    p.feed(reinterpret_cast<const uint8_t*>(s.data()), s.size(), [&](std::string_view) {
        n++;
        return false;
    });
    CHECK_EQ(n, 1);
}

TEST(le32_messages_split_empty_and_oversized)
{
    std::string stream = le32_message(std::string("heartbeat\0", 10)) + le32_message("") + le32_message("abc");
    Le32MessageParser p(16);
    std::vector<std::string> got;
    for (char c : stream) {
        p.feed(reinterpret_cast<const uint8_t*>(&c), 1, [&](std::string_view m) { got.emplace_back(m); });
    }
    REQUIRE(got.size() == 3);
    CHECK_STR(got[0], std::string("heartbeat\0", 10));
    CHECK_STR(got[1], "");
    CHECK_STR(got[2], "abc");
    // A message above the bound is consumed and dropped; the next one parses.
    stream = le32_message(std::string(17, 'x')) + le32_message("ok");
    got.clear();
    p.feed(reinterpret_cast<const uint8_t*>(stream.data()), stream.size(), [&](std::string_view m) { got.emplace_back(m); });
    CHECK_EQ(p.dropped(), 1u);
    REQUIRE(got.size() == 1);
    CHECK_STR(got[0], "ok");
    CHECK_STR(le32_message("OK"), std::string("\x02\x00\x00\x00OK", 6));
}

TEST(multidisplay_messages)
{
    // The stock reply to QUERY: "add id 0 width 1080 height 2340 dpi 440 flag 0".
    const std::string add = display_add_message(0, 1080, 2340, 440, 0);
    const std::string expected("\x15\x00\x00\x00\x01"
                               "\x00\x00\x00\x00"
                               "\x38\x04\x00\x00"
                               "\x24\x09\x00\x00"
                               "\xb8\x01\x00\x00"
                               "\x00\x00\x00\x00",
                               25);
    CHECK(add == expected);
    CHECK(display_del_message(3) == std::string("\x05\x00\x00\x00\x02\x03\x00\x00\x00", 9));
    // The guest's fillMsg(QUERY): size 1, command 3.
    CHECK(display_guest_message(kDisplayQuery) == std::string("\x01\x00\x00\x00\x03", 5));
    CHECK(display_guest_message(kDisplayBind, {2, 0x1234}) ==
          std::string("\x09\x00\x00\x00\x04\x02\x00\x00\x00\x34\x12\x00\x00", 13));
}

TEST(sensor_reports_match_the_stock_emulator)
{
    // Lines of the R1 oracle trace (stock emulator 37.2.13, API 37.0).
    const float accel[3] = {0, 9.77631f, 0.812349f};
    CHECK_STR(sensor_report(VAN_SENSOR_ACCELERATION, accel, 1), "acceleration:0:9.77631:0.812349:1");
    const float mag[3] = {0, 9.88766f, -47.7452f};
    CHECK_STR(sensor_report(VAN_SENSOR_MAGNETIC_FIELD, mag, 1), "magnetic:0:9.88766:-47.7452:1");
    CHECK_STR(sensor_report(VAN_SENSOR_MAGNETIC_FIELD_UNCALIBRATED, mag, 1),
              "magnetic-uncalibrated:0:9.88766:-47.7452:1");
    const float orient[3] = {-0.0829031f, 0, 0};
    CHECK_STR(sensor_report(VAN_SENSOR_ORIENTATION, orient, 1), "orientation:-0.0829031:0:0:1");
    const float pressure[1] = {1013.25f};
    CHECK_STR(sensor_report(VAN_SENSOR_PRESSURE, pressure, 1), "pressure:1013.25:1");
    const float prox[1] = {1};
    CHECK_STR(sensor_report(VAN_SENSOR_PROXIMITY, prox, 1), "proximity:1:1");
    const float zero[4] = {0, 0, 0, 0};
    CHECK_STR(sensor_report(VAN_SENSOR_GYROSCOPE_UNCALIBRATED, zero, 1), "gyroscope-uncalibrated:0:0:0:1");
    CHECK_STR(sensor_report(VAN_SENSOR_ACCELERATION_UNCALIBRATED, accel, 1),
              "acceleration-uncalibrated:0:9.77631:0.812349:1");
    CHECK_STR(sensor_report(VAN_SENSOR_RGBC_LIGHT, zero, 7), "rgbc-light:0:0:0:0:7");
}

TEST(sensor_names_follow_the_guest_list)
{
    CHECK_EQ(sensor_from_name("acceleration"), 0);
    CHECK_EQ(sensor_from_name("magnetic-field"), 2);
    CHECK_EQ(sensor_from_name("magnetic-field-uncalibrated"), 9);
    CHECK_EQ(sensor_from_name("acceleration-uncalibrated"), 17);
    CHECK_EQ(sensor_from_name("low-latency-off-body-detect"), 19);
    CHECK_EQ(sensor_from_name("magnetic"), -1);  // the event prefix is not a name
    CHECK_EQ(sensor_desc(VAN_SENSOR_GYROSCOPE).twin, static_cast<int>(VAN_SENSOR_GYROSCOPE_UNCALIBRATED));
}

TEST(nmea_sentences_parse_as_the_guest_gnss_hal_does)
{
    VanLocation loc{};
    loc.latitude_deg = 31.2304;
    loc.longitude_deg = -121.4737;
    loc.altitude_m = 12.5;
    loc.speed_mps = 5.144;
    loc.bearing_deg = 370.0;
    loc.horizontal_accuracy_m = 10.0;
    std::string gga, rmc;
    REQUIRE(format_nmea(loc, 1700000000123, gga, rmc));  // 2023-11-14 22:13:20 UTC
    CHECK_STR(gga, "$GPGGA,221320,3113.8240,N,12128.4220,W,1,08,2.0,12.5,M,0.0,M,,*" +
                       [&] {
                           char cs[3];
                           std::snprintf(cs, sizeof(cs), "%02X", nmea_checksum(gga));
                           return std::string(cs);
                       }() + "\r\n");
    CHECK(rmc.starts_with("$GPRMC,221320,A,3113.8240,N,12128.4220,W,10.0,10.0,141123,0.0,E*"));
    CHECK(rmc.ends_with("\r\n"));
    // GnssHwListener::parseGPRMC() / parseGPGGA() field patterns.
    int hhmmss = 0, latdmm = 0, latf = 0, londmm = 0, lonf = 0, ddmoyy = 0, a = 0, b = 0, c = 0, d = 0;
    char validity = 0, ns = 0, ew = 0, var_ew = 0;
    double knots = 0, course = 0, variation = 0;
    CHECK_EQ(std::sscanf(rmc.c_str() + 7, "%06d,%c,%d.%n%d%n,%c,%d.%n%d%n,%c,%lf,%lf,%d,%lf,%c*", &hhmmss, &validity,
                         &latdmm, &a, &latf, &b, &ns, &londmm, &c, &lonf, &d, &ew, &knots, &course, &ddmoyy,
                         &variation, &var_ew),
             13);
    CHECK_EQ(validity, 'A');
    CHECK_EQ(latdmm, 3113);
    CHECK_EQ(latf, 8240);
    CHECK_EQ(ns, 'N');
    CHECK_EQ(ew, 'W');
    CHECK(std::fabs(knots - 10.0) < 0.01);
    int fix = 0, sats = 0, consumed = 0;
    CHECK_EQ(std::sscanf(gga.c_str() + 7, "%06d,%d.%n%d%n,%c,%d.%n%d%n,%c,%d,%d,%n", &hhmmss, &latdmm, &a, &latf, &b,
                         &ns, &londmm, &c, &lonf, &d, &ew, &fix, &sats, &consumed),
             9);
    CHECK_EQ(fix, 1);
    CHECK_EQ(sats, 8);
    // The checksum is the XOR between '$' and '*'.
    CHECK_EQ(nmea_checksum("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47"), 0x47u);
    loc.latitude_deg = 91;
    CHECK(!format_nmea(loc, 0, gga, rmc));
}

TEST(camera_replies)
{
    // The stock answer to "list" without cameras (R1 oracle): "00000004" "ok:" "\n".
    CHECK_STR(camera_reply(true, "\n"), "00000004ok:\n");
    CHECK_STR(camera_reply(true, ""), std::string("00000003ok\0", 11));
    CHECK_STR(camera_reply(false, std::string("Unknown query\0", 14)), std::string("00000011ko:Unknown query\0", 25));
    std::string_view v;
    REQUIRE(camera_param("dim=640x480 pix=842094169 offset=4096 expcomp=0", "offset", v));
    CHECK_STR(std::string(v), "4096");
    REQUIRE(camera_param("name=webcam1", "name", v));
    CHECK_STR(std::string(v), "webcam1");
    CHECK(!camera_param("video=1 preview=2", "vid", v));
}
