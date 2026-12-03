// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Linux-host runtime: everything on the host side of the UML kernel's
// bridge (van/um_host.h). It owns the ranchu board (devices/), its backends
// (disk files, console sinks, the vsock services and forwards), the device
// memory area, the interrupt kick and the device worker threads.
//
// Lifecycle (runtime/README.md): create() early in the kernel's boot, before
// its allocator is up (no threads yet); start() once it is, before drivers
// probe; stop() from the kernel's exit path. The runtime never calls kernel
// code; the kernel calls it through the C ABI on its host thread.
#pragma once

#include <signal.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/guest_memory.h"
#include "van/devices/irq.h"
#include "van/devices/ranchu_board.h"
#include "van/devices/virtio/sound.h"
#include "van/devices/virtio/wifi_hwsim.h"
#include "van/runtime/config.h"
#include "van/runtime/device_memory.h"
#include "van/runtime/port_endpoint.h"

namespace van::runtime {

class Runtime;
class ConsoleSinks;
class AdbForward;
class StdinPump;

// An extension adds host services to the runtime (test services; later the
// graphics and pipe-service components). The build links a list of them
// (van_runtime_extensions()); the option file's `extensions` key enables
// them by name. init() runs in Runtime::create() (no threads yet), start()
// in Runtime::start(), stop() first in Runtime::stop().
struct Extension {
    const char* name;
    bool (*init)(Runtime& runtime, std::string* error);
    bool (*start)(Runtime& runtime, std::string* error);
    void (*stop)(Runtime& runtime);
};

// A host network behind virtio-net (the option file's net.backend): frames
// to and from the guest (devices/include/van/devices/virtio/net.h) and the
// threads that move them, started and stopped with the runtime.
class HostNetBackend : public devices::virtio::NetBackend {
public:
    // In Runtime::start(): its threads (start_host_thread())
    virtual bool start(std::string* error) = 0;
    // In Runtime::stop(), before the board goes: the threads it runs have
    // ended and no frame reaches the guest once it returns. A helper thread
    // it detached (the slirp network's DNS lookups) may still run, after
    // the backend is gone too, but touches neither the board nor the
    // Runtime. Idempotent.
    virtual void stop() = 0;
};

// What a network backend serves: a board device ("net": virtio-net,
// net.backend; "wifi": the Wi-Fi's access point, wifi.backend) and the
// first address its DHCP server leases (host byte order)
struct HostNetOptions {
    std::string device = "net";
    uint32_t dhcp_start = 0x0a00020f;  // 10.0.2.15 (the Wi-Fi's: 10.0.2.16)
};

// A network backend a library of the build provides, by name. The build
// links the list (van_runtime_net_backends()); the runtime's weak
// definition lists none.
struct NetBackendProvider {
    const char* name;
    // In Runtime::create(), before the board is built (no threads yet)
    std::unique_ptr<HostNetBackend> (*create)(Runtime& runtime, const HostNetOptions& options, std::string* error);
};

struct RamInfo {
    void* host = nullptr;  // host address of guest-physical 0
    uint64_t size = 0;
};

// What the host of a freestanding kernel offers the runtime beyond the C
// ABI (the kernel runs in the host's process): read-only files mapped
// into the kernel's physical memory, and RAM faulted in ahead of the
// kernel. The Linux-host kernel has none. Set before van_um_host_init().
class KernelServices {
public:
    virtual ~KernelServices() = default;
    // Maps [0, size) of fd read-only at a guest-physical range of the
    // files area after RAM, which the kernel reserves (its pages have
    // struct pages, the kernel reads them at its linear address), at host
    // address *host (the window's); false with the reason. The host sized
    // the area by the option file's read-only disks. The mapping lasts as
    // long as the process.
    virtual bool map_file(int fd, uint64_t size, uint64_t* gpa, void** host, std::string* error) = 0;
    // Faults RAM [offset, offset + length) in without changing it (on a
    // thread of the caller's, never the vCPU)
    virtual void prefault_ram(uint64_t offset, uint64_t length) = 0;
    // Writes the host's lifecycle counts (the vCPU's scheduling classes,
    // suspensions) to its log, tagged with when ("boot completed")
    virtual void report(const char* when) = 0;
};
void set_kernel_services(KernelServices* services);
KernelServices* kernel_services();

class WorkingSet;

enum class UserMode { Engine, Ptrace, Seccomp };

class Runtime {
public:
    static std::unique_ptr<Runtime> create(Config config, RamInfo ram, UserMode mode, std::string* error);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    bool start(std::string* error);
    // Idempotent. Stops extensions, forwards and worker threads, then
    // destroys the board and closes the backends.
    void stop();
    bool started() const { return started_; }
    // stop() began: the board may be gone (read under current_lock())
    bool stopped() const { return stopped_; }
    // The adb forward's port (option adb.forward), 0 without one
    uint16_t adb_port() const;

