// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-ring-vibration: Telecom's lines of its ring's vibration
// (android/ring_vibration.h) as `logcat -v brief -v uid` gives them on the
// API 37 image: START_VIBRATOR and STOP_VIBRATOR of a call written by uid
// 1000 are events; the same lines of another writer (an app, the shell:
// any may write any tag to any log), without the writer, Telecom's other
// events (STOP_RINGER) and other tags' lines with the same text are none,
// nor logcat's "beginning of" lines; the stream's lines across pieces,
// with a CR, and one cut at kMaxLine, its ready line; the reader's command
// (the system log, uid 1000); the silence per API level (as root before
// 35, the check for root and its answer) and the levels whose Android
// forwards vibrations to input devices (31 on); the holds (RingHolds): a
// stop makes one, its silence due once, further stops part of it; a start,
// a replacement of its loop and the run's stop end it (its silence not
// wanted, what ended it said), the silence's end ends it once; a try
// counts only where the guest was not paused during it.
#include <cstdint>
#include <string>
#include <vector>

#include "check.h"
#include "ring_vibration.h"

using namespace van::runtime::android;

namespace {

// the image's lines (logcat -v brief -v uid: system_server's uid 1000 and
// pid 617), the session suffixes as logged
const std::string kStart =
    "I/Telecom ( 1000:  617): Event: RecordEntry TC@1: START_VIBRATOR, hasVibrator=true, userRequestsVibrate=true, "
    "ringerMode=2, isVibrating=false: ICSBC.oSC->CAMSM.pM_2002->ARP.hPE(cab)@AMQ";
const std::string kStop =
    "I/Telecom ( 1000: 1709): Event: RecordEntry TC@1: STOP_VIBRATOR, null: TSI.aRC->CSC.aC->CSFM.rF(a)@APE";
const std::string kStopRinger = "I/Telecom ( 1000: 1709): Event: RecordEntry TC@1: STOP_RINGER, null: TSI.aRC@APE";

}  // namespace

TEST(telecom_lines)
{
    const auto start = ring_line(kStart);
    REQUIRE(start.has_value());
    CHECK(start->event == RingEvent::Start && start->call == "TC@1");
    const auto stop = ring_line(kStop);
    REQUIRE(stop.has_value());
    CHECK(stop->event == RingEvent::Stop && stop->call == "TC@1");
    // the event at the line's end, another call's id, the uid by its name
    const auto bare = ring_line("I/Telecom ( 1000:  617): Event: RecordEntry TC@12: STOP_VIBRATOR");
    CHECK(bare && bare->event == RingEvent::Stop && bare->call == "TC@12");
    CHECK(ring_line("I/Telecom (system:  617): Event: RecordEntry TC@2: STOP_VIBRATOR, null").has_value());
    // another writer: the shell (`log -t Telecom ...`), an app, root; no
    // writer (-v tag), the uid cut
    CHECK(!ring_line("I/Telecom (shell: 2110): Event: RecordEntry TC@9: STOP_VIBRATOR, null: fake"));
    CHECK(!ring_line("I/Telecom ( 2000: 2531): Event: RecordEntry TC@9: STOP_VIBRATOR, null: fake"));
    CHECK(!ring_line("I/Telecom (10123: 4242): Event: RecordEntry TC@9: STOP_VIBRATOR, null: fake"));
    CHECK(!ring_line("I/Telecom ( root:  300): Event: RecordEntry TC@9: STOP_VIBRATOR, null: fake"));
    CHECK(!ring_line("I/Telecom (11000:  617): Event: RecordEntry TC@9: STOP_VIBRATOR, null: fake"));
    CHECK(!ring_line("I/Telecom : Event: RecordEntry TC@1: STOP_VIBRATOR, null: TSI.aRC@APE"));
    CHECK(!ring_line("I/Telecom: Event: RecordEntry TC@2: STOP_VIBRATOR, null"));
    CHECK(!ring_line("I/Telecom (  617): Event: RecordEntry TC@2: STOP_VIBRATOR, null"));
    CHECK(!ring_line("I/Telecom ( 1000"));
    // not the ring's vibration
    CHECK(!ring_line(kStopRinger));
    CHECK(!ring_line("I/Telecom ( 1000:  617): Event: RecordEntry TC@1: STOP_VIBRATORS, null"));
    CHECK(!ring_line("I/Telecom ( 1000:  617): Event: RecordEntry TC@1: SKIP_VIBRATION, null"));
    CHECK(!ring_line("I/Telecom ( 1000:  617): Event: RecordEntry : STOP_VIBRATOR, null"));
    CHECK(!ring_line("I/Telecom ( 1000:  617): STOP_VIBRATOR, null"));
    // other tags, logcat's own lines, broken lines
    CHECK(!ring_line("I/TelecomX( 1000:  617): Event: RecordEntry TC@1: STOP_VIBRATOR, null"));
    CHECK(!ring_line("I/Other   ( 1000:  617): Event: RecordEntry TC@1: STOP_VIBRATOR, null"));
    CHECK(!ring_line("--------- beginning of system"));
    CHECK(!ring_line(""));
    CHECK(!ring_line("I/Telecom"));
}

