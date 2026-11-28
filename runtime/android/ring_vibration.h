// SPDX-License-Identifier: GPL-2.0-or-later
//
// The ring's vibration once a call stops ringing (runtime/README.md, Host
// bridges: vibration). With Settings.System vibrate_input_devices 1,
// Android's vibrator service forwards each vibration to the input
// devices' vibrators and ends its own record of it at once; InputReader
// then steps a repeating waveform by itself (Telecom's ring: 0 ms off,
// 1000 ms at full amplitude, 1000 ms off, again from the second step),
// and the service's cancel, Telecom's stop of the ring among them, never
// reaches it: only a later vibration of the input devices replaces it.
// Telecom logs each start and stop of its ring's vibration ("Event:
// RecordEntry TC@<n>: START_VIBRATOR, ..." and "...: STOP_VIBRATOR, ...")
// in the system log, as system_server (uid 1000). One long-lived logcat of
// those lines (kRingCommand, through the guest's adbd: guest_adb.h)
// carries them and RingStream reads its output; at a stop the runtime
// holds the host's vibration (vm_host.h, Vibrator::hold()) and replaces
// InputReader's loop with a silent vibration (ring_silence_command()),
// after which the host takes the guest's vibrations again. Pure: no I/O,
// no clock.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace van::runtime::android {

// The guest command: a line kRingReady once it runs, then Telecom's lines
// of its ring's vibration ("<priority>/<tag>(<uid>:<pid>): <message>") of
// the system log as they are written, only those that uid 1000 (the
// system) wrote (logd's --uid: an app may write any tag to any of the
// logs, the uid is the writer's own), without the logs' history (-T 1:
// their last line, before the filters)
inline constexpr const char* kRingCommand =
    "echo van-ring-reader; exec logcat -b system --uid=1000 -v brief -v uid -T 1 -s Telecom:I -e "
    "'RecordEntry [^ ]+: ST(ART|OP)_VIBRATOR'";
inline constexpr std::string_view kRingReady = "van-ring-reader";

enum class RingEvent { Start, Stop };

struct RingLine {
    RingEvent event = RingEvent::Stop;
    std::string call;  // Telecom's id of the call ("TC@1")
    bool operator==(const RingLine&) const = default;
};

// A line's event: Telecom's "RecordEntry <call>: START_VIBRATOR" or
// "...: STOP_VIBRATOR" (then ", <data>" or the line's end) of the tag
// Telecom written by uid 1000 ("1000" or "system"); none for any other
// line, another writer's among them
std::optional<RingLine> ring_line(std::string_view text);

// kRingCommand's output: lines put together across its pieces
class RingStream {
public:
    static constexpr size_t kMaxLine = 4096;  // longer: cut there

    // A piece of the output: the events of the lines it completed, in order
    std::vector<RingLine> feed(std::string_view piece);
    // The command's kRingReady line came: it reads the log
    bool ready() const { return ready_; }

private:
    std::string line_;
    bool ready_ = false;
};

// Whether the guest's Android forwards vibrations to its input devices'
// vibrators (Settings.System vibrate_input_devices: API 31 on), and so
// whether the ring's vibration can outlive its stop there
bool ring_silence_applies(int api_level);

// The vibration that ends what the input devices' vibrators play: one
// step of 1 ms at amplitude 0 through the vibrator service (InputReader
// takes the newest vibration; a step at amplitude 0 is a stop, and a
// waveform without a repeat ends), which the service forwards to the
// input devices; the command returns once it did (without -B it waits for
// the vibration's end, which a forwarded one has at once). -f: the bypass
// flags (on API 37 neither Do Not Disturb, the ringer mode nor an
// intensity set off ignores it); from API 35 as the shell, whose
// vibrations (usage COMMUNICATION_REQUEST) the service takes from a
// process in the background, before as root (su 0), as the shell's are
// TOUCH there, which it ignores from the background. Its description is
// kSilenceTag.
inline constexpr const char* kSilenceTag = "van-ring-end";
std::string ring_silence_command(int api_level);

// Whether the silence needs root (before API 35), and the command that
// tells whether the guest has it: its output is "0" where su gives root
// (a user build, the Play Store images, has no su: there the ring's end
// is not read)
bool ring_silence_needs_root(int api_level);
inline constexpr const char* kRingRootCommand = "su 0 id -u 2>&1";
bool ring_root_answer(std::string_view output);

// The holds of the host's vibration at the ring's stops and their
// silences, as the runtime's threads drive them: the reader's (stop(),
// start()), the device models' event loop (replaced()), the pause handler
// (pause()), the silence's (take_due(), counts(), finish()). Each stop
// while no hold is in effect makes one hold, whose one silence is due;
// further stops while it is in effect are part of it. A hold ends at its
// silence's end (finish()), at a start (the next call's ring replaced the
// loop), when the host's vibrator found a vibration of another shape
// (that replaced the loop) or at the run's stop; its silence is then
// not sent, or cancelled, where it was not yet done. A try of the silence
// that did not run counts only where the guest was not paused during it
// (a paused guest answers none). Pure: no I/O, no clock; the caller
// serialises it.
class RingHolds {
public:
    // the silence's tries: kTries that count, at most kTriesMax in all
    static constexpr int kTries = 3;
    static constexpr int kTriesMax = 20;

    // Telecom's stop of call's ring: the new hold's number (from 1), its
    // silence due, or 0 (a hold is in effect, or the run stops)
    uint64_t stop(std::string_view call);
    // Telecom's start of a ring: whether it ended a hold
    bool start();
    // The host's vibrator found hold n's loop replaced: whether it ended
    // the hold
    bool replaced(uint64_t n);
    // The guest paused (true) or resumed
    void pause(bool paused);
    // The run stops: whether it ended a hold; no stop makes one after it
    bool stopping();

    struct Due {
        uint64_t hold = 0;
        std::string call;
        bool operator==(const Due&) const = default;
    };
    // The hold whose silence is due, taken (once), or none
    std::optional<Due> take_due();
    // Whether hold n is in effect (its silence wanted)
    bool wanted(uint64_t n) const { return !stopping_ && held_ && hold_ == n; }
    bool paused() const { return paused_; }
    bool stopped() const { return stopping_; }
    // The guest's pauses so far
    uint64_t pauses() const { return pauses_; }
    // A try that did not run, started when pauses() was pauses_then:
    // whether it counts (no pause since, none now)
    bool counts(uint64_t pauses_then) const { return pauses_ == pauses_then && !paused_; }
    // Hold n's silence ended (sent, failed, not wanted): whether the hold
    // was still in effect, which this ends (the host's vibration is to be
    // released); otherwise ended() says what ended it
    bool finish(uint64_t n);
    // What ended the last hold that ended before its silence's end: "a
    // call rings", "a vibration of another shape replaced the ring's", "the
    // run stops" ("" for none)
    const char* ended() const { return ended_; }

private:
    bool end(const char* why);
    bool held_ = false;
    bool due_ = false;
    bool stopping_ = false;
    bool paused_ = false;
    uint64_t hold_ = 0;
    uint64_t pauses_ = 0;
    std::string call_;
    const char* ended_ = "";
};

}  // namespace van::runtime::android
