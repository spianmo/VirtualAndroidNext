// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-guest-keyboard: the guest's keyboard (android/guest_keyboard.h)
// without a guest. The van/vm.h values; each keyboard's one decision
// command and the parse of its output (settings get and the setting's
// dumpsys line, its writer only where the line's value is the one read,
// then the write's read-back) against the decision it asks; the decision
// table on the value and its writer (the image's 0 by android, the
// runtime's 1 by the shell, another writer's: root's, as on the build
// server, or an app's such as the guest's Settings, an unknown writer);
// the worker with a scripted shell in place of the guest's adbd (which
// keeps the value and its writer as SettingsProvider does, prints its row
// with or without the fields after its value, and runs a decision as one
// command, its write only where the command's own case pattern matches
// the row, as root's where adbd runs as root and the command does not run
// its put as the shell's uid): nothing before the boot completed; never
// chosen reads nothing; the guest's keyboard writes 1 over the image's 0
// and leaves any 1; the host's writes 0 only over the shell's 1 and
// leaves the user's 1 and any 0, also on a row without a default (its
// line ending at its value); another writer's 1 right after a
// decision's command is left; changes coalesce (before the boot, and
// while a command runs: only the last one is applied after it); an adbd
// that is not up yet, one that does not answer, a write the guest refuses
// and an answer lost after the write are retried within their bounds
// (each try decided anew) and logged, then given up until the next
// change; with adbd as root the runtime's 1 is the shell's still and
// undone by the host's keyboard (without su nothing is written, each try
// logged); a change during a retry's wait takes over at once; a stop in
// the middle of a decision ends it within 1 s and nothing runs after it,
// and so does a cancel (a run that could not stop), which does not join.
#include <fnmatch.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "guest_keyboard.h"
#include "van/vm.h"

using namespace van::runtime::android;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

// Each decision's put runs as the shell's uid (2000) also where adbd
// runs as root (adb root), through the image's su
const std::string kAsShell = "as=; if [ \"$(id -u)\" = 0 ]; then as='su 2000'; fi; ";
// The guest's keyboard: its 1 only where the value is not 1 (read last)
const std::string kGuest =
    kAsShell +
    "l=$(dumpsys settings 2>/dev/null | grep -m 1 ' name:show_ime_with_hard_keyboard '); "
    "v=$(settings get secure show_ime_with_hard_keyboard); printf '%s\\n%s\\n' \"$v\" \"$l\"; "
    "if [ -n \"$v\" ] && [ \"$v\" != 1 ]; then $as settings put secure show_ime_with_hard_keyboard 1 && settings get "
    "secure show_ime_with_hard_keyboard; fi";
// The host's: its 0 only over 1 on a line of the shell's (the line read
// last), the value its last field or followed by others
const std::string kHost =
    kAsShell +
    "v=$(settings get secure show_ime_with_hard_keyboard); "
    "l=$(dumpsys settings 2>/dev/null | grep -m 1 ' name:show_ime_with_hard_keyboard '); "
    "printf '%s\\n%s\\n' \"$v\" \"$l\"; if [ \"$v\" = 1 ]; then case \"$l\" in *' pkg:com.android.shell value:1'|"
    "*' pkg:com.android.shell value:1 '*) "
    "$as settings put secure show_ime_with_hard_keyboard 0 && settings get secure show_ime_with_hard_keyboard;; esac; fi";
// The guest's shell where it has no su to run the put with
const std::string kNoSu = "/system/bin/sh: su: inaccessible or not found";
constexpr const char* kSettings = "com.android.settings";
const std::string kRefused = "Error: no permission WRITE_SECURE_SETTINGS";

// The host's decision's write condition as the guest's shell applies it:
// the command's own case patterns (`case "$l" in <p>|<p>) ...`, each a
// glob with quoted literal parts) against the setting's line
bool host_case_matches(const std::string& command, const std::string& line)
{
    const std::string in = "case \"$l\" in ";
    const size_t at = command.find(in);
    if (at == std::string::npos) return false;
    const size_t end = command.find(") ", at);
    if (end == std::string::npos) return false;
    const std::string patterns = command.substr(at + in.size(), end - at - in.size());
    size_t from = 0;
    for (;;) {
        const size_t bar = patterns.find('|', from);
        std::string glob;
        for (char c : patterns.substr(from, bar == std::string::npos ? std::string::npos : bar - from))
            if (c != '\'') glob += c;
        if (::fnmatch(glob.c_str(), line.c_str(), 0) == 0) return true;
        if (bar == std::string::npos) return false;
        from = bar + 1;
    }
}

