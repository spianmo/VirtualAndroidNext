// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-audio-ring: the host's side of the guest's sound (src/
// host_audio.h) without a guest. The ring: whole units, the fill limit,
// the wrap, both flushes, and a producer and a consumer thread moving a
// counting sequence without a gap or a repeat. HostAudio: nothing moves
// without a stream or for a direction the host does not take; the
// listener hears each start and stop, a restart and the balanced off of
// detach(); the rings carry each direction's frames; a stream change
// skips the last stream's frames; the host's side and the device's side
// on threads of their own while streams start and stop (also under
// ThreadSanitizer on the build server); the board's virtio-snd backend on
// them (HostAudioBackend). The speaker's pacing: a fill far above the
// target cut to it, digital silence at the head skipped above the band,
// a producer 500 ppm faster or slower than the host kept in the band by
// corrections of one frame in 1000 at most, a correction's interpolation.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <tuple>
#include <vector>

#include "check.h"
#include "host_audio.h"

using namespace van::runtime::audio;

TEST(ring_units_limit_wrap_and_generations)
{
    Ring r(10);  // a power of two: 16
    CHECK_EQ(r.capacity(), size_t{16});
    std::vector<int16_t> in(40), out(40);
    for (size_t i = 0; i < in.size(); i++) in[i] = static_cast<int16_t>(i);
    CHECK_EQ(r.read(out.data(), 4, 1, 1), size_t{0});  // nothing of stream 1 yet
    CHECK_EQ(r.write(in.data(), 5, 2, 1), size_t{4});  // whole units of 2
    CHECK_EQ(r.available(1), size_t{4});
    CHECK_EQ(r.available(2), size_t{0});
    CHECK_EQ(r.read(out.data(), 3, 2, 1), size_t{2});
    CHECK(out[0] == 0 && out[1] == 1);
    r.set_limit(6);
    CHECK_EQ(r.write(in.data() + 4, 10, 1, 1), size_t{4});  // 2 left + 4 = the limit
    CHECK_EQ(r.write(in.data() + 8, 10, 1, 1), size_t{0});
    CHECK_EQ(r.read(out.data(), 40, 1, 1), size_t{6});
    CHECK(out[0] == 2 && out[5] == 7);
    r.set_limit(100);  // the capacity at most
    // across the end of the buffer (8 written and read so far)
    CHECK_EQ(r.write(in.data(), 40, 1, 1), size_t{16});
    CHECK_EQ(r.read(out.data(), 40, 1, 1), size_t{16});
    for (size_t i = 0; i < 16; i++) CHECK_EQ(out[i], in[i]);
    // a new stream: what the ring held of the last one is skipped, and a
    // reader of the last one reads nothing more
    CHECK_EQ(r.write(in.data(), 6, 1, 1), size_t{6});
    CHECK_EQ(r.read(out.data(), 2, 1, 2), size_t{0});  // stream 2 not begun
    CHECK_EQ(r.write(in.data() + 20, 3, 1, 2), size_t{3});
    CHECK_EQ(r.available(2), size_t{3});
    CHECK_EQ(r.read(out.data(), 40, 1, 1), size_t{0});
    CHECK_EQ(r.read(out.data(), 40, 1, 2), size_t{3});
    CHECK(out[0] == 20 && out[2] == 22);
    // a skipped stream does not count towards the limit, but samples the
    // consumer may still read keep their room
    r.set_limit(4);
    CHECK_EQ(r.write(in.data(), 4, 1, 3), size_t{4});
    CHECK_EQ(r.write(in.data(), 8, 1, 4), size_t{4});
    CHECK_EQ(r.read(out.data(), 40, 1, 4), size_t{4});
}

