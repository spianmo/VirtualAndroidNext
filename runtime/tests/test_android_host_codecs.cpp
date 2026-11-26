// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-android-host-codecs: the Android extension's host video decoders
// (android/host_codecs.h) without a kernel, with the stand-in renderer
// (android/fake_gfx.cpp); a process of its own (one renderer per process).
// The plan from boot.json's androidboot properties and the option; a run
// whose properties switch on H.264 and HEVC serves the media sub-device on
// the board's goldfish_address_space as the guest's c2.goldfish decoder
// uses it (its block, a decoder, an access unit, a picture into a colour
// buffer through van_gfx_update_color_buffer() on a host thread, a version
// 100 decoder's picture into the block's guest memory), releases the
// decoders' sessions at a pause (each decoder's suspend) and reports at
// its stop; a run without the properties refuses the media sub-device;
// host VP8/VP9 is refused. The uploads with a renderer that is behind (a
// late picture, the pictures dropped while it is, a queued one never
// written once its wait ended, a bounded end) and a run's end with a
// request still running (the object kept, its uploads and log ended).
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "android/fake_gfx.h"
#include "android_host.h"
#include "check.h"
#include "host_codecs.h"
#include "van/devices/goldfish/address_space.h"
#include "van/runtime/runtime.h"

using namespace van::runtime;
namespace android = van::runtime::android;
namespace gf = van::devices::goldfish;
namespace ranchu = van::devices::ranchu;
namespace media = van::services::media;

namespace {

constexpr uint64_t kRamSize = 64ull << 20;

FakeGfxState* fake_state()
{
    void* h = dlopen(VAN_TEST_FAKE_GFX, RTLD_NOW | RTLD_NOLOAD);
    if (!h) return nullptr;
    auto fn = reinterpret_cast<FakeGfxStateFn>(dlsym(h, "van_fake_gfx_state"));
    dlclose(h);
    return fn ? fn() : nullptr;
}

std::string log_path()
{
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    return std::string(scratch ? scratch : "/tmp") + "/van-rt-android-host-codecs.log";
}

bool log_has(const std::string& text)
{
    std::ifstream in(log_path());
    for (std::string line; std::getline(in, line);)
        if (line.find(text) != std::string::npos) return true;
    return false;
}

std::unique_ptr<Runtime> make_run(void* ram, const std::map<std::string, std::string>& boot, std::string* err)
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::File, log_path()};
    c.extensions = {"android"};
    c.extension_options["android.gfx"] = VAN_TEST_FAKE_GFX;
    c.extension_options["android.host_codecs"] = "synthetic";
    c.androidboot = boot;
    return Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, err);
}

// The guest's goldfish_address_space driver and GoldfishMediaTransportImpl
// on the board's device
struct MediaGuest {
    MediaGuest(Runtime& rt, void* ram) : rt(rt), ram(static_cast<uint8_t*>(ram)), bus(rt.board().bus())
    {
        h = bus.map(ranchu::kAddressSpaceBase, gf::kAddressSpaceWindowSize);
    }
    Runtime& rt;
    uint8_t* ram;
    const van::devices::MmioBus& bus;
    std::optional<van::devices::MmioHandle> h;
    uint64_t handle = 0;
    uint64_t offset = 0;
    static constexpr uint64_t kPingPage = 0x100000;
    const uint64_t base = ranchu::kAddressSpaceAreaBase;