    // The guest is paused (its kernel's vCPUs parked: van_vm_pause()):
    // the device loops hold (the queues' work, the models' timers, the
    // pipe services' timers, the sound card's pacing), keeping what is
    // posted and armed for the resume, and their threads wait without
    // waking up. The host's ends that are not loops (the adb forward, the
    // network backends, the console sinks) go on: what reaches the guest
    // meanwhile waits in its queues. stop() lets held loops run again
    // first. No-op before start() and after stop(); idempotent. Any
    // thread (under current_lock(), shared).
    void pause();
    void resume();
    bool paused() const { return paused_.load(std::memory_order_acquire); }
    // Called with true at each pause (after the loops hold) and false at
    // each resume (before they run), on the thread that pauses or resumes;
    // from an extension's init() or start(), for this run. It must not
    // wait for the guest or a device loop.
    void add_pause_handler(std::function<void(bool paused)> handler);
    // The device loops' tasks and timer callbacks run so far (the virtio
    // queues', the models', the sound card's): it does not move while
    // paused. Any thread (under current_lock(), shared).
    uint64_t loop_runs() const;

    const Config& config() const { return config_; }
    UserMode mode() const { return mode_; }
    devices::GuestMemory& memory() { return memory_; }
    devices::IrqController& irqs() { return irqs_; }
    devices::ranchu::RanchuBoard& board() { return *board_; }
    // The Wi-Fi radio (the wifi device), or null
    devices::virtio::VirtioWifi* wifi() { return wifi_.get(); }
    DeviceMemory& device_memory() { return device_memory_; }
    const devices::Clock& clock() const { return clock_; }
    // The models' background executor and scheduler; extensions may post
    // short work here (not before start()). Never a call that waits for the
    // guest (GoldfishSync::create_timeline(), create_fence()): the models'
    // timers that the guest's reply may need run on this thread; use a
    // thread of the extension's own (start_host_thread()).
    devices::EventLoop& loop() { return *device_loop_; }
    // The virtio queues' loop and the sound card's (null without the
    // sound device), for the pause's tests; extensions post to loop()
    devices::EventLoop& virtio_loop() { return *virtio_loop_; }
    devices::EventLoop* sound_loop() { return sound_loop_.get(); }
    const std::vector<uint8_t>& dtb() const { return dtb_; }

    // The endpoint for the console port of this name (on either console),
    // in place of its default sink; from an extension's init() or before
    // start(). False with the reason when no port has the name, the option
    // file gives the port a sink (console.<name>) or it has an endpoint.
    bool add_port_endpoint(const std::string& name, std::shared_ptr<PortEndpoint> endpoint, std::string* error);

    // The interrupt kick (van_um_host_irq_*). By default a line that becomes
    // pending while unmasked writes a byte to a pipe (irq_fd(), the Linux-host
    // kernel's SIGIO source); with a kick handler (the freestanding kernel's
    // bridge, which raises a pending bit instead) it calls the handler. Either
    // way at most once until the next irq_drain(). Set before start().
    int irq_fd() const { return kick_read_; }
    void irq_drain();
    void irq_unmask(unsigned line);
    void set_kick_handler(void (*fn)(void* opaque), void* opaque);

    // The guest reported its boot completed (the Android extension): the
    // kernel's host logs its counts (KernelServices::report()) and the
    // working set is recorded (once per run). Any thread.
    void guest_boot_completed();

    // Runtime log (the option file's `log`). Any thread.
    void log(const char* format, ...) __attribute__((format(printf, 2, 3)));
    void debug(const char* format, ...) __attribute__((format(printf, 2, 3)));

private:
    Runtime(Config config, RamInfo ram, UserMode mode);
    bool build(std::string* error);
    std::unique_ptr<HostNetBackend> make_net_backend(const std::string& name, const HostNetOptions& options,
                                                     std::string* error);
    bool open_disks(std::string* error);
    devices::ranchu::BoardOptions board_options();
    static void kick(void* opaque, unsigned line);
    void kick_now();
    void vlog(bool debug, const char* format, va_list args);