// Whether a decision's put runs as the shell's uid where the guest's
// shell is root (adbd as root): the command's own uid check first, its put
// through it
bool puts_as_shell(const std::string& command)
{
    return command.rfind(kAsShell, 0) == 0 && command.find("$as settings put ") != std::string::npos;
}

// The guest as the worker sees it: each command recorded, answered from
// the script or, without one, as the guest's shell runs a decision (the
// value and the setting's dumpsys line, then, where the decision's
// condition holds, a put that sets the value with its uid's package as
// its writer, the shell's or (adbd as root, the put not run as the
// shell's uid) root's, and its read-back)
struct FakeGuest {
    struct Reply {
        bool ok = true;
        std::string output;  // empty: the guest's answer
        std::string why;
        bool block = false;  // until release(), a cancel or the timeout
        bool lost = false;   // the guest's answer applied, then the connection lost (why)
    };

    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> commands;
    std::deque<Reply> script;
    bool released = false;
    std::string value = "0";        // the image's own (API 37.0)
    std::string package = "android";
    // the row's fields after its value (none: a row without a default, as
    // after `settings delete` and the shell's writes since)
    std::string tail = " default:0 defaultSystemSet:true";
    // after the nth command's answer (another writer), with the lock held
    std::function<void(size_t n)> after;
    // writes the guest refuses (settings put's error instead of the read-back)
    int refuse = 0;
    // adbd runs as root (adb root): its shell's uid is 0, whose writes
    // SettingsProvider names root; the image's su takes a command to
    // another uid (none: the shell's error for su)
    bool root = false;
    bool su = true;

    void set(const std::string& v, const std::string& pkg)
    {
        std::lock_guard lock(mu);
        value = v;
        package = pkg;
    }

    GuestKeyboard::Shell shell()
    {
        return [this](const std::string& command, std::chrono::milliseconds timeout, const std::atomic<bool>& cancel,
                      std::string* output, std::string* why) {
            Reply r;
            std::unique_lock lock(mu);
            commands.push_back(command);
            if (!script.empty()) {
                r = script.front();
                script.pop_front();
            }
            cv.notify_all();
            if (r.block) {
                released = false;
                const auto deadline = Clock::now() + timeout;
                while (!released && !cancel.load() && Clock::now() < deadline) cv.wait_for(lock, 10ms);
                if (cancel.load()) {
                    *why = "cancelled";
                    return false;
                }
                if (!released) {
                    *why = "no answer within " + std::to_string(timeout.count()) + " ms";
                    return false;
                }
            }
            if (!r.ok) {
                *why = r.why;
                return false;
            }
            if (r.output.empty()) r.output = answer(command);
            if (after) after(commands.size());
            if (r.lost) {
                *why = r.why;
                return false;
            }
            *output = r.output;
            return true;
        };
    }

    // A decision as the guest's shell runs it (the lock held)
    std::string answer(const std::string& command)
    {
        if (command != kGuest && command != kHost) return "?\n";
        std::string out = value + "\n";
        std::string line;
        if (value != "null") line = "_id:115 name:show_ime_with_hard_keyboard pkg:" + package + " value:" + value + tail;
        out += line + "\n";
        const bool write = command == kGuest ? value != "1" : value == "1" && host_case_matches(command, line);
        if (!write) return out;
        if (refuse > 0) {
            refuse--;
            return out + kRefused + "\n";
        }
        const bool as_shell = !root || puts_as_shell(command);
        if (root && as_shell && !su) return out + kNoSu + "\n";
        value = command == kGuest ? "1" : "0";
        package = as_shell ? "com.android.shell" : "root";
        return out + value + "\n";
    }

    void release()
    {
        std::lock_guard lock(mu);
        released = true;
        cv.notify_all();
    }

    bool wait_commands(size_t n, std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, timeout, [&] { return commands.size() >= n; });
    }

    std::vector<std::string> sent()
    {
        std::lock_guard lock(mu);
        return commands;
    }
    std::string last()
    {
        std::lock_guard lock(mu);
        return commands.empty() ? std::string("(none)") : commands.back();
    }
    std::string now()
    {
        std::lock_guard lock(mu);
        return value + " by " + package;
    }
};

struct Logs {
    std::mutex mu;
    std::vector<std::string> lines;

