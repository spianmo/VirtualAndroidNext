// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/modem/at_modem.h"

#include <cctype>
#include <charconv>
#include <initializer_list>

namespace van::devices::modem {

namespace {

constexpr int kCmeNotAllowed = 3;
constexpr int kCmeNotSupported = 4;
constexpr int kCmeSimNotInserted = 10;
constexpr int kCmeNoNetwork = 30;
constexpr int kCmeBadParameters = 50;
constexpr std::string_view kCmsNotAllowed = "+CMS ERROR: 302";

// Registration state while never registered: not searching
constexpr int kNotRegistered = 0;

// The trimmed line in upper case outside double quotes
std::string normalize(std::string_view line)
{
    size_t b = 0, e = line.size();
    while (b < e && (line[b] == ' ' || line[b] == '\t')) b++;
    while (e > b && (line[e - 1] == ' ' || line[e - 1] == '\t')) e--;
    std::string s(line.substr(b, e - b));
    bool quoted = false;
    for (char& c : s) {
        if (c == '"') quoted = !quoted;
        else if (!quoted) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

bool in(std::string_view name, std::initializer_list<std::string_view> names)
{
    for (std::string_view n : names)
        if (name == n) return true;
    return false;
}

// The first parameter of a set command's arguments as an integer in
// [lo, hi]; with only, nothing may follow it
bool first_int(std::string_view args, int lo, int hi, int& v, bool only = false)
{
    const char* end = args.data() + args.size();
    const auto [p, ec] = std::from_chars(args.data(), end, v);
    if (ec != std::errc() || v < lo || v > hi) return false;
    return p == end || (!only && *p == ',');
}

bool has_semicolon_outside_quotes(std::string_view s)
{
    bool quoted = false;
    for (char c : s) {
        if (c == '"') quoted = !quoted;
        else if (c == ';' && !quoted) return true;
    }
    return false;
}

void frame(std::string& out, std::initializer_list<std::string_view> lines)
{
    out += '\r';
    for (std::string_view l : lines) {
        out += l;
        out += '\r';
    }
}

}  // namespace

std::string AtModem::error(int cme) const
{
    return cmee_ == 0 ? std::string("ERROR") : "+CME ERROR: " + std::to_string(cme);
}

void AtModem::restart_framing()
{
    line_.clear();
    overlong_ = false;
}

void AtModem::receive(const uint8_t* data, size_t len, std::string& out)
{
    for (size_t i = 0; i < len; i++) {
        const char c = static_cast<char>(data[i]);
        if (c == '\r') {
            if (overlong_) {
                commands_++;
                unsupported_++;
                frame(out, {error(kCmeNotSupported)});
            } else {
                answer(line_, out);
            }
            restart_framing();
        } else if (c == '\n' || overlong_) {
            continue;
        } else if (line_.size() >= kMaxLine) {
            overlong_ = true;
            line_.clear();
        } else {
            line_ += c;
        }
    }
}

std::string AtModem::reply(std::string_view line)
{
    std::string out;
    answer(line, out);
    return out;
}

void AtModem::answer(std::string_view raw, std::string& out)
{
    const std::string line = normalize(raw);
    if (line.empty()) return;  // a bare CR: nothing to answer
    commands_++;
    auto ok = [&] { frame(out, {"OK"}); };
    auto value = [&](std::string_view v) { frame(out, {v, "OK"}); };
    auto fail = [&](int cme) { frame(out, {error(cme)}); };
    auto unsupported = [&] {
        unsupported_++;
        fail(kCmeNotSupported);
    };
    if (line.size() < 2 || line[0] != 'A' || line[1] != 'T') return unsupported();
    const std::string_view c = std::string_view(line).substr(2);
    if (c.empty()) return ok();
    // Basic commands: dial (no network), answer (no call), hang up (nothing
    // to hang up), and the settings (E, Q, V, Z, &F, S...), accepted
    if (c[0] != '+' && c[0] != '%' && c[0] != '^') {
        if (c[0] == 'D') return fail(kCmeNoNetwork);
        if (c[0] == 'A') return fail(kCmeNotAllowed);
        return ok();
    }
    // The HAL's operator query, AT+COPS=3,0;+COPS?;+COPS=3,1;+COPS?;...: no
    // operator while not registered. No other concatenation is supported.
    if (has_semicolon_outside_quotes(c)) {
        if (c.substr(0, 8) == "+COPS=3,") return fail(kCmeNoNetwork);
        return unsupported();
    }
    const size_t eq = c.find_first_of("=?");
    const std::string_view name = c.substr(0, eq);
    const std::string_view rest = eq == std::string_view::npos ? std::string_view() : c.substr(eq);
    const bool read = rest == "?";
    const bool test = rest == "=?";
    const bool set = !rest.empty() && rest[0] == '=' && !test;
    const bool action = rest.empty();
    const std::string_view args = set ? rest.substr(1) : std::string_view();
    int v = 0;

    if (name == "+CMEE") {
        if (read) return value("+CMEE: " + std::to_string(cmee_));
        if (set && first_int(args, 0, 2, v, true)) {
            cmee_ = v;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    if (name == "+CFUN") {
        if (read) return value(cfun_ ? "+CFUN: 1" : "+CFUN: 0");
        if (set && first_int(args, 0, 4, v) && v != 2 && v != 3) {
            cfun_ = v == 1;
            ok();
            // the registration state, for each report mode on (unsolicited)
            const std::string state = std::to_string(kNotRegistered);
            if (creg_) out += "+CREG: " + state + "\r";
            if (cgreg_) out += "+CGREG: " + state + "\r";
            if (cereg_) out += "+CEREG: " + state + "\r";
            return;
        }
        return fail(kCmeBadParameters);
    }
    if (name == "+CREG" || name == "+CGREG" || name == "+CEREG") {
        int& mode = name == "+CREG" ? creg_ : name == "+CGREG" ? cgreg_ : cereg_;
        if (read) return value(std::string(name) + ": " + std::to_string(mode) + "," + std::to_string(kNotRegistered));
        if (set && first_int(args, 0, 5, v, true)) {
            mode = v;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    // No SIM
    if (in(name, {"+CPIN", "+CPINR", "+CPWD", "+CLCK", "+CICCID", "+CIMI", "+CNUM", "+CRSM", "+CSIM", "+CCHO",
                  "+CCHC", "+CGLA", "^MBAU", "+CUSATE", "+CUSATT"}))
        return fail(kCmeSimNotInserted);
    if (name == "+CUSATD") {
        if (read) return value("+CUSATD: 0,0");
        return fail(kCmeSimNotInserted);
    }
    // Radio technologies: GSM, WCDMA and LTE supported (the HAL's
    // ModemTechnology indices 0, 1, 5); LTE current (bit 5), all preferred
    if (name == "+CTEC") {
        if (test) return value("+CTEC: 0,1,5");
        if (read) return value("+CTEC: 32,\"FF\"");
        if (set) return value("+CTEC: DONE");
        return unsupported();
    }
    // Signal strength: unknown everywhere (the HAL's 12-value form)
    if (name == "+CSQ" && action)
        return value("+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,99,"
                     "2147483647,2147483647,2147483647,2147483647");
    if (name == "+COPS") {
        // automatic selection, no operator
        if (read) return value("+COPS: 0,0,0");
        if (set && first_int(args, 0, 4, v)) {
            if (v == 1 || v == 4) return fail(kCmeNoNetwork);  // a manual choice: none to register on
            return ok();
        }
        if (test) return fail(kCmeNoNetwork);
        return fail(kCmeBadParameters);
    }
    if (name == "+CGSN" && (action || (set && first_int(args, 0, 2, v, true)))) return value(kImei);
    // Calls: none, and none to place
    if (name == "+CLCC" && action) return ok();
    if (in(name, {"+CHLD", "+VTS"})) return fail(kCmeNotAllowed);
    if (name == "+CCWA") {
        if (read) return value("+CCWA: " + std::to_string(ccwa_));
        if (set && first_int(args, 0, 1, v, true)) {
            ccwa_ = v;
            return ok();
        }
        return fail(kCmeNoNetwork);  // a query of or change to the network's service
    }
    if (in(name, {"+CCFC", "+CCFCU"})) return fail(kCmeNoNetwork);
    if (name == "+CUSD") {
        if (read) return value("+CUSD: 1");
        if (set && first_int(args, 0, 2, v, true)) return ok();
        return fail(kCmeNoNetwork);  // a USSD string to send
    }
    // Caller id: presentation as set, the network's provisioning unknown (2)
    if (name == "+CLIP") {
        if (read) return value("+CLIP: " + std::to_string(clip_) + ",2");
        if (set && first_int(args, 0, 1, v, true)) {
            clip_ = v;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    if (name.substr(0, 5) == "+CLIR") {
        if (read) return value("+CLIR: " + std::to_string(clir_) + ",2");
        // AT+CLIR=<n>, or the HAL's own AT+CLIR: <n>
        std::string_view n = set ? args : name.substr(5);
        if (!n.empty() && n[0] == ':') n.remove_prefix(1);
        while (!n.empty() && n[0] == ' ') n.remove_prefix(1);
        if (first_int(n, 0, 2, v, true)) {
            clir_ = v;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    if (name == "+CMUT") {
        if (read) return value(mute_ ? "+CMUT: 1" : "+CMUT: 0");
        if (set && first_int(args, 0, 1, v, true)) {
            mute_ = v == 1;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    // Settings the modem accepts and keeps no state for
    if (in(name, {"+CMOD", "+CSSN", "+COLP", "+CSCS", "+CGEREP", "+CMGF", "+WSOS"}) && set) return ok();
    if (name == "+WRMP") {
        if (read) return value("+WRMP: 0");
        if (set) return ok();
        return unsupported();
    }
    if (name == "+CCSS") {
        if (read) return value("+CCSS: 0");
        if (set) return ok();
        return unsupported();
    }
    // Cell broadcast: no channels; the SMS centre: none
    if (name == "+CSCB") {
        if (read) return value("+CSCB: 0,\"\",\"\"");
        if (set) return ok();
        return unsupported();
    }
    if (name == "+CSCA") {
        if (read) return value("+CSCA: \"\",145");
        if (set) return ok();
        return unsupported();
    }
    // SMS: no SIM storage (deleting answers as the SIM's commands do, which
    // the HAL's filter takes), an acknowledgement taken (OK, the only
    // answer the HAL's filter takes); the rest +CMS ERROR: 302 (sending
    // and writing wait for a "> " prompt, which no SIM-less modem gives:
    // the HAL's 3 s timeout, never reached without a SIM)
    if (name == "+CMGD") return fail(kCmeSimNotInserted);
    if (name == "+CNMA") return ok();
    if (in(name, {"+CMGS", "+CMGW", "+CMGR", "+CMGL", "+CMSS"})) return frame(out, {kCmsNotAllowed});
    // Data: no network
    if (in(name, {"+CGDCONT", "+CGCONTRDP", "+CGACT", "+CGATT", "+CGDATA", "+CGPADDR"})) return fail(kCmeNoNetwork);
    return unsupported();
}

}  // namespace van::devices::modem