TEST(ring_threads_keep_order)
{
    Ring r(256);
    constexpr int64_t kTotal = 400000;
    std::thread producer([&] {
        std::vector<int16_t> buf(97);
        int64_t next = 0;
        while (next < kTotal) {
            const size_t n = static_cast<size_t>(std::min<int64_t>(97, kTotal - next));
            for (size_t i = 0; i < n; i++) buf[i] = static_cast<int16_t>((next + static_cast<int64_t>(i)) & 0x7fff);
            const size_t w = r.write(buf.data(), n, 1, 7);
            next += static_cast<int64_t>(w);
            if (!w) std::this_thread::yield();
        }
    });
    std::vector<int16_t> buf(61);
    int64_t seen = 0, wrong = 0;
    while (seen < kTotal) {
        const size_t n = r.read(buf.data(), buf.size(), 1, 7);
        for (size_t i = 0; i < n; i++) wrong += buf[i] != static_cast<int16_t>((seen + static_cast<int64_t>(i)) & 0x7fff);
        seen += static_cast<int64_t>(n);
        if (!n) std::this_thread::yield();
    }
    producer.join();
    CHECK_EQ(seen, kTotal);
    CHECK_EQ(wrong, int64_t{0});
}

namespace {

struct Heard {
    std::vector<std::tuple<int, bool, uint32_t, uint32_t>> events;
};

void listen(void* opaque, Direction dir, bool on, uint32_t rate, uint32_t channels)
{
    static_cast<Heard*>(opaque)->events.emplace_back(dir, on, rate, channels);
}

}  // namespace

TEST(streams_listener_and_balanced_off)
{
    HostAudio a;
    Heard heard;
    std::vector<int16_t> pcm(4800 * 2, 1), out(4800 * 2);
    // no attach: nothing taken, nothing moves
    CHECK(!a.start(kOut, 48000, 2));
    CHECK(!a.streaming(kOut));
    CHECK_EQ(a.host_read(out.data(), 10, 2), size_t{0});
    CHECK_EQ(a.device_write(pcm.data(), 10), size_t{0});
    // the host takes the speaker only
    a.attach(1u << kOut, listen, &heard);
    CHECK(!a.start(kIn, 48000, 1));
    CHECK_EQ(a.host_write(pcm.data(), 10, 1), size_t{0});
    CHECK(!a.start(kOut, 96000, 2));  // another format: silence paced by the device
    CHECK(!a.start(kOut, 48000, 3));
    REQUIRE(a.start(kOut, 48000, 2));
    CHECK(a.streaming(kOut));
    // 100 ms of 48 kHz stereo at most
    CHECK_EQ(a.device_write(pcm.data(), 4800), size_t{4800});
    CHECK_EQ(a.device_write(pcm.data(), 10), size_t{0});
    // 100 ms is far above the speaker's target (a call of 1000 frames:
    // 20.8 + 15 ms, 1720 frames): cut to it
    CHECK_EQ(a.host_read(out.data(), 1000, 2), size_t{1000});
    CHECK_EQ(a.out_stats().resync_frames, uint64_t{3080});
    CHECK_EQ(a.out_stats().short_frames, uint64_t{0});
    CHECK_EQ(a.out_stats().target_us, 35833u);
    CHECK_EQ(a.host_read(out.data(), 1000, 2), size_t{720});
    CHECK_EQ(a.out_stats().short_frames, uint64_t{280});
    CHECK_EQ(a.device_write(pcm.data(), 2000), size_t{2000});
    // a restart (another rate, mono): the last stream's frames are skipped
    REQUIRE(a.start(kOut, 16000, 1));
    CHECK_EQ(a.host_read(out.data(), 10000, 1), size_t{0});
    for (size_t i = 0; i < 100; i++) pcm[i] = static_cast<int16_t>(1000 + i);
    CHECK_EQ(a.device_write(pcm.data(), 300), size_t{300});  // under the 20 ms target
    CHECK_EQ(a.host_read(out.data(), 100, 2), size_t{0});    // not stereo any more
    CHECK_EQ(a.host_read(out.data(), 100, 1), size_t{100});
    CHECK(out[0] == 1000 && out[99] == 1099);
    CHECK_EQ(a.device_write(pcm.data(), 5000), size_t{1400});  // 100 ms of 16 kHz mono
    a.stop(kOut);
    CHECK(!a.streaming(kOut));
    CHECK_EQ(a.host_read(out.data(), 100, 1), size_t{0});
    // the microphone too, then detach: every stream still on is stopped
    a.attach(3u, listen, &heard);
    REQUIRE(a.start(kOut, 44100, 2));
    REQUIRE(a.start(kIn, 48000, 1));
    CHECK_EQ(a.host_write(pcm.data(), 4800, 1), size_t{4800});
    CHECK_EQ(a.host_write(pcm.data(), 1, 1), size_t{0});
    CHECK_EQ(a.device_read(out.data(), 4900), size_t{4800});
    a.detach();
    CHECK(!a.streaming(kOut) && !a.streaming(kIn));
    CHECK(!a.start(kOut, 48000, 2));
    const std::vector<std::tuple<int, bool, uint32_t, uint32_t>> want = {
        {kOut, true, 48000, 2},  {kOut, false, 0, 0}, {kOut, true, 16000, 1}, {kOut, false, 0, 0},
        {kOut, true, 44100, 2},  {kIn, true, 48000, 1}, {kOut, false, 0, 0},  {kIn, false, 0, 0},
    };
    CHECK(heard.events == want);
}