    std::function<void(const std::string&)> sink()
    {
        return [this](const std::string& l) {
            std::lock_guard lock(mu);
            lines.push_back(l);
        };
    }
    bool has(const std::string& part)
    {
        std::lock_guard lock(mu);
        for (const auto& l : lines) {
            if (l.find(part) != std::string::npos) return true;
        }
        return false;
    }
    bool wait(const std::string& part, std::chrono::milliseconds timeout)
    {
        const auto deadline = Clock::now() + timeout;
        while (!has(part)) {
            if (Clock::now() >= deadline) return false;
            std::this_thread::sleep_for(5ms);
        }
        return true;
    }
    void dump()
    {
        std::lock_guard lock(mu);
        for (const auto& l : lines) std::fprintf(stderr, "  log: %s\n", l.c_str());
    }
};

GuestKeyboard::Options options(FakeGuest& guest, Logs& logs)
{
    GuestKeyboard::Options o;
    o.shell = guest.shell();
    o.log = logs.sink();
    o.tries = 3;
    o.timeout = 2000ms;
    o.retry = 20ms;
    return o;
}

ImeSetting setting(const char* value, const char* package) { return ImeSetting{value, package}; }

}  // namespace

TEST(vm_values)
{
    CHECK(keyboard_from(VAN_VM_KEYBOARD_DEFAULT) == Keyboard::unset);
    CHECK(keyboard_from(VAN_VM_KEYBOARD_HOST) == Keyboard::host);
    CHECK(keyboard_from(VAN_VM_KEYBOARD_GUEST) == Keyboard::guest);
    CHECK(!keyboard_from(3));
    CHECK(!keyboard_from(UINT32_MAX));
}

TEST(commands_and_outputs)
{
    CHECK_EQ(decision_command(Keyboard::guest), kGuest);
    CHECK_EQ(decision_command(Keyboard::host), kHost);
    CHECK(decision_command(Keyboard::unset).empty());
    const std::string image = "_id:26 name:show_ime_with_hard_keyboard pkg:android value:0 default:0";
    const std::string shells = "_id:115 name:show_ime_with_hard_keyboard pkg:com.android.shell value:1 default:0";
    const std::string roots = "_id:116 name:show_ime_with_hard_keyboard pkg:root value:1 default:0";
    Decision d;
    // nothing written: the setting, no read-back
    REQUIRE(parse_decision("0\n" + image + "\n", &d));
    CHECK_EQ(d.before.value, std::string("0"));
    CHECK_EQ(d.before.package, std::string("android"));
    CHECK(!d.after);
    CHECK(decision_done(Keyboard::host, d));
    CHECK(!decision_done(Keyboard::guest, d));
    // the guest's 1 over the image's 0, read back
    REQUIRE(parse_decision("0\n" + image + "\n1\n", &d));
    CHECK(d.after == std::string("1"));
    CHECK(decision_done(Keyboard::guest, d));
    CHECK(!decision_done(Keyboard::host, d));
    // the host's 0 over the shell's 1 (carriage returns dropped)
    REQUIRE(parse_decision("1\r\n" + shells + "\r\n0\r\n", &d));
    CHECK_EQ(d.before.package, std::string("com.android.shell"));
    CHECK(decision_done(Keyboard::host, d));
    CHECK(!decision_done(Keyboard::guest, d));
    REQUIRE(parse_decision("1\n" + shells + "\n", &d));
    CHECK(decision_done(Keyboard::guest, d));
    CHECK(!decision_done(Keyboard::host, d));
    // another writer's 1: left by both, a write is not what was asked
    REQUIRE(parse_decision("1\n" + roots + "\n", &d));
    CHECK(decision_done(Keyboard::guest, d));
    CHECK(decision_done(Keyboard::host, d));
    REQUIRE(parse_decision("1\n" + roots + "\n0\n", &d));
    CHECK(!decision_done(Keyboard::host, d));
    // never set: no line
    REQUIRE(parse_decision("null\n\n1\n", &d));
    CHECK_EQ(d.before.value, std::string("null"));
    CHECK(d.before.package.empty());
    CHECK(decision_done(Keyboard::guest, d));
    // a write the guest refused, or a read-back of another value
    REQUIRE(parse_decision("0\n" + image + "\n" + kRefused + "\n", &d));
    CHECK(!decision_done(Keyboard::guest, d));
    REQUIRE(parse_decision("0\n" + image + "\n0\n", &d));
    CHECK(!decision_done(Keyboard::guest, d));
    // not a decision's output
    CHECK(!parse_decision("", &d));
    CHECK(!parse_decision("0\n", &d));
    CHECK(!parse_decision("0\n" + image + "\n1\n1\n", &d));
    CHECK(!parse_decision("Error: unknown command\n\n", &d));
    CHECK(!parse_decision("\n" + image + "\n", &d));
}

