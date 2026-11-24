// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's default overlays: the plan of a run and the shell command
// that checks and changes them (guest_cutout.h).
#include "guest_cutout.h"

#include <algorithm>
#include <cstdint>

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

}  // namespace van::runtime::android::cutout
