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
// warning once (VAN_GFX_FEATURES unset); the renderer's Vulkan from the
// overrides and the environment, and the guest's driver waiting only
// without it, also alone. The host's peripherals of an embedder (van_vm_host), through
// the guest's pipes: its cameras listed (the stock fake camera off),
// started (only at a listed size), refused and fed from the latest-frame
// buffer (its new frames counted); the sensor mask the stock set and the
// host's, only the host's sensors forwarded, an uncalibrated twin's
// clients as its calibrated sensor's (on while either is, at the faster
// period); location forwarded and the fix to the guest; the fingerprint
// and the battery; everything still on called off at the run's end, once;
// the next run as new; a host with a bad value refused at init. A run
// whose pipe lock another thread holds (a vCPU stuck in a callback): its
// balanced off gives up within 2 s, calls nothing and lets nothing reach
// the host after it. The console ports' model endpoints: the modem and the
// UWB controller on the API 37 board's ports of those names, their counts
// logged at the run's stop (the modem's virtual SIM with ext.android.sim
// on: named at init with its data link, its counts; another value refused); a port the option file gives a sink keeps it;
// none on a board without the ports. The modem's calls through the
// extension: the init's plan from the host's call_handoff and outgoing
// calls, the pushes taken by the run's modem and logged, refused without
// a run and for bad values. The Bluetooth controller is the
// endpoint of the console port "bluetooth" where the board has one and the
// option file gives it no sink, and logs its counts at the run's end;
// with a host's Bluetooth LE (van_vm_host.bluetooth) it is the host's
// central: the host's pushes reach the run from its init to its end, bad
// values refused, the LE counts and the host's calls logged at the end, a
// host without the three callbacks refused. A
// run that ends while its keyboard worker is in a decision (its boot
// completed, no guest answering) ends within 2 s, and the next run's init
// takes the process's keyboard, the latest change; a run that could not
// stop (stop_host_peripherals()) ends its worker's decision, and no change
// reaches that worker after it.
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "android/fake_gfx.h"
#include "android_host.h"
#include "guest_vulkan.h"
#include "check.h"
#include "fake_pipe.h"
#include "van/devices/goldfish/address_space.h"
#include "van/runtime/runtime.h"
#include "van/services/protocol.h"
#include "van/services/services.h"
#include "van/vm.h"
#include "vm_host.h"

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
    // the overrides alone decide the renderer's Vulkan here
    ::unsetenv("VAN_GFX_FEATURES");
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

// The renderer's Vulkan: the last exact "Vulkan:" item of the overrides,
// then of the environment; the guest's driver waits only when the
// bootconfig names one and the renderer has none
TEST(renderer_vulkan_and_the_guest_driver)
{
    namespace android = van::runtime::android;
    CHECK(!android::renderer_has_vulkan("", nullptr));
    CHECK(!android::renderer_has_vulkan("HostComposition:disabled", nullptr));
    CHECK(android::renderer_has_vulkan("Vulkan:enabled", nullptr));
    CHECK(android::renderer_has_vulkan("HostComposition:disabled,Vulkan:enabled", nullptr));
    CHECK(!android::renderer_has_vulkan("Vulkan:enabled,HostComposition:disabled,Vulkan:disabled", nullptr));
    CHECK(android::renderer_has_vulkan("Vulkan:disabled,Vulkan:enabled", nullptr));
    CHECK(!android::renderer_has_vulkan("Vulkan:enabledX,XVulkan:enabled,vulkan:enabled", nullptr));
    CHECK(android::renderer_has_vulkan("", "Vulkan:enabled"));
    CHECK(!android::renderer_has_vulkan("Vulkan:enabled", "Vulkan:disabled"));
    CHECK(android::renderer_has_vulkan("Vulkan:disabled", "Vulkan:enabled"));
    CHECK(android::renderer_has_vulkan("Vulkan:enabled", ""));
    CHECK(android::guest_vulkan_waits("ranchu", false));
    CHECK(!android::guest_vulkan_waits("ranchu", true));
    CHECK(!android::guest_vulkan_waits("", false));
}

// ---- the host's peripherals (van_vm_host through the embedder) ----