TEST(read_parsed)
{
    ImeSetting s;
    // as the build server's guest gave it (API 37.0 r6): the image's 0
    REQUIRE(parse_read("0\n_id:26 name:show_ime_with_hard_keyboard pkg:android value:0 default:0 "
                       "defaultSystemSet:true notPreservedInRestore\n",
                       &s));
    CHECK_EQ(s.value, std::string("0"));
    CHECK_EQ(s.package, std::string("android"));
    REQUIRE(parse_read("1\r\n_id:115 name:show_ime_with_hard_keyboard pkg:com.android.shell value:1 default:0 "
                       "defaultSystemSet:true\r\n",
                       &s));
    CHECK_EQ(s.value, std::string("1"));
    CHECK_EQ(s.package, std::string("com.android.shell"));
    // more lines after the setting's (dumpsys's complaint about the pipe
    // grep closed early, when its stderr reaches the output)
    REQUIRE(parse_read("0\n_id:26 name:show_ime_with_hard_keyboard pkg:android value:0 default:0\n"
                       "Failed to write while dumping service settings: Broken pipe\n",
                       &s));
    CHECK_EQ(s.package, std::string("android"));
    // never set: no line
    REQUIRE(parse_read("null\n", &s));
    CHECK_EQ(s.value, std::string("null"));
    CHECK(s.package.empty());
    // a line of another value (changed between the get and the dumpsys)
    // or another setting: no writer
    REQUIRE(parse_read("1\n_id:9 name:show_ime_with_hard_keyboard pkg:com.android.shell value:0 default:0\n", &s));
    CHECK_EQ(s.value, std::string("1"));
    CHECK(s.package.empty());
    REQUIRE(parse_read("1\n_id:9 name:show_ime_with_hard_keyboard_x pkg:com.android.shell value:1\n", &s));
    CHECK(s.package.empty());
    REQUIRE(parse_read("1\n_id:9 name:show_ime_with_hard_keyboard pkg: value:1\n", &s));
    CHECK(s.package.empty());
    // not one value
    CHECK(!parse_read("", &s));
    CHECK(!parse_read("\n", &s));
    CHECK(!parse_read("Error: unknown command\n", &s));
}

TEST(decision_table)
{
    // never chosen: nothing, whatever the guest has
    CHECK(keyboard_step(Keyboard::unset, setting("1", "com.android.shell")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::unset, setting("0", "android")) == KeyboardStep::none);
    // the guest's: 1 unless it is 1, whoever set it
    CHECK(keyboard_step(Keyboard::guest, setting("0", "android")) == KeyboardStep::write_1);
    CHECK(keyboard_step(Keyboard::guest, setting("0", "com.android.shell")) == KeyboardStep::write_1);
    CHECK(keyboard_step(Keyboard::guest, setting("0", kSettings)) == KeyboardStep::write_1);
    CHECK(keyboard_step(Keyboard::guest, setting("null", "")) == KeyboardStep::write_1);
    CHECK(keyboard_step(Keyboard::guest, setting("1", "com.android.shell")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::guest, setting("1", kSettings)) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::guest, setting("1", "")) == KeyboardStep::none);
    // the host's: 0 only over the shell's 1 (the runtime's)
    CHECK(keyboard_step(Keyboard::host, setting("1", "com.android.shell")) == KeyboardStep::write_0);
    CHECK(keyboard_step(Keyboard::host, setting("1", kSettings)) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::host, setting("1", "root")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::guest, setting("1", "root")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::guest, setting("0", "root")) == KeyboardStep::write_1);
    CHECK(keyboard_step(Keyboard::host, setting("1", "android")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::host, setting("1", "")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::host, setting("0", "com.android.shell")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::host, setting("0", "android")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::host, setting("null", "")) == KeyboardStep::none);
    CHECK(keyboard_step(Keyboard::host, setting("2", "com.android.shell")) == KeyboardStep::none);
}

TEST(never_chosen_touches_nothing)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::unset);
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent().empty());
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: untouched (no keyboard chosen)"));
    // the same again: nothing at all
    w.set(Keyboard::unset);
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent().empty());
    w.stop();
    // a user's 1 (from the guest's Settings, or a shell's) is never read
    FakeGuest users;
    users.set("1", "com.android.shell");
    GuestKeyboard u(options(users, logs), Keyboard::unset);
    u.ready();
    REQUIRE(u.idle_within(5000ms));
    CHECK(users.sent().empty());
    CHECK_EQ(users.now(), std::string("1 by com.android.shell"));
}

TEST(nothing_before_the_boot)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::guest);
    w.set(Keyboard::host);
    w.set(Keyboard::guest);
    std::this_thread::sleep_for(100ms);
    CHECK(guest.sent().empty());
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest}));
    w.stop();
}

