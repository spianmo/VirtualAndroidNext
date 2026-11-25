// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's emulation overlays (runtime/README.md, Host bridges;
// app/README.md, Guest screen): the display cutout an embedder that draws
// the display under a sensor housing tells the guest about. The embedder
// names overlays of the image in the boot's default overlays
// (androidboot.vendor.overlay.theme, a prepare `props` option: the
// framework's emulator cutout overlay, which Android's overlay manager then
// enables at the boot, and SystemUI's status bar padding, which has no
// category and so is not a default overlay the overlay manager enables);
// the guest keeps an enabled overlay enabled in its data. The window
// manager and SystemUI lay out with the overlays' state at the boot's start,
// except that the data's first boot lays out with the overlay manager's
// default overlays and SystemUI with what was enabled before it started:
// an overlay enabled later takes effect at the next boot. So, as early in
// the boot as the guest's overlay service answers, the extension enables
// the boot's overlays that are off and turns off those an earlier boot of
// this data named and this one does not (that takes effect at once), and
// boots the guest once more when an overlay was enabled too late for this
// boot. The record <instance>/guest-cutout has the overlays in effect for
// the data (in_effect: a change the overlay service refused is tried
// again at the next boot). Only overlays a boot named are touched; Developer options'
// Display cutout choices (another category) stay the user's.
//
// After the boot (Verify): the display service gets the cutout late in
// every boot, and the window manager learns of it only from its display
// listener, which drops a change that adds nothing but the cutout once the
// display's committed state reached it before; it then lays out with no
// cutout, and SystemUI's status bar is its default height, under the
// housing. So every boot whose overlays are in effect is checked once its
// boot completed, and a miss is repaired once by applying the framework's
// overlays again (kRepairCommand), which tells the window manager as well;
// neither leaves anything in the guest. A restart of the guest's framework
// in the same boot (its clipboard monitor connects again; no second boot
// completed) takes the same path: it is checked in the same way once its
// window manager enabled the screen (await_framework). The logic and the
// steps over a guest shell are here (run_verify, Io); the extension gives
// them the guest's adbd and its run (android_extension.cpp).
#pragma once

#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace van::runtime::android::cutout {

// The boot property that names default overlays
inline constexpr const char* kProperty = "androidboot.vendor.overlay.theme";

// The property's overlays (separated by ';'), in order, once each; an item
// that is not a package name ([A-Za-z0-9._], a letter first) is dropped
std::vector<std::string> overlays(const std::string& theme);

// The record of the overlays in effect for a userdata ("<device>:<inode>"):
// "<overlay>;<overlay> userdata=<id>\n"
std::string record_line(const std::vector<std::string>& overlays, const std::string& userdata);
// A record's overlays and userdata; false for a malformed one
bool parse_record(const std::string& text, std::vector<std::string>& overlays, std::string& userdata);

// Whether a userdata disk's bytes at offset 1024 (at least 0x3A of them)
// are an ext4 superblock that was never mounted, as prepare writes it
// (magic 0xEF53, no mount time, no mount count): the guest's first mount
// sets them, and its metadata encryption leaves no plain superblock
bool never_mounted(const std::string& superblock);

enum class Plan {
    None,     // the record has the boot's overlays (or neither has any): nothing
    Check,    // named, not recorded for this data: once the overlay service answers,
              // turn off `disable`, enable `check` where off, record them, and boot
              // again when one is not in effect for this boot (reboot())
    Disable,  // none named, the record's for this data: turn them off, drop the record
};

struct Decision {
    Plan plan = Plan::None;
    std::vector<std::string> check;    // the boot's overlays (Check)
    std::vector<std::string> disable;  // recorded for this data, not named
    bool forget = false;               // the record is another userdata's: drop it
    bool fresh = false;                // the data's first boot
};

// What a run does: the boot's overlays, the record's text ("" when there
// is none), this userdata and whether it was never mounted
Decision plan(const std::vector<std::string>& named, const std::string& record, const std::string& userdata,
              bool fresh);

// One try's shell command (Check, Disable): one marker line per overlay,
// "van-overlay:<state>:<overlay>", or "van-overlay:wait" while the overlay
// service does not answer
std::string command(const std::vector<std::string>& check, const std::vector<std::string>& disable);

enum class State {
    On,        // on since the boot's start
    Default,   // enabled at this boot by the overlay manager (a default overlay)
    Early,     // enabled by the command before SystemUI started
    Late,      // enabled by the command while SystemUI ran
    Disabled,  // was on, now off
    Off,       // was off
    Absent,    // the image has no such overlay
    Failed,    // the overlay service refused the change
};

struct Answer {
    bool wait = true;
    std::vector<std::pair<std::string, State>> overlays;
};

Answer answer(const std::string& output);

// The overlays in effect for the data once the overlay service answered,
// the ones the record keeps: of the boot's overlays (Check) those it took
// (on, enabled, or not in the image), and of the ones to turn off those it
// did not turn off (refused, or not answered). An overlay it refused to
// enable stays out of the record and one it refused to turn off stays in,
// so the next boot of the data tries again; empty: no record.
std::vector<std::string> in_effect(const Decision& decision, const Answer& answer);

// Whether the guest boots once more for the overlays to take effect: on
// the data's first boot when one was enabled after SystemUI started, on
// later boots when one was enabled at this boot at all
bool reboot(const Answer& answer, bool fresh);

const char* name(State s);

// ---- after the boot: the cutout the window manager and SystemUI have ----