    void put(uint64_t off, uint64_t v) { std::memcpy(ram + kPingPage + off, &v, 8); }
    uint64_t get(uint64_t off)
    {
        uint64_t v;
        std::memcpy(&v, ram + kPingPage + off, 8);
        return v;
    }
    uint64_t ping(uint64_t at, uint64_t size, uint64_t metadata)
    {
        put(0, base + at);
        put(8, size);
        put(16, metadata);
        bus.write(*h, gf::as_reg::kPing, 4, handle);
        return get(16);
    }
    // open, allocate the block, select the media sub-device; the selection's answer
    uint64_t open()
    {
        bus.write(*h, gf::as_reg::kGuestPageSize, 4, 4096);
        bus.write(*h, gf::as_reg::kPhysStartLow, 4, base & 0xffffffff);
        bus.write(*h, gf::as_reg::kPhysStartHigh, 4, base >> 32);
        bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kGenHandle);
        handle = bus.read(*h, gf::as_reg::kHandle, 4);
        bus.write(*h, gf::as_reg::kPingInfoAddrLow, 4, kPingPage);
        bus.write(*h, gf::as_reg::kPingInfoAddrHigh, 4, 0);
        bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kTellPingInfoAddr);
        bus.write(*h, gf::as_reg::kBlockSizeLow, 4, gf::kMediaBlockSize & 0xffffffff);
        bus.write(*h, gf::as_reg::kBlockSizeHigh, 4, gf::kMediaBlockSize >> 32);
        bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kAllocateBlock);
        offset = bus.read(*h, gf::as_reg::kBlockOffsetLow, 4) |
                 (uint64_t{bus.read(*h, gf::as_reg::kBlockOffsetHigh, 4)} << 32);
        return ping(offset, 0, static_cast<uint64_t>(gf::as_type::kMedia));
    }
    uint8_t* block(unsigned slot = 0) { return rt.device_memory().arena() + offset + slot * media::kSlotSize; }
    void param(unsigned n, uint64_t v, unsigned slot = 0) { std::memcpy(block(slot) + 8 * n, &v, 8); }
    template <typename T>
    T ret(unsigned byte, unsigned slot = 0)
    {
        T v{};
        std::memcpy(&v, block(slot) + media::kResultOffset + byte, sizeof(T));
        return v;
    }
    void send(media::Codec c, media::Op op, unsigned slot = 0)
    {
        ping(offset, 0, uint64_t{static_cast<uint8_t>(c)} << 56 | uint64_t{slot} << 8 | static_cast<uint8_t>(op));
    }
    void close() { bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kDestroyHandle); }
};

const std::vector<uint8_t> kIdr = {0, 0, 0, 1, 0x65, 0x88, 0x84, 0, 0x33};

// A renderer that holds the pictures while `hold` is set (at most 20 s),
// and records the colour buffers written
struct SlowRenderer {
    std::mutex mu;
    std::condition_variable cv;
    bool hold = false;
    int entered = 0;
    std::vector<uint32_t> written;

    void set_hold(bool h)
    {
        std::lock_guard lock(mu);
        hold = h;
        cv.notify_all();
    }
    bool wait_entered(int n)
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, std::chrono::seconds(10), [&] { return entered >= n; });
    }
    bool wait_written(size_t n)
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, std::chrono::seconds(10), [&] { return written.size() >= n; });
    }
    std::vector<uint32_t> writes()
    {
        std::lock_guard lock(mu);
        return written;
    }
};

SlowRenderer& slow()
{
    static SlowRenderer r;
    return r;
}

int slow_update(uint32_t handle, uint32_t, uint32_t, const uint8_t*, size_t)
{
    SlowRenderer& r = slow();
    std::unique_lock lock(r.mu);
    r.entered++;
    r.cv.notify_all();
    r.cv.wait_for(lock, std::chrono::seconds(20), [&] { return !r.hold; });
    r.written.push_back(handle);
    r.cv.notify_all();
    return 0;
}

// The service's requests straight from a host buffer that stands for the
// block (GoldfishMediaTransportImpl's layout)
struct HostGuest {
    explicit HostGuest(media::MediaCodecService& s) : svc(s), block(gf::kMediaBlockSize, 0) {}
    media::MediaCodecService& svc;
    std::vector<uint8_t> block;

    uint8_t* at(unsigned slot) { return block.data() + slot * media::kSlotSize; }
    void param(unsigned slot, unsigned n, uint64_t v) { std::memcpy(at(slot) + 8 * n, &v, 8); }
    void send(media::Op op, unsigned slot)
    {
        svc.ping(1, uint64_t{static_cast<uint8_t>(media::Codec::H264)} << 56 | uint64_t{slot} << 8 |
                        static_cast<uint8_t>(op),
                 block.data(), block.size());
    }
    uint64_t init(unsigned slot)
    {
        const uint64_t p[] = {200, 64, 32, 64, 32, 1};
        for (unsigned n = 0; n < 6; n++) param(slot, n, p[n]);
        send(media::Op::InitContext, slot);
        uint64_t id = 0;
        std::memcpy(&id, at(slot) + media::kResultOffset, 8);
        return id;
    }
    // an access unit, then its picture to colour buffer `cb`
    void picture(unsigned slot, uint64_t id, uint64_t pts, uint32_t cb)
    {
        std::memcpy(at(slot) + 4096, kIdr.data(), kIdr.size());
        param(slot, 0, id);
        param(slot, 1, 4096);
        param(slot, 2, kIdr.size());
        param(slot, 3, pts);
        send(media::Op::DecodeImage, slot);
        param(slot, 0, id);
        param(slot, 1, 4096);
        param(slot, 2, cb);
        send(media::Op::GetImage, slot);
    }
};

