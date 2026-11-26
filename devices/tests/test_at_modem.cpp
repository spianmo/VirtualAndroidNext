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
        {"ATD112;", "\r+CME ERROR: 30\r"},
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
    // the call commands the HAL sends without waiting: no result at all
    // (calls.h; test_modem_calls.cpp)
    for (const char* cmd : {"ATH", "ATA", "AT+CHLD=1", "AT+VTS=1"}) CHECK_BYTES(feed(m, std::string(cmd) + "\r"), "");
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

// ---- the virtual SIM ----

namespace {

AtModem::Options sim() { return AtModem::Options{true}; }

// The lines of a reply (its leading CR dropped)
std::vector<std::string> lines_of(const std::string& r)
{
    std::vector<std::string> lines;
    for (size_t b = 1; b < r.size();) {
        const size_t e = r.find('\r', b);
        if (e == std::string::npos) break;
        lines.push_back(r.substr(b, e - b));
        b = e + 1;
    }
    return lines;
}

// Every "+" line is one the HAL's reader knows (AtResponse::parse's
// table; any other one makes it reopen the port), and a reply is the
// HAL's shape: a leading CR, CR-ended lines, no LF
bool hal_reads(const std::string& r)
{
    static const char* const kKnown[] = {
        "CPIN",    "CPINR",     "CRSM", "CFUN", "CREG",   "CEREG",  "CGREG",  "CTEC",   "COPS",
        "WRMP",    "CCSS",      "CSQ",  "CLCC", "CCFCU",  "CCWA",   "CUSATD", "CUSATP", "CUSATE",
        "CUSATT",  "CUSATEND",  "CGDCONT", "CGCONTRDP", "CLCK", "CSIM", "CGLA", "CCHC", "CLIP",
        "CLIR",    "CMUT",      "WSOS", "CSCA", "CSCB",   "CMGS",   "CMGW",   "CME ERROR", "CMS ERROR"};
    if (r.empty()) return true;
    if (r.front() != '\r' || r.back() != '\r' || r.find('\n') != std::string::npos) return false;
    for (const std::string& l : lines_of(r)) {
        if (l.empty() || l[0] != '+') continue;
        bool known = false;
        for (const char* k : kKnown) {
            const std::string p = std::string("+") + k;
            known = known || (l.rfind(p, 0) == 0 && (l.size() == p.size() || l[p.size()] == ':'));
        }
        if (!known) return false;
    }
    return true;
}

const std::string kRegistered = "1,\"0001\",\"00000001\",7";
const std::string kSignal = "+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,25,85,7,150,15";
const std::string kPushed =
    "+CREG: " + kRegistered + "\r+CGREG: " + kRegistered + "\r+CEREG: " + kRegistered + "\r" + kSignal + "\r";

// The HAL's conversation with the virtual SIM as one byte stream, and
// what the modem answers to it: its init, the SIM's status and files, the
// radio on, the network's reports, a data call, a dial and an SMS
const std::vector<std::pair<std::string, std::string>>& sim_conversation()
{
    static const std::vector<std::pair<std::string, std::string>> c = [] {
        std::vector<std::pair<std::string, std::string>> v;
        for (const auto& cmd : kInit) v.push_back({cmd, "\rOK\r"});
        v.push_back({"AT+CFUN?", "\r+CFUN: 0\rOK\r"});
        v.push_back({"AT+CPIN?", "\r+CPIN: READY\rOK\r"});
        v.push_back({"AT+CICCID", "\r89001010000000000018\rOK\r"});
        v.push_back({"AT+CGSN=2", "\r004999010640000\rOK\r"});
        v.push_back({"AT+CTEC=?", "\r+CTEC: 0,1,5\rOK\r"});
        v.push_back({"AT+CFUN=1", "\rOK\r" + kPushed});
        v.push_back({"AT+CFUN?", "\r+CFUN: 1\rOK\r" + kPushed});
        v.push_back({"AT+CIMI", "\r310260000000000\rOK\r"});
        v.push_back({"AT+CRSM=192,12258,0,0,15", "\r+CRSM: 144,0,0000000A2FE204000AFFAA01020000\rOK\r"});
        v.push_back({"AT+CRSM=176,12258,0,0,10", "\r+CRSM: 144,0,98000101000000000081\rOK\r"});
        v.push_back({"AT+CRSM=192,28589,0,0,15", "\r+CRSM: 144,0,000000046FAD04000AFFAA01020000\rOK\r"});
        v.push_back({"AT+CRSM=176,28589,0,0,4", "\r+CRSM: 144,0,00000003\rOK\r"});
        v.push_back({"AT+CRSM=192,28480,0,0,15", "\r+CRSM: 144,0,0000001C6F4004000AFFAA0102011C\rOK\r"});
        v.push_back({"AT+CRSM=178,28480,1,4,28",
                     "\r+CRSM: 144,0,FFFFFFFFFFFFFFFFFFFFFFFFFFFF07915155550501F0FFFFFFFFFFFF\rOK\r"});
        v.push_back({"AT+CRSM=192,28618,0,0,15", "\r+CRSM: 106,130\rOK\r"});
        v.push_back({"AT+CRSM=214,28618,0,0,5,0100000000,", "\r+CRSM: 106,130\rOK\r"});
        v.push_back({"AT+CLCK=\"SC\",2,\"\",7", "\r+CLCK: 0\rOK\r"});
        v.push_back({"AT+CLCK=\"FD\",2,\"\",7", "\r+CLCK: 0\rOK\r"});
        v.push_back({"AT+CUSATD?", "\r+CUSATD: 0,0\rOK\r"});
        v.push_back({"AT+CCHO=A00000015141434C00", "\r+CME ERROR: 22\r"});
        v.push_back({"AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;+COPS=3,2;+COPS?",
                     "\r+COPS: 0,0,Virtual Network\r+COPS: 0,1,Virtual\r+COPS: 0,2,310260\rOK\r"});
        v.push_back({"AT+COPS?", "\r+COPS: 0,2,310260\rOK\r"});
        v.push_back({"AT+CTEC?", "\r+CTEC: 32,\"FF\"\rOK\r"});
        v.push_back({"AT+CLCC", "\rOK\r"});
        v.push_back({"AT+CSCB=0,\"4352-4354\",\"0-255\"", "\rOK\r"});
        v.push_back({"AT+CSCA?", "\r+CSCA: ,145\rOK\r"});
        // a data call, as RadioData sets one up
        v.push_back({"AT+CGDCONT=1,\"IP\",\"phone\",,0,0", "\rOK\r"});
        v.push_back({"AT+CGCONTRDP=1", "\r+CGCONTRDP: 1,5,\"phone\",10.0.2.15/24,10.0.2.2,10.0.2.3\rOK\r"});
        // a dial, the call poll after it: a simulated call (calls.h)
        v.push_back({"ATD5555550123;", "\rOK\r"});
        v.push_back({"AT+CLCC", "\r+CLCC: 1,0,2,0,0,5555550123,129\rOK\r"});
        // an SMS: the prompt, the PDU (Ctrl-Z, then the HAL's CR) taken
        v.push_back({"AT+CMGS=17", "\r> \r"});
        v.push_back({"0011000B915155550521F30000AA05E8329BFD06\x1a", "\r+CMGS: 0\rOK\r"});
        return v;
    }();
    return c;
}

}  // namespace