// The board's virtio-snd on the rings (HostAudioBackend): its output
// stream is the speaker's, its input the microphone's
TEST(the_sound_device_backend)
{
    namespace snd = van::devices::virtio::snd;
    HostAudio a;
    Heard heard;
    HostAudioBackend b(a);
    std::vector<int16_t> pcm(960, 0), out(960, 0);
    CHECK(!b.start(snd::kDirectionOutput, 48000, 2));  // not attached: paced silence
    a.attach(1u << kOut, listen, &heard);
    CHECK(!b.start(snd::kDirectionInput, 48000, 1));  // the host has no microphone
    REQUIRE(b.start(snd::kDirectionOutput, 48000, 2));
    for (size_t i = 0; i < pcm.size(); i++) pcm[i] = static_cast<int16_t>(i);
    CHECK_EQ(b.write(pcm.data(), 480), size_t{480});
    CHECK_EQ(a.host_read(out.data(), 480, 2), size_t{480});
    CHECK(out[0] == 0 && out[959] == 959);
    b.stop(snd::kDirectionOutput);
    CHECK(!a.streaming(kOut));
    a.attach(3u, listen, &heard);
    REQUIRE(b.start(snd::kDirectionInput, 16000, 1));
    CHECK_EQ(a.host_write(pcm.data(), 160, 1), size_t{160});
    CHECK_EQ(b.read(out.data(), 200), size_t{160});
    CHECK(out[0] == 0 && out[159] == 159);
    a.detach();
    CHECK_EQ(b.read(out.data(), 200), size_t{0});
    const std::vector<std::tuple<int, bool, uint32_t, uint32_t>> want = {
        {kOut, true, 48000, 2}, {kOut, false, 0, 0}, {kIn, true, 16000, 1}, {kIn, false, 0, 0}};
    CHECK(heard.events == want);
}

TEST(host_and_device_threads)
{
    // the host's side on threads of its own, the device's on another,
    // which restarts the streams with other channels every round. The
    // microphone's host writes frames of the channels the listener last
    // told it (each frame's samples equal, the frames counting): one
    // written for the last stream is skipped, so the device reads whole
    // frames only. The threads race on nothing (ThreadSanitizer).
    HostAudio a;
    std::atomic<uint32_t> channels[2] = {0, 0};  // as the listener told them
    a.attach(
        3u,
        [](void* opaque, Direction dir, bool on, uint32_t, uint32_t ch) {
            static_cast<std::atomic<uint32_t>*>(opaque)[dir].store(on ? ch : 0);
        },
        channels);
    std::atomic<bool> done{false};
    std::atomic<uint64_t> bad{0}, host_moved{0};
    auto host = [&](bool out_dir) {
        std::vector<int16_t> buf(480 * 2);
        int16_t v = 0;
        while (!done.load()) {
            if (out_dir) {
                if (const uint32_t ch = channels[kOut].load()) {
                    const size_t n = a.host_read(buf.data(), 480, ch);
                    // the device's frames: each frame's samples are equal
                    for (size_t f = 0; f < n; f++)
                        for (uint32_t c = 1; c < ch; c++) bad += buf[f * ch + c] != buf[f * ch];
                    host_moved += n;
                }
            } else if (const uint32_t ch = channels[kIn].load()) {
                for (size_t f = 0; f < 480; f++) {
                    for (uint32_t c = 0; c < ch; c++) buf[f * ch + c] = v;
                    v = static_cast<int16_t>((v + 1) & 0x7fff);
                }
                host_moved += a.host_write(buf.data(), 480, ch);
            }
            std::this_thread::yield();
        }
    };
    std::thread out_host(host, true), in_host(host, false);
    std::vector<int16_t> frame(480 * 2);
    for (int round = 0; round < 200; round++) {
        const uint32_t ch = 1 + static_cast<uint32_t>(round & 1);
        REQUIRE(a.start(kOut, 48000, ch));
        REQUIRE(a.start(kIn, 48000, ch));
        for (int i = 0; i < 20; i++) {
            for (size_t f = 0; f < 480; f++)
                for (uint32_t c = 0; c < ch; c++)
                    frame[f * ch + c] = static_cast<int16_t>((round % 30) * 1000 + i * 10 + static_cast<int>(f % 7));
            a.device_write(frame.data(), 480);
            const size_t n = a.device_read(frame.data(), 480);
            // the microphone's frames: each frame's samples are equal
            for (size_t f = 0; f < n; f++)
                for (uint32_t c = 1; c < ch; c++) bad += frame[f * ch + c] != frame[f * ch];
            std::this_thread::yield();
        }
    }
    a.detach();
    done.store(true);
    out_host.join();
    in_host.join();
    CHECK_EQ(bad.load(), uint64_t{0});
    CHECK(host_moved.load() > 0);
}

