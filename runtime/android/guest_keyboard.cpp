// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's keyboard and its worker (guest_keyboard.h).
#include "guest_keyboard.h"

#include <utility>

namespace van::runtime::android {

namespace {

std::string_view trimmed(std::string_view s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

std::string_view first_line(std::string_view s)
{
    const size_t nl = s.find('\n');
    return trimmed(nl == std::string_view::npos ? s : s.substr(0, nl + 1));
}

// One value: no space, no line break, not empty
bool one_value(std::string_view v)
{
    return !v.empty() && v.find_first_of(" \t\r\n") == std::string_view::npos;
}

}  // namespace

std::optional<Keyboard> keyboard_from(uint32_t value)
{
    switch (value) {
    case static_cast<uint32_t>(Keyboard::unset):
        return Keyboard::unset;
    case static_cast<uint32_t>(Keyboard::host):
        return Keyboard::host;
    case static_cast<uint32_t>(Keyboard::guest):
        return Keyboard::guest;
    default:
        return std::nullopt;
    }
}

const char* keyboard_name(Keyboard keyboard)
{
    switch (keyboard) {
    case Keyboard::unset:
        return "the host's (not chosen)";
    case Keyboard::host:
        return "the host's";
    case Keyboard::guest:
        return "the guest's";
    }
    return "?";
}

std::string read_command()
{
    const std::string name(kImeSetting);
    // dumpsys's complaint about the pipe grep closes early stays out
    return "settings get secure " + name + " && dumpsys settings 2>/dev/null | grep -m 1 ' name:" + name + " '";
}

bool parse_read(std::string_view output, ImeSetting* out)
{
    const std::string_view value = first_line(output);
    if (!one_value(value)) return false;
    ImeSetting s;
    s.value = std::string(value);
    // "_id:<n> name:<name> pkg:<package> value:<value> default:<d> ...":
    // its package, when its value is the one read
    const size_t nl = output.find('\n');
    const std::string_view line = nl == std::string_view::npos ? std::string_view{} : first_line(output.substr(nl + 1));
    std::string_view name, package, dumped;
    bool have_value = false;
    size_t at = 0;
    while (at < line.size()) {
        size_t sp = line.find(' ', at);
        if (sp == std::string_view::npos) sp = line.size();
        const std::string_view word = line.substr(at, sp - at);
        if (word.substr(0, 5) == "name:") name = word.substr(5);
        else if (word.substr(0, 4) == "pkg:") package = word.substr(4);
        else if (word.substr(0, 6) == "value:" && !have_value) {
            dumped = word.substr(6);
            have_value = true;
        }
        at = sp + 1;
    }
    if (name == kImeSetting && have_value && dumped == value && one_value(package)) s.package = std::string(package);
    *out = std::move(s);
    return true;
}

std::string write_command(std::string_view value)
{
    const std::string where = "secure " + std::string(kImeSetting);
    return "settings put " + where + " " + std::string(value) + " && settings get " + where;
}

bool read_back(std::string_view output, std::string_view value) { return trimmed(output) == value; }

KeyboardStep keyboard_step(Keyboard want, const ImeSetting& now)
{
    switch (want) {
    case Keyboard::unset:
        return KeyboardStep::none;
    case Keyboard::guest:
        return now.value == "1" ? KeyboardStep::none : KeyboardStep::write_1;
    case Keyboard::host:
        return now.value == "1" && now.package == kShellPackage ? KeyboardStep::write_0 : KeyboardStep::none;
    }
    return KeyboardStep::none;
}

// ---- the worker ----

GuestKeyboard::GuestKeyboard(Options options, Keyboard keyboard) : o_(std::move(options)), keyboard_(keyboard)
{
    if (o_.tries < 1) o_.tries = 1;
}

GuestKeyboard::~GuestKeyboard() { stop(); }

void GuestKeyboard::log(const std::string& line)
{
    if (o_.log) o_.log(line);
}

void GuestKeyboard::set(Keyboard keyboard)
{
    {
        std::lock_guard lock(mu_);
        if (keyboard == keyboard_) return;
        keyboard_ = keyboard;
        generation_++;
    }
    cv_.notify_all();
}

void GuestKeyboard::ready()
{
    std::lock_guard lock(mu_);
    if (ready_ || stopping_) return;
    ready_ = true;
    auto body = [this] { run(); };
    thread_ = o_.start_thread ? o_.start_thread(body) : std::thread(body);
}

void GuestKeyboard::stop()
{
    {
        std::lock_guard lock(mu_);
        stopping_ = true;
        cancel_.store(true);
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool GuestKeyboard::pending_locked() const { return ready_ && applied_ != generation_; }

bool GuestKeyboard::idle_within(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mu_);
    return cv_.wait_for(lock, timeout, [this] { return ready_ && !busy_ && !pending_locked(); });
}

GuestKeyboard::Counts GuestKeyboard::counts()
{
    std::lock_guard lock(mu_);
    return counts_;
}

void GuestKeyboard::run()
{
    std::unique_lock lock(mu_);
    for (;;) {
        cv_.wait(lock, [this] { return stopping_ || pending_locked(); });
        if (stopping_) break;
        busy_ = true;
        const Keyboard want = keyboard_;
        const uint64_t generation = generation_;
        lock.unlock();
        job(want, generation);
        lock.lock();
        busy_ = false;
        cv_.notify_all();
    }
    busy_ = false;
    cv_.notify_all();
}

GuestKeyboard::Outcome GuestKeyboard::attempt(const std::string& command, const char* verb, uint64_t generation,
                                              const std::function<bool(std::string_view)>& accept,
                                              std::string* output)
{
    const std::string what = "guest setting " + std::string(kImeSetting);
    for (int i = 0; i < o_.tries; i++) {
        {
            std::unique_lock lock(mu_);
            if (i) cv_.wait_for(lock, o_.retry, [&] { return stopping_ || generation_ != generation; });
            if (stopping_) return Outcome::stopped;
            if (generation_ != generation) return Outcome::superseded;
            counts_.commands++;
        }
        std::string out, why;
        if (!o_.shell(command, o_.timeout, cancel_, &out, &why)) {
            if (cancel_.load()) return Outcome::stopped;
            log(what + ": try " + std::to_string(i + 1) + ": " + why);
            continue;
        }
        if (!accept(out)) {
            std::string shown(trimmed(out));
            for (char& c : shown) {
                if (c == '\n' || c == '\r') c = ' ';
            }
            if (shown.size() > 96) shown.resize(96);
            log(what + ": try " + std::to_string(i + 1) + ": the guest's settings gave '" + shown + "'");
            continue;
        }
        *output = std::move(out);
        return Outcome::done;
    }
    {
        std::lock_guard lock(mu_);
        counts_.failed++;
    }
    log(what + ": not " + verb + " after " + std::to_string(o_.tries) + " tries");
    return Outcome::failed;
}

void GuestKeyboard::job(Keyboard want, uint64_t generation)
{
    const std::string what = "guest setting " + std::string(kImeSetting);
    // done (or given up) for this generation: the next change or run tries again
    auto finish = [&] {
        std::lock_guard lock(mu_);
        if (applied_ < generation) applied_ = generation;
    };
    if (want == Keyboard::unset) {
        log(what + ": untouched (no keyboard chosen)");
        finish();
        return;
    }
    std::string out;
    ImeSetting now;
    Outcome r = attempt(read_command(), "read", generation,
                        [&now](std::string_view o) { return parse_read(o, &now); }, &out);
    if (r == Outcome::failed) finish();
    if (r != Outcome::done) return;
    const std::string by = now.package.empty() ? std::string("an unknown writer") : now.package;
    const KeyboardStep step = keyboard_step(want, now);
    if (step == KeyboardStep::none) {
        if (want == Keyboard::guest) {
            log(what + ": 1 already (the guest's keyboard; set by " + by + ", left as it is)");
        } else if (now.value == "1") {
            log(what + ": untouched (the host's keyboard; its 1 was set by " + by + ", not the runtime)");
        } else {
            log(what + ": untouched (the host's keyboard; it is " + now.value + ")");
        }
        finish();
        return;
    }
    const std::string value = step == KeyboardStep::write_1 ? "1" : "0";
    r = attempt(write_command(value), "set", generation,
                [&value](std::string_view o) { return read_back(o, value); }, &out);
    if (r == Outcome::done) {
        {
            std::lock_guard lock(mu_);
            counts_.writes++;
        }
        log(what + (step == KeyboardStep::write_1 ? " = 1 (the guest's keyboard; it was " + now.value + ")"
                                                  : std::string(" = 0 (the host's keyboard; the runtime's 1 undone)")));
    }
    if (r == Outcome::done || r == Outcome::failed) finish();
}

}  // namespace van::runtime::android