TEST(sim_the_hal_conversation_byte_for_byte)
{
    AtModem m(sim());
    CHECK(m.sim());
    for (const auto& [cmd, want] : sim_conversation()) {
        const std::string got = feed(m, cmd + "\r");
        if (esc(got) != esc(want)) std::fprintf(stderr, "command %s\n", esc(cmd).c_str());
        CHECK_BYTES(got, want);
        CHECK(hal_reads(got));
    }
    CHECK(m.radio_on());
    CHECK_EQ(m.unsupported(), uint64_t{0});
    CHECK_EQ(m.data_calls(), uint64_t{1});
    CHECK_EQ(m.dials(), uint64_t{1});
    CHECK_EQ(m.sms(), uint64_t{1});
}

TEST(sim_the_conversation_in_every_split)
{
    std::string in, want;
    for (const auto& [cmd, reply] : sim_conversation()) {
        in += cmd + "\r";
        want += reply;
    }
    AtModem whole(sim());
    CHECK_BYTES(feed(whole, in), want);
    for (size_t piece = 1; piece <= 13; piece++) {
        AtModem m(sim());
        std::string out;
        for (size_t i = 0; i < in.size(); i += piece) out += feed(m, in.substr(i, piece));
        CHECK_BYTES(out, want);
    }
}

