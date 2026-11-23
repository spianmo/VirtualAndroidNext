// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android extension (android/android_extension.cpp) in a runtime
// without a kernel, with a stand-in renderer (android/fake_gfx.cpp): the
// renderer is started and torn down on threads with the kernel's host
// signals blocked and, as the freestanding kernel's host reports their
// faults (set_host_thread_faults()), SIGSEGV unblocked, and its DMA hook
// reaches no more than the one goldfish_address_space allocation behind
// an access. The instance's bootconfig names the guest's Vulkan driver
// while the overrides leave the renderer's Vulkan off: the run logs the
// warning once.
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#include "android/fake_gfx.h"
#include "check.h"
#include "van/devices/goldfish/address_space.h"
#include "van/runtime/runtime.h"

using namespace van::runtime;
namespace gf = van::devices::goldfish;
namespace ranchu = van::devices::ranchu;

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

}  // namespace

TEST(renderer_threads_and_dma_bounds)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    const std::string log_path = std::string(scratch ? scratch : "/tmp") + "/van-rt-android.log";
    ::unlink(log_path.c_str());
    c.log = Sink{Sink::Kind::File, log_path};
    c.extensions = {"android"};
    c.extension_options["android.gfx"] = VAN_TEST_FAKE_GFX;
    // the last item wins: off
    c.extension_options["android.gfx_features"] = "Vulkan:enabled,HostComposition:disabled,Vulkan:disabled";
    c.androidboot["androidboot.hardware.vulkan"] = "ranchu";
    std::string err;
    auto rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    // The kernel's thread takes its host signals (UML: SIGALRM, SIGIO).
    sigset_t kernel;
    sigemptyset(&kernel);
    sigaddset(&kernel, SIGALRM);
    sigaddset(&kernel, SIGIO);
    pthread_sigmask(SIG_UNBLOCK, &kernel, nullptr);
    set_host_thread_faults(true);
    REQUIRE(rt->start(&err));
    FakeGfxState* fake = fake_state();
    REQUIRE(fake);
    CHECK_EQ(fake->inits, 1);
    CHECK(fake->init_caller.recorded && fake->init_caller.sigalrm_blocked && fake->init_caller.sigio_blocked);
    CHECK(fake->init_thread.recorded && fake->init_thread.sigalrm_blocked && fake->init_thread.sigio_blocked);
    CHECK(!fake->init_caller.sigsegv_blocked && !fake->init_thread.sigsegv_blocked);
    {
        std::ifstream in(log_path);
        std::string line;
        int warnings = 0;
        while (std::getline(in, line)) {
            if (line.rfind("van-rt: android: warning: androidboot.hardware.vulkan=ranchu but the renderer has no "
                           "Vulkan",
                           0) == 0)
                warnings++;
        }
        CHECK_EQ(warnings, 1);
    }

    // The DMA hook: two adjacent shared slots, adjacent host memory too.
    const VanGfxConfig& cfg = fake->config;
    REQUIRE(cfg.dma_host_addr);
    CHECK_EQ(cfg.shared_slots, 1u);
    auto dma = [&](uint64_t gpa, uint64_t size) { return cfg.dma_host_addr(cfg.dma_opaque, gpa, size); };
    auto& bus = rt->board().bus();
    auto h = bus.map(ranchu::kAddressSpaceBase, gf::kAddressSpaceWindowSize);
    REQUIRE(h);
    const uint64_t base = ranchu::kAddressSpaceAreaBase;
    bus.write(*h, gf::as_reg::kGuestPageSize, 4, 4096);
    bus.write(*h, gf::as_reg::kPhysStartLow, 4, base & 0xffffffff);
    bus.write(*h, gf::as_reg::kPhysStartHigh, 4, base >> 32);
    const uint64_t ping_page = 0x100000;
    auto* page = static_cast<uint8_t*>(ram) + ping_page;
    auto put = [&](uint64_t off, uint64_t v) { std::memcpy(page + off, &v, 8); };
    auto get = [&](uint64_t off) {
        uint64_t v;
        std::memcpy(&v, page + off, 8);
        return v;
    };
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kGenHandle);
    const uint64_t handle = bus.read(*h, gf::as_reg::kHandle, 4);
    bus.write(*h, gf::as_reg::kPingInfoAddrLow, 4, ping_page);
    bus.write(*h, gf::as_reg::kPingInfoAddrHigh, 4, 0);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kTellPingInfoAddr);
    auto ping = [&](uint64_t offset, uint64_t size, uint64_t metadata) {
        put(0, base + offset);
        put(8, size);
        put(16, metadata);
        bus.write(*h, gf::as_reg::kPing, 4, handle);
        return get(16);
    };
    REQUIRE(ping(0, 0, static_cast<uint64_t>(gf::as_type::kSharedSlotsHostMemoryAllocator)) == 0);
    REQUIRE(ping(0, 2 * 4096, gf::hma_cmd::kAllocate) == 0);
    const uint64_t a = get(0), a_size = get(8);
    REQUIRE(ping(0, 4096, gf::hma_cmd::kAllocate) == 0);
    const uint64_t b = get(0), b_size = get(8);
    REQUIRE(b == a + a_size);
    uint8_t* arena = rt->device_memory().arena();
    CHECK(dma(base + a, a_size) == arena + a);
    CHECK(dma(base + a + 100, a_size - 100) == arena + a + 100);
    CHECK(dma(base + b, b_size) == arena + b);
    CHECK(dma(base + a, a_size + 1) == nullptr);       // into the next slot
    CHECK(dma(base + a, a_size + b_size) == nullptr);  // over both
    CHECK(dma(base + b, b_size + 1) == nullptr);       // into the free space
    CHECK(dma(base + b + b_size, 1) == nullptr);
    CHECK(dma(base + a, 0) == nullptr);
    CHECK(dma(base + a, ~uint64_t{0}) == nullptr);
    CHECK(dma(base - 4096, 8192) == nullptr);
    CHECK(dma(base + gf::kAddressSpaceAreaSize - 1, 2) == nullptr);  // past the area

    rt->stop();
    CHECK_EQ(fake->teardowns, 1);
    CHECK(fake->teardown_caller.recorded && fake->teardown_caller.sigalrm_blocked &&
          fake->teardown_caller.sigio_blocked);
    CHECK(fake->teardown_thread.recorded && fake->teardown_thread.sigalrm_blocked &&
          fake->teardown_thread.sigio_blocked);
    CHECK(!fake->teardown_caller.sigsegv_blocked && !fake->teardown_thread.sigsegv_blocked);
    set_host_thread_faults(false);
    rt.reset();
    ::munmap(ram, kRamSize);
}
