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
constexpr int kCmeNotFound = 22;
constexpr int kCmeNoNetwork = 30;
constexpr int kCmeBadParameters = 50;
constexpr std::string_view kCmsNotAllowed = "+CMS ERROR: 302";
constexpr std::string_view kCmsInvalidPdu = "+CMS ERROR: 304";
constexpr std::string_view kCmsInvalidIndex = "+CMS ERROR: 321";
constexpr std::string_view kSmsPrompt = "> ";

// Registration states (TS 27.007 +CREG <stat>) and the access technology
// of the virtual SIM's cell (E-UTRAN)
constexpr int kNotRegistered = 0;
constexpr int kRegisteredHome = 1;
constexpr int kEutran = 7;

// Signal quality in the HAL's 12-value +CSQ form: GSM RSSI and BER, CDMA
// dBm and Ec/Io, EVDO dBm, Ec/Io and SNR, LTE RSSI (0..31), RSRP (-dBm),
// RSRQ (-dB), RSSNR (0.1 dB) and CQI; unknown everywhere, or LTE's
constexpr std::string_view kCsqUnknown =
    "+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,99,"
    "2147483647,2147483647,2147483647,2147483647";
constexpr std::string_view kCsqLte =
    "+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,25,85,7,150,15";
// TS 27.007 +CESQ: RXLEV, BER, RSCP, Ec/No unknown; RSRQ -7 dB (26),
// RSRP -85 dBm (56)
constexpr std::string_view kCesqLte = "+CESQ: 99,99,255,255,26,56";
constexpr std::string_view kCesqUnknown = "+CESQ: 99,99,255,255,255,255";

constexpr char kCtrlZ = 0x1a;
constexpr char kEsc = 0x1b;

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

bool to_int(std::string_view s, int& v)
{
    if (s.empty()) return false;
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    return ec == std::errc() && p == s.data() + s.size();
}

// A set command's parameters: split at commas outside quotes, each
// trimmed and without its quotes
std::vector<std::string> fields(std::string_view args)
{
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    auto push = [&] {
        size_t b = 0, e = cur.size();
        while (b < e && cur[b] == ' ') b++;
        while (e > b && cur[e - 1] == ' ') e--;
        std::string f = cur.substr(b, e - b);
        if (f.size() >= 2 && f.front() == '"' && f.back() == '"') f = f.substr(1, f.size() - 2);
        out.push_back(std::move(f));
        cur.clear();
    };
    for (char c : args) {
        if (c == '"') quoted = !quoted;
        if (c == ',' && !quoted) {
            push();
        } else {
            cur += c;
        }
    }
    push();
    return out;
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

// The commands of a line joined by ';' (outside quotes), the empty ones
// left out
std::vector<std::string_view> split_commands(std::string_view s)
{
    std::vector<std::string_view> out;
    bool quoted = false;
    size_t b = 0;
    for (size_t i = 0; i <= s.size(); i++) {
        if (i < s.size() && s[i] == '"') quoted = !quoted;
        if (i == s.size() || (s[i] == ';' && !quoted)) {
            if (i > b) out.push_back(s.substr(b, i - b));
            b = i + 1;
        }
    }
    return out;
}

// The line for a trace: a dialled number, a USSD string, a PIN, a
// password or a forwarding number left out
// A reply for a trace: each +CLCC line's number left out
std::string traced_reply(std::string_view reply)
{
    std::string out;
    size_t b = 0;
    while (b < reply.size()) {
        size_t e = reply.find('\r', b);
        if (e == std::string_view::npos) e = reply.size();
        std::string_view l = reply.substr(b, e - b);
        if (l.substr(0, 7) == "+CLCC: ") {
            // +CLCC: <id>,<dir>,<stat>,<mode>,<mpty>,<number>,<type>
            size_t comma = 0, at = 0;
            while (comma < 5 && (at = l.find(',', at)) != std::string_view::npos) {
                comma++;
                at++;
            }
            const size_t end = comma == 5 ? l.find(',', at) : std::string_view::npos;
            if (end != std::string_view::npos) {
                out += std::string(l.substr(0, at)) + "<number>" + std::string(l.substr(end));
            } else {
                out += l;
            }
        } else {
            out += l;
        }
        if (e < reply.size()) out += '\r';
        b = e + 1;
    }
    return out;
}

std::string traced(std::string_view line)
{
    if (line.substr(0, 3) == "ATD") return "ATD...";
    for (std::string_view secret : {"AT+CPIN=", "AT+CPWD=", "AT+CLCK=", "AT+CUSD=", "AT+CCFC=", "AT+CCFCU="}) {
        if (line.substr(0, secret.size()) == secret) return std::string(secret) + "...";
    }
    return std::string(line);
}

}  // namespace

