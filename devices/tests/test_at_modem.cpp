// SPDX-License-Identifier: GPL-2.0-or-later
//
// The radio HAL's host modem (van/devices/modem/at_modem.h): the HAL's init
// sequence and every command it sent in its first minutes on API 37
// (no SIM), byte for byte; the framing (any split of the guest's bytes,
// LF, bare CR, an over-long line, a restart mid-line); the CFUN state and
// its unsolicited registration lines; CMEE's error forms; garbage and
// unknown commands answered at once; every reply in the form the HAL's
// parser reads (CR-separated lines, a value's end at "\rOK\r").
#include <cstring>
#include <string>
#include <vector>

#include "check.h"
#include "van/devices/modem/at_modem.h"

using van::devices::modem::AtModem;

namespace {

// \r and \n visible in failure messages
std::string esc(const std::string& s)
{
    std::string o;
    for (char c : s) {
        if (c == '\r') o += "\\r";
        else if (c == '\n') o += "\\n";
        else if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) o += '?';
        else o += c;
    }
    return o;
}

#define CHECK_BYTES(a, b) CHECK_STR(esc(a), esc(b))

std::string feed(AtModem& m, const std::string& bytes)
{
    std::string out;
    m.receive(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), out);
    return out;
}

const std::vector<std::string> kInit = {
    "ATE0Q0V1", "AT+CMEE=1", "AT+CREG=2", "AT+CGREG=2", "AT+CEREG=2", "AT+CCWA=1", "AT+CMOD=0",
    "AT+CMUT=0", "AT+CSSN=0,1", "AT+COLP=0", "AT+CSCS=\"HEX\"", "AT+CUSD=1", "AT+CGEREP=1,0", "AT+CMGF=0",
};

std::string init_bytes()
{
    std::string s;
    for (const auto& c : kInit) s += c + "\r";
    return s + "AT+CFUN?\r";
}

std::string init_replies()
{
    std::string s;
    for (size_t i = 0; i < kInit.size(); i++) s += "\rOK\r";
    return s + "\r+CFUN: 0\rOK\r";
}

// A reply as the HAL's reader takes it: starts with CR, every line ends in
// CR, no LF, and its last line but the unsolicited registration reports
// after it is a final result
bool well_formed(const std::string& r)
{
    if (r.size() < 2 || r.front() != '\r' || r.back() != '\r' || r.find('\n') != std::string::npos) return false;
    std::vector<std::string> lines;
    for (size_t b = 1; b < r.size();) {
        const size_t e = r.find('\r', b);
        lines.push_back(r.substr(b, e - b));
        b = e + 1;
    }
    while (!lines.empty() && (lines.back().rfind("+CREG: ", 0) == 0 || lines.back().rfind("+CGREG: ", 0) == 0 ||
                              lines.back().rfind("+CEREG: ", 0) == 0))
        lines.pop_back();
    if (lines.empty()) return false;
    const std::string& final = lines.back();
    return final == "OK" || final == "ERROR" || final.rfind("+CME ERROR: ", 0) == 0 ||
           final.rfind("+CMS ERROR: ", 0) == 0;
}

}  // namespace

TEST(init_sequence_whole_and_in_every_split)
{
    AtModem whole;
    CHECK_BYTES(feed(whole, init_bytes()), init_replies());
    CHECK_EQ(whole.commands(), uint64_t{15});
    CHECK_EQ(whole.unsupported(), uint64_t{0});
    // one byte at a time, and in pieces of 2..13 bytes: the same replies
    for (size_t piece = 1; piece <= 13; piece++) {
        AtModem m;
        const std::string in = init_bytes();
        std::string out;
        for (size_t i = 0; i < in.size(); i += piece) out += feed(m, in.substr(i, piece));
        CHECK_BYTES(out, init_replies());
    }
}

TEST(the_commands_of_a_no_sim_boot)
{
    AtModem m;
    feed(m, init_bytes());
    // the API 37 HAL's commands after its init (no SIM), in order
    const std::vector<std::pair<std::string, std::string>> conversation = {
        {"AT+CPIN?", "\r+CME ERROR: 10\r"},
        {"AT+CGSN=2", "\r004999010640000\rOK\r"},
        {"AT+CTEC=?", "\r+CTEC: 0,1,5\rOK\r"},
        {"AT+CFUN=1", "\rOK\r+CREG: 0\r+CGREG: 0\r+CEREG: 0\r"},
        {"AT+CFUN?", "\r+CFUN: 1\rOK\r"},
        {"AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;+COPS=3,2;+COPS?", "\r+CME ERROR: 30\r"},
        {"AT+COPS?", "\r+COPS: 0,0,0\rOK\r"},
        {"AT+CLCC", "\rOK\r"},
        {"AT+CTEC?", "\r+CTEC: 32,\"FF\"\rOK\r"},
        {"AT+CSCB=0,\"4352-4354,4355,4356,4370-4379,4380-4382,4383-4392,4393-4395\",\"0-255,0-255,0-255,0-255,"
         "0-255,0-255,0-255\"",
         "\rOK\r"},
    };
    for (const auto& [cmd, want] : conversation) {
        const std::string got = feed(m, cmd + "\r");
        if (esc(got) != esc(want)) std::fprintf(stderr, "command %s\n", cmd.c_str());
        CHECK_BYTES(got, want);
        CHECK(well_formed(got));
    }
    CHECK(m.radio_on());
    CHECK_EQ(m.unsupported(), uint64_t{0});
}

