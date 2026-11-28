// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-ring-vibration: Telecom's lines of its ring's vibration
// (android/ring_vibration.h) as `logcat -v tag` gives them on the API 37
// image: START_VIBRATOR and STOP_VIBRATOR of a call, Telecom's other
// events (STOP_RINGER) and other tags' lines with the same text are no
// event, nor logcat's "beginning of" lines; the stream's lines across
// pieces, with a CR, and one cut at kMaxLine, its ready line; the silence per API level
// (as root before 35) and the levels whose Android forwards vibrations to
// input devices (31 on).
#include <string>
#include <vector>

#include "check.h"
#include "ring_vibration.h"

using namespace van::runtime::android;

namespace {

// the image's lines (logcat -v tag), the session suffixes as logged
const std::string kStart =
    "I/Telecom : Event: RecordEntry TC@1: START_VIBRATOR, hasVibrator=true, userRequestsVibrate=true, "
    "ringerMode=2, isVibrating=false: ICSBC.oSC->CAMSM.pM_2002->ARP.hPE(cab)@AMQ";
const std::string kStop = "I/Telecom : Event: RecordEntry TC@1: STOP_VIBRATOR, null: TSI.aRC->CSC.aC->CSFM.rF(a)@APE";
const std::string kStopRinger = "I/Telecom : Event: RecordEntry TC@1: STOP_RINGER, null: TSI.aRC->CSC.aC@APE";

}  // namespace

TEST(telecom_lines)
{
    const auto start = ring_line(kStart);
    REQUIRE(start.has_value());
    CHECK(start->event == RingEvent::Start && start->call == "TC@1");
    const auto stop = ring_line(kStop);
    REQUIRE(stop.has_value());
    CHECK(stop->event == RingEvent::Stop && stop->call == "TC@1");
    // the event at the line's end, another call's id
    const auto bare = ring_line("I/Telecom : Event: RecordEntry TC@12: STOP_VIBRATOR");
    CHECK(bare && bare->event == RingEvent::Stop && bare->call == "TC@12");
    // the tag without padding
    CHECK(ring_line("I/Telecom: Event: RecordEntry TC@2: STOP_VIBRATOR, null").has_value());
    // not the ring's vibration
    CHECK(!ring_line(kStopRinger));
    CHECK(!ring_line("I/Telecom : Event: RecordEntry TC@1: STOP_VIBRATORS, null"));
    CHECK(!ring_line("I/Telecom : Event: RecordEntry TC@1: SKIP_VIBRATION, null"));
    CHECK(!ring_line("I/Telecom : Event: RecordEntry : STOP_VIBRATOR, null"));
    CHECK(!ring_line("I/Telecom : STOP_VIBRATOR, null"));
    // other tags, logcat's own lines, broken lines
    CHECK(!ring_line("I/TelecomX: Event: RecordEntry TC@1: STOP_VIBRATOR, null"));
    CHECK(!ring_line("I/Other   : Event: RecordEntry TC@1: STOP_VIBRATOR, null"));
    CHECK(!ring_line("--------- beginning of main"));
    CHECK(!ring_line(""));
    CHECK(!ring_line("I/Telecom"));
}

TEST(stream_lines_across_pieces)
{
    RingStream s;
    CHECK(!s.ready());
    CHECK(s.feed("van-ring-rea").empty());
    CHECK(!s.ready());
    CHECK(s.feed("der\r\n--------- beginning of main\n" + kStart.substr(0, 30)).empty());
    CHECK(s.ready());
    std::vector<RingLine> got = s.feed(kStart.substr(30) + "\n" + kStopRinger + "\r\n" + kStop.substr(0, 10));
    CHECK(got == (std::vector<RingLine>{{RingEvent::Start, "TC@1"}}));
    got = s.feed(kStop.substr(10) + "\r\n");
    CHECK(got == (std::vector<RingLine>{{RingEvent::Stop, "TC@1"}}));
    // two in one piece, in order
    got = s.feed("I/Telecom : Event: RecordEntry TC@2: START_VIBRATOR, x\nI/Telecom : Event: RecordEntry TC@2: "
                 "STOP_VIBRATOR, null\n");
    CHECK(got == (std::vector<RingLine>{{RingEvent::Start, "TC@2"}, {RingEvent::Stop, "TC@2"}}));
    // a line longer than kept is cut there (not read), the next one read
    const std::string head = "I/Telecom : Event: RecordEntry TC@3: ";
    got = s.feed(head + std::string(RingStream::kMaxLine, ' ') + "STOP_VIBRATOR\n" + kStop + "\n");
    CHECK(got == (std::vector<RingLine>{{RingEvent::Stop, "TC@1"}}));
}

TEST(silence_per_api_level)
{
    CHECK(ring_silence_command(37) == "cmd vibrator_manager synced -f -d van-ring-end waveform -a 1 0");
    CHECK(ring_silence_command(35) == ring_silence_command(37));
    CHECK(ring_silence_command(34) == "su 0 cmd vibrator_manager synced -f -d van-ring-end waveform -a 1 0");
    CHECK(ring_silence_command(31) == ring_silence_command(34));
    CHECK(std::string(kSilenceTag) == "van-ring-end");
    CHECK(ring_silence_applies(31) && ring_silence_applies(37));
    CHECK(!ring_silence_applies(30) && !ring_silence_applies(28));
    // the reader's command: Telecom's two events of the system log (and the
    // main one), no history
    CHECK(std::string(kRingCommand) == "echo van-ring-reader; exec logcat -b main,system -v tag -T 1 -s Telecom:I "
                                       "-e 'RecordEntry [^ ]+: ST(ART|OP)_VIBRATOR'");
}
