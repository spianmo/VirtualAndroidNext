// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-android-renderer: the process's renderer across runs of the
// Android extension (android/android_extension.cpp), with the stand-in
// renderer (android/fake_gfx.cpp) and an embedder that keeps it, as the
// in-process guest's does; a process of its own (one renderer per
// process). The first run creates the renderer with its display; a run
// with another display (size and density) gets the same renderer, given
// that display before its guest runs (van_gfx_set_display(), once), and a
// run with the same display again gets it unchanged; renderer_serves()
// answers for any display of the same library, not for another library; a
// renderer that refuses the display fails that run's start with the reason
// (and the next run with a display it takes starts); what the renderer
// would refuse renderer_serves() refuses and the run's start fails with
// that reason before the renderer is asked: a display the renderer takes in
// no case (0, over VAN_GFX_MAX_DISPLAY) and another display while guest
// connections of an earlier run are open (dpi 0 is 320: the same display
// then, served); once a run without the embedder tore it down, no run with
// a renderer can start in the process and renderer_serves() says why.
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
    return std::string(scratch ? scratch : "/tmp") + "/van-rt-android-renderer.log";
}

// A run's runtime with the stand-in renderer and that display
std::unique_ptr<Runtime> make_run(void* ram, uint32_t width, uint32_t height, uint32_t dpi, std::string* err)
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::File, log_path()};
    c.extensions = {"android"};
    c.extension_options["android.gfx"] = VAN_TEST_FAKE_GFX;
    c.display.width = width;
    c.display.height = height;
    c.display.density = dpi;
    return Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, err);
}

bool log_has(const std::string& text)
{
    std::ifstream in(log_path());
    for (std::string line; std::getline(in, line);)
        if (line.find(text) != std::string::npos) return true;
    return false;
}

}  // namespace

TEST(renderer_follows_the_display)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    std::remove(log_path().c_str());
    const android::Embedder keeper{};  // keeps the renderer, as the in-process guest's
    android::set_embedder(&keeper);
    std::string err, why;

    // the first run creates the renderer with its display
    auto rt = make_run(ram, 720, 1280, 320, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    FakeGfxState* fake = fake_state();
    REQUIRE(fake);
    CHECK_EQ(fake->inits, 1);
    CHECK_EQ(fake->config.display_width, 720u);
    CHECK_EQ(fake->config.display_height, 1280u);
    CHECK_EQ(fake->config.display_dpi, 320u);
    rt->stop();
    rt.reset();
    CHECK_EQ(fake->teardowns, 0);

    // between runs: any display of the same library, not another library
    CHECK(android::renderer_serves(VAN_TEST_FAKE_GFX, 1080, 1920, 420, &why));
    CHECK(android::renderer_serves("", 1080, 1920, 420, &why));
    CHECK(!android::renderer_serves("/elsewhere/libvan_gfx.so", 720, 1280, 320, &why));
    CHECK(why.find("another library") != std::string::npos);
    // what van_gfx_set_display() would refuse
    why.clear();
    CHECK(!android::renderer_serves(VAN_TEST_FAKE_GFX, VAN_GFX_MAX_DISPLAY + 1, 1280, 320, &why));
    CHECK(why.find("takes no display of 8193x1280") != std::string::npos);
    why.clear();
    CHECK(!android::renderer_serves(VAN_TEST_FAKE_GFX, 720, 0, 320, &why));
    CHECK(why.find("takes no display of 720x0") != std::string::npos);
    CHECK(android::renderer_serves(VAN_TEST_FAKE_GFX, VAN_GFX_MAX_DISPLAY, VAN_GFX_MAX_DISPLAY, 320, &why));
    fake->open_pipes = 2;
    why.clear();
    CHECK(!android::renderer_serves(VAN_TEST_FAKE_GFX, 1080, 1920, 420, &why));
    CHECK(why.find("connections of an earlier run are still open to this process's renderer (2)") !=
          std::string::npos);
    CHECK(android::renderer_serves(VAN_TEST_FAKE_GFX, 720, 1280, 320, &why));
    CHECK(android::renderer_serves(VAN_TEST_FAKE_GFX, 720, 1280, 0, &why));  // 320 dpi: the same display
    fake->open_pipes = 0;

    // another display: the same renderer, given the run's display once
    rt = make_run(ram, 1080, 1920, 420, &err);
    REQUIRE(rt);
    CHECK(rt->start(&err));
    if (!err.empty()) std::fprintf(stderr, "start: %s\n", err.c_str());
    CHECK_EQ(fake->inits, 1);
    CHECK_EQ(fake->set_displays, 1);
    CHECK_EQ(fake->display_width, 1080u);
    CHECK_EQ(fake->display_height, 1920u);
    CHECK_EQ(fake->display_dpi, 420u);
    CHECK(log_has("android: renderer fake of an earlier run, display 1080x1920 at 420 dpi (was 720x1280 at 320 dpi)"));
    rt->stop();
    rt.reset();

    // the same display again: unchanged
    rt = make_run(ram, 1080, 1920, 420, &err);
    REQUIRE(rt);
    CHECK(rt->start(&err));
    CHECK_EQ(fake->set_displays, 1);
    rt->stop();
    rt.reset();

    // a display renderer_serves() refuses fails the run's start with its
    // reason, before the renderer is asked
    rt = make_run(ram, 9000, 1280, 320, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(!rt->start(&err));
    CHECK(err.find("android: the renderer takes no display of 9000x1280") != std::string::npos);
    CHECK_EQ(fake->set_displays, 1);
    rt->stop();
    rt.reset();
    fake->open_pipes = 1;
    rt = make_run(ram, 720, 1280, 320, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(!rt->start(&err));
    CHECK(err.find("connections of an earlier run are still open to this process's renderer (1)") !=
          std::string::npos);
    CHECK_EQ(fake->set_displays, 1);
    rt->stop();
    rt.reset();
    fake->open_pipes = 0;

    // a display the renderer refuses fails the run's start, with the reason
    fake->refuse_set_display = true;
    rt = make_run(ram, 720, 1280, 320, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(!rt->start(&err));
    CHECK(err.find("the renderer did not take the display 720x1280") != std::string::npos);
    rt->stop();
    rt.reset();
    fake->refuse_set_display = false;
    rt = make_run(ram, 720, 1280, 320, &err);
    REQUIRE(rt);
    CHECK(rt->start(&err));
    CHECK_EQ(fake->set_displays, 2);
    CHECK_EQ(fake->display_width, 720u);

    // without the embedder the run's stop tears the renderer down: no run
    // with a renderer starts in the process after it
    android::set_embedder(nullptr);
    rt->stop();
    rt.reset();
    CHECK_EQ(fake->teardowns, 1);
    CHECK(!android::renderer_serves(VAN_TEST_FAKE_GFX, 720, 1280, 320, &why));
    CHECK(why.find("torn down") != std::string::npos);
    rt = make_run(ram, 720, 1280, 320, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(!rt->start(&err));
    CHECK(err.find("torn down") != std::string::npos);
    rt->stop();
    rt.reset();
    ::munmap(ram, kRamSize);
}