std::string AtModem::error(int cme) const
{
    return cmee_ == 0 ? std::string("ERROR") : "+CME ERROR: " + std::to_string(cme);
}

void AtModem::frame(const Reply& r, std::string& out)
{
    if (r.none) return;
    out += '\r';
    for (const std::string& l : r.info) {
        out += l;
        out += '\r';
    }
    out += r.final;
    out += '\r';
    for (const std::string& l : r.unsolicited) {
        out += l;
        out += '\r';
    }
}

void AtModem::restart_framing()
{
    line_.clear();
    overlong_ = false;
    pdu_ = false;
    pdu_text_.clear();
}

void AtModem::receive(const uint8_t* data, size_t len, std::string& out)
{
    for (size_t i = 0; i < len; i++) {
        const char c = static_cast<char>(data[i]);
        if (pdu_) {
            // the SMS PDU after the prompt: hex until Ctrl-Z (ESC cancels)
            if (c == kCtrlZ || c == kEsc) {
                finish_pdu(out, c == kEsc);
            } else if (c != '\r' && c != '\n') {
                if (pdu_text_.size() >= kMaxLine) overlong_ = true;
                else pdu_text_ += c;
            }
            continue;
        }
        if (c == '\r') {
            if (overlong_) {
                commands_++;
                unsupported_++;
                frame(Reply{{}, error(kCmeNotSupported), {}}, out);
            } else {
                answer(line_, out);
            }
            line_.clear();
            overlong_ = false;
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

void AtModem::finish_pdu(std::string& out, bool cancel)
{
    Reply r;
    bool hex = !pdu_text_.empty() && !overlong_;
    for (char c : pdu_text_) hex = hex && std::isxdigit(static_cast<unsigned char>(c));
    if (cancel) {
        r.final = "OK";
    } else if (!hex || (pdu_text_.size() & 1)) {
        r.final = std::string(kCmsInvalidPdu);
    } else if (cmgw_) {
        sms_++;
        r.info.push_back("+CMGW: 1");
        r.final = "OK";
    } else {
        sms_++;
        r.info.push_back("+CMGS: " + std::to_string(message_ref_++));
        r.final = "OK";
    }
    const size_t n = pdu_text_.size();
    pdu_ = false;
    overlong_ = false;
    pdu_text_.clear();
    std::string reply;
    frame(r, reply);
    out += reply;
    if (trace_) trace_(cancel ? "<ESC>" : "<PDU of " + std::to_string(n) + " characters>", reply);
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
    Reply r;
    if (line.size() < 2 || line[0] != 'A' || line[1] != 'T') {
        unsupported_++;
        r.final = error(kCmeNotSupported);
    } else if (line.size() == 2) {
        r.final = "OK";
    } else if (!options_.sim) {
        no_sim(std::string_view(line).substr(2), r);
    } else {
        const std::string_view c = std::string_view(line).substr(2);
        // a basic command line (ATE0Q0V1, ATD...;, ATH) as one; extended
        // commands joined by ';' in order, one final result
        cops_format_ = 2;
        cops_format_set_ = false;
        if (c[0] != '+' && c[0] != '%' && c[0] != '^') {
            with_sim(c, r);
        } else {
            bool results = false;  // a command with a result (calls.h: some have none)
            for (std::string_view one : split_commands(c)) {
                Reply sub;
                with_sim(one, sub);
                r.info.insert(r.info.end(), sub.info.begin(), sub.info.end());
                r.unsolicited.insert(r.unsolicited.end(), sub.unsolicited.begin(), sub.unsolicited.end());
                if (sub.none) continue;
                results = true;
                r.final = sub.final;
                if (sub.final != "OK") break;
            }
            if (!results && r.info.empty() && r.unsolicited.empty()) r.none = true;
            if (r.final.empty()) r.final = "OK";
        }
    }
    const size_t at = out.size();
    frame(r, out);
    if (trace_) trace_(traced(line), traced_reply(std::string_view(out).substr(at)));
}

// The commands both cards answer alike; done when it was one of them
void AtModem::common(std::string_view name, std::string_view rest, Reply& r, bool& done)
{
    done = true;
    const bool read = rest == "?";
    const bool test = rest == "=?";
    const bool set = !rest.empty() && rest[0] == '=' && !test;
    const bool action = rest.empty();
    const std::string_view args = set ? rest.substr(1) : std::string_view();
    auto ok = [&] { r.final = "OK"; };
    auto value = [&](std::string v) {
        r.info.push_back(std::move(v));
        r.final = "OK";
    };
    auto fail = [&](int cme) { r.final = error(cme); };
    auto unsupported = [&] {
        unsupported_++;
        fail(kCmeNotSupported);
    };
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
        if (read) {
            value(cfun_ ? "+CFUN: 1" : "+CFUN: 0");
            // the virtual SIM's state for a HAL that started again (its
            // init ends with this query)
            if (options_.sim && cfun_) registration_lines(r.unsolicited);
            return;
        }
        if (set && first_int(args, 0, 4, v) && v != 2 && v != 3) {
            cfun_ = v == 1;
            if (!cfun_) calls_.radio_off();
            ok();
            // the registration state, for each report mode on (unsolicited)
            registration_lines(r.unsolicited);
            return;
        }
        return fail(kCmeBadParameters);
    }
    // Radio technologies: GSM, WCDMA and LTE supported (the HAL's
    // ModemTechnology indices 0, 1, 5); LTE current (bit 5), all preferred
    if (name == "+CTEC") {
        if (test) return value("+CTEC: 0,1,5");
        if (read) return value("+CTEC: 32,\"FF\"");
        if (set) return value("+CTEC: DONE");
        return unsupported();
    }
    if (name == "+CGSN" && (action || (set && first_int(args, 0, 2, v, true)))) return value(std::string(kImei));
    // Calls (calls.h)
    call_command(name, rest, r, done);
    if (done) return;
    done = true;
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
    // Cell broadcast: no channels
    if (name == "+CSCB") {
        if (read) return value("+CSCB: 0,\"\",\"\"");
        if (set) return ok();
        return unsupported();
    }
    // An SMS acknowledgement taken (OK, the only answer the HAL's filter takes)
    if (name == "+CNMA") return ok();
    done = false;
}

// The registration reports (each report mode on) and, with the virtual
// SIM's radio on, the signal
void AtModem::registration_lines(std::vector<std::string>& lines) const
{
    for (std::string_view name : {"+CREG", "+CGREG", "+CEREG"}) {
        const int mode = name == "+CREG" ? creg_ : name == "+CGREG" ? cgreg_ : cereg_;
        if (mode) lines.push_back(registration(name, mode, false));
    }
    if (options_.sim && cfun_) lines.emplace_back(kCsqLte);
}

// A registration report: AT+C*REG?'s "<name>: <mode>,<stat>[,<tac>,<ci>,<act>]",
// or the unsolicited "<name>: <stat>[,<tac>,<ci>,<act>]" (the location from
// report mode 2 on, while registered)
std::string AtModem::registration(std::string_view name, int mode, bool read) const
{
    const bool registered = options_.sim && cfun_;
    std::string s = std::string(name) + ": ";
    if (read) s += std::to_string(mode) + ",";
    s += std::to_string(registered ? kRegisteredHome : kNotRegistered);
    if (registered && mode >= 2) {
        s += ",\"" + std::string(kTac) + "\",\"" + std::string(kCell) + "\"," + std::to_string(kEutran);
    }
    return s;
}

std::string AtModem::signal() const { return std::string(options_.sim && cfun_ ? kCsqLte : kCsqUnknown); }

void AtModem::no_sim(std::string_view c, Reply& r)
{
    auto ok = [&] { r.final = "OK"; };
    auto value = [&](std::string v) {
        r.info.push_back(std::move(v));
        r.final = "OK";
    };
    auto fail = [&](int cme) { r.final = error(cme); };
    auto unsupported = [&] {
        unsupported_++;
        fail(kCmeNotSupported);
    };
    // Basic commands: dial (no network but for an emergency number: calls.h),
    // answer, hang up, and the settings (E, Q, V, Z, &F, S...), accepted
    if (c[0] != '+' && c[0] != '%' && c[0] != '^') {
        if (c[0] == 'D' || c[0] == 'A' || c == "H" || c == "H0") return call_basic(c, r);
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

    if (name == "+CREG" || name == "+CGREG" || name == "+CEREG") {
        int& mode = name == "+CREG" ? creg_ : name == "+CGREG" ? cgreg_ : cereg_;
        if (read) return value(registration(name, mode, true));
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
    // Signal strength: unknown everywhere (the HAL's 12-value form)
    if (name == "+CSQ" && action) return value(signal());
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
    bool done = false;
    common(name, rest, r, done);
    if (done) return;
    // The SMS centre: none
    if (name == "+CSCA") {
        if (read) return value("+CSCA: \"\",145");
        if (set) return ok();
        return unsupported();
    }
    // SMS: no SIM storage (deleting answers as the SIM's commands do, which
    // the HAL's filter takes); the rest +CMS ERROR: 302 (sending and
    // writing wait for a "> " prompt, which no SIM-less modem gives: the
    // HAL's 3 s timeout, never reached without a SIM)
    if (name == "+CMGD") return fail(kCmeSimNotInserted);
    if (in(name, {"+CMGS", "+CMGW", "+CMGR", "+CMGL", "+CMSS"})) {
        r.final = std::string(kCmsNotAllowed);
        return;
    }
    // Data: no network
    if (in(name, {"+CGDCONT", "+CGCONTRDP", "+CGACT", "+CGATT", "+CGDATA", "+CGPADDR"})) return fail(kCmeNoNetwork);
    return unsupported();
}

void AtModem::with_sim(std::string_view c, Reply& r)
{
    auto ok = [&] { r.final = "OK"; };
    auto value = [&](std::string v) {
        r.info.push_back(std::move(v));
        r.final = "OK";
    };
    auto fail = [&](int cme) { r.final = error(cme); };
    auto unsupported = [&] {
        unsupported_++;
        fail(kCmeNotSupported);
    };
    // Basic commands: dial, answer, hang up (calls.h); the settings (E, Q,
    // V, Z, &F, S...) accepted
    if (c[0] != '+' && c[0] != '%' && c[0] != '^') {
        if (c[0] == 'D') dials_++;
        if (c[0] == 'D' || c[0] == 'A' || c == "H" || c == "H0") return call_basic(c, r);
        return ok();
    }
    const size_t eq = c.find_first_of("=?");
    const std::string_view name = c.substr(0, eq);
    const std::string_view rest = eq == std::string_view::npos ? std::string_view() : c.substr(eq);
    const bool read = rest == "?";
    const bool test = rest == "=?";
    const bool set = !rest.empty() && rest[0] == '=' && !test;
    const bool action = rest.empty();
    const std::string_view args = set ? rest.substr(1) : std::string_view();
    const std::vector<std::string> f = set ? fields(args) : std::vector<std::string>{};
    int v = 0;

    if (name == "+CREG" || name == "+CGREG" || name == "+CEREG") {
        int& mode = name == "+CREG" ? creg_ : name == "+CGREG" ? cgreg_ : cereg_;
        if (read) return value(registration(name, mode, true));
        if (set && first_int(args, 0, 5, v, true)) {
            mode = v;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    // ---- the SIM ----
    if (name == "+CPIN") {
        if (read) return value("+CPIN: READY");
        if (test) return ok();
        return fail(kCmeNotAllowed);  // no PIN to enter or change
    }
    if (name == "+CPINR") {
        static constexpr std::pair<std::string_view, std::string_view> kRetries[] = {
            {"SIM PIN", "3,3"}, {"SIM PIN2", "3,3"}, {"SIM PUK", "10,10"}, {"SIM PUK2", "10,10"}};
        for (const auto& [code, n] : kRetries) {
            if (action || (set && f.size() == 1 && f[0] == code))
                r.info.push_back("+CPINR: " + std::string(code) + "," + std::string(n));
        }
        if (r.info.empty()) return fail(kCmeBadParameters);
        return ok();
    }
    if (name == "+CPWD") return fail(kCmeNotAllowed);
    if (name == "+CLCK") {
        // the SIM's locks: none (unlocked, not to be changed); the call
        // barrings: the network's
        if (!set || f.size() < 2 || !to_int(f[1], v) || v < 0 || v > 2) return fail(kCmeBadParameters);
        const std::string& fac = f[0];
        if (in(fac, {"AO", "OI", "OX", "AI", "IR", "AB", "AG", "AC"})) return fail(kCmeNoNetwork);
        if (!in(fac, {"SC", "FD", "PS", "PN", "PU", "PP", "PC", "PF"})) return fail(kCmeBadParameters);
        if (v == 2) return value("+CLCK: 0");
        return fail(kCmeNotAllowed);
    }
    if ((name == "+CICCID" || name == "+CCID") && action) return value(std::string(SimCard::kIccid));
    if (name == "+CIMI" && action) return value(std::string(SimCard::kImsi));
    if (name == "+CNUM" && action) return value("+CNUM: ,\"" + std::string(SimCard::kMsisdn) + "\",145");
    if (name == "+CRSM") {
        int n[5] = {0, 0, 0, 0, 0};
        if (!set || f.size() < 2) return fail(kCmeBadParameters);
        for (size_t i = 0; i < 5 && i < f.size(); i++) {
            if (!to_int(f[i], n[i]) || n[i] < 0 || n[i] > 0xffff) return fail(kCmeBadParameters);
        }
        return value("+CRSM: " + card_.io(n[0], n[1], n[2], n[3], n[4]));
    }
    if (in(name, {"+CCHO", "+CCHC"})) return fail(kCmeNotFound);  // no application, no channel
    if (in(name, {"+CSIM", "+CGLA", "^MBAU", "+CUSATE", "+CUSATT"})) return fail(kCmeNotSupported);
    if (name == "+CUSATD") {
        if (read) return value("+CUSATD: 0,0");
        if (set) return ok();
        return unsupported();
    }
    // ---- the network ----
    if (name == "+CSQ" && action) return value(signal());
    if (name == "+CESQ" && action) return value(std::string(cfun_ ? kCesqLte : kCesqUnknown));
    if (name == "+COPS") {
        if (read) {
            if (!cfun_) {
                // not registered: the HAL's operator query reads no operator
                if (cops_format_ != 2) return fail(kCmeNoNetwork);
                return value("+COPS: " + std::to_string(cops_mode_) + ",0,0");
            }
            const std::string_view oper = cops_format_ == 0   ? kOperatorLong
                                          : cops_format_ == 1 ? kOperatorShort
                                                              : kOperatorNumeric;
            // the HAL's operator query reads the mode in its first line
            // (format 0) and takes its other lines only with mode 0
            const int mode = cops_format_set_ && cops_format_ != 0 ? 0 : cops_mode_;
            return value("+COPS: " + std::to_string(mode) + "," + std::to_string(cops_format_) + "," +
                         std::string(oper));
        }
        if (test) {
            if (!cfun_) return fail(kCmeNoNetwork);
            return value("+COPS: (2," + std::string(kOperatorLong) + "," + std::string(kOperatorShort) + "," +
                         std::string(kOperatorNumeric) + ")");
        }
        if (!set || f.empty() || !to_int(f[0], v) || v < 0 || v > 4) return fail(kCmeBadParameters);
        int format = 2;
        if (f.size() >= 2 && (!to_int(f[1], format) || format < 0 || format > 2)) return fail(kCmeBadParameters);
        if (v == 3) {
            if (f.size() < 2) return fail(kCmeBadParameters);
            cops_format_ = format;
            cops_format_set_ = true;
            return ok();
        }
        if (v == 1 || v == 4) {
            // a manual choice: the virtual network, by any of its names
            const std::string want = f.size() >= 3 ? f[2] : std::string();
            const bool ours = want == kOperatorLong || want == kOperatorShort || want == kOperatorNumeric;
            if (!ours && v == 1) return fail(kCmeNoNetwork);
            // AT+COPS=4 falls back to automatic selection
            cops_mode_ = ours && v == 1 ? 1 : 0;
            return ok();
        }
        if (v == 0) cops_mode_ = 0;
        return ok();
    }
    bool done = false;
    common(name, rest, r, done);
    if (done) return;
    // ---- SMS: taken and dropped ----
    if (name == "+CSCA") {
        if (read) return value("+CSCA: ,145");
        if (set) return ok();
        return unsupported();
    }
    if (name == "+CMGS" || name == "+CMGW") {
        // (the HAL's AT+CMGW sends its format string's "%d,%d" as they
        // are: a write takes any parameters)
        if (!set || (name == "+CMGS" && (f.empty() || !to_int(f[0], v) || v < 1 || v > 255))) {
            r.final = std::string(kCmsInvalidPdu);
            return;
        }
        pdu_ = true;
        cmgw_ = name == "+CMGW";
        pdu_text_.clear();
        r.final = std::string(kSmsPrompt);
        return;
    }
    if (name == "+CMGD") return ok();  // nothing stored, nothing to keep
    if (name == "+CMGL") return ok();  // nothing stored
    if (in(name, {"+CMGR", "+CMSS"})) {
        r.final = std::string(kCmsInvalidIndex);
        return;
    }
    // ---- data ----
    if (name == "+CGDCONT") {
        if (read) {
            for (int cid = 1; cid <= kMaxContexts; cid++) {
                const Context& x = contexts_[cid];
                if (x.defined)
                    r.info.push_back("+CGDCONT: " + std::to_string(cid) + ",\"" + x.type + "\",\"" + x.apn + "\",,0,0");
            }
            return ok();
        }
        if (test) {
            for (std::string_view type : {"IP", "IPV6", "IPV4V6"})
                r.info.push_back("+CGDCONT: (1-" + std::to_string(kMaxContexts) + "),\"" + std::string(type) +
                                 "\",,,(0),(0)");
            return ok();
        }
        if (!set || f.empty() || !to_int(f[0], v) || v < 1 || v > kMaxContexts) return fail(kCmeBadParameters);
        Context& x = contexts_[v];
        if (f.size() == 1) {
            x = Context{};
            return ok();
        }
        std::string type = f[1];
        for (char& ch : type) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (!in(type, {"IP", "IPV6", "IPV4V6"})) return fail(kCmeBadParameters);
        x.defined = true;
        x.active = false;
        x.type = type;
        x.apn = f.size() >= 3 ? f[2] : std::string();
        return ok();
    }
    if (name == "+CGCONTRDP") {
        // a defined context's dynamic settings: the slirp network's
        if (!cfun_) return fail(kCmeNoNetwork);
        if (!(set || action)) return test ? ok() : fail(kCmeBadParameters);
        for (int cid = 1; cid <= kMaxContexts; cid++) {
            if (set && (!to_int(f.empty() ? std::string() : f[0], v) || v != cid)) continue;
            Context& x = contexts_[cid];
            if (!x.defined) continue;
            x.active = true;
            data_calls_++;
            r.info.push_back("+CGCONTRDP: " + std::to_string(cid) + ",5,\"" + x.apn + "\"," +
                             std::string(kDataAddress) + "/" + std::to_string(kDataPrefix) + "," +
                             std::string(kDataGateway) + "," + std::string(kDataDns));
        }
        if (set && r.info.empty()) return fail(kCmeBadParameters);
        return ok();
    }
    if (name == "+CGACT") {
        if (read) {
            for (int cid = 1; cid <= kMaxContexts; cid++)
                if (contexts_[cid].defined)
                    r.info.push_back("+CGACT: " + std::to_string(cid) + "," + (contexts_[cid].active ? "1" : "0"));
            return ok();
        }
        if (test) return value("+CGACT: (0,1)");
        if (!set || f.empty() || !to_int(f[0], v) || v < 0 || v > 1) return fail(kCmeBadParameters);
        if (v == 1 && !cfun_) return fail(kCmeNoNetwork);
        std::vector<int> cids;
        for (size_t i = 1; i < f.size(); i++) {
            int cid = 0;
            if (!to_int(f[i], cid) || cid < 1 || cid > kMaxContexts || !contexts_[cid].defined)
                return fail(kCmeBadParameters);
            cids.push_back(cid);
        }
        if (cids.empty())
            for (int cid = 1; cid <= kMaxContexts; cid++)
                if (contexts_[cid].defined) cids.push_back(cid);
        for (int cid : cids) contexts_[cid].active = v == 1;
        return ok();
    }
    if (name == "+CGATT") {
        if (read) return value(std::string("+CGATT: ") + (cfun_ && attached_ ? "1" : "0"));
        if (test) return value("+CGATT: (0,1)");
        if (set && first_int(args, 0, 1, v, true)) {
            if (v == 1 && !cfun_) return fail(kCmeNoNetwork);
            attached_ = v == 1;
            return ok();
        }
        return fail(kCmeBadParameters);
    }
    if (name == "+CGPADDR") {
        if (!(set || action)) return test ? ok() : fail(kCmeBadParameters);
        for (int cid = 1; cid <= kMaxContexts; cid++) {
            const Context& x = contexts_[cid];
            if (!x.defined) continue;
            bool asked = action;
            for (const std::string& s : f) asked = asked || (to_int(s, v) && v == cid);
            if (asked)
                r.info.push_back("+CGPADDR: " + std::to_string(cid) + (x.active ? "," + std::string(kDataAddress) : ""));
        }
        return ok();
    }
    if (name == "+CGDATA") return fail(kCmeNotSupported);  // no PPP: the data goes through eth0
    return unsupported();
}

// ---- calls (calls.h) ----

namespace {
constexpr std::string_view kRing = "\rRING\r";
}  // namespace

void AtModem::sync_calls()
{
    Calls::Options o;
    o.network = options_.sim && cfun_;
    o.host = options_.call_host;
    o.outgoing_to_host = options_.call_host && options_.outgoing_to_host;
    calls_.set_options(o);
}

void AtModem::call_basic(std::string_view c, Reply& r)
{
    sync_calls();
    if (c[0] == 'D') {
        const int e = calls_.dial(c.substr(1), now());
        r.final = e == Calls::kOk ? std::string("OK") : error(e);
        return;
    }
    if (c[0] == 'A') {
        calls_.answer();
    } else {
        calls_.hang_up();
    }
    r.none = true;
}

void AtModem::call_command(std::string_view name, std::string_view rest, Reply& r, bool& done)
{
    done = true;
    if (name == "+CLCC") {
        if (rest.empty()) {
            r.info = calls_.list();
            r.final = "OK";
        } else {
            r.final = rest == "=?" ? std::string("OK") : error(kCmeBadParameters);
        }
        return;
    }
    if (name == "+CHLD") {
        if (rest == "=?") {
            r.final = "OK";
            return;
        }
        if (!rest.empty() && rest[0] == '=') {
            sync_calls();
            calls_.hold(rest.substr(1));
        }
        r.none = true;
        return;
    }
    if (name == "+VTS") {
        // a DTMF tone to the other side, which is silent
        if (rest == "=?") {
            r.final = "OK";
        } else {
            r.none = true;
        }
        return;
    }
    done = false;
}

void AtModem::advance(std::string& out)
{
    sync_calls();
    if (!calls_.advance(now())) return;
    out += kRing;
    if (trace_) trace_("(the calls changed)", kRing);
}

bool AtModem::incoming_call(std::string_view number, std::string& out)
{
    sync_calls();
    if (!options_.sim || !cfun_ || !calls_.incoming(number, now())) return false;
    out += kRing;
    if (trace_) trace_("(an incoming call)", kRing);
    return true;
}

bool AtModem::remote_hangup(std::string& out)
{
    if (!calls_.remote_hangup()) return false;
    out += kRing;
    if (trace_) trace_("(the other side hung up)", kRing);
    return true;
}

int AtModem::handoff_state(uint32_t id, Calls::HostState state, std::string& out)
{
    const int rc = calls_.host_state(id, state);
    if (rc == 1) {
        out += kRing;
        if (trace_) trace_("(the host's call changed)", kRing);
    }
    return rc;
}

}  // namespace van::devices::modem