namespace {

namespace android = van::runtime::android;
namespace svc = van::services;
using van_test::FakePipe;
using van_test::qemud_frames;
using van_test::qemud_send;

// What the host's callbacks were called with, in order
struct Calls {
    std::mutex mu;
    std::vector<std::string> list;
    void add(const std::string& s)
    {
        std::lock_guard lock(mu);
        list.push_back(s);
    }
    std::vector<std::string> take()
    {
        std::lock_guard lock(mu);
        return std::exchange(list, {});
    }
} g_calls;

void on_sensor(void*, int32_t sensor, int32_t on, uint32_t period_ms)
{
    g_calls.add("sensor " + std::to_string(sensor) + " " + std::to_string(on) + " " + std::to_string(period_ms));
}
void on_location(void*, int32_t on) { g_calls.add("location " + std::to_string(on)); }
int32_t on_camera_start(void*, uint32_t index, uint32_t w, uint32_t h)
{
    g_calls.add("camera start " + std::to_string(index) + " " + std::to_string(w) + "x" + std::to_string(h));
    return index == 1 ? -1 : 0;  // the front camera refuses
}
void on_camera_stop(void*, uint32_t index) { g_calls.add("camera stop " + std::to_string(index)); }

van_vm_host bridges_host()
{
    van_vm_host h{};
    h.size = sizeof(h);
    h.version = VAN_VM_HOST_VERSION;
    // the acceleration (in the stock set) and a hinge angle (not in it)
    h.sensors = 1u << VAN_VM_SENSOR_ACCELERATION | 1u << VAN_VM_SENSOR_HINGE_ANGLE0;
    h.sensor_enable = on_sensor;
    h.location = 1;
    h.location_enable = on_location;
    h.camera_count = 2;
    h.cameras[0].facing = 0;
    h.cameras[0].orientation_deg = 90;
    h.cameras[0].sizes[0] = {640, 480};
    h.cameras[0].sizes[1] = {320, 240};
    h.cameras[1].facing = 1;
    h.cameras[1].orientation_deg = 270;
    h.cameras[1].sizes[0] = {320, 240};
    h.camera_start = on_camera_start;
    h.camera_stop = on_camera_stop;
    return h;
}

van_vm_host g_bridges_host = bridges_host();

android::Embedder bridges_embedder()
{
    android::Embedder e;
    e.host = &g_bridges_host;
    e.keep_renderer = false;
    return e;
}

const android::Embedder g_bridges_embedder = bridges_embedder();

std::unique_ptr<Runtime> bridges_runtime(void* ram, std::string* err)
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::Null, {}};
    c.extensions = {"android"};
    // frames through the pipe (protocol 0), so the test reads them back
    c.androidboot["androidboot.qemu.camera_protocol_ver"] = "0";
    return Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, err);
}

std::unique_ptr<FakePipe> open_pipe(const std::string& name)
{
    auto p = std::make_unique<FakePipe>(gf::PipeCore::global());
    if (!p->open(name)) return nullptr;
    return p;
}

std::string camera_query(FakePipe& p, const std::string& q)
{
    p.write(std::string(q.c_str(), q.size() + 1));
    return p.read_all();
}

bool has_frame_starting(const std::vector<std::string>& frames, const std::string& prefix)
{
    for (const auto& f : frames)
        if (f.rfind(prefix, 0) == 0) return true;
    return false;
}

}  // namespace