TEST(sim_registration_and_signal_follow_the_radio)
{
    AtModem m(sim());
    feed(m, "AT+CMEE=1\r");
    // radio off: not registered, no operator, no signal
    CHECK_BYTES(feed(m, "AT+CREG?\r"), "\r+CREG: 0,0\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 0,0,0\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;+COPS=3,2;+COPS?\r"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(m, "AT+CSQ\r"),
                "\r+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,99,2147483647,2147483647,"
                "2147483647,2147483647\rOK\r");
    // no report mode on: CFUN=1 pushes the signal only
    CHECK_BYTES(feed(m, "AT+CFUN=1\r"), "\rOK\r" + kSignal + "\r");
    CHECK_BYTES(feed(m, "AT+CREG?\r"), "\r+CREG: 0,1\rOK\r");
    feed(m, "AT+CREG=1\r");
    CHECK_BYTES(feed(m, "AT+CREG?\r"), "\r+CREG: 1,1\rOK\r");
    feed(m, "AT+CEREG=2\r");
    CHECK_BYTES(feed(m, "AT+CEREG?\r"), "\r+CEREG: 2," + kRegistered + "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CFUN?\r"), "\r+CFUN: 1\rOK\r+CREG: 1\r+CEREG: " + kRegistered + "\r" + kSignal + "\r");
    CHECK_BYTES(feed(m, "AT+CSQ\r"), "\r" + kSignal + "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CESQ\r"), "\r+CESQ: 99,99,255,255,26,56\rOK\r");
    // radio off again (airplane mode): the reports say so
    CHECK_BYTES(feed(m, "AT+CFUN=4\r"), "\rOK\r+CREG: 0\r+CEREG: 0\r");
    CHECK_BYTES(feed(m, "AT+CFUN?\r"), "\r+CFUN: 0\rOK\r");
    CHECK_BYTES(feed(m, "AT+CESQ\r"), "\r+CESQ: 99,99,255,255,255,255\rOK\r");
    CHECK(!m.radio_on());
}