struct Lines {
    std::mutex mu;
    std::vector<std::string> lines;
    android::HostCodecs::LogFn fn()
    {
        return [this](const std::string& l) {
            std::lock_guard lock(mu);
            lines.push_back(l);
        };
    }
    size_t count()
    {
        std::lock_guard lock(mu);
        return lines.size();
    }
    bool has(const std::string& text)
    {
        std::lock_guard lock(mu);
        for (const auto& l : lines)
            if (l.find(text) != std::string::npos) return true;
        return false;
    }
};

double ms_since(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

TEST(plan_from_the_boot_properties)
{
    android::HostCodecsPlan p;
    std::string err;
    REQUIRE(android::plan_host_codecs({}, nullptr, p, &err));
    CHECK(!p.wanted());
    REQUIRE(android::plan_host_codecs({{"androidboot.qemu.hwcodec.avcdec", "2"}}, nullptr, p, &err));
    CHECK(p.h264 && !p.hevc);
#ifdef __APPLE__
    CHECK(p.decoder == "videotoolbox");
#else
    CHECK(p.decoder == "none");
#endif
    REQUIRE(android::plan_host_codecs(
        {{"androidboot.qemu.hwcodec.avcdec", "2"}, {"androidboot.qemu.hwcodec.hevcdec", "2"}}, nullptr, p, &err));
    CHECK(p.h264 && p.hevc);
    // only "2" switches a family on (the guest's store reads it so)
    REQUIRE(android::plan_host_codecs({{"androidboot.qemu.hwcodec.avcdec", "1"}}, nullptr, p, &err));
    CHECK(!p.wanted());
    const std::string synthetic = "synthetic", bogus = "ffmpeg";
    REQUIRE(android::plan_host_codecs({{"androidboot.qemu.hwcodec.hevcdec", "2"}}, &synthetic, p, &err));
    CHECK(p.decoder == "synthetic");
    CHECK(!android::plan_host_codecs({}, &bogus, p, &err));
    CHECK(err.find("host_codecs is auto, synthetic") != std::string::npos);
    err.clear();
    CHECK(!android::plan_host_codecs({{"androidboot.qemu.hwcodec.vpxdec", "2"}}, nullptr, p, &err));
    CHECK(err.find("VP8/VP9") != std::string::npos);
}

TEST(a_run_serves_the_guests_decoders)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    std::remove(log_path().c_str());
    const android::Embedder keeper{};  // keeps the renderer across the runs, as the in-process guest's
    android::set_embedder(&keeper);
    std::string err;
    auto rt = make_run(ram, {{"androidboot.qemu.hwcodec.avcdec", "2"}, {"androidboot.qemu.hwcodec.hevcdec", "2"}},
                       &err);
    REQUIRE(rt);
    sigset_t kernel;  // the kernel's thread takes its host signals (UML: SIGALRM, SIGIO)
    sigemptyset(&kernel);
    sigaddset(&kernel, SIGALRM);
    sigaddset(&kernel, SIGIO);
    pthread_sigmask(SIG_UNBLOCK, &kernel, nullptr);
    set_host_thread_faults(true);
    REQUIRE(rt->start(&err));
    FakeGfxState* fake = fake_state();
    REQUIRE(fake);
    CHECK(log_has("android: host video decoding of H.264, HEVC with synthetic, pictures to colour buffers through "
                  "the renderer"));

    MediaGuest g(*rt, ram);
    REQUIRE(g.h);
    REQUIRE(g.open() == 0);  // the media sub-device answers the selection
    CHECK_EQ(rt->board().address_space()->media_block_count(), 1u);
    // a version 200 decoder: the picture into colour buffer 42
    g.param(0, 200);
    g.param(1, 64);
    g.param(2, 32);
    g.param(3, 64);
    g.param(4, 32);
    g.param(5, 1);
    g.send(media::Codec::H264, media::Op::InitContext);
    const uint64_t id = g.ret<uint64_t>(0);
    REQUIRE(id != 0);
    std::memcpy(g.block() + 4096, kIdr.data(), kIdr.size());
    g.param(0, id);
    g.param(1, 4096);
    g.param(2, kIdr.size());
    g.param(3, 1234);
    g.send(media::Codec::H264, media::Op::DecodeImage);
    CHECK_EQ(g.ret<uint64_t>(0), kIdr.size());
    g.param(0, id);
    g.param(1, 4096);
    g.param(2, 42);
    g.send(media::Codec::H264, media::Op::GetImage);
    CHECK_EQ(g.ret<int32_t>(0), static_cast<int32_t>(media::i420_size(64, 32)));
    CHECK_EQ(g.ret<uint64_t>(24), 1234u);
    CHECK_EQ(fake->updates, 1);
    CHECK_EQ(fake->update_handle, 42u);
    CHECK_EQ(fake->update_width, 64u);
    CHECK_EQ(fake->update_height, 32u);
    {
        std::vector<uint8_t> want(media::i420_size(64, 32));
        for (size_t i = 0; i < want.size(); i++) want[i] = media::synthetic_byte(1234, i);
        uint64_t sum = 1469598103934665603ull;
        for (uint8_t b : want) sum = (sum ^ b) * 1099511628211ull;
        CHECK_EQ(fake->update_sum, sum);
    }
    // on a host thread, never the pinging one: the kernel's signals blocked
    CHECK(fake->update_caller.recorded && fake->update_caller.sigalrm_blocked && fake->update_caller.sigio_blocked);
    CHECK(!fake->update_caller.sigsegv_blocked);

    // a version 100 decoder (slot 1): the picture into the block's guest
    // memory, at the output offset GetImage names
    g.param(0, 100, 1);
    g.param(1, 32, 1);
    g.param(2, 16, 1);
    g.param(3, 32, 1);
    g.param(4, 16, 1);
    g.param(5, 1, 1);
    g.send(media::Codec::Hevc, media::Op::InitContext, 1);
    const uint64_t id100 = g.ret<uint64_t>(0, 1);
    REQUIRE(id100 != 0);
    const std::vector<uint8_t> hevc_idr = {0, 0, 0, 1, 0x26, 0x01, 0xaf, 0x10};  // IDR_W_RADL
    std::memcpy(g.block(1) + 4096, hevc_idr.data(), hevc_idr.size());
    g.param(0, id100, 1);
    g.param(1, 4096, 1);
    g.param(2, hevc_idr.size(), 1);
    g.param(3, 77, 1);
    g.send(media::Codec::Hevc, media::Op::DecodeImage, 1);
    CHECK_EQ(g.ret<uint64_t>(0, 1), hevc_idr.size());
    std::memset(g.block(1) + 8192, 0, media::i420_size(32, 16));
    g.param(0, id100, 1);
    g.param(1, 8192, 1);
    g.param(2, ~uint64_t{0}, 1);  // no colour buffer
    g.send(media::Codec::Hevc, media::Op::GetImage, 1);
    CHECK_EQ(g.ret<int32_t>(0, 1), static_cast<int32_t>(media::i420_size(32, 16)));
    CHECK_EQ(g.ret<uint64_t>(24, 1), 77u);
    {
        size_t wrong = 0;
        for (size_t i = 0; i < media::i420_size(32, 16); i++) wrong += g.block(1)[8192 + i] != media::synthetic_byte(77, i);
        CHECK_EQ(wrong, 0u);
    }
    CHECK_EQ(fake->updates, 1);  // none to the renderer

    // the pause releases the decoders' sessions: each decoder's suspend
    rt->pause();
    CHECK(log_has("android: host video decoding: the decoders' sessions released for the pause"));
    rt->resume();

    // the codec process goes: its decoders with it
    g.close();
    CHECK_EQ(rt->board().address_space()->media_block_count(), 0u);
    rt->stop();
    CHECK(log_has("android: host video decoding (synthetic): 2 decoders (0 refused), 2 pictures, 0 black, 0 errors, "
                  "0 session resets, 1 pauses (2 decoder suspends); 1 to colour buffers (0 late, 0 dropped, 0 failed), "
                  "1 to guest memory"));
    CHECK_EQ(android::host_codecs_kept(), 0u);
    rt.reset();

    // without the properties the media sub-device is not there
    rt = make_run(ram, {}, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    MediaGuest none(*rt, ram);
    CHECK_EQ(none.open(), ~uint64_t{0});
    CHECK_EQ(rt->board().address_space()->media_block_count(), 0u);
    rt->stop();
    rt.reset();

    // host VP8/VP9 is refused: the guest's decoders would find no host
    rt = make_run(ram, {{"androidboot.qemu.hwcodec.vpxdec", "2"}}, &err);
    if (rt) {
        CHECK(!rt->start(&err));
        rt->stop();
        rt.reset();
    }
    CHECK(err.find("VP8/VP9") != std::string::npos);
    set_host_thread_faults(false);
    android::set_embedder(nullptr);
    ::munmap(ram, kRamSize);
}

// The renderer is behind: a picture it holds past the request's 1 s is
// late (it may still land); while it is, the next pictures are dropped at
// once; a picture still queued when its wait ends is never written; the
// end waits at most 1 s for a picture the renderer holds
TEST(the_uploads_when_the_renderer_is_behind)
{
    android::HostCodecsPlan plan;
    plan.h264 = true;
    plan.decoder = "synthetic";
    Lines log;
    auto codecs = std::make_unique<android::HostCodecs>(
        plan, [] { return static_cast<VanGfxUpdateColorBufferFn>(&slow_update); }, log.fn());
    HostGuest a(codecs->service()), b(codecs->service());
    const uint64_t ida = a.init(0), idb = b.init(1);
    REQUIRE(ida != 0 && idb != 0);

    // A's picture (colour buffer 5) is held; B's (8) queues behind it
    slow().set_hold(true);
    auto t0 = std::chrono::steady_clock::now();
    std::thread first([&] { a.picture(0, ida, 1, 5); });
    REQUIRE(slow().wait_entered(1));
    std::thread second([&] { b.picture(1, idb, 2, 8); });
    first.join();
    const double first_ms = ms_since(t0);
    second.join();
    std::printf("held picture's request %.0f ms, the queued one's %.0f ms\n", first_ms, ms_since(t0));
    CHECK(first_ms >= 900 && first_ms < 3000);
    CHECK_EQ(codecs->upload_timeouts(), 2u);
    // while A's is late: dropped at once
    t0 = std::chrono::steady_clock::now();
    a.picture(0, ida, 3, 6);
    CHECK(ms_since(t0) < 500);
    CHECK_EQ(codecs->uploads_dropped(), 1u);
    CHECK(log.has("media: a picture for colour buffer 6 dropped: the renderer has not finished an earlier one"));
    // the late one lands; B's never does; then pictures go again
    slow().set_hold(false);
    REQUIRE(slow().wait_written(1));
    for (int i = 0; i < 200 && codecs->uploads() < 1; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    a.picture(0, ida, 4, 7);
    CHECK_EQ(codecs->uploads(), 2u);
    CHECK((slow().writes() == std::vector<uint32_t>{5, 7}));

    // the end with a picture the renderer holds: at most 1 s, and the
    // upload thread, left to end on its own, logs nothing more
    slow().set_hold(true);
    std::thread held([&] { a.picture(0, ida, 5, 9); });
    REQUIRE(slow().wait_entered(3));
    held.join();  // its request gave up after 1 s
    const size_t lines = log.count();
    t0 = std::chrono::steady_clock::now();
    android::finish_host_codecs(std::move(codecs), true, log.fn());
    const double end_ms = ms_since(t0);
    std::printf("the end with the renderer stuck: %.0f ms\n", end_ms);
    CHECK(end_ms >= 900 && end_ms < 3000);
    CHECK(log.has("android: host video decoding (synthetic): 2 decoders (0 refused), 5 pictures"));
    CHECK(log.has("to colour buffers (3 late, 1 dropped, 0 failed)"));
    CHECK_EQ(android::host_codecs_kept(), 0u);
    const size_t at_end = log.count();
    CHECK(at_end > lines);
    slow().set_hold(false);
    REQUIRE(slow().wait_written(3));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_EQ(log.count(), at_end);
    CHECK((slow().writes() == std::vector<uint32_t>{5, 7, 9}));
}

// A run's end while a request still runs (the device's detach timed out):
// the object stays, its uploads and its log end
TEST(the_end_with_a_request_still_running)
{
    android::HostCodecsPlan plan;
    plan.h264 = true;
    plan.decoder = "synthetic";
    Lines log;
    const int entered = slow().entered;
    auto codecs = std::make_unique<android::HostCodecs>(
        plan, [] { return static_cast<VanGfxUpdateColorBufferFn>(&slow_update); }, log.fn());
    android::HostCodecs* kept = codecs.get();
    HostGuest a(kept->service());
    const uint64_t id = a.init(0);
    REQUIRE(id != 0);
    const auto t0 = std::chrono::steady_clock::now();
    android::finish_host_codecs(std::move(codecs), false, log.fn());
    CHECK(ms_since(t0) < 500);
    CHECK_EQ(android::host_codecs_kept(), 1u);
    CHECK(log.has("android: host video decoding (synthetic): 1 decoders (0 refused), 0 pictures"));
    CHECK(log.has("android: host video decoding: a request still runs after the device's 2 s; the decoders stay "
                  "until the process ends"));
    // the request that still ran: its picture reaches no renderer, nothing is logged
    const size_t lines = log.count();
    a.picture(0, id, 1, 5);
    a.send(media::Op::GetImage, 31);  // a bad request (no such decoder), which logs otherwise
    CHECK_EQ(slow().entered, entered);
    CHECK_EQ(log.count(), lines);
}
