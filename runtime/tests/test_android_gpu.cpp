// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-android-gpu: the renderer's GPU gate through the Android
// extension (android_host.h, gpu_pause(); gfx/README.md, The GPU gate) with
// the stand-in renderer (android/fake_gfx.cpp), in a process of its own
// (one renderer per process). A pause asked before the renderer exists is
// held and the renderer starts with its gate closed, before the guest's
// pipes are registered; a resume opens it; a pause of a running renderer
// passes the bound and answers VAN_VM_GPU_E_BUSY with the reason when the
// renderer's work did not finish; the state reaches gpu_info(); a lost GPU
// context reported by the renderer reaches the run's log, the embedder
// once, gpu_info() and gpu_lost() for the rest of the process, and the
// embedder again at the start of a later run (gpu_gate_through_the_extension).
// A renderer without the gate (a host other than Apple's: its state's gate
// 0) is never asked to close, and a pause answers VAN_VM_GPU_E_NONE with
// that reason, nothing paused (gpu_without_a_gate). One case per process:
//
//   van-runtime-test-android-gpu gpu_gate_through_the_extension|gpu_without_a_gate
#include <dlfcn.h>
#include <sys/mman.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>

#include "android/fake_gfx.h"
#include "android_host.h"
#include "check.h"
#include "van/runtime/runtime.h"

using namespace van::runtime;
namespace android = van::runtime::android;

namespace {

constexpr uint64_t kRamSize = 64ull << 20;

// The stand-in's state before the extension loads it
FakeGfxState* load_fake_state()
{
    void* h = dlopen(VAN_TEST_FAKE_GFX, RTLD_NOW);
    if (!h) return nullptr;
    auto fn = reinterpret_cast<FakeGfxStateFn>(dlsym(h, "van_fake_gfx_state"));
    return fn ? fn() : nullptr;  // (kept loaded)
}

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
    return std::string(scratch ? scratch : "/tmp") + "/van-rt-android-gpu.log";
}

std::unique_ptr<Runtime> make_run(void* ram, std::string* err)
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::File, log_path()};
    c.extensions = {"android"};
    c.extension_options["android.gfx"] = VAN_TEST_FAKE_GFX;
    c.display.width = 720;
    c.display.height = 1280;
    c.display.density = 320;
    return Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, err);
}

bool log_has(const std::string& text)
{
    std::ifstream in(log_path());
    for (std::string line; std::getline(in, line);)
        if (line.find(text) != std::string::npos) return true;
    return false;
}

struct Lost {
    int calls = 0;
    std::string reason;
} g_lost;

void on_lost(void*, const char* reason)
{
    g_lost.calls++;
    g_lost.reason = reason ? reason : "";
}

}  // namespace