// ---- the speaker's pacing ----

namespace {

// A stereo ramp from v: each frame's samples (v, -v), v counting
std::vector<int16_t> ramp(int16_t from, size_t frames)
{
    std::vector<int16_t> r(frames * 2);
    for (size_t f = 0; f < frames; f++) {
        r[2 * f] = static_cast<int16_t>(from + static_cast<int16_t>(f));
        r[2 * f + 1] = static_cast<int16_t>(-r[2 * f]);
    }
    return r;
}

}  // namespace

TEST(speaker_fill_cut_and_silence_skipped)
{
    HostAudio a;
    a.attach(1u << kOut, nullptr, nullptr);
    REQUIRE(a.start(kOut, 48000, 2));
    // 80 ms (the host's engine started late): cut to the 20 ms target,
    // the newest kept
    auto r = ramp(1, 3840);
    CHECK_EQ(a.device_write(r.data(), 3840), size_t{3840});
    std::vector<int16_t> out(480 * 2);
    CHECK_EQ(a.host_read(out.data(), 240, 2), size_t{240});
    CHECK_EQ(out[0], int16_t{1 + 2880});
    CHECK_EQ(out[1], int16_t{-(1 + 2880)});
    OutStats st = a.out_stats();
    CHECK_EQ(st.resync_frames, uint64_t{2880});
    CHECK_EQ(st.silence_skipped, uint64_t{0});
    CHECK_EQ(st.max_fill_us, 80000u);
    // a new stream: 30 ms of digital silence, then 10 ms of sound: above
    // the band (25 ms), the silence goes down to the target first
    REQUIRE(a.start(kOut, 48000, 2));
    std::vector<int16_t> quiet(1440 * 2, 0);
    CHECK_EQ(a.device_write(quiet.data(), 1440), size_t{1440});
    r = ramp(100, 480);
    CHECK_EQ(a.device_write(r.data(), 480), size_t{480});
    CHECK_EQ(a.host_read(out.data(), 240, 2), size_t{240});
    st = a.out_stats();
    CHECK_EQ(st.silence_skipped, uint64_t{960});  // 40 ms down to 20 ms
    CHECK_EQ(st.resync_frames, uint64_t{2880});
    CHECK(out[0] == 0 && out[479] == 0);  // the 10 ms of silence left come first
    CHECK_EQ(a.host_read(out.data(), 240, 2), size_t{240});
    CHECK(out[0] == 0 && out[479] == 0);
    CHECK_EQ(a.host_read(out.data(), 240, 2), size_t{240});
    CHECK_EQ(out[0], int16_t{100});
    CHECK_EQ(out[478], int16_t{100 + 239});
    // sound above the band is never skipped
    REQUIRE(a.start(kOut, 48000, 2));
    r = ramp(7, 1440);
    CHECK_EQ(a.device_write(r.data(), 1440), size_t{1440});  // 30 ms
    CHECK_EQ(a.host_read(out.data(), 240, 2), size_t{240});
    CHECK_EQ(out[0], int16_t{7});
    CHECK_EQ(a.out_stats().silence_skipped, uint64_t{960});
    a.detach();
}