TEST(bridges_forwarded_and_balanced)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    android::set_embedder(&g_bridges_embedder);
    g_calls.take();
    std::string err;
    auto rt = bridges_runtime(ram, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    const std::string ok = svc::protocol::camera_reply(true, "");
    {
        // the cameras listed, the stock fake camera off
        auto boot = open_pipe("pipe:qemud:boot-properties");
        REQUIRE(boot);
        qemud_send(*boot, "list");
        CHECK(has_frame_starting(qemud_frames(boot->read_all()), "qemu.sf.fake_camera=none"));
        auto factory = open_pipe("pipe:qemud:camera");
        REQUIRE(factory);
        const std::string list = camera_query(*factory, "list");
        CHECK(list.find("name=webcam0 channel=0 pix=") != std::string::npos);
        CHECK(list.find("dir=back sensor_orientation=90 framedims=640x480,320x240\n") != std::string::npos);
        CHECK(list.find("name=webcam1 ") != std::string::npos);
        CHECK(list.find("dir=front sensor_orientation=270 framedims=320x240\n") != std::string::npos);

        // the front camera's host refuses: the guest's start fails
        auto front = open_pipe("pipe:qemud:camera:name=webcam1");
        REQUIRE(front);
        CHECK(camera_query(*front, "connect") == ok);
        CHECK(camera_query(*front, "start dim=320x240").find("ko:") != std::string::npos);
        // the back camera: not at a size it does not list (no host call),
        // started at its size, frames from the latest-frame buffer
        auto back = open_pipe("pipe:qemud:camera:name=webcam0");
        REQUIRE(back);
        CHECK(camera_query(*back, "connect") == ok);
        const uint32_t nv21 = 0x3132564e;  // 'NV21'
        CHECK(camera_query(*back, "start dim=480x360 pix=" + std::to_string(nv21)).find("ko:") != std::string::npos);
        CHECK(camera_query(*back, "start dim=640x480 pix=" + std::to_string(nv21)) == ok);
        CHECK(g_calls.take() == (std::vector<std::string>{"camera start 1 320x240", "camera start 0 640x480"}));
        std::vector<uint8_t> frame(640 * 480 * 3 / 2);
        for (size_t i = 0; i < frame.size(); i++) frame[i] = static_cast<uint8_t>(i * 7);
        CHECK(!android::camera_frame(0, frame.data(), frame.size(), 320, 240, 1));  // not its size
        CHECK(!android::camera_frame(1, frame.data(), frame.size(), 320, 240, 1));  // not started
        CHECK(android::camera_frame(0, frame.data(), frame.size(), 640, 480, 2));
        const std::string got = camera_query(*back, "frame video=" + std::to_string(frame.size()) + " preview=0");
        REQUIRE(got.size() == 8 + 3 + frame.size());
        CHECK(std::memcmp(got.data() + 11, frame.data(), frame.size()) == 0);
        // the same frame again: read, not new
        CHECK(camera_query(*back, "frame video=" + std::to_string(frame.size()) + " preview=0") == got);
        const android::CameraCounts counts = android::camera_counts(0);
        CHECK(counts.pushed == 1 && counts.dropped == 1 && counts.read == 2 && counts.fresh == 1);

        // sensors: the stock set and the host's; only the host's forwarded
        auto sensors = open_pipe("pipe:qemud:sensors");
        REQUIRE(sensors);
        qemud_send(*sensors, "list-sensors");
        CHECK(qemud_frames(sensors->read_all()) ==
              std::vector<std::string>{std::to_string(svc::kDefaultSensorsMask | 1u << VAN_VM_SENSOR_HINGE_ANGLE0)});
        const float accel[3] = {1.5f, -2.0f, 3.25f};
        CHECK(android::sensor_event(VAN_VM_SENSOR_ACCELERATION, accel, 3));
        CHECK(!android::sensor_event(VAN_VM_SENSOR_COUNT, accel, 3));
        // the uncalibrated twin alone turns the host's acceleration on
        qemud_send(*sensors, "set-delay:50");
        qemud_send(*sensors, "set:acceleration-uncalibrated:1");
        CHECK(has_frame_starting(qemud_frames(sensors->read_all()), "acceleration-uncalibrated:1.5:-2:3.25:"));
        CHECK(g_calls.take() == std::vector<std::string>{"sensor 0 1 50"});
        qemud_send(*sensors, "set:acceleration:1");
        qemud_send(*sensors, "set:gyroscope:1");
        CHECK(has_frame_starting(qemud_frames(sensors->read_all()), "acceleration:1.5:-2:3.25:"));
        CHECK(g_calls.take().empty());  // on already, at that period
        // a faster client of the twin: the host's period follows it, and
        // back when it goes
        auto fast = open_pipe("pipe:qemud:sensors");
        REQUIRE(fast);
        qemud_send(*fast, "set-delay:20");
        qemud_send(*fast, "set:acceleration-uncalibrated:1");
        CHECK(g_calls.take() == std::vector<std::string>{"sensor 0 1 20"});
        qemud_send(*fast, "set:acceleration-uncalibrated:0");
        CHECK(g_calls.take() == std::vector<std::string>{"sensor 0 1 50"});
        fast.reset();
        // the twin off, the acceleration still on: nothing for the host
        qemud_send(*sensors, "set:acceleration-uncalibrated:0");
        CHECK(g_calls.take().empty());
        // what the services report of the twins agrees with the runtime's
        // mapping (vm_host.h, host_sensor_for())
        for (int id = 0; id < VAN_VM_SENSOR_COUNT; id++) {
            const int twin = svc::protocol::sensor_desc(static_cast<VanSensor>(id)).twin;
            if (twin < 0) continue;
            CHECK_EQ(van::runtime::vm::host_sensor_for(uint64_t{1} << id, twin), int32_t{id});
        }

        // location: forwarded, the fix to the guest's GNSS HAL
        auto gps = open_pipe("pipe:qemud:gps");
        REQUIRE(gps);
        CHECK(g_calls.take() == std::vector<std::string>{"location 1"});
        const van_vm_location fix = {51.5, -0.25, 10, 0, 0, 5};
        CHECK(android::location_update(fix));
        CHECK(!android::location_update(van_vm_location{91, 0, 0, 0, 0, 0}));
        CHECK(gps->read_all().find(",5130.0000,N,00015.0000,W,") != std::string::npos);

        // the fingerprint
        auto fp = open_pipe("pipe:qemud:fingerprintlisten");
        REQUIRE(fp);
        qemud_send(*fp, "listen");
        CHECK(android::fingerprint_touch(7));
        CHECK(qemud_frames(fp->read_all()) == std::vector<std::string>{std::string("on:7\0", 5)});

        // the battery, to the run's board
        const van_vm_battery b{sizeof(van_vm_battery), 42, 0, 0, 0};
        android::battery_set(b);
        REQUIRE(rt->board().battery());
        CHECK_EQ(rt->board().battery()->state().capacity_percent, 42u);
        CHECK(!rt->board().battery()->state().ac_online);

        // the run ends with all of it on: every one called off, at the stop
        rt->stop();
        CHECK(g_calls.take() == (std::vector<std::string>{"camera stop 0", "location 0", "sensor 0 0 0"}));
        // nothing reaches the host or the guest after it
        CHECK(!android::camera_frame(0, frame.data(), frame.size(), 640, 480, 3));
        CHECK(!android::sensor_event(VAN_VM_SENSOR_ACCELERATION, accel, 3));
        CHECK(!android::location_update(fix));
        CHECK(!android::fingerprint_touch(7));
    }
    // the guest's pipes closed after the stop: no second off
    CHECK(g_calls.take().empty());

    // the next run: the host's battery from its start, its camera anew
    rt.reset();
    rt = bridges_runtime(ram, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    CHECK_EQ(rt->board().battery()->state().capacity_percent, 42u);
    {
        auto back = open_pipe("pipe:qemud:camera:name=webcam0");
        REQUIRE(back);
        CHECK(camera_query(*back, "connect") == ok);
        CHECK(camera_query(*back, "start dim=320x240") == ok);
        CHECK(camera_query(*back, "stop") == ok);
        CHECK(g_calls.take() == (std::vector<std::string>{"camera start 0 320x240", "camera stop 0"}));
        rt->stop();
        CHECK(g_calls.take().empty());  // nothing still on
    }
    rt.reset();

    // a host the runtime refuses: the run does not start
    g_bridges_host.camera_count = 3;
    CHECK(!bridges_runtime(ram, &err));
    CHECK(err.find("at most 2 cameras") != std::string::npos);
    g_bridges_host.camera_count = 2;
    android::set_embedder(nullptr);
    ::munmap(ram, kRamSize);
}

// A run that cannot stop (a vCPU left in the kernel, maybe inside a host
// callback, holding the pipe lock): the boot thread's balanced off
// (stop_host_peripherals()) waits for the pipe lock 2 s at most, calls
// nothing off then, and nothing reaches the host after it
TEST(balanced_off_with_the_pipe_lock_held)
{
    using namespace std::chrono_literals;
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    android::set_embedder(&g_bridges_embedder);
    g_calls.take();
    std::string err;
    auto rt = bridges_runtime(ram, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    {
        auto gps = open_pipe("pipe:qemud:gps");
        REQUIRE(gps);
        CHECK(g_calls.take() == std::vector<std::string>{"location 1"});
        std::atomic<bool> held{false}, release{false};
        std::thread stuck([&] {
            gf::PipeLockGuard guard(gf::PipeCore::global());
            held = true;
            const auto until = std::chrono::steady_clock::now() + 15s;
            while (!release && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(5ms);
        });
        while (!held) std::this_thread::sleep_for(1ms);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(!android::stop_host_peripherals());
        const auto took = std::chrono::steady_clock::now() - t0;
        CHECK(took >= 2s && took < 6s);
        CHECK(g_calls.take().empty());
        release = true;
        stuck.join();
        // the guest's late stop and the run's own stop call nothing
        gps.reset();
        rt->stop();
        CHECK(g_calls.take().empty());
    }
    rt.reset();
    android::set_embedder(nullptr);
    ::munmap(ram, kRamSize);
}

// ---- the console ports' model endpoints ----

namespace {

std::string read_file(const std::string& path)
{
    std::ifstream in(path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

class NullEndpoint final : public PortEndpoint {
public:
    size_t on_data(van::devices::virtio::ConsolePort&, const uint8_t*, size_t len) override { return len; }
};

}  // namespace

// The modem's calls through the extension (van_vm_host version 7): the
// init's plan from the host's call_handoff and the outgoing calls' choice;
// the pushes posted to the run's modem and logged (a live change of the
// outgoing calls, a hand-off state of an id the guest has no call of, an
// incoming call refused while the radio is off, a remote hang-up without a
// call); every push refused without a run and for bad values; no
// call_handoff without a hand-off open
static std::mutex g_handoff_mu;
static std::vector<std::string> g_handoffs;
static void on_call_handoff(void*, int32_t event, uint32_t id, const char*, int32_t emergency)
{
    std::lock_guard lock(g_handoff_mu);
    g_handoffs.push_back(std::to_string(event) + " " + std::to_string(id) + " " + std::to_string(emergency));
}

TEST(modem_calls_through_the_extension)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    const std::string log_path = std::string(scratch ? scratch : "/tmp") + "/van-rt-android-calls.log";
    auto run = [&](const van_vm_host* host, bool sim, const std::function<void(const std::string&)>& during) {
        ::unlink(log_path.c_str());
        android::Embedder e;
        e.host = host;
        e.keep_renderer = false;
        android::set_embedder(&e);
        Config c;
        c.api_level = 37;
        c.console_ports = stock_console_ports(37);
        c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
        c.log = Sink{Sink::Kind::File, log_path};
        c.extensions = {"android"};
        c.console2 = true;
        std::string err;
        REQUIRE(parse_console_ports("- port:modem", c.console2_ports, &err));
        if (sim) c.extension_options["android.sim"] = "on";
        auto rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
        REQUIRE(rt);
        REQUIRE(rt->start(&err));
        during(log_path);
        rt->stop();
        rt.reset();
        android::set_embedder(nullptr);
    };
    // a line in the log within 5 s (the pushes are taken on the event loop)
    auto logged = [](const std::string& path, const std::string& line) {
        for (int i = 0; i < 500; i++) {
            if (read_file(path).find(line) != std::string::npos) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    // no run: every push refused; bad values refused
    CHECK(!android::modem_incoming_call("+15555550199"));
    CHECK(!android::modem_handoff_state(1, VAN_VM_HANDOFF_ENDED));
    CHECK(!android::modem_remote_hangup());
    CHECK(!android::set_outgoing_calls(2));
    CHECK(android::set_outgoing_calls(VAN_VM_OUTGOING_HOST));
    CHECK_EQ(android::outgoing_calls(), uint32_t{VAN_VM_OUTGOING_HOST});

    van_vm_host h{};
    h.size = sizeof(h);
    h.version = VAN_VM_HOST_VERSION;
    h.outgoing_calls = VAN_VM_OUTGOING_HOST;
    h.call_handoff = on_call_handoff;
    run(&h, true, [&](const std::string& path) {
        CHECK(logged(path, "van-rt: android: modem: calls simulated, the outgoing ones to the host; emergency "
                           "numbers to the host\n"));
        // the radio is off (no guest): no incoming call
        CHECK(!android::modem_incoming_call("+15555550199"));
        CHECK(!android::modem_incoming_call("12ab"));
        CHECK(!android::modem_incoming_call("+" + std::string(21, '1')));
        CHECK(!android::modem_handoff_state(1, 3));
        CHECK(android::modem_handoff_state(7, VAN_VM_HANDOFF_ACTIVE));
        CHECK(logged(path, "van-rt: android: call hand-off 7: the host's active ignored (the guest has no such "
                           "call)\n"));
        CHECK(android::modem_remote_hangup());
        CHECK(logged(path, "van-rt: android: modem: the other side hung up (no simulated call)\n"));
        CHECK(android::set_outgoing_calls(VAN_VM_OUTGOING_SIMULATED));
        CHECK(logged(path, "van-rt: android: modem: outgoing calls simulated from now on\n"));
        CHECK(android::set_outgoing_calls(VAN_VM_OUTGOING_HOST));
        CHECK(logged(path, "van-rt: android: modem: outgoing calls to the host from now on\n"));
    });
    // no hand-off was open: none ended at the run's end
    {
        std::lock_guard lock(g_handoff_mu);
        CHECK(g_handoffs.empty());
    }
    // after the run: refused again
    CHECK(!android::modem_remote_hangup());
    CHECK(!android::modem_handoff_state(7, VAN_VM_HANDOFF_ENDED));
    // a host without call_handoff (an earlier version's): no host takes
    // calls, and the outgoing choice reaches no modem's host
    van_vm_host old{};
    old.size = van::runtime::vm::kHostSizes[van::runtime::vm::kHostCallsVersion - 1];
    old.version = van::runtime::vm::kHostCallsVersion - 1;
    run(&old, true, [&](const std::string& path) {
        CHECK(logged(path, "van-rt: android: modem: calls simulated; no host takes calls (an emergency call fails "
                           "at once)\n"));
    });
    // no SIM: no calls but the host's emergency numbers
    run(&h, false, [&](const std::string& path) {
        CHECK(logged(path, "van-rt: android: modem: calls none without a SIM; emergency numbers to the host\n"));
    });
    CHECK(android::set_outgoing_calls(VAN_VM_OUTGOING_SIMULATED));
    ::munmap(ram, kRamSize);
}

// The extension's init adds the modem and UWB endpoints on the board's
// ports of those names (the stock API 37 board with its second console):
// taken, so no other endpoint fits; their counts logged at the run's
// stop. A port the option file gives a sink keeps it; a board without the
// ports gets none.
TEST(console_port_models_on_the_boards_ports)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    android::set_embedder(nullptr);
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    const std::string log_path = std::string(scratch ? scratch : "/tmp") + "/van-rt-android-ports.log";
    auto config = [&](int api) {
        Config c;
        c.api_level = api;
        c.console_ports = stock_console_ports(api);
        c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
        c.log = Sink{Sink::Kind::File, log_path};
        c.extensions = {"android"};
        return c;
    };
    auto other = std::make_shared<NullEndpoint>();
    std::string err;
    {
        ::unlink(log_path.c_str());
        Config c = config(37);
        c.console2 = true;
        REQUIRE(parse_console_ports("- port:modem", c.console2_ports, &err));
        auto rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
        REQUIRE(rt);
        CHECK(!rt->add_port_endpoint("modem", other, &err));
        CHECK(err.find("has an endpoint") != std::string::npos);
        CHECK(!rt->add_port_endpoint("uwb", other, &err));
        CHECK(err.find("has an endpoint") != std::string::npos);
        REQUIRE(rt->start(&err));
        rt->stop();
        rt.reset();
        const std::string log = read_file(log_path);
        CHECK(log.find("van-rt: android: console port endpoints modem uwb\n") != std::string::npos);
        CHECK(log.find("van-rt: android: modem: 0 commands (not supported 0), radio off\n") != std::string::npos);
        CHECK(log.find("van-rt: android: uwb: 0 commands (resets 0, rejected 0)\n") != std::string::npos);
        CHECK(log.find("virtual SIM") == std::string::npos);
    }
    {
        // the virtual SIM (ext.android.sim on): named at init, its counts
        // at the stop; without virtio-net's network no mobile data
        ::unlink(log_path.c_str());
        Config c = config(37);
        c.console2 = true;
        REQUIRE(parse_console_ports("- port:modem", c.console2_ports, &err));
        c.extension_options["android.sim"] = "on";
        auto rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
        REQUIRE(rt);
        REQUIRE(rt->start(&err));
        rt->stop();
        rt.reset();
        const std::string log = read_file(log_path);
        CHECK(log.find("van-rt: android: modem: virtual SIM on network 310260 (Virtual Network), no mobile "
                       "data (virtio-net has no network: net.backend none)\n") != std::string::npos);
        CHECK(log.find("van-rt: android: modem: 0 commands (not supported 0), radio off; virtual SIM: 0 data calls, "
                       "0 dials, 0 SMS taken\n") != std::string::npos);
        // off is the default's; another value is refused
        c.extension_options["android.sim"] = "off";
        ::unlink(log_path.c_str());
        rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
        REQUIRE(rt);
        rt.reset();
        CHECK(read_file(log_path).find("virtual SIM") == std::string::npos);
        c.extension_options["android.sim"] = "yes";
        err.clear();
        CHECK(!Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err));
        CHECK(err.find("android: sim is on or off") != std::string::npos);
    }
    {
        ::unlink(log_path.c_str());
        Config c = config(37);
        c.console_sinks["uwb"] = Sink{Sink::Kind::Null, {}};
        auto rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
        REQUIRE(rt);
        CHECK(!rt->add_port_endpoint("uwb", other, &err));
        CHECK(err.find("option file") != std::string::npos);
        rt.reset();
        const std::string log = read_file(log_path);
        CHECK(log.find("van-rt: android: console port uwb: the option file gives it a sink\n") != std::string::npos);
        CHECK(log.find("console port endpoints") == std::string::npos);  // no modem port either
    }
    {
        ::unlink(log_path.c_str());
        auto rt = Runtime::create(config(35), RamInfo{ram, kRamSize}, UserMode::Engine, &err);
        REQUIRE(rt);
        CHECK(!rt->add_port_endpoint("uwb", other, &err));
        CHECK(err.find("no console port is named uwb") != std::string::npos);
        rt.reset();
        const std::string log = read_file(log_path);
        CHECK(log.find("console port endpoints") == std::string::npos);
        CHECK(log.find("console port uwb") == std::string::npos);
    }
    ::munmap(ram, kRamSize);
}

// The Bluetooth controller on the console port "bluetooth" (API 31+), not
// where the option file gives the port a sink or the board has none; its
// counts in the log at the run's end
TEST(bluetooth_controller_on_its_port)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    const std::string log_path = std::string(scratch ? scratch : "/tmp") + "/van-rt-bluetooth.log";
    auto lines = [&] {
        std::vector<std::string> out;
        std::ifstream in(log_path);
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("van-rt: android: bluetooth: ", 0) == 0) out.push_back(line.substr(28));
        }
        return out;
    };
    for (int api : {37, 33, 30}) {
        for (bool sink : {false, true}) {
            if (api == 30 && sink) continue;
            ::unlink(log_path.c_str());
            Config c;
            c.api_level = api;
            c.console_ports = stock_console_ports(api);
            c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
            if (sink) c.console_sinks["bluetooth"] = Sink{Sink::Kind::Null, {}};
            c.log = Sink{Sink::Kind::File, log_path};
            c.extensions = {"android"};
            std::string err;
            auto rt = Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err);
            REQUIRE(rt);
            std::vector<std::string> l = lines();
            REQUIRE(l.size() == 1);
            if (api == 30) {
                CHECK(l[0] == std::string("no controller: no console port is named bluetooth"));
            } else if (sink) {
                CHECK(l[0] == std::string("no controller: console port bluetooth: the option file gives it a sink"));
            } else {
                CHECK(l[0] == std::string("controller on console port bluetooth (Bluetooth 4.2, no radio)"));
                CHECK(!rt->add_port_endpoint("bluetooth", std::make_shared<NullEndpoint>(), &err));
                CHECK(err.find("has an endpoint") != std::string::npos);
            }
            REQUIRE(rt->start(&err));
            rt->stop();
            l = lines();
            if (api == 30 || sink) {
                CHECK_EQ(l.size(), 1u);
            } else {
                REQUIRE(l.size() == 2);
                CHECK(l[1] == std::string("0 commands (0 unknown), 0 resets, 0 inquiries (0 ended), 0 pages, 0 "
                                          "events (0 dropped), 0 data packets dropped"));
            }
            rt.reset();
        }
    }
    ::munmap(ram, kRamSize);
}