TEST(gpu_gate_through_the_extension)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    std::remove(log_path().c_str());
    android::Embedder keeper{};
    keeper.gpu_lost = on_lost;
    android::set_embedder(&keeper);
    std::string err, why;

    // before the renderer: held, no renderer asked
    CHECK_EQ(android::gpu_pause(500, &why), 0);
    CHECK(android::gpu_info().paused);
    CHECK(!android::gpu_lost(nullptr));

    // the run's renderer starts with its gate closed
    auto rt = make_run(ram, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    FakeGfxState* fake = fake_state();
    REQUIRE(fake);
    CHECK_EQ(fake->inits, 1);
    CHECK_EQ(fake->gpu_calls, 1);
    CHECK(fake->gpu_closed);
    CHECK(log_has("android: the renderer starts with its GPU gate closed (0)"));
    CHECK(fake->gpu_lost != nullptr);

    // a resume opens it; a pause closes it with the caller's bound
    CHECK_EQ(android::gpu_resume(), 0);
    CHECK(!fake->gpu_closed);
    CHECK(!android::gpu_info().paused);
    CHECK_EQ(android::gpu_pause(1500, &why), 0);
    CHECK(fake->gpu_closed);
    CHECK_EQ(fake->gpu_timeout_ms, 1500u);
    android::GpuInfo info = android::gpu_info();
    CHECK(info.paused);
    CHECK_EQ(info.pauses, 2u);
    CHECK_EQ(info.close_ms, 7u);
    CHECK_EQ(info.refused, 3u);
    CHECK(info.probe);
    // the renderer's work did not finish in time: closed, with the reason
    fake->gpu_busy = true;
    why.clear();
    CHECK_EQ(android::gpu_pause(250, &why), VAN_VM_GPU_E_BUSY);
    CHECK(why.find("did not finish within 250 ms") != std::string::npos);
    CHECK(fake->gpu_closed);
    fake->gpu_busy = false;
    CHECK_EQ(android::gpu_resume(), 0);
    CHECK(!fake->gpu_closed);

    // the renderer reports its GPU context lost (its probe's thread)
    REQUIRE(fake->gpu_lost);
    fake->gpu_lost(fake->gpu_lost_opaque, "the probe's context reports a reset");
    fake->gpu_lost(fake->gpu_lost_opaque, "again");
    CHECK_EQ(g_lost.calls, 1);
    CHECK(g_lost.reason == "the probe's context reports a reset");
    CHECK(log_has("android: the renderer's GPU context was lost (the probe's context reports a reset): the "
                  "renderer cannot draw again in this process"));
    std::string reason;
    CHECK(android::gpu_lost(&reason));
    CHECK(reason == "the probe's context reports a reset");
    info = android::gpu_info();
    CHECK(info.lost);
    CHECK(info.reason == reason);
    // a pause asks the renderer nothing more (nothing to hold)
    const int calls = fake->gpu_calls;
    CHECK_EQ(android::gpu_pause(500, &why), 0);
    CHECK_EQ(fake->gpu_calls, calls);
    CHECK_EQ(android::gpu_resume(), 0);

    rt->stop();
    rt.reset();
    // the loss outlives the run
    CHECK(android::gpu_lost(nullptr));
    // a later run of the renderer (a reboot, or a run whose start came
    // between the loss and the stop request) tells the embedder again at
    // its start, when the run can be stopped
    rt = make_run(ram, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    CHECK_EQ(fake->inits, 1);
    CHECK_EQ(g_lost.calls, 2);
    CHECK(g_lost.reason == "the probe's context reports a reset");
    CHECK(log_has("android: the renderer's GPU context was lost before this run (the probe's context reports a "
                  "reset): the embedder is told again"));
    rt->stop();
    rt.reset();
    android::set_embedder(nullptr);
    ::munmap(ram, kRamSize);
}

TEST(gpu_without_a_gate)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    std::remove(log_path().c_str());
    FakeGfxState* fake = load_fake_state();
    REQUIRE(fake);
    fake->no_gate = true;
    android::Embedder keeper{};
    keeper.gpu_lost = on_lost;
    android::set_embedder(&keeper);
    std::string err, why;

    // held before the renderer, as with a gate
    CHECK_EQ(android::gpu_pause(500, &why), 0);
    CHECK(android::gpu_info().paused);
    auto rt = make_run(ram, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    CHECK_EQ(fake->inits, 1);
    // the renderer has none: not asked, no close in the log
    CHECK_EQ(fake->gpu_calls, 0);
    CHECK(!log_has("starts with its GPU gate closed"));
    CHECK(!android::gpu_info().paused);
    why.clear();
    CHECK_EQ(android::gpu_pause(500, &why), VAN_VM_GPU_E_NONE);
    CHECK(why.find("has no GPU gate") != std::string::npos);
    CHECK_EQ(fake->gpu_calls, 0);
    CHECK(!android::gpu_info().paused);
    CHECK(!android::gpu_info().probe);
    CHECK_EQ(android::gpu_resume(), 0);
    CHECK_EQ(fake->gpu_calls, 0);

    rt->stop();
    rt.reset();
    android::set_embedder(nullptr);
    ::munmap(ram, kRamSize);
}