TEST(guest_then_host)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::guest);
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    auto sent = guest.sent();
    CHECK(sent == (std::vector<std::string>{kGuest}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard = 1 (the guest's keyboard; it was 0)"));
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    // the host's, live: the shell's 1 back to 0
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    sent = guest.sent();
    CHECK(sent == (std::vector<std::string>{kGuest, kHost}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard = 0 (the host's keyboard; the runtime's 1 undone)"));
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    // the guest's again: 1; a later run (a reboot, a new start) with the
    // guest's keyboard finds the 1 and leaves it
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.sent().size(), size_t{3});
    w.stop();
    const auto c = w.counts();
    CHECK_EQ(c.commands, 3u);
    CHECK_EQ(c.writes, 3u);
    CHECK_EQ(c.failed, 0u);
    GuestKeyboard again(options(guest, logs), Keyboard::guest);
    again.ready();
    REQUIRE(again.idle_within(5000ms));
    sent = guest.sent();
    REQUIRE(sent.size() == 4u);
    CHECK_EQ(sent[3], kGuest);
    CHECK_EQ(again.counts().writes, 0u);
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: 1 already (the guest's keyboard; set by "
                   "com.android.shell, left as it is)"));
    again.stop();
    // ... and a run with the host's keyboard undoes it
    GuestKeyboard host(options(guest, logs), Keyboard::host);
    host.ready();
    REQUIRE(host.idle_within(5000ms));
    CHECK_EQ(guest.last(), kHost);
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    host.stop();
    if (rt_test::failures()) logs.dump();
}

// The user's own 1 (another writer's: the guest's Settings, on an image
// that has its toggle, names com.android.settings): the guest's keyboard
// leaves it, the host's leaves it 1; a 0 of theirs becomes the runtime's
// 1 with the guest's keyboard, and its 0 again with the host's
TEST(users_own_toggle_left_alone)
{
    FakeGuest guest;
    Logs logs;
    guest.set("1", kSettings);
    GuestKeyboard w(options(guest, logs), Keyboard::host);
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kHost}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: untouched (the host's keyboard; its 1 was set by "
                   "com.android.settings, not the runtime)"));
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kHost, kGuest}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: 1 already (the guest's keyboard; set by "
                   "com.android.settings, left as it is)"));
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.sent().size(), size_t{3});
    CHECK_EQ(guest.now(), std::string("1 by com.android.settings"));
    CHECK_EQ(w.counts().writes, 0u);
    // the user turns it off in the guest's Settings: the guest's keyboard
    // then writes 1 (the shell's), the host's undoes it
    guest.set("0", kSettings);
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kHost, kGuest, kHost, kGuest, kHost}));
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    // the user turns it on over the runtime's 1: theirs from then on
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    guest.set("1", kSettings);
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.last(), kHost);
    CHECK_EQ(guest.now(), std::string("1 by com.android.settings"));
    CHECK_EQ(w.counts().failed, 0u);
    w.stop();
    // a run with the host's keyboard and the user's 0: nothing to write
    guest.set("0", kSettings);
    const size_t before = guest.sent().size();
    GuestKeyboard h(options(guest, logs), Keyboard::host);
    h.ready();
    REQUIRE(h.idle_within(5000ms));
    CHECK_EQ(guest.sent().size(), before + 1);
    CHECK_EQ(guest.last(), kHost);
    CHECK_EQ(guest.now(), std::string("0 by com.android.settings"));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: untouched (the host's keyboard; it is 0)"));
    h.stop();
    if (rt_test::failures()) logs.dump();
}

// Another writer's 1 (root's, as `su 0 settings put`) that lands right
// after the worker's first command of a decision is never written over:
// the decision's condition and its write are one guest command
TEST(another_writer_right_after_the_first_command)
{
    Logs logs;
    // the host's keyboard over the runtime's 1 of an earlier run
    FakeGuest host;
    host.set("1", "com.android.shell");
    {
        std::lock_guard lock(host.mu);
        host.after = [&host](size_t n) {
            if (n == 1) host.value = "1", host.package = "root";
        };
    }
    GuestKeyboard h(options(host, logs), Keyboard::host);
    h.ready();
    REQUIRE(h.idle_within(5000ms));
    CHECK(host.sent() == (std::vector<std::string>{kHost}));
    CHECK_EQ(host.now(), std::string("1 by root"));
    h.stop();
    // the guest's keyboard over the image's 0
    FakeGuest guest;
    {
        std::lock_guard lock(guest.mu);
        guest.after = [&guest](size_t n) {
            if (n == 1) guest.value = "1", guest.package = "root";
        };
    }
    GuestKeyboard g(options(guest, logs), Keyboard::guest);
    g.ready();
    REQUIRE(g.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest}));
    CHECK_EQ(guest.now(), std::string("1 by root"));
    g.stop();
    if (rt_test::failures()) logs.dump();
}

