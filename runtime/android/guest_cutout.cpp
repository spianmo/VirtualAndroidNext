// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's default overlays: the plan of a run and the shell command
// that checks and changes them; after the boot, the check of the cutout
// the window manager and SystemUI have and its repair (guest_cutout.h).
#include "guest_cutout.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace van::runtime::android::cutout {

namespace {

bool package_name(const std::string& s)
{
    if (s.empty() || s.size() > 200) return false;
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (!letter(s[0])) return false;
    return std::all_of(s.begin(), s.end(),
                       [&](char c) { return letter(c) || (c >= '0' && c <= '9') || c == '.' || c == '_'; });
}

bool contains(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

bool same_set(const std::vector<std::string>& a, const std::vector<std::string>& b)
{
    if (a.size() != b.size()) return false;
    return std::all_of(a.begin(), a.end(), [&](const std::string& s) { return contains(b, s); });
}

}  // namespace

std::vector<std::string> overlays(const std::string& theme)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= theme.size()) {
        size_t end = theme.find(';', at);
        if (end == std::string::npos) end = theme.size();
        const std::string item = theme.substr(at, end - at);
        if (package_name(item) && !contains(out, item)) out.push_back(item);
        at = end + 1;
    }
    return out;
}

std::string record_line(const std::vector<std::string>& list, const std::string& userdata)
{
    std::string s;
    for (const auto& o : list) s += (s.empty() ? "" : ";") + o;
    return s + " userdata=" + userdata + "\n";
}

bool parse_record(const std::string& text, std::vector<std::string>& list, std::string& userdata)
{
    std::string t = text;
    if (!t.empty() && t.back() == '\n') t.pop_back();
    const size_t sp = t.find(" userdata=");
    if (sp == std::string::npos || t.find('\n') != std::string::npos) return false;
    list = overlays(t.substr(0, sp));
    userdata = t.substr(sp + 10);
    return !list.empty() && !userdata.empty() && userdata.find(' ') == std::string::npos;
}

bool never_mounted(const std::string& sb)
{
    if (sb.size() < 0x3A) return false;
    const auto byte = [&](size_t at) { return static_cast<uint32_t>(static_cast<unsigned char>(sb[at])); };
    const auto le16 = [&](size_t at) { return byte(at) | (byte(at + 1) << 8); };
    const auto le32 = [&](size_t at) { return le16(at) | (le16(at + 2) << 16); };
    // s_magic, s_mtime, s_mnt_count
    return le16(0x38) == 0xEF53 && le32(0x2C) == 0 && le16(0x34) == 0;
}

Decision plan(const std::vector<std::string>& named, const std::string& record, const std::string& userdata,
              bool fresh)
{
    Decision d;
    d.fresh = fresh;
    std::vector<std::string> had;
    std::string owner;
    if (!record.empty()) {
        if (parse_record(record, had, owner) && owner == userdata) {
            for (const auto& o : had)
                if (!contains(named, o)) d.disable.push_back(o);
        } else {
            d.forget = true;
            had.clear();
        }
    }
    if (!named.empty()) {
        if (same_set(had, named)) {
            d.plan = Plan::None;
        } else {
            d.plan = Plan::Check;
            d.check = named;
        }
    } else {
        d.plan = had.empty() ? Plan::None : Plan::Disable;
    }
    return d;
}

std::string command(const std::vector<std::string>& check, const std::vector<std::string>& disable)
{
    // mksh: the list is empty until the overlay service runs ("Can't find
    // service" goes to stderr); its lines are "[x] <name>" (enabled) and
    // "[ ] <name>", under their target's name
    std::string s = "o=$(cmd overlay list 2>/dev/null | sed 's/^ *//'); case \"$o\" in *\"]\"*) ;; *) echo "
                    "van-overlay:wait; exit 0;; esac; st() { if printf '%s\\n' \"$o\" | grep -qxF \"[x] $1\"; then "
                    "echo on; elif printf '%s\\n' \"$o\" | grep -qxF \"[ ] $1\"; then echo off; else echo absent; fi; }";
    for (const auto& p : disable) {
        s += "; case $(st " + p + ") in on) cmd overlay disable " + p +
             " >/dev/null 2>&1 && echo van-overlay:disabled:" + p + " || echo van-overlay:failed:" + p +
             ";; off) echo van-overlay:off:" + p + ";; *) echo van-overlay:absent:" + p + ";; esac";
    }
    for (const auto& p : check) {
        s += "; case $(st " + p + ") in on) if logcat -d -s OverlayManager:W 2>/dev/null | grep -qF \"default overlay '" +
             p + "'\"; then echo van-overlay:default:" + p + "; else echo van-overlay:on:" + p +
             "; fi;; off) if pidof com.android.systemui >/dev/null; then w=late; else w=early; fi; cmd overlay enable " +
             p + " >/dev/null 2>&1 && echo van-overlay:$w:" + p + " || echo van-overlay:failed:" + p +
             ";; *) echo van-overlay:absent:" + p + ";; esac";
    }
    return s;
}