TEST(the_rest_of_the_table)
{
    AtModem m;
    feed(m, "AT+CMEE=1\r");
    const std::vector<std::pair<std::string, std::string>> table = {
        {"AT", "\rOK\r"},
        {"ATZ", "\rOK\r"},
        {"ATH", "\rOK\r"},
        {"ATD112;", "\r+CME ERROR: 30\r"},
        {"ATA", "\r+CME ERROR: 3\r"},
        {"AT+CMEE?", "\r+CMEE: 1\rOK\r"},
        {"AT+CREG?", "\r+CREG: 0,0\rOK\r"},
        {"AT+CREG=2", "\rOK\r"},
        {"AT+CREG?", "\r+CREG: 2,0\rOK\r"},
        {"AT+CEREG?", "\r+CEREG: 0,0\rOK\r"},
        {"AT+CREG=9", "\r+CME ERROR: 50\r"},
        {"AT+CPIN=\"1234\"", "\r+CME ERROR: 10\r"},
        {"AT+CICCID", "\r+CME ERROR: 10\r"},
        {"AT+CIMI", "\r+CME ERROR: 10\r"},
        {"AT+CRSM=176,28423,0,0,9", "\r+CME ERROR: 10\r"},
        {"AT+CSIM=10,\"0070000001\"", "\r+CME ERROR: 10\r"},
        {"AT+CCHO=A000000087", "\r+CME ERROR: 10\r"},
        {"AT^MBAU=\"00\"", "\r+CME ERROR: 10\r"},
        {"AT+CUSATD?", "\r+CUSATD: 0,0\rOK\r"},
        {"AT+CTEC=1,\"FF\"", "\r+CTEC: DONE\rOK\r"},
        {"AT+CSQ",
         "\r+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,99,2147483647,2147483647,"
         "2147483647,2147483647\rOK\r"},
        {"AT+COPS=?", "\r+CME ERROR: 30\r"},
        {"AT+COPS=0", "\rOK\r"},
        {"AT+COPS=1,2,\"00101\"", "\r+CME ERROR: 30\r"},
        {"AT+COPS=2", "\rOK\r"},
        {"AT+CGSN", "\r004999010640000\rOK\r"},
        {"AT+CHLD=1", "\r+CME ERROR: 3\r"},
        {"AT+VTS=1", "\r+CME ERROR: 3\r"},
        {"AT+CCWA?", "\r+CCWA: 0\rOK\r"},
        {"AT+CCWA=1,2,1", "\r+CME ERROR: 30\r"},
        {"AT+CCFCU=2,2,1,2,\"\"", "\r+CME ERROR: 30\r"},
        {"AT+CUSD=1,\"*100#\"", "\r+CME ERROR: 30\r"},
        {"AT+CUSD=2", "\rOK\r"},
        {"AT+CLIP?", "\r+CLIP: 0,2\rOK\r"},
        {"AT+CLIP=1", "\rOK\r"},
        {"AT+CLIP?", "\r+CLIP: 1,2\rOK\r"},
        {"AT+CLIR: 1", "\rOK\r"},
        {"AT+CLIR?", "\r+CLIR: 1,2\rOK\r"},
        {"AT+CMUT=1", "\rOK\r"},
        {"AT+CMUT?", "\r+CMUT: 1\rOK\r"},
        {"AT+WRMP?", "\r+WRMP: 0\rOK\r"},
        {"AT+WRMP=2", "\rOK\r"},
        {"AT+CCSS?", "\r+CCSS: 0\rOK\r"},
        {"AT+CSCB?", "\r+CSCB: 0,\"\",\"\"\rOK\r"},
        {"AT+CSCA?", "\r+CSCA: \"\",145\rOK\r"},
        {"AT+CMGS=23", "\r+CMS ERROR: 302\r"},
        {"AT+CMGW=23,1", "\r+CMS ERROR: 302\r"},
        // SMS as the HAL's filters take it: a delete as a SIM command, an
        // acknowledgement OK
        {"AT+CMGD=1", "\r+CME ERROR: 10\r"},
        {"AT+CNMA=1", "\rOK\r"},
        {"AT+CGDCONT=1,\"IP\",\"internet\"", "\r+CME ERROR: 30\r"},
        {"AT+CGCONTRDP=1", "\r+CME ERROR: 30\r"},
        {"AT+WSOS=0", "\rOK\r"},
        // the registration report: CREG's only (its mode set to 2 above)
        {"AT+CFUN=0", "\rOK\r+CREG: 0\r"},
        {"AT+CFUN?", "\r+CFUN: 0\rOK\r"},
        {"AT+CFUN=4", "\rOK\r+CREG: 0\r"},
        {"AT+CFUN=2", "\r+CME ERROR: 50\r"},
    };
    for (const auto& [cmd, want] : table) {
        const std::string got = feed(m, cmd + "\r");
        if (esc(got) != esc(want)) std::fprintf(stderr, "command %s\n", cmd.c_str());
        CHECK_BYTES(got, want);
        CHECK(well_formed(got));
    }
    CHECK(!m.radio_on());
    CHECK_EQ(m.unsupported(), uint64_t{0});
}