    Config config_;
    RamInfo ram_;
    UserMode mode_;
    devices::HostClock clock_;
    devices::GuestMemory memory_;
    devices::IrqController irqs_;
    DeviceMemory device_memory_;
    int log_fd_ = 2;
    bool log_owned_ = false;
    int kick_read_ = -1;
    int kick_write_ = -1;
    std::atomic<bool> kicked_{false};
    void (*kick_handler_)(void*) = nullptr;
    void* kick_opaque_ = nullptr;
    std::unique_ptr<devices::EventLoop> virtio_loop_;
    std::unique_ptr<devices::EventLoop> device_loop_;
    // The board's virtio-snd (the device set's sound) on the process's
    // audio rings (src/host_audio.h), paced on a loop of its own (no other
    // model's work delays its timers); after the loops, before the board
    std::unique_ptr<devices::EventLoop> sound_loop_;
    std::unique_ptr<devices::virtio::SoundBackend> sound_backend_;
    std::unique_ptr<devices::virtio::VirtioSound> sound_;
    std::vector<std::unique_ptr<devices::virtio::BlockBackend>> backends_;
    std::unique_ptr<ConsoleSinks> consoles_;
    std::unique_ptr<AdbForward> adb_;
    std::unique_ptr<HostNetBackend> net_;
    std::unique_ptr<HostNetBackend> wifi_net_;  // the access point's uplink
    std::unique_ptr<devices::virtio::VirtioWifi> wifi_;  // after the loops, before the board
    std::unique_ptr<StdinPump> stdin_pump_;
    std::vector<const Extension*> extensions_;
    std::unique_ptr<devices::ranchu::RanchuBoard> board_;
    std::vector<uint8_t> dtb_;
    struct HostWindow {
        unsigned slot = 0;
        uint64_t gpa = 0;
        uint64_t size = 0;  // the window's (the disk's, 4 KiB aligned)
        uint8_t* host = nullptr;
        int fd = -1;
    };
    std::vector<HostWindow> windows_;
    std::unique_ptr<WorkingSet> working_set_;
    bool started_ = false;
    bool stopped_ = false;
    std::atomic<bool> paused_{false};
    std::vector<std::function<void(bool)>> pause_handlers_;
};

// The signal mask of a host thread (start_host_thread(), the loops, the
// renderer and every thread it starts, which inherit it and keep the
// fault signals as inherited, gfx/patches/0006; the renderer's calls on
// the kernel's thread): every signal, as the UML kernel's host
// signals must only reach its own thread, but the synchronous fault
// signals (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP) once
// set_host_thread_faults(true). Blocked, such a fault runs no handler and
// nothing reports where it was: on Linux it kills the process (the system
// resets it to the default action), on Darwin the thread takes it again
// for ever (the process hangs). The freestanding kernel's host sets it at
// each run (its handler reports a fault of any thread that is not the
// kernel's), and the in-process guest before it starts its boot thread;
// the Linux-host kernel's handler takes only its own thread's faults.
void host_thread_signal_mask(sigset_t* set);
void set_host_thread_faults(bool reported);

// Runs fn on a new thread with host_thread_signal_mask(). Returns a
// joinable thread.
std::thread start_host_thread(std::function<void()> fn);

// The process's runtime (set by the C ABI's van_um_host_init), or null.
Runtime* current();
// Stops (if the kernel did not) and destroys the process's runtime, so
// that a later van_um_host_init() makes a new one: the freestanding
// kernel's host when a run ended (a reboot or another boot in the same
// process). Not while the kernel runs.
void destroy_current();
// Serializes the users of current() outside the kernel's thread (an
// embedder's input and clipboard calls) with its creation and destruction:
// held shared while using it, exclusively by van_um_host_init() and
// destroy_current().
std::shared_mutex& current_lock();

}  // namespace van::runtime

// The extensions linked into this build, a null-terminated list. The
// runtime's own definition is weak and lists none; a library that defines it
// (linked whole into the kernel's host bundle) provides the list.
extern "C" const van::runtime::Extension* const* van_runtime_extensions(void);

// The network backends linked into this build, a null-terminated list (the
// same scheme: van_runtime_net_slirp, linked whole, lists "slirp").
extern "C" const van::runtime::NetBackendProvider* const* van_runtime_net_backends(void);
