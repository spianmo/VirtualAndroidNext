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
// RecordEntry TC@<n>: START_VIBRATOR, ..." and "...: STOP_VIBRATOR, ...").
// One long-lived logcat of those lines (kRingCommand, through the guest's
// adbd: guest_adb.h) carries them and RingStream reads its output; at a
// stop the runtime holds the host's vibration (vm_host.h,
// Vibrator::hold()) and replaces InputReader's loop with a silent
// vibration (ring_silence_command()), after which the host takes the
// guest's vibrations again. Pure: no I/O, no clock.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace van::runtime::android {

// The guest command: a line kRingReady once it runs, then Telecom's lines
// of its ring's vibration ("<priority>/<tag>: <message>"; Telecom runs in
// system_server, whose lines are in the system log) as they are written,
// without the logs' history (-T 1: their last line, before the filters)
inline constexpr const char* kRingCommand =
    "echo van-ring-reader; exec logcat -b main,system -v tag -T 1 -s Telecom:I -e "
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
// Telecom; none for any other line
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

}  // namespace van::runtime::android