TEST(unsolicited_lines_follow_the_report_modes)
{
    AtModem m;
    CHECK_BYTES(feed(m, "AT+CFUN=1\r"), "\rOK\r");
    CHECK(m.radio_on());
    feed(m, "AT+CEREG=1\r");
    CHECK_BYTES(feed(m, "AT+CFUN=0\r"), "\rOK\r+CEREG: 0\r");
}

TEST(garbage_and_unknown_commands)
{
    AtModem m;
    // before CMEE=1: plain ERROR
    CHECK_BYTES(feed(m, "hello\r"), "\rERROR\r");
    CHECK_BYTES(feed(m, "AT+FOO=1\r"), "\rERROR\r");
    feed(m, "AT+CMEE=1\r");
    CHECK_BYTES(feed(m, "hello\r"), "\r+CME ERROR: 4\r");
    CHECK_BYTES(feed(m, "AT+FOO=1\r"), "\r+CME ERROR: 4\r");
    CHECK_BYTES(feed(m, "AT%CGFPCCFG?\r"), "\r+CME ERROR: 4\r");
    CHECK_BYTES(feed(m, "AT+CFUN=1;+CFUN?\r"), "\r+CME ERROR: 4\r");
    // binary bytes in a line: one error at its CR
    CHECK_BYTES(feed(m, std::string("\x00\x01\xff\x7f", 4) + "\r"), "\r+CME ERROR: 4\r");
    CHECK_EQ(m.unsupported(), uint64_t{7});
    // case and surrounding blanks do not matter; strings keep their case
    CHECK_BYTES(feed(m, "  at+cmee?\t\r"), "\r+CMEE: 1\rOK\r");
    // LF is ignored, a bare CR answers nothing
    CHECK_BYTES(feed(m, "AT\r\n"), "\rOK\r");
    CHECK_BYTES(feed(m, "\r\r\n\r"), "");
    CHECK_BYTES(feed(m, "\nAT+CMEE?\n\r"), "\r+CMEE: 1\rOK\r");
    // an over-long line: dropped up to its CR, one error; the next command
    // is answered
    const std::string longline = "AT+CSCB=0,\"" + std::string(5000, '1') + "\"";
    std::string out;
    for (size_t i = 0; i < longline.size(); i += 700) out += feed(m, longline.substr(i, 700));
    CHECK_BYTES(out, "");
    CHECK_BYTES(feed(m, "\rAT+CFUN?\r"), "\r+CME ERROR: 4\r\r+CFUN: 0\rOK\r");
    CHECK_EQ(m.unsupported(), uint64_t{8});
    // a line of exactly kMaxLine bytes is still a line
    CHECK_BYTES(feed(m, "AT" + std::string(AtModem::kMaxLine - 2, 'Z') + "\r"), "\rOK\r");
}

TEST(restart_drops_a_partial_line_and_keeps_the_state)
{
    AtModem m;
    feed(m, "AT+CMEE=1\rAT+CFUN=1\r");
    CHECK_BYTES(feed(m, "AT+CF"), "");
    m.restart_framing();
    // "UN?" alone is not a command
    CHECK_BYTES(feed(m, "UN?\r"), "\r+CME ERROR: 4\r");
    CHECK_BYTES(feed(m, "AT+CFUN?\r"), "\r+CFUN: 1\rOK\r");
    std::string big(AtModem::kMaxLine + 10, 'A');
    feed(m, big);
    m.restart_framing();
    CHECK_BYTES(feed(m, "AT\r"), "\rOK\r");
}
