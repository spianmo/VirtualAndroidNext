// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-android-init: Android extension inits that fail, in a runtime
// without a kernel. The first fails after it made the run's keyboard
// worker (android/guest_keyboard.h; the pipe services do not install, the
// process's pipe registry being full); the next fails before it makes one
// (a bad option), after the last run's state went. Keyboard changes after
// each (set_keyboard(), as van_vm_set_keyboard() calls it, from any
// thread) reach no worker of a failed init: one that is gone would be a
// use after free, which AddressSanitizer on the build server reports. The
// process's keyboard is kept for the next run, and a value other than
// van/vm.h's is refused. A process of its own: the full registry stays.
#include <sys/mman.h>

#include <cstdint>
#include <string>
#include <thread>

#include "android_host.h"
#include "check.h"
#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/runtime/runtime.h"
#include "van/vm.h"

using namespace van::runtime;
namespace gf = van::devices::goldfish;

namespace {

constexpr uint64_t kRamSize = 64ull << 20;

void* filler_init(void*, void*, const char*) { return nullptr; }
void filler_close(void*) {}
int filler_send(void*, const AndroidPipeBuffer*, int) { return PIPE_ERROR_IO; }
int filler_recv(void*, AndroidPipeBuffer*, int) { return PIPE_ERROR_IO; }
unsigned filler_poll(void*) { return 0; }
void filler_wake(void*, int) {}
const AndroidPipeFuncs kFiller = {filler_init, filler_close, filler_send, filler_recv,
                                  filler_poll, filler_wake,  nullptr,     nullptr};

Config instance_config()
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::Null, {}};
    c.extensions = {"android"};
    return c;
}

}  // namespace

TEST(failed_inits_leave_no_worker_behind)
{
    // the registry full: no service of an init installs
    int filled = 0;
    while (filled < 256 &&
           gf::PipeCore::global().add_type(("van-test-filler-" + std::to_string(filled)).c_str(), nullptr, &kFiller))
        filled++;
    REQUIRE(filled > 0 && filled < 256);
    void* ram = ::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    const Config c = instance_config();
    std::string err;
    CHECK_EQ(android::keyboard(), uint32_t{VAN_VM_KEYBOARD_DEFAULT});

    // an init that fails after its worker was made
    CHECK(!Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err));
    CHECK(err.find("the pipe services did not install") != std::string::npos);
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_GUEST));
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_HOST));

    // the next init fails before it makes one, the last run's state gone
    Config bad = c;
    bad.extension_options["android.gfx_log"] = "loud";
    err.clear();
    CHECK(!Runtime::create(bad, RamInfo{ram, kRamSize}, UserMode::Engine, &err));
    CHECK(err.find("gfx_log is") != std::string::npos);
    // changes from another thread (an application's) and this one: kept
    // for the next run, no worker reached
    std::thread other([] {
        CHECK(android::set_keyboard(VAN_VM_KEYBOARD_GUEST));
        CHECK(android::set_keyboard(VAN_VM_KEYBOARD_HOST));
    });
    other.join();
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_GUEST));
    CHECK_EQ(android::keyboard(), uint32_t{VAN_VM_KEYBOARD_GUEST});
    CHECK(!android::set_keyboard(3));
    CHECK_EQ(android::keyboard(), uint32_t{VAN_VM_KEYBOARD_GUEST});
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_DEFAULT));
    CHECK_EQ(android::keyboard(), uint32_t{VAN_VM_KEYBOARD_DEFAULT});
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_HOST));

    // once more after an init that failed late: its worker goes with the
    // next init's state
    err.clear();
    CHECK(!Runtime::create(c, RamInfo{ram, kRamSize}, UserMode::Engine, &err));
    err.clear();
    CHECK(!Runtime::create(bad, RamInfo{ram, kRamSize}, UserMode::Engine, &err));
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_GUEST));
    CHECK(android::set_keyboard(VAN_VM_KEYBOARD_HOST));
    ::munmap(ram, kRamSize);
}