// One check's shell command (uid shell): the display device's cutout
// (dumpsys display), then of display 0 in dumpsys window displays the
// window manager's cutout, the status bar's frame and the rotation, as
// "van-cutout:display:", "van-cutout:window:", "van-cutout:status:" and
// "van-cutout:rotation:" lines with what was found (nothing when absent),
// then "van-cutout:end"
std::string check_command();

// The repair: the framework's overlays applied again, as an overlay change
// applies them (the window manager's and every process's configuration;
// no activity is relaunched, nothing is persisted)
inline constexpr const char* kRepairCommand = "cmd activity update-appinfo 0 android";

struct Layout {
    bool complete = false;     // the end marker came
    bool display = false;      // the display device has a cutout
    int display_top = 0;       // its top inset
    bool window_read = false;  // the window manager's cutout was found
    bool window = false;       // it has one
    int rotation = -1;         // the window manager's (0-3), -1: not found
    int status_bar = -1;       // the status bar's height, -1: none (SystemUI has not added it)
};

Layout layout(const std::string& output);

enum class Look {
    Fine,        // the window manager has the cutout; at rotation 0 the status bar is as tall as its top
    None,        // the display has no cutout (not yet, or the image has none)
    Missed,      // the display has one; the window manager has none, or at rotation 0 the status bar is
                 // laid out shorter than its top
    BarPending,  // the window manager has it; at rotation 0 SystemUI's status bar is not laid out yet
                 // (none, or 0 high: until well after the boot completed)
    Unread,      // the output does not say
};

Look look(const Layout& l);

// For the log: "display 171, window manager none, status bar 60, rotation 0"
std::string describe(const Layout& l);

// The steps after the boot completed: a check at once; a miss checked
// again kConfirm later (the cutout may still be on its way) and then
// repaired once (a repair command that did not run tried again kRepairPoll
// later, kRepairTries times at most), after which it is checked every
// kRepairPoll until it holds, kRepairChecks times at most; a status bar not laid out yet
// checked every kBarPoll, kBarChecks times at most (before and after a
// repair together); a display with no cutout checked kNoneChecks times
// kNoneWait apart, an unread output kUnreadChecks times. Every path ends
// (Done) within those bounds, with one repair at most.
class Verify {
public:
    enum class Step { Check, Repair, Done };
    struct Next {
        Step step = Step::Check;
        std::chrono::milliseconds wait{0};  // before the step
    };
    enum class Outcome { Pending, InPlace, NoCutout, Repaired, NotRepaired, RepairNotRun, NoStatusBar, Unread };

    static constexpr std::chrono::milliseconds kConfirm{2000};
    static constexpr std::chrono::milliseconds kRepairPoll{1000};
    static constexpr int kRepairChecks = 15;
    static constexpr int kRepairTries = 2;
    static constexpr std::chrono::milliseconds kBarPoll{2000};
    static constexpr int kBarChecks = 45;
    static constexpr std::chrono::milliseconds kNoneWait{2000};
    static constexpr int kNoneChecks = 5;
    static constexpr std::chrono::milliseconds kUnreadWait{2000};
    static constexpr int kUnreadChecks = 3;

    Next first() const { return {}; }
    Next checked(Look look);  // after a Check
    Next repaired(bool ran);  // after a Repair step: whether its command ran
    Outcome outcome() const { return outcome_; }
    bool repairing() const { return repaired_; }
    int checks() const { return checks_; }
    int repair_tries() const { return tries_; }  // repair commands that did not run

private:
    Next done(Outcome o);
    Outcome outcome_ = Outcome::Pending;
    bool repaired_ = false;
    int checks_ = 0;
    int misses_ = 0;
    int none_ = 0;
    int unread_ = 0;
    int after_ = 0;
    int bar_ = 0;
    int tries_ = 0;
};

const char* name(Verify::Outcome o);

// ---- the steps over the guest's shell ----

// What run_verify() and await_framework() need of a run (all set)
struct Io {
    // one guest shell command (uid shell): true with its output, false with
    // the reason (also when the run stops)
    std::function<bool(const std::string& command, std::string& out, std::string& why)> shell;
    // a wait: false when the run stops first
    std::function<bool(std::chrono::milliseconds)> wait;
    std::function<void(const std::string& line)> log;
    std::function<bool()> stopped;  // the run stops
    std::function<bool()> stale;    // the guest's framework started again since the steps began
};

// The check (Verify's steps over io): "guest cutout: ..." lines in io.log,
// one before a repair (and one for a repair command that did not run), one
// with the outcome, the last check's values, the checks and the seconds
// since `since` ("the boot completed"). Pending, with no line, when the run
// stops or the framework starts again first.
Verify::Outcome run_verify(const Io& io, const std::string& since);

// A restart of the guest's framework: its window manager's boot flags
// (dumpsys window windows), "mSystemBooted=true mDisplayEnabled=true" once
// it enabled the screen, as the boot completes
std::string framework_command();
bool framework_booted(const std::string& output);

enum class Await { Booted, Restarted, Stopped, TimedOut };
inline constexpr std::chrono::milliseconds kFrameworkPoll{2000};
inline constexpr int kFrameworkPolls = 300;  // 10 minutes

// framework_command() at once and then every kFrameworkPoll until the
// framework booted, kFrameworkPolls times at most; Restarted when it
// started again meanwhile (io.stale), Stopped when the run stops
Await await_framework(const Io& io);

}  // namespace van::runtime::android::cutout