TEST(stream_lines_across_pieces)
{
    RingStream s;
    CHECK(!s.ready());
    CHECK(s.feed("van-ring-rea").empty());
    CHECK(!s.ready());
    CHECK(s.feed("der\r\n--------- beginning of system\n" + kStart.substr(0, 30)).empty());
    CHECK(s.ready());
    std::vector<RingLine> got = s.feed(kStart.substr(30) + "\n" + kStopRinger + "\r\n" + kStop.substr(0, 10));
    CHECK(got == (std::vector<RingLine>{{RingEvent::Start, "TC@1"}}));
    got = s.feed(kStop.substr(10) + "\r\n");
    CHECK(got == (std::vector<RingLine>{{RingEvent::Stop, "TC@1"}}));
    // two in one piece, in order
    got = s.feed("I/Telecom ( 1000:  617): Event: RecordEntry TC@2: START_VIBRATOR, x\nI/Telecom ( 1000:  617): "
                 "Event: RecordEntry TC@2: STOP_VIBRATOR, null\n");
    CHECK(got == (std::vector<RingLine>{{RingEvent::Start, "TC@2"}, {RingEvent::Stop, "TC@2"}}));
    // a line longer than kept is cut there (not read), the next one read
    const std::string head = "I/Telecom ( 1000:  617): Event: RecordEntry TC@3: ";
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
    // the reader's command: Telecom's two events of the system log as
    // uid 1000 wrote them, with the writer, no history
    CHECK(std::string(kRingCommand) == "echo van-ring-reader; exec logcat -b system --uid=1000 -v brief -v uid -T 1 "
                                       "-s Telecom:I -e 'RecordEntry [^ ]+: ST(ART|OP)_VIBRATOR'");
    // root before 35: su's answer
    CHECK(ring_silence_needs_root(34) && ring_silence_needs_root(31) && !ring_silence_needs_root(35));
    CHECK(std::string(kRingRootCommand) == "su 0 id -u 2>&1");
    CHECK(ring_root_answer("0\n") && ring_root_answer("0\r\n") && ring_root_answer("0"));
    CHECK(!ring_root_answer("/system/bin/sh: su: inaccessible or not found\n"));
    CHECK(!ring_root_answer("2000\n") && !ring_root_answer("") && !ring_root_answer("10\n"));
}

TEST(holds)
{
    RingHolds h;
    // a stop: hold 1, its silence due once; stops while it is in effect
    // are part of it
    CHECK_EQ(h.stop("TC@1"), uint64_t{1});
    CHECK(h.wanted(1) && !h.wanted(2));
    CHECK_EQ(h.stop("TC@1"), uint64_t{0});
    CHECK_EQ(h.stop("TC@9"), uint64_t{0});
    CHECK(h.take_due() == (RingHolds::Due{1, "TC@1"}));
    CHECK(!h.take_due());
    // its silence's end ends it once; it is not wanted after it
    CHECK(h.finish(1));
    CHECK(!h.wanted(1) && !h.finish(1));
    CHECK(std::string(h.ended()).empty());
    // a start ends the next hold, its silence not taken yet: none due
    CHECK_EQ(h.stop("TC@2"), uint64_t{2});
    CHECK(h.start());
    CHECK(!h.wanted(2) && !h.take_due() && !h.finish(2));
    CHECK(std::string(h.ended()) == "a call rings");
    CHECK(!h.start());  // no hold: nothing ended
    // a replacement of the hold's loop while its silence is sent: the
    // silence not wanted; one of an older hold changes nothing
    CHECK_EQ(h.stop("TC@3"), uint64_t{3});
    CHECK(h.take_due() == (RingHolds::Due{3, "TC@3"}));
    CHECK(!h.replaced(2));
    CHECK(h.wanted(3));
    CHECK(h.replaced(3));
    CHECK(!h.wanted(3) && !h.finish(3));
    CHECK(std::string(h.ended()) == "a vibration of another shape replaced the ring's");
    // the next hold while an older silence still ends: the older one
    // ends nothing, the newer is due
    CHECK_EQ(h.stop("TC@4"), uint64_t{4});
    CHECK(!h.finish(3));
    CHECK(std::string(h.ended()) == "a vibration of another shape replaced the ring's");
    CHECK(h.take_due() == (RingHolds::Due{4, "TC@4"}));
    // tries: one in which the guest paused (or is paused) does not count
    CHECK(!h.paused() && h.pauses() == 0u);
    uint64_t at = h.pauses();
    CHECK(h.counts(at));
    h.pause(true);
    CHECK(h.paused() && h.pauses() == 1u);
    CHECK(!h.counts(at));
    at = h.pauses();
    CHECK(!h.counts(at));  // still paused
    h.pause(true);         // a second pause call: the same pause
    CHECK(h.pauses() == 1u);
    h.pause(false);
    CHECK(h.counts(at) && !h.counts(0));
    CHECK(h.wanted(4));  // a pause ends no hold
    // the run's stop ends the hold; no stop makes one after it, none due
    CHECK(h.stopping());
    CHECK(h.stopped() && !h.wanted(4) && !h.finish(4));
    CHECK(std::string(h.ended()) == "the run stops");
    CHECK_EQ(h.stop("TC@5"), uint64_t{0});
    CHECK(!h.take_due());
    CHECK(!h.stopping());  // no hold: nothing ended
    CHECK(RingHolds::kTries == 3 && RingHolds::kTriesMax == 20);
}
