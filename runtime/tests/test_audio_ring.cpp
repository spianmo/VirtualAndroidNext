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
// them (HostAudioBackend).
#include <atomic>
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
    CHECK_EQ(a.host_read(out.data(), 1000, 2), size_t{1000});
    CHECK_EQ(a.device_write(pcm.data(), 2000), size_t{1000});
    // a restart (another rate, mono): the last stream's frames are skipped
    REQUIRE(a.start(kOut, 16000, 1));
    CHECK_EQ(a.host_read(out.data(), 10000, 1), size_t{0});
    for (size_t i = 0; i < 100; i++) pcm[i] = static_cast<int16_t>(1000 + i);
    CHECK_EQ(a.device_write(pcm.data(), 5000), size_t{1600});  // 100 ms of 16 kHz mono
    CHECK_EQ(a.host_read(out.data(), 100, 2), size_t{0});       // not stereo any more
    CHECK_EQ(a.host_read(out.data(), 100, 1), size_t{100});
    CHECK(out[0] == 1000 && out[99] == 1099);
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