namespace {

// A runtime log's lines that hold the text
int log_count(const std::string& path, const std::string& text)
{
    std::ifstream in(path);
    int n = 0;
    for (std::string line; std::getline(in, line);)
        if (line.find(text) != std::string::npos) n++;
    return n;
}

bool log_has(const std::string& path, const std::string& text) { return log_count(path, text) > 0; }

// An API 37 run of the Android extension alone, its log in the file
Config keyboard_run_config(const std::string& log)
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::File, log};
    c.extensions = {"android"};
    return c;
}

std::string scratch_path(const std::string& name)
{
    const char* scratch = std::getenv("VAN_TEST_SCRATCH");
    return (scratch ? std::string(scratch) : std::string("/tmp")) + "/" + name;
}

// The guest's boot completed (QemuMiscPipe's bootcomplete): the run's
// keyboard worker starts its decision; its first try fails at once (no
// vsock driver in the guest), the next one waits. True once the log has
// that try, within 10 s.
bool keyboard_decision_started(const std::string& log)
{
    auto misc = open_pipe("pipe:QemuMiscPipe");
    if (!misc) return false;
    const std::string done = svc::protocol::le32_message(std::string("bootcomplete", 13));
    if (misc->write(done) != static_cast<int>(done.size())) return false;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!log_has(log, "show_ime_with_hard_keyboard: try 1: ") && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return log_has(log, "show_ime_with_hard_keyboard: try 1: ");
}

}  // namespace