TEST(sim_operator_selection)
{
    AtModem m(sim());
    feed(m, "AT+CMEE=1\rAT+CFUN=1\r");
    CHECK_BYTES(feed(m, "AT+COPS=?\r"), "\r+COPS: (2,Virtual Network,Virtual,310260)\rOK\r");
    // manual to the virtual network (by any name), then automatic
    CHECK_BYTES(feed(m, "AT+COPS=1,2,\"310260\"\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 1,2,310260\rOK\r");
    // the HAL's manual selection (with a radio access network), then its
    // operator query: the mode in the first line only, the HAL's parser
    // takes its other lines as "+COPS: 0,1,..." and "+COPS: 0,2,..."
    CHECK_BYTES(feed(m, "AT+COPS=1,2,\"310260\",7\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;+COPS=3,2;+COPS?\r"),
                "\r+COPS: 1,0,Virtual Network\r+COPS: 0,1,Virtual\r+COPS: 0,2,310260\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 1,2,310260\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=1,0,\"Virtual Network\",7\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=1,2,\"00101\"\r"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 1,2,310260\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=0\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 0,2,310260\rOK\r");
    // manual/automatic to another: automatic
    CHECK_BYTES(feed(m, "AT+COPS=4,2,\"00101\"\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 0,2,310260\rOK\r");
    // the format is the line's: a later line's read is numeric again
    CHECK_BYTES(feed(m, "AT+COPS=3,0\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS?\r"), "\r+COPS: 0,2,310260\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=3,1;+COPS?\r"), "\r+COPS: 0,1,Virtual\rOK\r");
    CHECK_BYTES(feed(m, "AT+COPS=3,9\r"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(m, "AT+COPS=7\r"), "\r+CME ERROR: 50\r");
    // a joined line ends at its first error, with that error only
    CHECK_BYTES(feed(m, "AT+COPS=3,0;+COPS?;+FOO;+COPS?\r"), "\r+COPS: 0,0,Virtual Network\r+CME ERROR: 4\r");
    CHECK_EQ(m.unsupported(), uint64_t{1});
}

TEST(sim_card_commands)
{
    AtModem m(sim());
    feed(m, "AT+CMEE=1\r");
    const std::vector<std::pair<std::string, std::string>> table = {
        {"AT+CPIN=\"1234\"", "\r+CME ERROR: 3\r"},
        {"AT+CPIN=\"12345678\",\"1234\"", "\r+CME ERROR: 3\r"},
        {"AT+CPINR=\"SIM PIN\"", "\r+CPINR: SIM PIN,3,3\rOK\r"},
        {"AT+CPINR=\"SIM PUK2\"", "\r+CPINR: SIM PUK2,10,10\rOK\r"},
        {"AT+CPINR",
         "\r+CPINR: SIM PIN,3,3\r+CPINR: SIM PIN2,3,3\r+CPINR: SIM PUK,10,10\r+CPINR: SIM PUK2,10,10\rOK\r"},
        {"AT+CPINR=\"SIM XYZ\"", "\r+CME ERROR: 50\r"},
        {"AT+CPWD=\"P2\",\"1234\",\"5678\"", "\r+CME ERROR: 3\r"},
        {"AT+CLCK=\"SC\",1,\"1234\"", "\r+CME ERROR: 3\r"},
        {"AT+CLCK=\"AO\",2,\"\",1", "\r+CME ERROR: 30\r"},
        {"AT+CLCK=\"ZZ\",2", "\r+CME ERROR: 50\r"},
        {"AT+CLCK=\"SC\",5", "\r+CME ERROR: 50\r"},
        {"AT+CCID", "\r89001010000000000018\rOK\r"},
        {"AT+CNUM", "\r+CNUM: ,\"+15555550100\",145\rOK\r"},
        {"AT+CRSM=242,0,0,0,0", "\r+CRSM: 144,0\rOK\r"},
        {"AT+CRSM=176,28423,0,0,9", "\r+CRSM: 144,0,083901620000000000\rOK\r"},
        {"AT+CRSM=176,28486,0,0,17", "\r+CRSM: 144,0,005669727475616C2053494DFFFFFFFFFF\rOK\r"},
        {"AT+CRSM=176", "\r+CME ERROR: 50\r"},
        {"AT+CRSM=176,x,0,0,1", "\r+CME ERROR: 50\r"},
        {"AT+CRSM=176,99999,0,0,1", "\r+CME ERROR: 50\r"},
        {"AT+CSIM=10,\"0070000001\"", "\r+CME ERROR: 4\r"},
        {"AT+CGLA=1,14,00A4000C023F00", "\r+CME ERROR: 4\r"},
        {"AT+CCHC=1", "\r+CME ERROR: 22\r"},
        {"AT^MBAU=\"00\"", "\r+CME ERROR: 4\r"},
        {"AT+CUSATE=\"D1\"", "\r+CME ERROR: 4\r"},
        {"AT+CUSATD=0,1", "\rOK\r"},
    };
    for (const auto& [cmd, want] : table) {
        const std::string got = feed(m, cmd + "\r");
        if (esc(got) != esc(want)) std::fprintf(stderr, "command %s\n", cmd.c_str());
        CHECK_BYTES(got, want);
        CHECK(well_formed(got));
    }
    CHECK_EQ(m.unsupported(), uint64_t{0});
}

TEST(sim_data_calls)
{
    AtModem m(sim());
    feed(m, "AT+CMEE=1\r");
    // the radio off: a context is kept, its settings are not there yet
    CHECK_BYTES(feed(m, "AT+CGDCONT=1,\"IP\",\"phone\",,0,0\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGCONTRDP=1\r"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(m, "AT+CGACT=1,1\r"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(m, "AT+CGATT?\r"), "\r+CGATT: 0\rOK\r");
    feed(m, "AT+CFUN=1\r");
    CHECK_BYTES(feed(m, "AT+CGATT?\r"), "\r+CGATT: 1\rOK\r");
    // two calls, as RadioData sets them up: each its own context, the same
    // interface's settings; the HAL reads one DNS server (the rest of the
    // line)
    const std::string rdp = feed(m, "AT+CGCONTRDP=1\r");
    CHECK_BYTES(rdp, "\r+CGCONTRDP: 1,5,\"phone\",10.0.2.15/24,10.0.2.2,10.0.2.3\rOK\r");
    const std::string line = lines_of(rdp)[0];
    CHECK_STR(line.substr(line.rfind(',') + 1), std::string(AtModem::kDataDns));
    CHECK(line.find(std::string(AtModem::kDataAddress) + "/" + std::to_string(AtModem::kDataPrefix)) !=
          std::string::npos);
    CHECK_BYTES(feed(m, "AT+CGDCONT=2,\"ipv4v6\",\"VZWINTERNET\",,0,0\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGCONTRDP=2\r"), "\r+CGCONTRDP: 2,5,\"VZWINTERNET\",10.0.2.15/24,10.0.2.2,10.0.2.3\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGDCONT?\r"),
                "\r+CGDCONT: 1,\"IP\",\"phone\",,0,0\r+CGDCONT: 2,\"IPV4V6\",\"VZWINTERNET\",,0,0\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGACT?\r"), "\r+CGACT: 1,1\r+CGACT: 2,1\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGPADDR=1\r"), "\r+CGPADDR: 1,10.0.2.15\rOK\r");
    // TS 27.007's own activation; an undefined, a bad or an unknown context
    CHECK_BYTES(feed(m, "AT+CGACT=0,2\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGACT?\r"), "\r+CGACT: 1,1\r+CGACT: 2,0\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGPADDR\r"), "\r+CGPADDR: 1,10.0.2.15\r+CGPADDR: 2\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGACT=1\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGACT=1,9\r"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(m, "AT+CGCONTRDP=3\r"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(m, "AT+CGDCONT=16,\"IP\",\"x\"\r"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(m, "AT+CGDCONT=3,\"PPP\",\"x\"\r"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(m, "AT+CGDATA=\"PPP\",1\r"), "\r+CME ERROR: 4\r");
    // a context deleted: no settings
    CHECK_BYTES(feed(m, "AT+CGDCONT=1\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGCONTRDP=1\r"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(m, "AT+CGDCONT?\r"), "\r+CGDCONT: 2,\"IPV4V6\",\"VZWINTERNET\",,0,0\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGATT=0\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CGATT?\r"), "\r+CGATT: 0\rOK\r");
    CHECK_EQ(m.data_calls(), uint64_t{2});
    CHECK_EQ(m.unsupported(), uint64_t{0});
}

TEST(sim_calls_and_sms)
{
    AtModem m(sim());
    feed(m, "AT+CMEE=1\rAT+CFUN=1\r");
    // calls (calls.h; test_modem_calls.cpp): an emergency dial without a
    // host fails at once (never simulated); a dial is a simulated call, a
    // second one waits for it; ATH ends it, without a result
    CHECK_BYTES(feed(m, "ATD112@,#;\r"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(m, "ATD+15555550123;\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CLCC\r"), "\r+CLCC: 1,0,2,0,0,15555550123,145\rOK\r");
    CHECK_BYTES(feed(m, "ATD5555550123i;\r"), "\r+CME ERROR: 3\r");
    CHECK_BYTES(feed(m, "ATA\r"), "");
    CHECK_BYTES(feed(m, "ATH\r"), "");
    CHECK_BYTES(feed(m, "AT+CLCC\r"), "\rOK\r");
    CHECK_EQ(m.dials(), uint64_t{3});
    // SMS: refs count; the PDU in pieces, its CR after Ctrl-Z answers
    // nothing; ESC cancels; a PDU that is not hex is refused
    const std::string pdu = "0001000B915155550521F30000AA05E8329BFD06";
    CHECK_BYTES(feed(m, "AT+CMGS=20\r"), "\r> \r");
    CHECK_BYTES(feed(m, pdu.substr(0, 9)), "");
    CHECK_BYTES(feed(m, pdu.substr(9) + "\x1a"), "\r+CMGS: 0\rOK\r");
    CHECK_BYTES(feed(m, "\r"), "");
    CHECK_BYTES(feed(m, "AT+CMGS=20\r" + pdu + "\x1a\r"), "\r> \r\r+CMGS: 1\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGS=20\r" + pdu.substr(0, 4) + "\x1b"), "\r> \r\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGS=20\rZZ\x1a"), "\r> \r\r+CMS ERROR: 304\r");
    CHECK_BYTES(feed(m, "AT+CMGS=0\r"), "\r+CMS ERROR: 304\r");
    // the HAL's own AT+CMGW (its format string's literal %d) and a proper one
    CHECK_BYTES(feed(m, "AT+CMGW=%d,%d\r" + pdu + "\x1a"), "\r> \r\r+CMGW: 1\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGW=20,1\r" + pdu + "\x1a"), "\r> \r\r+CMGW: 1\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGW\r"), "\r+CMS ERROR: 304\r");
    CHECK_BYTES(feed(m, "AT+CMGD=1\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGL=4\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGR=1\r"), "\r+CMS ERROR: 321\r");
    CHECK_BYTES(feed(m, "AT+CNMA=1\r"), "\rOK\r");
    CHECK_BYTES(feed(m, "AT+CSCA=\"+15555550199\",145\r"), "\rOK\r");
    CHECK_EQ(m.sms(), uint64_t{4});
    // a restart mid-PDU: back to commands
    CHECK_BYTES(feed(m, "AT+CMGS=20\r00"), "\r> \r");
    m.restart_framing();
    CHECK_BYTES(feed(m, "AT\r"), "\rOK\r");
    CHECK_EQ(m.sms(), uint64_t{4});
    // 256 refs wrap
    for (int i = 0; i < 254; i++) feed(m, "AT+CMGS=20\r" + pdu + "\x1a");
    CHECK_BYTES(feed(m, "AT+CMGS=20\r" + pdu + "\x1a"), "\r> \r\r+CMGS: 0\rOK\r");
}

TEST(sim_trace_leaves_numbers_and_messages_out)
{
    AtModem m(sim());
    std::vector<std::pair<std::string, std::string>> seen;
    m.set_trace([&](std::string_view line, std::string_view reply) { seen.emplace_back(line, reply); });
    feed(m, "AT+CMEE=1\rATD+15555550123;\rAT+CPIN=\"1234\"\rAT+CMGS=20\r0001000B91\x1a\rAT+CIMI\r");
    REQUIRE(seen.size() == 6);
    CHECK_STR(seen[0].first, std::string("AT+CMEE=1"));
    CHECK_STR(seen[1].first, std::string("ATD..."));
    CHECK_BYTES(seen[1].second, "\r+CME ERROR: 30\r");
    CHECK_STR(seen[2].first, std::string("AT+CPIN=..."));
    CHECK_STR(seen[3].first, std::string("AT+CMGS=20"));
    CHECK_BYTES(seen[3].second, "\r> \r");
    CHECK_STR(seen[4].first, std::string("<PDU of 10 characters>"));
    CHECK_BYTES(seen[4].second, "\r+CMGS: 0\rOK\r");
    CHECK_STR(seen[5].first, std::string("AT+CIMI"));
    for (const auto& [l, r] : seen)
        CHECK(l.find("5555550123") == std::string::npos && l.find("1234") == std::string::npos);
}

TEST(no_sim_is_the_default_and_the_switch_off)
{
    // Options{false} is the default modem, byte for byte
    AtModem a, b(AtModem::Options{false});
    CHECK(!a.sim() && !b.sim());
    std::string in;
    for (const auto& [cmd, reply] : sim_conversation()) in += cmd + "\r";
    CHECK_BYTES(feed(a, in), feed(b, in));
    AtModem m(AtModem::Options{false});
    feed(m, init_bytes());
    CHECK_BYTES(feed(m, "AT+CPIN?\r"), "\r+CME ERROR: 10\r");
    CHECK_BYTES(feed(m, "AT+CFUN=1\r"), "\rOK\r+CREG: 0\r+CGREG: 0\r+CEREG: 0\r");
    CHECK_BYTES(feed(m, "AT+CFUN?\r"), "\r+CFUN: 1\rOK\r");
    CHECK_BYTES(feed(m, "AT+CMGS=17\r"), "\r+CMS ERROR: 302\r");
    CHECK_EQ(m.data_calls(), uint64_t{0});
}