Answer answer(const std::string& output)
{
    Answer a;
    a.wait = false;
    size_t at = 0;
    bool any = false;
    while (at < output.size()) {
        size_t end = output.find('\n', at);
        if (end == std::string::npos) end = output.size();
        std::string line = output.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line == "van-overlay:wait") {
            a.wait = true;
            continue;
        }
        if (line.rfind("van-overlay:", 0) != 0) continue;
        const size_t colon = line.find(':', 12);
        if (colon == std::string::npos) continue;
        const std::string state = line.substr(12, colon - 12), overlay = line.substr(colon + 1);
        State s;
        if (state == "on") s = State::On;
        else if (state == "default") s = State::Default;
        else if (state == "early") s = State::Early;
        else if (state == "late") s = State::Late;
        else if (state == "disabled") s = State::Disabled;
        else if (state == "off") s = State::Off;
        else if (state == "absent") s = State::Absent;
        else if (state == "failed") s = State::Failed;
        else continue;
        a.overlays.emplace_back(overlay, s);
        any = true;
    }
    if (!any) a.wait = true;
    return a;
}

std::vector<std::string> in_effect(const Decision& d, const Answer& a)
{
    const auto state = [&](const std::string& o, State& s) {
        for (const auto& [name, st] : a.overlays)
            if (name == o) {
                s = st;
                return true;
            }
        return false;
    };
    std::vector<std::string> out;
    State s{};
    for (const auto& o : d.check) {
        const bool taken = state(o, s) && (s == State::On || s == State::Default || s == State::Early ||
                                           s == State::Late || s == State::Absent);
        if (taken && !contains(out, o)) out.push_back(o);
    }
    for (const auto& o : d.disable) {
        const bool off = state(o, s) && (s == State::Disabled || s == State::Off || s == State::Absent);
        if (!off && !contains(out, o)) out.push_back(o);
    }
    return out;
}

bool reboot(const Answer& answer, bool fresh)
{
    return std::any_of(answer.overlays.begin(), answer.overlays.end(), [&](const auto& o) {
        return o.second == State::Late || (!fresh && (o.second == State::Default || o.second == State::Early));
    });
}

const char* name(State s)
{
    switch (s) {
    case State::On: return "on since the boot's start";
    case State::Default: return "enabled at this boot by the overlay manager";
    case State::Early: return "enabled before SystemUI started";
    case State::Late: return "enabled while SystemUI ran";
    case State::Disabled: return "turned off";
    case State::Off: return "off already";
    case State::Absent: return "not in this image";
    case State::Failed: return "refused by the overlay service";
    }
    return "?";
}

// ---- after the boot ----

std::string check_command()
{
    // mksh and toybox; dumpsys's "Broken pipe" when grep -m1 leaves goes
    // to stderr. Display 0's part of the window manager's dump runs from
    // its "Display: mDisplayId=0" to the next display's. The status bar's
    // insets source is "type=statusBars" from API 34 on and
    // "type=ITYPE_STATUS_BAR" in API 33's dump.
    return "d=$(dumpsys display 2>/dev/null | grep -m1 'DisplayDeviceInfo{.*uniqueId=\"local:' | grep -o 'cutout "
           "DisplayCutout{insets=Rect([^)]*)'); w=$(dumpsys window displays 2>/dev/null | sed -n '/Display: "
           "mDisplayId=0/,/Display: mDisplayId=[1-9]/p'); echo \"van-cutout:display:$d\"; echo "
           "\"van-cutout:window:$(printf '%s\\n' \"$w\" | grep -m1 -o "
           "'mDisplayCutout=DisplayCutout{insets=Rect([^)]*)')\"; "
           "echo \"van-cutout:status:$(printf '%s\\n' \"$w\" | grep -m1 -o -E 'type=(statusBars|ITYPE_STATUS_BAR) "
           "frame=\\[[^]]*\\]\\[[^]]*\\]')\"; echo \"van-cutout:rotation:$(printf '%s\\n' \"$w\" | grep -m1 -o "
           "'mRotation=[0-3] ')\"; echo van-cutout:end";
}