// The guest's keyboard across runs (android/guest_keyboard.h): a run that
// ends while its worker is in a decision (the guest's boot completed,
// QemuMiscPipe's bootcomplete; no guest answers, as none does once the
// kernel panicked; the run's runtime destroyed, as the freestanding
// kernel's host destroys it at a stop, a reboot or the kernel's panic)
// ends within 2 s; a change after it reaches no worker, and the next run's
// init takes the process's keyboard, the latest change (the app's restart
// starts the next run with it)
TEST(a_run_that_ends_in_a_keyboard_decision)
{
    android::set_embedder(nullptr);
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    std::string err;
    REQUIRE(android::set_keyboard(VAN_VM_KEYBOARD_GUEST));
    const std::string first = scratch_path("van-rt-android-keyboard-1.log");
    ::unlink(first.c_str());
    auto rt = Runtime::create(keyboard_run_config(first), RamInfo{ram, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    CHECK(keyboard_decision_started(first));
    CHECK(log_has(first, "android: guest keyboard: the guest's"));
    CHECK(log_has(first, "guest setting show_ime_with_hard_keyboard: try 1: the guest's vsock driver is not live"));
    // a change during the run, from another thread: the worker's
    std::thread during([] { CHECK(android::set_keyboard(VAN_VM_KEYBOARD_HOST)); });
    during.join();
    const auto t0 = std::chrono::steady_clock::now();
    rt.reset();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK(!log_has(first, "not applied after"));
    // after the run: kept for the next one, no worker reached
    std::thread after([] { CHECK(android::set_keyboard(VAN_VM_KEYBOARD_GUEST)); });
    after.join();

    // the next run's init takes the latest change
    const std::string second = scratch_path("van-rt-android-keyboard-2.log");
    ::unlink(second.c_str());
    rt = Runtime::create(keyboard_run_config(second), RamInfo{ram, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    CHECK(log_has(second, "android: guest keyboard: the guest's"));
    rt.reset();
    CHECK_EQ(android::keyboard(), uint32_t{VAN_VM_KEYBOARD_GUEST});
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_DEFAULT));
    ::munmap(ram, kRamSize);
}

// A run that could not stop (a vCPU left in the kernel: the boot thread
// calls stop_host_peripherals() before FAILED, the run's device runtime
// kept) while its keyboard worker is in a decision: the decision ends and
// no change reaches the worker from then on (a change starts no guest
// command), as no push reaches the run; the process's keyboard still
// takes the change
TEST(a_run_that_could_not_stop_in_a_keyboard_decision)
{
    android::set_embedder(nullptr);
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    std::string err;
    REQUIRE(android::set_keyboard(VAN_VM_KEYBOARD_GUEST));
    const std::string log = scratch_path("van-rt-android-keyboard-stuck.log");
    ::unlink(log.c_str());
    auto rt = Runtime::create(keyboard_run_config(log), RamInfo{ram, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    REQUIRE(rt->start(&err));
    REQUIRE(keyboard_decision_started(log));
    const float values[3] = {0.f, 9.8f, 0.f};
    CHECK(android::stop_host_peripherals());
    CHECK(!android::sensor_event(0, values, 3));
    const int tries = log_count(log, "show_ime_with_hard_keyboard: try ");
    // the worker waits 5 s for its next try, and a change would take over
    // that wait at once
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_HOST));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK_EQ(log_count(log, "show_ime_with_hard_keyboard: try "), tries);
    CHECK(!log_has(log, "not applied after"));
    CHECK_EQ(android::keyboard(), uint32_t{VAN_VM_KEYBOARD_HOST});
    // the run's runtime destroyed after all (the process's end never does)
    const auto t0 = std::chrono::steady_clock::now();
    rt.reset();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK_EQ(log_count(log, "show_ime_with_hard_keyboard: try "), tries);
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_DEFAULT));
    ::munmap(ram, kRamSize);
}