// A 1 whose writer the read could not name (a line of another value, a
// changed format) is left by the host's keyboard: never undo what may be
// the user's
// adbd as root (adb root, which a computer allowed on ADB over the
// network may ask for): the runtime's puts still run as the shell's uid,
// so its 1 is the shell's and the host's keyboard undoes it, each
// decision still one command; without su to run it so, nothing is
// written (root's 1 would stay) and the decision is retried, logged and
// given up until the next change
TEST(adbd_as_root_writes_as_the_shell)
{
    FakeGuest guest;
    guest.root = true;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::guest);
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard = 1 (the guest's keyboard; it was 0)"));
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest, kHost}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard = 0 (the host's keyboard; the runtime's 1 undone)"));
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    CHECK_EQ(w.counts().commands, 2u);
    CHECK_EQ(w.counts().writes, 2u);
    w.stop();

    FakeGuest nosu;
    nosu.root = true;
    nosu.su = false;
    Logs nlogs;
    GuestKeyboard n(options(nosu, nlogs), Keyboard::guest);
    n.ready();
    REQUIRE(n.idle_within(5000ms));
    CHECK(nosu.sent() == std::vector<std::string>(3, kGuest));
    CHECK(nlogs.has("guest setting show_ime_with_hard_keyboard: try 1: the guest's settings gave '0 | _id:115 "
                    "name:show_ime_with_hard_keyboard pkg:android value:0 default:0 defaultSystemSet:true | " +
                    kNoSu + "'"));
    CHECK(nlogs.has("guest setting show_ime_with_hard_keyboard: not applied after 3 tries"));
    CHECK_EQ(nosu.now(), std::string("0 by android"));
    CHECK_EQ(n.counts().writes, 0u);
    CHECK_EQ(n.counts().failed, 1u);
    // adbd as the shell again (adb unroot): the next change applies it
    {
        std::lock_guard lock(nosu.mu);
        nosu.root = false;
    }
    n.set(Keyboard::host);
    n.set(Keyboard::guest);
    REQUIRE(n.idle_within(5000ms));
    CHECK_EQ(nosu.now(), std::string("1 by com.android.shell"));
    n.stop();
    if (rt_test::failures()) {
        logs.dump();
        nlogs.dump();
    }
}

TEST(unknown_writer_left)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::host);
    {
        std::lock_guard lock(guest.mu);
        guest.script.push_back(FakeGuest::Reply{
            true, "1\n_id:9 name:show_ime_with_hard_keyboard pkg:com.android.shell value:0 default:0\n", "", false});
    }
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kHost}));
    CHECK(logs.has("its 1 was set by an unknown writer, not the runtime"));
    w.stop();
}

// A row without a default (dumpsys prints its fields up to its value, as
// after `settings delete` and the shell's writes since; API 37.0 r6): the
// host's keyboard still undoes the shell's 1 and leaves another writer's,
// the guest's writes 1 over the 0
TEST(a_row_without_a_default)
{
    FakeGuest guest;
    Logs logs;
    {
        std::lock_guard lock(guest.mu);
        guest.tail = "";
    }
    guest.set("1", "com.android.shell");
    GuestKeyboard w(options(guest, logs), Keyboard::host);
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kHost}));
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard = 0 (the host's keyboard; the runtime's 1 undone)"));
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kHost, kGuest, kHost}));
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    // the field after the value that the first write after a delete leaves
    {
        std::lock_guard lock(guest.mu);
        guest.tail = " notPreservedInRestore";
    }
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    // another writer's 1 on such a row: left
    {
        std::lock_guard lock(guest.mu);
        guest.tail = "";
    }
    guest.set("1", "root");
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.now(), std::string("1 by root"));
    const auto c = w.counts();
    CHECK_EQ(c.failed, 0u);
    CHECK_EQ(c.writes, 5u);
    CHECK(!logs.has("not applied after"));
    w.stop();
    if (rt_test::failures()) logs.dump();
}

