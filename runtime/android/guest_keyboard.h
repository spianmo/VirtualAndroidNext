// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's keyboard (van/vm.h, enum van_vm_keyboard; runtime/README.md,
// Guest settings): the host's or the guest's own input method, applied
// through Settings.Secure show_ime_with_hard_keyboard by one worker per
// run that talks to the guest's adbd (guest_adb.h) once the guest's boot
// completed. The board's virtio keyboard is a built-in hardware keyboard
// to Android (qwerty2.idc keyboard.builtIn = 1), so the image's input
// method keeps its view hidden on a focused field unless that setting is
// 1.
//
// The runtime keeps no record of its own: what it wrote is the guest's
// own fact, the package SettingsProvider names as the setting's last
// writer (dumpsys settings' "pkg:", kept across reboots): the runtime's
// writes go through the guest's shell (com.android.shell; as the shell's
// uid through the image's su where adbd runs as root, after adb root,
// whose own writes would be root's), the image's value on fresh data is 0
// by android, and any other writer is named as itself (root, an app, the
// guest's Settings on images that have the toggle; API 37's has none).
// So:
//
//   default (never chosen)  the setting is neither read nor written
//   guest's keyboard        read it; anything but 1 becomes 1 (a 1
//                           already there, whoever set it, is left: a
//                           write would make it the shell's)
//   host's keyboard         read it; a 1 the shell wrote becomes 0, any
//                           other value or writer is left (another
//                           writer's 1 stays theirs)
//
// A user's own "adb shell settings put" is the shell's too and looks like
// the runtime's. Each decision is one shell command: it reads the value
// and its writer, writes only where the decision's condition holds in the
// guest at that moment and reads the write back, so another writer's
// change between a read and a write of the host's is never written over
// (one between the guest's own check and its put, a fraction of a second,
// still is: Android's settings have no compare-and-set). Decisions are
// bounded and retried; changes coalesce (the last one wins); stop()
// cancels a command in progress and joins. Pure but for the shell, which
// the caller gives: unit-tested without a guest.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace van::runtime::android {

// The keyboard the guest's text fields get (van/vm.h's values)
enum class Keyboard : uint32_t {
    unset = 0,  // VAN_VM_KEYBOARD_DEFAULT: the host's, never chosen: the setting untouched
    host = 1,   // VAN_VM_KEYBOARD_HOST: the host's, chosen: the runtime's own 1 goes back to 0
    guest = 2,  // VAN_VM_KEYBOARD_GUEST: the guest's own input method shows itself
};
// The keyboard of a van/vm.h value; none for another
std::optional<Keyboard> keyboard_from(uint32_t value);
const char* keyboard_name(Keyboard keyboard);

inline constexpr std::string_view kImeSetting = "show_ime_with_hard_keyboard";
// The package of the guest's shell, through which the runtime writes,
// and its uid (Android's AID_SHELL), which each put runs as also where
// adbd runs as root
inline constexpr std::string_view kShellPackage = "com.android.shell";
inline constexpr unsigned kShellUid = 2000;

// The setting as the guest has it
struct ImeSetting {
    std::string value;    // settings get's: "0", "1", "null" when never set
    std::string package;  // its last writer (dumpsys settings' pkg:); "" when unknown
};

// The setting of its first two lines (settings get's value, then the
// setting's line of dumpsys settings: the first, user 0's secure table;
// empty when there is none), with the package of that line when it names
// the same value; false when the first line is not one value
bool parse_read(std::string_view output, ImeSetting* out);

// What a keyboard asks of the setting as the guest has it (never reached
// for unset, which reads nothing)
enum class KeyboardStep { none, write_1, write_0 };
KeyboardStep keyboard_step(Keyboard want, const ImeSetting& now);

// The one guest command of a decision of the guest's or the host's
// keyboard (unset runs none): the value and its dumpsys line, one line
// each, then, where keyboard_step()'s condition holds in the guest (the
// guest's: a value that is not 1; the host's: 1 on a line that names the
// shell, "pkg:com.android.shell value:1" at the line's end or before a
// space), the write (as kShellUid through su where the shell is root)
// and its read-back as a third line
std::string decision_command(Keyboard want);
// A decision's output: the setting before it, and the value read back
// after its write (none when it wrote nothing)
struct Decision {
    ImeSetting before;
    std::optional<std::string> after;
};
// Its lines (each line ending and carriage return dropped): false when
// there are fewer than two or more than three, or parse_read() refuses
// the first two
bool parse_decision(std::string_view output, Decision* out);
// The output is what keyboard_step() asks of the setting before: nothing
// written for none, else the value written read back
bool decision_done(Keyboard want, const Decision& decision);

// The worker: one thread per run, started once the guest's boot completed
// (ready()). Every call but stop() returns at once (a lock held for no
// I/O); stop() cancels a command in progress, which ends within
// guest_shell()'s 50 ms slice, and joins; cancel() does the same without
// the join.
class GuestKeyboard {
public:
    // The command run by the guest's shell (guest_shell()): true with its
    // output, false with the reason (also for a cancel)
    using Shell = std::function<bool(const std::string& command, std::chrono::milliseconds timeout,
                                     const std::atomic<bool>& cancel, std::string* output, std::string* why)>;
    struct Options {
        Shell shell;
        std::function<void(const std::string& line)> log;               // lines of the runtime log
        std::function<std::thread(std::function<void()>)> start_thread;  // the worker's (start_host_thread())
        int tries = 3;  // per decision, each up to timeout, retry apart
        std::chrono::milliseconds timeout{60000};
        std::chrono::milliseconds retry{5000};
    };

    GuestKeyboard(Options options, Keyboard keyboard);
    ~GuestKeyboard();
    GuestKeyboard(const GuestKeyboard&) = delete;
    GuestKeyboard& operator=(const GuestKeyboard&) = delete;

    // The keyboard chosen: the last call wins; one equal to the last one
    // set does nothing
    void set(Keyboard keyboard);
    // The guest's boot completed: the worker's thread starts (once)
    void ready();
    // The run ends: a command in progress is cancelled, the thread joined;
    // nothing runs after it
    void stop();
    // The run could not stop (its device runtime stays): as stop(), but
    // the thread, which ends within 50 ms, is joined only by a later stop()
    // or the destructor
    void cancel();

    // For the tests: nothing to apply and nothing in progress, within timeout
    bool idle_within(std::chrono::milliseconds timeout);
    struct Counts {
        unsigned commands = 0;  // shell commands run (each try)
        unsigned writes = 0;    // writes read back as asked
        unsigned failed = 0;    // decisions given up after their tries
    };
    Counts counts();

private:
    enum class Outcome { done, failed, superseded, stopped };
    void run();
    bool pending_locked() const;
    // A command with its tries, done once its output is accepted;
    // superseded when the keyboard changed meanwhile, stopped by stop()
    Outcome attempt(const std::string& command, uint64_t generation,
                    const std::function<bool(std::string_view)>& accept);
    void job(Keyboard want, uint64_t generation);
    void log(const std::string& line);

    Options o_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool ready_ = false;
    bool stopping_ = false;
    bool busy_ = false;
    Keyboard keyboard_;
    uint64_t generation_ = 1;  // of the last set() that changed it
    uint64_t applied_ = 0;     // the generation the worker finished
    std::atomic<bool> cancel_{false};
    std::thread thread_;
    Counts counts_;
};

}  // namespace van::runtime::android