namespace {

// The integers of s from `from` up to the first `until` after it (a '-'
// right before a digit is a sign; anything else between them separates)
std::vector<long> numbers(const std::string& s, size_t from, char until)
{
    std::vector<long> out;
    size_t i = from;
    while (i < s.size() && s[i] != until) {
        const bool neg = s[i] == '-' && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '9';
        if (neg) i++;
        if (s[i] >= '0' && s[i] <= '9') {
            long v = 0;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9' && v < 1000000) v = v * 10 + (s[i++] - '0');
            out.push_back(neg ? -v : v);
            continue;
        }
        i++;
    }
    return out;
}

// "...Rect(l, t - r, b)": its four values
bool rect(const std::string& s, std::vector<long>& v)
{
    const size_t at = s.find("Rect(");
    if (at == std::string::npos || s.find(')', at) == std::string::npos) return false;
    v = numbers(s, at + 5, ')');
    return v.size() == 4;
}

}  // namespace

Layout layout(const std::string& output)
{
    Layout l;
    size_t at = 0;
    while (at < output.size()) {
        size_t end = output.find('\n', at);
        if (end == std::string::npos) end = output.size();
        std::string line = output.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const auto value = [&](const char* key, std::string& v) {
            const std::string k = std::string("van-cutout:") + key + ":";
            if (line.rfind(k, 0) != 0) return false;
            v = line.substr(k.size());
            return true;
        };
        std::string v;
        std::vector<long> r;
        if (line == "van-cutout:end") {
            l.complete = true;
        } else if (value("display", v)) {
            if (rect(v, r)) {
                l.display = r[0] > 0 || r[1] > 0 || r[2] > 0 || r[3] > 0;
                l.display_top = static_cast<int>(std::max(0L, r[1]));
            }
        } else if (value("window", v)) {
            if (rect(v, r)) {
                l.window_read = true;
                l.window = r[0] > 0 || r[1] > 0 || r[2] > 0 || r[3] > 0;
            }
        } else if (value("status", v)) {
            const size_t f = v.find("frame=[");
            if (f != std::string::npos) {
                // [left,top][right,bottom]
                const size_t close = v.find(']', v.find(']', f) + 1);
                if (close != std::string::npos) {
                    const std::vector<long> n = numbers(v.substr(0, close), f + 7, '\0');
                    if (n.size() == 4 && n[3] >= n[1]) l.status_bar = static_cast<int>(n[3] - n[1]);
                }
            }
        } else if (value("rotation", v)) {
            if (v.size() == 11 && v.rfind("mRotation=", 0) == 0 && v[10] >= '0' && v[10] <= '3')
                l.rotation = v[10] - '0';
        }
    }
    return l;
}

Look look(const Layout& l)
{
    if (!l.complete) return Look::Unread;
    if (!l.display) return Look::None;
    if (!l.window_read) return Look::Unread;
    if (!l.window) return Look::Missed;
    if (l.rotation == 0) {
        if (l.status_bar <= 0) return Look::BarPending;
        if (l.status_bar < l.display_top) return Look::Missed;
    }
    return Look::Fine;
}

std::string describe(const Layout& l)
{
    return "display " + (l.display ? std::to_string(l.display_top) : std::string("none")) + ", window manager " +
           (l.window_read ? (l.window ? "has it" : "none") : "?") + ", status bar " +
           (l.status_bar < 0 ? std::string("none") : std::to_string(l.status_bar)) + ", rotation " +
           (l.rotation < 0 ? std::string("?") : std::to_string(l.rotation));
}

Verify::Next Verify::done(Outcome o)
{
    outcome_ = o;
    return {Step::Done, {}};
}