// A decision the guest never answers: given up after its tries, nothing
// written; the next change tries again
TEST(decision_given_up)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::guest);
    {
        std::lock_guard lock(guest.mu);
        for (int i = 0; i < 3; i++)
            guest.script.push_back(FakeGuest::Reply{false, "", "the guest did not accept vsock port 5555", false});
    }
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == std::vector<std::string>(3, kGuest));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: not applied after 3 tries"));
    CHECK_EQ(w.counts().failed, 1u);
    CHECK_EQ(guest.now(), std::string("0 by android"));
    w.set(Keyboard::host);
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.last(), kGuest);
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    w.stop();
}

TEST(failures_retried_and_logged)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard::Options o = options(guest, logs);
    o.timeout = 100ms;
    GuestKeyboard w(std::move(o), Keyboard::guest);
    {
        // adbd not up yet twice (a refused connection, a silent one), then
        // the decision
        std::lock_guard lock(guest.mu);
        guest.script.push_back(FakeGuest::Reply{false, "", "the guest did not accept vsock port 5555", false});
        guest.script.push_back(FakeGuest::Reply{true, "", "", true});
    }
    const auto t0 = Clock::now();
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(Clock::now() - t0 < 2000ms);
    CHECK(guest.sent() == (std::vector<std::string>{kGuest, kGuest, kGuest}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: try 1: the guest did not accept vsock port 5555"));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: try 2: no answer within 100 ms"));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard = 1 (the guest's keyboard; it was 0)"));
    // the guest refuses the write each time: given up after 3 tries
    {
        std::lock_guard lock(guest.mu);
        guest.refuse = 3;
    }
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest, kGuest, kGuest, kHost, kHost, kHost}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: try 3: the guest's settings gave '1 | _id:115 "
                   "name:show_ime_with_hard_keyboard pkg:com.android.shell value:1 default:0 defaultSystemSet:true | " +
                   kRefused + "'"));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: not applied after 3 tries"));
    const auto c = w.counts();
    CHECK_EQ(c.failed, 1u);
    CHECK_EQ(c.writes, 1u);
    CHECK_EQ(c.commands, 6u);
    // the 1 is still the shell's: the next change to the host's undoes it
    w.set(Keyboard::guest);
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK_EQ(guest.last(), kHost);
    CHECK_EQ(guest.now(), std::string("0 by com.android.shell"));
    w.stop();
    if (rt_test::failures()) logs.dump();
}

// The answer lost after the guest wrote: the next try decides anew and
// finds the write done (nothing written twice)
TEST(a_lost_answer_is_decided_again)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::guest);
    {
        std::lock_guard lock(guest.mu);
        FakeGuest::Reply lost;
        lost.lost = true;
        lost.why = "the guest closed the stream";
        guest.script.push_back(lost);
    }
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest, kGuest}));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: try 1: the guest closed the stream"));
    CHECK(logs.has("guest setting show_ime_with_hard_keyboard: 1 already (the guest's keyboard; set by "
                   "com.android.shell, left as it is)"));
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    CHECK_EQ(w.counts().failed, 0u);
    w.stop();
}

TEST(changes_coalesce)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::unset);
    // before the boot completed: only the last one
    for (Keyboard k : {Keyboard::guest, Keyboard::host, Keyboard::guest, Keyboard::host, Keyboard::guest}) w.set(k);
    w.ready();
    REQUIRE(w.idle_within(5000ms));
    CHECK(guest.sent() == (std::vector<std::string>{kGuest}));
    // while a command runs: it ends, then only the last change is applied
    {
        std::lock_guard lock(guest.mu);
        guest.script.push_back(FakeGuest::Reply{true, "", "", true});
    }
    w.set(Keyboard::host);
    REQUIRE(guest.wait_commands(2, 5000ms));
    for (Keyboard k : {Keyboard::guest, Keyboard::unset, Keyboard::guest}) w.set(k);
    std::this_thread::sleep_for(50ms);
    CHECK_EQ(guest.sent().size(), size_t{2});
    guest.release();
    REQUIRE(w.idle_within(5000ms));
    // the host's decision ran to its end in the guest (its 0), then the
    // last change: the guest's 1 again
    CHECK(guest.sent() == (std::vector<std::string>{kGuest, kHost, kGuest}));
    CHECK_EQ(guest.now(), std::string("1 by com.android.shell"));
    w.stop();
}