namespace {

void on_bt_scan(void*, int32_t on, int32_t active)
{
    g_calls.add("bt scan " + std::to_string(on) + " " + std::to_string(active));
}
void on_bt_connect(void*, uint64_t peripheral, int32_t on)
{
    g_calls.add("bt connect " + std::to_string(peripheral) + " " + std::to_string(on));
}
void on_bt_gatt(void*, const van_vm_bt_gatt_request* r) { g_calls.add("bt gatt " + std::to_string(r->op)); }

}  // namespace

// The host's Bluetooth LE (van_vm_host.bluetooth): the controller's LE
// central is the host's for the run (its log line), the host's pushes
// reach the run (true) from its init to its end and are refused with a bad
// value or after it, the run's end logs the LE counts and the host's calls,
// and a host with bluetooth 1 but not all three callbacks is refused
TEST(bluetooth_with_the_hosts_central)
{
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    const std::string log = scratch_path("van-rt-bluetooth-le.log");
    ::unlink(log.c_str());
    van_vm_host host = bridges_host();
    host.bluetooth = 1;
    host.bluetooth_scan = on_bt_scan;
    host.bluetooth_connect = on_bt_connect;
    host.bluetooth_gatt = on_bt_gatt;
    android::Embedder e;
    e.host = &host;
    e.keep_renderer = false;
    android::set_embedder(&e);
    g_calls.take();
    van_vm_bt_advertisement a{};
    a.size = sizeof(a);
    a.peripheral = 3;
    a.rssi = -50;
    a.connectable = 1;
    a.tx_power = 127;
    CHECK(!android::bluetooth_advertisement(a));  // no run
    std::string err;
    auto rt = Runtime::create(keyboard_run_config(log), RamInfo{ram, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    CHECK(log_has(log, "android: bluetooth: controller on console port bluetooth (Bluetooth 4.2, the host's LE "
                       "central)"));
    CHECK(log_has(log, "android: host peripherals: ") && log_has(log, ", bluetooth 1"));
    REQUIRE(rt->start(&err));
    CHECK(android::bluetooth_advertisement(a));
    van_vm_bt_attribute svc{};
    svc.kind = VAN_VM_BT_PRIMARY_SERVICE;
    svc.id = 1;
    svc.uuid.bytes[0] = 0x18;
    svc.uuid.bytes[1] = 0x0d;
    svc.uuid.size = 2;
    CHECK(android::bluetooth_connected(3, &svc, 1, 185));
    CHECK(android::bluetooth_gatt_result(3, 1, 0, nullptr, 0));
    const uint8_t v[] = {1, 2};
    CHECK(android::bluetooth_notification(3, 1, v, sizeof(v)));
    CHECK(android::bluetooth_disconnected(3, VAN_VM_BT_REMOTE));
    // bad values
    a.peripheral = 0;
    CHECK(!android::bluetooth_advertisement(a));
    a.peripheral = 3;
    CHECK(!android::bluetooth_connected(0, &svc, 1, 185));
    CHECK(!android::bluetooth_connected(3, nullptr, 1, 185));
    CHECK(!android::bluetooth_disconnected(3, 9));
    CHECK(!android::bluetooth_gatt_result(3, 1, 300, nullptr, 0));
    CHECK(!android::bluetooth_gatt_result(3, 1, 0, nullptr, 4));
    CHECK(!android::bluetooth_notification(3, 1, nullptr, 2));
    // a peripheral connected that the guest did not ask for: the host's
    // connect off, on the device models' event loop
    std::vector<std::string> calls;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (calls.empty() && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        calls = g_calls.take();
    }
    CHECK(calls == std::vector<std::string>{"bt connect 3 0"});
    rt->stop();
    // nothing the guest turned on, so no off; the counts and the calls logged
    CHECK(g_calls.take().empty());
    CHECK(log_has(log, "android: bluetooth: LE: 0 scans, 0 reports"));
    CHECK(log_has(log, "android: host bluetooth calls this run: 0 scans, 0 connects, 0 GATT requests"));
    CHECK(!android::bluetooth_advertisement(a));  // the run ended
    CHECK(!android::bluetooth_disconnected(3, VAN_VM_BT_REMOTE));
    rt.reset();
    // without its callbacks: refused at init
    host.bluetooth_gatt = nullptr;
    CHECK(!Runtime::create(keyboard_run_config(log), RamInfo{ram, kRamSize}, UserMode::Engine, &err));
    CHECK(err.find("bluetooth 1 needs") != std::string::npos);
    // without the host's Bluetooth: no radio, pushes refused
    host.bluetooth = 0;
    ::unlink(log.c_str());
    rt = Runtime::create(keyboard_run_config(log), RamInfo{ram, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    CHECK(log_has(log, "(Bluetooth 4.2, no radio)"));
    REQUIRE(rt->start(&err));
    CHECK(!android::bluetooth_advertisement(a));
    rt->stop();
    CHECK(!log_has(log, "android: bluetooth: LE: "));
    rt.reset();
    android::set_embedder(nullptr);
    ::munmap(ram, kRamSize);
}