Verify::Next Verify::checked(Look look)
{
    if (outcome_ != Outcome::Pending) return {Step::Done, {}};
    checks_++;
    if (look == Look::Fine) return done(repaired_ ? Outcome::Repaired : Outcome::InPlace);
    if (look == Look::BarPending) {
        if (++bar_ >= kBarChecks) return done(Outcome::NoStatusBar);
        return {Step::Check, kBarPoll};
    }
    if (repaired_) {
        if (++after_ >= kRepairChecks) return done(Outcome::NotRepaired);
        return {Step::Check, kRepairPoll};
    }
    switch (look) {
    case Look::Missed:
        if (++misses_ < 2) return {Step::Check, kConfirm};
        return {Step::Repair, {}};
    case Look::None:
        if (++none_ >= kNoneChecks) return done(Outcome::NoCutout);
        return {Step::Check, kNoneWait};
    case Look::Unread:
        if (++unread_ >= kUnreadChecks) return done(Outcome::Unread);
        return {Step::Check, kUnreadWait};
    case Look::Fine:
    case Look::BarPending:
        break;
    }
    return done(Outcome::InPlace);
}

Verify::Next Verify::repaired(bool ran)
{
    if (outcome_ != Outcome::Pending) return {Step::Done, {}};
    if (repaired_) return done(Outcome::NotRepaired);
    if (!ran) {
        if (++tries_ >= kRepairTries) return done(Outcome::RepairNotRun);
        return {Step::Repair, kRepairPoll};
    }
    repaired_ = true;
    return {Step::Check, kRepairPoll};
}

const char* name(Verify::Outcome o)
{
    switch (o) {
    case Verify::Outcome::Pending: return "not checked";
    case Verify::Outcome::InPlace: return "the window manager and the status bar have it";
    case Verify::Outcome::NoCutout: return "the display has none";
    case Verify::Outcome::Repaired: return "the window manager missed it, repaired";
    case Verify::Outcome::NotRepaired: return "the window manager missed it, not repaired";
    case Verify::Outcome::RepairNotRun: return "the window manager missed it, the repair did not run";
    case Verify::Outcome::NoStatusBar: return "the status bar did not show";
    case Verify::Outcome::Unread: return "not read";
    }
    return "?";
}

Verify::Outcome run_verify(const Io& io, const std::string& since)
{
    const auto start = std::chrono::steady_clock::now();
    Verify v;
    Layout last;
    std::string out, why;
    for (Verify::Next next = v.first(); next.step != Verify::Step::Done;) {
        if (next.wait.count() > 0 && !io.wait(next.wait)) return Verify::Outcome::Pending;
        if (io.stale()) return Verify::Outcome::Pending;
        out.clear();
        if (next.step == Verify::Step::Repair) {
            if (v.repair_tries() == 0)
                io.log("guest cutout: the window manager missed it (" + describe(last) +
                       "): the framework's overlays applied again (" + kRepairCommand + ")");
            const bool ran = io.shell(kRepairCommand, out, why);
            if (!ran) {
                if (io.stopped()) return Verify::Outcome::Pending;
                io.log("guest cutout: the repair did not run: " + why);
            }
            next = v.repaired(ran);
            continue;
        }
        const bool ran = io.shell(check_command(), out, why);
        if (!ran && io.stopped()) return Verify::Outcome::Pending;
        if (ran) last = layout(out);
        next = v.checked(ran ? look(last) : Look::Unread);
    }
    const double s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    char tail[96];
    std::snprintf(tail, sizeof(tail), "; %d checks, %.1f s after ", v.checks(), s);
    io.log(std::string("guest cutout: ") + name(v.outcome()) + " (" + describe(last) + tail + since + ")");
    return v.outcome();
}

std::string framework_command()
{
    return "dumpsys window windows 2>/dev/null | grep -m1 -o 'mSystemBooted=[a-z]* mDisplayEnabled=[a-z]*'";
}

bool framework_booted(const std::string& output)
{
    return output.find("mSystemBooted=true mDisplayEnabled=true") != std::string::npos;
}

Await await_framework(const Io& io)
{
    std::string out, why;
    for (int i = 0; i < kFrameworkPolls; i++) {
        if (i > 0 && !io.wait(kFrameworkPoll)) return Await::Stopped;
        if (io.stale()) return Await::Restarted;
        out.clear();
        if (io.shell(framework_command(), out, why) && framework_booted(out)) return Await::Booted;
        if (io.stopped()) return Await::Stopped;
    }
    return Await::TimedOut;
}

}  // namespace van::runtime::android::cutout