// The device writes 11.3 ms periods on the host's clock, the host reads
// 5 ms on its audio hardware's, 500 ppm apart either way, for 120 s of
// simulated time: the mean fill stays within the band of the target
// (without the corrections it would walk 60 ms), the host never runs dry
// after the start, and the corrections are at most one frame in 1000
TEST(speaker_drift_corrected)
{
    for (const double ppm : {500.0, -500.0}) {
        HostAudio a;
        a.attach(1u << kOut, nullptr, nullptr);
        REQUIRE(a.start(kOut, 48000, 2));
        std::vector<int16_t> period(544 * 2), out(240 * 2);
        int16_t v = 0;
        double produced = 1088;  // simulated frames due (the 25 ms written first among them)
        uint64_t written = 0, read = 0;
        // 22.7 ms written before the host starts
        for (size_t f = 0; f < 544 * 2; f++) period[f] = static_cast<int16_t>(++v | 1);
        a.device_write(period.data(), 544);
        a.device_write(period.data(), 544);
        written = 1088;
        const double rate_p = 48000.0 * (1 + ppm * 1e-6);
        double min_fill_ms = 1e9, max_fill_ms = 0;
        const int ticks = 120 * 200;  // 5 ms each
        for (int t = 0; t < ticks; t++) {
            produced += rate_p * 0.005;
            while (produced - double(written) >= 544) {
                for (size_t f = 0; f < 544 * 2; f++) period[f] = static_cast<int16_t>(++v | 1);
                CHECK_EQ(a.device_write(period.data(), 544), size_t{544});
                written += 544;
            }
            const size_t n = a.host_read(out.data(), 240, 2);
            read += n;
            if (t > 400) {  // after the first 2 s
                const double fill_ms = a.out_stats().fill_us / 1000.0;
                min_fill_ms = std::min(min_fill_ms, fill_ms);
                max_fill_ms = std::max(max_fill_ms, fill_ms);
            }
        }
        const OutStats st = a.out_stats();
        std::printf("drift %+.0f ppm: mean fill %.1f..%.1f ms, %llu dropped, %llu repeated, %llu short\n", ppm,
                    min_fill_ms, max_fill_ms, static_cast<unsigned long long>(st.dropped),
                    static_cast<unsigned long long>(st.repeated), static_cast<unsigned long long>(st.short_frames));
        CHECK(min_fill_ms >= kOutTargetMs - kOutBandMs - 1.0);
        CHECK(max_fill_ms <= kOutTargetMs + kOutBandMs + 1.0);
        CHECK_EQ(st.resync_frames, uint64_t{0});
        CHECK(st.short_frames < 240);
        // 500 ppm of 120 s = 2880 frames; corrections of 1 in 1000 frames at most
        const uint64_t fixes = ppm > 0 ? st.dropped : st.repeated;
        CHECK(fixes > 2000);
        CHECK(fixes <= read / kOutCorrectionPerFrames + 1);
        CHECK_EQ(ppm > 0 ? st.repeated : st.dropped, uint64_t{0});
        a.detach();
    }
}

