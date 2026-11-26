// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-android-host-codecs: the Android extension's host video decoders
// (android/host_codecs.h) without a kernel, with the stand-in renderer
// (android/fake_gfx.cpp); a process of its own (one renderer per process).
// The plan from boot.json's androidboot properties and the option; a run
// whose properties switch on H.264 and HEVC serves the media sub-device on
// the board's goldfish_address_space as the guest's c2.goldfish decoder
// uses it (its block, a decoder, an access unit, a picture into a colour
// buffer through van_gfx_update_color_buffer() on a host thread, the
// guest's memory for a version 100 decoder), releases the decoders'
// sessions at a pause and reports at its stop; a run without the
// properties refuses the media sub-device; host VP8/VP9 is refused.
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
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
    uint8_t* block() { return rt.device_memory().arena() + offset; }
    void param(unsigned n, uint64_t v) { std::memcpy(block() + 8 * n, &v, 8); }
    template <typename T>
    T ret(unsigned byte)
    {
        T v{};
        std::memcpy(&v, block() + media::kResultOffset + byte, sizeof(T));
        return v;
    }
    void send(media::Codec c, media::Op op)
    {
        ping(offset, 0, uint64_t{static_cast<uint8_t>(c)} << 56 | static_cast<uint8_t>(op));
    }
    void close() { bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kDestroyHandle); }
};

const std::vector<uint8_t> kIdr = {0, 0, 0, 1, 0x65, 0x88, 0x84, 0, 0x33};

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

    // the pause releases the decoders' sessions
    rt->pause();
    CHECK(log_has("android: host video decoding: the decoders' sessions released for the pause"));
    rt->resume();

    // the codec process goes: its decoders with it
    g.close();
    CHECK_EQ(rt->board().address_space()->media_block_count(), 0u);
    rt->stop();
    CHECK(log_has("android: host video decoding (synthetic): 1 decoders (0 refused), 1 pictures, 0 black, 0 errors, "
                  "0 session resets, 1 pauses; 1 to colour buffers (0 late, 0 failed), 0 to guest memory"));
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