TEST(change_during_a_retry_takes_over)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard::Options o = options(guest, logs);
    o.retry = 3000ms;
    GuestKeyboard w(std::move(o), Keyboard::guest);
    {
        // a decision that fails once
        std::lock_guard lock(guest.mu);
        guest.script.push_back(FakeGuest::Reply{false, "", "the guest did not accept vsock port 5555", false});
    }
    w.ready();
    REQUIRE(logs.wait("try 1:", 5000ms));
    const auto t0 = Clock::now();
    w.set(Keyboard::host);
    REQUIRE(w.idle_within(5000ms));
    CHECK(Clock::now() - t0 < 1000ms);
    // the host's keyboard finds the image's 0: nothing to undo
    CHECK(guest.sent() == (std::vector<std::string>{kGuest, kHost}));
    CHECK_EQ(guest.now(), std::string("0 by android"));
    w.stop();
}

TEST(stop_in_the_middle_of_a_decision)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard::Options o = options(guest, logs);
    o.timeout = 60000ms;
    GuestKeyboard w(std::move(o), Keyboard::guest);
    {
        // a decision that does not end
        std::lock_guard lock(guest.mu);
        guest.script.push_back(FakeGuest::Reply{true, "", "", true});
    }
    w.ready();
    REQUIRE(guest.wait_commands(1, 5000ms));
    CHECK_EQ(guest.last(), kGuest);
    const auto t0 = Clock::now();
    w.stop();
    CHECK(Clock::now() - t0 < 1000ms);
    CHECK_EQ(w.counts().writes, 0u);
    CHECK(!logs.has("not applied after"));
    // nothing after the stop
    w.set(Keyboard::host);
    w.ready();
    std::this_thread::sleep_for(50ms);
    CHECK_EQ(guest.sent().size(), size_t{1});
    // stopped before the boot completed: nothing at all
    FakeGuest idle;
    GuestKeyboard s(options(idle, logs), Keyboard::guest);
    s.stop();
    s.ready();
    std::this_thread::sleep_for(50ms);
    CHECK(idle.sent().empty());
}

// cancel() (a run that could not stop): it returns at once, the decision
// in progress ends, nothing runs after it, and a later stop() joins at once
TEST(cancel_in_the_middle_of_a_decision)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard::Options o = options(guest, logs);
    o.timeout = 60000ms;
    GuestKeyboard w(std::move(o), Keyboard::guest);
    {
        std::lock_guard lock(guest.mu);
        guest.script.push_back(FakeGuest::Reply{true, "", "", true});
    }
    w.ready();
    REQUIRE(guest.wait_commands(1, 5000ms));
    auto t0 = Clock::now();
    w.cancel();
    CHECK(Clock::now() - t0 < 100ms);
    w.set(Keyboard::host);
    std::this_thread::sleep_for(200ms);
    CHECK_EQ(guest.sent().size(), size_t{1});
    CHECK_EQ(w.counts().writes, 0u);
    CHECK(!logs.has("not applied after"));
    t0 = Clock::now();
    w.stop();
    CHECK(Clock::now() - t0 < 100ms);
    CHECK_EQ(guest.now(), std::string("0 by android"));
    // in a retry's wait: no next try
    FakeGuest failing;
    GuestKeyboard::Options f = options(failing, logs);
    f.retry = 3000ms;
    GuestKeyboard r(std::move(f), Keyboard::guest);
    {
        std::lock_guard lock(failing.mu);
        failing.script.push_back(FakeGuest::Reply{false, "", "the guest did not accept vsock port 5555", false});
    }
    r.ready();
    REQUIRE(failing.wait_commands(1, 5000ms));
    r.cancel();
    r.set(Keyboard::host);
    std::this_thread::sleep_for(200ms);
    CHECK_EQ(failing.sent().size(), size_t{1});
    // before the boot completed: no thread at all
    FakeGuest idle;
    GuestKeyboard s(options(idle, logs), Keyboard::guest);
    s.cancel();
    s.ready();
    std::this_thread::sleep_for(50ms);
    CHECK(idle.sent().empty());
}

// set() from several threads while the worker runs and the run stops:
// every call returns at once, the last change wins
TEST(changes_from_threads)
{
    FakeGuest guest;
    Logs logs;
    GuestKeyboard w(options(guest, logs), Keyboard::host);
    w.ready();
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; t++) {
        threads.emplace_back([&w, &go, t] {
            while (!go.load()) std::this_thread::yield();
            for (int i = 0; i < 200; i++) w.set((i + t) % 2 ? Keyboard::guest : Keyboard::host);
        });
    }
    go.store(true);
    for (auto& t : threads) t.join();
    w.set(Keyboard::guest);
    REQUIRE(w.idle_within(10000ms));
    CHECK_EQ(guest.now().substr(0, 1), std::string("1"));
    std::thread late([&w] {
        for (int i = 0; i < 100; i++) w.set(i % 2 ? Keyboard::guest : Keyboard::host);
    });
    w.stop();
    late.join();
}