// The host's audio hardware asks for more per call than the 5 ms asked
// for (iOS may grant a larger IO buffer): the device writes 11.3 ms
// periods from the stream's start, the host's engine starts 23.7 ms later
// and reads N frames a call on the same clock, for 60 s. The target
// follows the largest call, so after the first second the host never runs
// dry, and in the last 30 s the fill needs no correction (one clock)
TEST(speaker_large_host_calls)
{
    for (const size_t n : {size_t{240}, size_t{480}, size_t{960}, size_t{1024}, size_t{2048}}) {
        HostAudio a;
        a.attach(1u << kOut, nullptr, nullptr);
        REQUIRE(a.start(kOut, 48000, 2));
        std::vector<int16_t> period(544 * 2), out(n * 2);
        int16_t v = 0;
        // in time order (frames of the one clock): the device's period k
        // at k * 544, the host's call m at 1136 + m * n
        uint64_t k = 0, m = 0, short_after = 0, calls_after = 0, fixes_half = 0;
        const uint64_t end = 60 * 48000, settle = 48000, half = 30 * 48000;
        double min_fill_ms = 1e9, max_fill_ms = 0;
        while (true) {
            const uint64_t tw = k * 544, tr = 1136 + m * n;
            if (std::min(tw, tr) >= end) break;
            if (tw <= tr) {
                for (size_t f = 0; f < 544 * 2; f++) period[f] = static_cast<int16_t>(++v | 1);
                a.device_write(period.data(), 544);
                k++;
                continue;
            }
            const uint64_t before = a.out_stats().short_frames;
            a.host_read(out.data(), n, 2);
            m++;
            if (tr >= half && !fixes_half) fixes_half = a.out_stats().dropped + a.out_stats().repeated + 1;
            if (tr >= settle) {
                calls_after++;
                short_after += a.out_stats().short_frames > before;
                const double fill_ms = a.out_stats().fill_us / 1000.0;
                min_fill_ms = std::min(min_fill_ms, fill_ms);
                max_fill_ms = std::max(max_fill_ms, fill_ms);
            }
        }
        const OutStats st = a.out_stats();
        const uint64_t late_fixes = st.dropped + st.repeated + 1 - fixes_half;
        std::printf("calls of %zu frames: %llu of %llu calls short after 1 s, target %.1f ms, mean fill %.1f..%.1f "
                    "ms, %llu dropped, %llu repeated (%llu in the last 30 s)\n",
                    n, static_cast<unsigned long long>(short_after), static_cast<unsigned long long>(calls_after),
                    st.target_us / 1000.0, min_fill_ms, max_fill_ms, static_cast<unsigned long long>(st.dropped),
                    static_cast<unsigned long long>(st.repeated), static_cast<unsigned long long>(late_fixes));
        CHECK_EQ(short_after, uint64_t{0});
        CHECK(late_fixes < 10);
        CHECK_EQ(st.resync_frames, uint64_t{0});
        CHECK_EQ(st.max_call_frames, static_cast<uint32_t>(n));
        // 5 ms calls keep the 20 ms target; larger ones the call plus 15 ms
        CHECK_EQ(st.target_us, static_cast<uint32_t>(std::max<double>(kOutTargetMs * 1000.0, n * 1e6 / 48000 + kOutHeadroomMs * 1000.0)));
        a.detach();
    }
}

TEST(speaker_correction_interpolates)
{
    // a fill held above the band (31 to 52 ms): each correction reads one frame
    // more, spread over the call by linear interpolation; a ramp stays a
    // ramp (monotonic, the other channel its negation within a rounding),
    // from the ring's next frame to the one after the call's last
    HostAudio a;
    a.attach(1u << kOut, nullptr, nullptr);
    REQUIRE(a.start(kOut, 48000, 2));
    auto pre = ramp(1, 1500);
    REQUIRE(a.device_write(pre.data(), 1500) == 1500);
    int16_t next = 1501;
    std::vector<int16_t> out(1000 * 2);
    uint64_t corrected = 0;
    int16_t first = 1;  // the ring's next frame
    for (int i = 0; i < 25; i++) {
        auto r = ramp(next, 1000);
        REQUIRE(a.device_write(r.data(), 1000) == 1000);
        next = static_cast<int16_t>(next + 1000);
        const uint64_t before = a.out_stats().dropped;
        REQUIRE(a.host_read(out.data(), 1000, 2) == 1000);
        CHECK_EQ(out[0], first);
        bool monotonic = true;
        for (size_t f = 1; f < 1000; f++)
            monotonic = monotonic && out[2 * f] >= out[2 * f - 2] && std::abs(out[2 * f + 1] + out[2 * f]) <= 1;
        CHECK(monotonic);
        const bool fixed = a.out_stats().dropped > before;
        corrected += fixed;
        // 1001 frames onto 1000 (the last is the 1001st), else 1000 as they are
        CHECK_EQ(out[2 * 999] - out[0], fixed ? 1000 : 999);
        first = static_cast<int16_t>(out[2 * 999] + 1);
    }
    CHECK(corrected > 5);
    CHECK_EQ(a.out_stats().repeated, uint64_t{0});
    a.detach();
}
