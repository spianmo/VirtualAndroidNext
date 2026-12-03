// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-android-vulkan: the renderer's Vulkan for the guest's Vulkan
// driver (android/guest_vulkan.h), through the Android extension with the
// stand-in renderer (android/fake_gfx.cpp) and an embedder that keeps it, a
// process of its own per case (one renderer per process: the test runs with
// the case's name):
//
//   vulkan_with     a guest whose bootconfig names its Vulkan driver gets a
//                   renderer given the Vulkan library (the host's default,
//                   or ext.android.gfx_vulkan's) and starts, the log naming
//                   the device; a later guest without a driver gets the
//                   same renderer and starts
//   vulkan_refused  the renderer's Vulkan does not start: the run does not
//                   start, its error naming the driver and the library; the
//                   renderer stays (GLES), so a guest without a driver
//                   starts on it; a guest with a driver is refused then
//                   before anything changes (its display is not given to
//                   the renderer)
#include <dlfcn.h>
#include <sys/mman.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>

#include "android/fake_gfx.h"
#include "android_host.h"
#include "check.h"
#include "guest_vulkan.h"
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

std::string g_log;

std::string log_path() { return g_log; }

// The case's log, fresh, and ram for its runs
void* begin(const char* name)
{
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    g_log = std::string(scratch ? scratch : "/tmp") + "/van-rt-android-" + name + ".log";
    std::remove(g_log.c_str());
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return ram == MAP_FAILED ? nullptr : ram;
}

// A run with the stand-in renderer; driver: the bootconfig's
// androidboot.hardware.vulkan ("" none); option: ext.android.gfx_vulkan
// (nullptr: absent)
std::unique_ptr<Runtime> make_run(void* ram, const char* driver, const char* option, uint32_t width,
                                  std::string* err)
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::File, log_path()};
    c.extensions = {"android"};
    c.extension_options["android.gfx"] = VAN_TEST_FAKE_GFX;
    if (option) c.extension_options["android.gfx_vulkan"] = option;
    if (*driver) c.androidboot["androidboot.hardware.vulkan"] = driver;
    c.display.width = width;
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

}  // namespace

const android::Embedder g_keeper{};  // keeps the renderer, as the in-process guest's

TEST(vulkan_with)
{
    void* ram = begin("vulkan-with");
    REQUIRE(ram);
    android::set_embedder(&g_keeper);
    std::string err;
    // the default library (Apple hosts; none elsewhere: an option names one)
    const bool has_default = !android::kDefaultVulkanLibrary.empty();
    auto rt = make_run(ram, "ranchu", has_default ? nullptr : "/opt/vk/libvulkan.so.1", 720, &err);
    REQUIRE(rt);
    CHECK(rt->start(&err));
    if (!err.empty()) std::fprintf(stderr, "start: %s\n", err.c_str());
    FakeGfxState* fake = fake_state();
    REQUIRE(fake);
    CHECK_EQ(fake->inits, 1);
    REQUIRE(fake->config.vulkan_library);
    CHECK_EQ(std::string(fake->config.vulkan_library),
             has_default ? std::string(android::kDefaultVulkanLibrary) : std::string("/opt/vk/libvulkan.so.1"));
    CHECK(log_has("read color buffer DMA on, Vulkan fake vulkan"));
    rt->stop();
    rt.reset();
    // between runs: a renderer with Vulkan serves a guest with a driver too
    std::string why;
    CHECK(android::renderer_serves_vulkan("ranchu", &why));
    CHECK(android::renderer_serves_vulkan("", &why));
    // a guest without a driver: the same renderer (its Vulkan unused)
    rt = make_run(ram, "", nullptr, 720, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(rt->start(&err));
    CHECK_EQ(fake->inits, 1);
    rt->stop();
    rt.reset();
    ::munmap(ram, kRamSize);
}

TEST(vulkan_refused)
{
    void* ram = begin("vulkan-refused");
    REQUIRE(ram);
    android::set_embedder(&g_keeper);
    std::string err;
    auto rt = make_run(ram, "ranchu", "/opt/vk/libvulkan.so.1", 720, &err);
    REQUIRE(rt);
    // the stand-in, loaded before the run's start loads it, fails its Vulkan
    void* h = dlopen(VAN_TEST_FAKE_GFX, RTLD_NOW | RTLD_LOCAL);
    REQUIRE(h);
    FakeGfxState* fake = fake_state();
    REQUIRE(fake);
    fake->vulkan_fails = true;
    CHECK(!rt->start(&err));
    CHECK(err.find("the guest's Vulkan driver (androidboot.hardware.vulkan=ranchu) needs the renderer's Vulkan: "
                   "the renderer's Vulkan on /opt/vk/libvulkan.so.1 did not start") != std::string::npos);
    CHECK_EQ(fake->inits, 1);
    CHECK(log_has("read color buffer DMA on, Vulkan off"));
    rt->stop();
    rt.reset();
    // the renderer stays: a guest without a driver starts on it
    rt = make_run(ram, "", nullptr, 720, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(rt->start(&err));
    CHECK_EQ(fake->inits, 1);
    rt->stop();
    rt.reset();
    // between runs: a guest without a driver served, one with a driver not
    std::string why;
    CHECK(android::renderer_serves_vulkan("", &why));
    CHECK(!android::renderer_serves_vulkan("ranchu", &why));
    CHECK(why.find("this process's renderer started without Vulkan") != std::string::npos);
    // a guest with a driver now: refused before its display reaches the renderer
    rt = make_run(ram, "ranchu", nullptr, 1080, &err);
    REQUIRE(rt);
    err.clear();
    CHECK(!rt->start(&err));
    CHECK(err.find("this process's renderer started without Vulkan; a guest with Vulkan starts with the process") !=
          std::string::npos);
    CHECK_EQ(fake->set_displays, 0);
    rt->stop();
    rt.reset();
    dlclose(h);
    ::munmap(ram, kRamSize);
}
