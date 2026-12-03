// SPDX-License-Identifier: GPL-2.0-or-later
//
// The in-process guest (van/vm.h; runtime/README.md, The in-process guest):
// an instance planned as van-run plans it (instance.h), the freestanding
// kernel run in this process on a boot thread (van/kernel_host.h) and run
// again on a guest reboot, the Android extension's renderer kept across
// runs (android/android_host.h), input to the board's virtio touchscreen
// and keyboard, the clipboard both ways, the host's peripherals (vm_host.h,
// host_audio.h: what van_vm_set_host() offers each run, and the pushes),
// the guest's keyboard (the extension's, android_host.h, set_keyboard()),
// adb on the network (adb_network.h: the process's listener, in front of
// each run's adb forward).
#include "van/vm.h"

#include <fcntl.h>
#include <unistd.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
// an iPhone's jetsam limit (the Simulator's processes are macOS
// processes without one)
#if TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR
#define VAN_VM_MEMORY_LIMIT 1
#include <os/proc.h>
#else
#define VAN_VM_MEMORY_LIMIT 0
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "adb_network.h"
#include "android_host.h"
#include "guest_files.h"
#include "host_audio.h"
#include "instance.h"
#include "native_code.h"
#include "van/devices/virtio/input.h"
#include "van/kernel_bridge.h"
#include "van/kernel_host.h"
#include "van/runtime/runtime.h"
#include "vm_host.h"
#include "vm_input.h"
#include "vm_run_end.h"

#define VAN_VM_EXPORT extern "C" __attribute__((visibility("default")))

struct van_vm {
    van_vm_options options{};
    van_vm_callbacks callbacks{};
    std::string kernel, instance, logs, gfx, working_set;
    uint64_t vcpus = 1;  // offered to every run
    std::vector<std::string> option_lines;

    std::mutex mu;  // the fields below
    std::condition_variable cv;
    std::thread boot;
    bool booting = false;  // the boot thread runs
    int state = VAN_VM_STOPPED;
    uint32_t boots = 0;
    int64_t exit_status = 0;
    std::string error;
    std::string clipboard;  // the host's, for the guest
    bool clipboard_set = false;
    std::atomic<bool> stop_requested{false};
    // the renderer's GPU context was lost (on_gpu_lost()): the run in
    // progress ends FAILED with this reason (mu)
    bool gpu_failed = false;
    std::string gpu_failure;
    std::atomic<uint64_t> frames{0};
    // a pause (van_vm_pause() to van_vm_resume() or the run's end): its
    // start and the pauses since the start with their time (mu); paused
    // mirrors it for the pushes, which take no lock
    std::mutex pause_calls;  // one pause or resume at a time
    bool pause_held = false;
    std::chrono::steady_clock::time_point paused_at{};
    uint32_t pauses = 0;
    uint64_t paused_ms = 0;
    std::atomic<bool> paused{false};
    uint32_t display_width = 0, display_height = 0, display_dpi = 0;
    bool has_host = false;  // van_vm_set_host()'s, for the next start
    van_vm_host host{};

    // adb on the network: taken under adb_mu, used and stopped outside it
    // (its callbacks may call van_vm_adb_network_answer())
    std::mutex adb_mu;
    std::shared_ptr<van::runtime::adbnet::Listener> adb_network;

    // native code (runtime/README.md, Native code): the instance's pipeline
    std::unique_ptr<van::runtime::native::NativeCode> native;
};

namespace {

using van::runtime::Runtime;
namespace android = van::runtime::android;
namespace vmi = van::runtime::vm;

// The process's guest, for the extension's callbacks (held shared while
// one runs, exclusively to set and clear it)
std::shared_mutex g_vm_mu;
van_vm* g_vm = nullptr;

void set_error(char* error, size_t size, const std::string& what)
{
    if (error && size) std::snprintf(error, size, "%s", what.c_str());
}

void set_state(van_vm* vm, int state, int64_t detail)
{
    {
        std::lock_guard lock(vm->mu);
        vm->state = state;
    }
    vm->cv.notify_all();
    if (vm->callbacks.state) vm->callbacks.state(vm->callbacks.opaque, state, detail);
}

// ---- the extension's embedder: to the process's guest ----

[[maybe_unused]] void on_surface(void*, const VanGfxSurfaceFrame* f)
{
    std::shared_lock lock(g_vm_mu);
    van_vm* vm = g_vm;
    if (!vm) return;
    vm->frames.fetch_add(1, std::memory_order_relaxed);
    if (!vm->callbacks.frame) return;
    const van_vm_frame frame{f->width, f->height, f->frame_number, f->surface, f->surface_index,
                             f->surface_count, nullptr, 0, 0};
    vm->callbacks.frame(vm->callbacks.opaque, &frame);
}

[[maybe_unused]] void on_frame(void*, const VanGfxFrame* f)
{
    std::shared_lock lock(g_vm_mu);
    van_vm* vm = g_vm;
    if (!vm) return;
    vm->frames.fetch_add(1, std::memory_order_relaxed);
    if (!vm->callbacks.frame) return;
    const van_vm_frame frame{f->width, f->height, f->frame_number, nullptr, 0, 0, f->rgba, f->stride, 0};
    vm->callbacks.frame(vm->callbacks.opaque, &frame);
}

void on_clipboard(void*, const char* utf8, size_t len)
{
    std::shared_lock lock(g_vm_mu);
    if (g_vm && g_vm->callbacks.clipboard) g_vm->callbacks.clipboard(g_vm->callbacks.opaque, utf8, len);
}

void on_boot_completed(void*)
{
    std::shared_lock lock(g_vm_mu);
    if (g_vm) set_state(g_vm, VAN_VM_RUNNING, 0);
}

// The renderer's GPU context was lost (its probe thread, once per
// process, and the extension at each later run's start): the run ends with
// the reason, as a failure (the framework of a guest whose GL answers
// nothing restarts in a loop); no run draws again
std::string gpu_failure_text(const std::string& reason)
{
    return "the renderer's GPU context was lost (" + reason +
           "); Android cannot draw again in this process: open the app again";
}

void on_gpu_lost(void*, const char* reason)
{
    std::shared_lock lock(g_vm_mu);
    van_vm* vm = g_vm;
    if (!vm) return;
    {
        std::lock_guard l(vm->mu);
        if (!vm->booting) return;
        if (!vm->gpu_failed) {
            vm->gpu_failed = true;
            vm->gpu_failure = gpu_failure_text(reason ? reason : "");
        }
    }
    // the run leaves the kernel; the boot thread reports it FAILED. No run
    // in progress (loading, between two runs): the boot thread sees
    // gpu_failed before the next run, or that run's start tells again
    van_kernel_host_request_stop();
}

// The host peripherals of the runs of the last start (its copy of
// van_vm_set_host()'s), which the extension takes at each run's init
van_vm_host g_host{};

android::Embedder g_embedder = {
    nullptr,
#ifdef __APPLE__
    on_surface,
    nullptr,
#else
    nullptr,
    on_frame,
#endif
    on_clipboard,
    on_boot_completed,
    nullptr,
    true,
    on_gpu_lost,
};

// ---- the kernel's log: <logs>/kernel.log (write(2) only: the vCPU's
// signal handler may log) ----

// The descriptor of the run's kernel.log, of the process (one guest per
// process). It stays open for the process after a run that returned with a
// vCPU still running, whose carrier may still log (van_kernel_host_running()):
// it is never closed under a carrier that may write to it.
std::atomic<int> g_kernel_log{-1};

void kernel_log(void*, const char* text, uint64_t len)
{
    const int fd = g_kernel_log.load(std::memory_order_acquire);
    while (len && fd >= 0) {
        const ssize_t n = ::write(fd, text, len);
        if (n <= 0) return;
        text += n;
        len -= static_cast<uint64_t>(n);
    }
}

// ---- native code ----

// The pipeline's log lines go to kernel.log with the host's (dropped
// between runs, when it is closed)
void native_log(const std::string& line)
{
    const std::string text = line + "\n";
    kernel_log(nullptr, text.data(), text.size());
}

// van_vm_host version 9's identity, as the pipeline asks for it
class HostIdentity final : public van::runtime::native::Identity {
public:
    explicit HostIdentity(const van_vm_host& h) : host_(h) {}
    bool certificate(std::vector<uint8_t>* der) override
    {
        der->assign(16384, 0);
        size_t len = der->size();
        if (!host_.native_certificate || host_.native_certificate(host_.opaque, der->data(), &len) != 0 ||
            len > der->size() || !len)
            return false;
        der->resize(len);
        return true;
    }
    bool sign(const uint8_t* message, size_t len, const uint8_t digest[32], std::vector<uint8_t>* signature) override
    {
        signature->assign(1024, 0);
        size_t n = signature->size();
        if (!host_.native_sign || host_.native_sign(host_.opaque, message, len, digest, signature->data(), &n) != 0 ||
            n > signature->size() || !n)
            return false;
        signature->resize(n);
        return true;
    }

private:
    van_vm_host host_;
};

// ---- pauses ----

// The pause in progress ends (its resume, its run's end): its time counted
void end_pause(van_vm* vm)
{
    std::lock_guard lock(vm->mu);
    if (!vm->pause_held) return;
    vm->native->set_paused(false);
    vm->pause_held = false;
    vm->paused.store(false, std::memory_order_release);
    vm->paused_ms += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - vm->paused_at)
            .count());
}

// ---- the boot thread ----

void boot_loop(van_vm* vm, van::runtime::InstancePlan plan, int instance_lock)
{
    // the instance's lock, before the last state is reported (an embedder
    // prepares the instance again once it reads STOPPED), once no vCPU of
    // the runs is left: a run whose vCPU still runs may still write the
    // disks, so the process keeps it then, as it keeps the kernel's log
    const auto release_instance = [&instance_lock] {
        if (instance_lock >= 0 && !van_kernel_host_running()) {
            ::close(instance_lock);
            instance_lock = -1;
        }
    };
    const std::string cmdline = plan.cmdline();
    for (uint32_t run = 1;; run++) {
        {
            std::lock_guard lock(vm->mu);
            vm->boots = run;
        }
        if (vm->stop_requested.load()) break;
        {
            // the GPU context was lost between two runs (a reboot)
            std::unique_lock lock(vm->mu);
            if (vm->gpu_failed) {
                vm->error = vm->gpu_failure;
                lock.unlock();
                release_instance();
                set_state(vm, VAN_VM_FAILED, -1);
                break;
            }
        }
        set_state(vm, VAN_VM_BOOTING, run);
        // (a descriptor still open is a run's whose vCPU still runs: this
        // run is refused, and its log stays where it is)
        if (g_kernel_log.load(std::memory_order_acquire) < 0)
            g_kernel_log.store(
                ::open((plan.logs + "/kernel.log").c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644),
                std::memory_order_release);
        // the native code of this run: its packs checked and loaded
        vm->native->before_run();
        van_kernel_host_options o{};
        o.size = sizeof(o);
        o.native = static_cast<van::runtime::native::Hooks*>(vm->native.get());
        o.image = vm->kernel.c_str();
        o.cmdline = cmdline.c_str();
        o.host_page_size = vm->options.host_page;
        o.vcpus = vm->vcpus;
        o.log = kernel_log;
        o.log_opaque = nullptr;
        char error[512] = {};
        const int64_t rc = van_kernel_host_run(&o, error, sizeof(error));
        // a pause ends with its run (a stop while paused)
        end_pause(vm);
        // every carrier ended: nothing logs any more; else the log stays
        // open for the vCPU that still runs (for the process)
        if (!van_kernel_host_running()) {
            const int fd = g_kernel_log.exchange(-1, std::memory_order_acq_rel);
            if (fd >= 0) ::close(fd);
        }
        // the kernel's result, a stop asked for, a lost GPU context
        // meanwhile (vm_run_end.h)
        vmi::RunEnd end;
        {
            std::lock_guard lock(vm->mu);
            vm->exit_status = rc;
            end = vmi::run_end(rc, error, vm->stop_requested.load(), vm->gpu_failed, vm->gpu_failure, vm->error);
            vm->error = end.error;
        }
        if (end.reboot) {
            set_state(vm, VAN_VM_REBOOTING, run);
            continue;
        }
        release_instance();
        // a run that could not stop keeps its device runtime: its host
        // peripherals are called off here (a stopped run's were), within
        // 2 s (its stuck vCPU may hold the pipe lock in a callback)
        if (rc < 0) android::stop_host_peripherals();
        set_state(vm, end.state, end.detail);
        break;
    }
    release_instance();
    {
        std::lock_guard lock(vm->mu);
        if (vm->stop_requested.load() && vm->state != VAN_VM_STOPPED && vm->state != VAN_VM_FAILED)
            vm->state = VAN_VM_STOPPED;
        vm->booting = false;
    }
    vm->cv.notify_all();
}

// The run's runtime, while it can take input (under its lock, shared)
template <typename Fn>
int with_runtime(Fn&& fn)
{
    std::shared_lock lock(van::runtime::current_lock());
    Runtime* rt = van::runtime::current();
    if (!rt || !rt->started() || rt->stopped()) return -1;
    return fn(*rt);
}

// The keys of the run (vm_input.h, KeyRouter: API 33's Ctrl on the host),
// fresh at each start
std::mutex key_router_mu;
vmi::KeyRouter key_router;

// A key as the guest's level lays the keyboard out (vm_input.h,
// KeyRouter: the stock key, or the shortcut of the same action; a key the
// layout cannot give at all, through the guest's shell at its press,
// outside the runtime's lock: it returns once dispatched)
int key_event(uint32_t code, bool down)
{
    vmi::KeyRoute route;
    const int rc = with_runtime([&](Runtime& rt) {
        auto* kb = rt.board().keyboard();
        if (code > UINT16_MAX || !kb) return -1;
        {
            std::lock_guard lock(key_router_mu);
            route = key_router.route(static_cast<uint16_t>(code), down, rt.config().api_level);
        }
        for (const vmi::KeyEvent& e : route.events)
            if (!kb->key(e.code, e.down)) return -1;
        return 0;
    });
    if (rc != 0 || route.shell.empty()) return rc;
    std::string why;
    return android::files::keys(route.shell, &why) ? 0 : -1;
}

int key_press(const vmi::KeyStroke& k)
{
    int rc = 0;
    if (k.shift) rc |= key_event(vmi::kKeyLeftShift, true);
    rc |= key_event(k.code, true);
    rc |= key_event(k.code, false);
    if (k.shift) rc |= key_event(vmi::kKeyLeftShift, false);
    return rc ? -1 : 0;
}

// The key strokes of a text go one at a time: the next once the guest's
// driver passed the last one's events on to evdev and kKeyGap later (for
// Android's InputReader to read them). A burst overruns evdev's buffer for
// qwerty2 before the reader reads it, and the reader then drops keys.
constexpr auto kKeyGap = std::chrono::milliseconds(16);

// Every keyboard event passed on by the guest's driver; false at the
// deadline or without a run
bool keys_delivered(std::chrono::steady_clock::time_point deadline)
{
    for (;;) {
        const int n = with_runtime([](Runtime& rt) {
            const auto* kb = rt.board().keyboard();
            return kb ? (kb->undelivered_events() ? 1 : 0) : -1;
        });
        if (n == 0) return true;
        if (n < 0 || std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

int type_keys(const std::vector<vmi::KeyStroke>& keys, uint32_t timeout_ms)
{
    for (const vmi::KeyStroke& k : keys) {
        if (key_press(k) != 0) return -1;
        if (!keys_delivered(std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms))) return -1;
        std::this_thread::sleep_for(kKeyGap);
    }
    return 0;
}

// The guest's clipboard monitor sets the clip right after it read the
// host's text (it sends no echo): the paste key waits this much more
constexpr auto kClipSettle = std::chrono::milliseconds(300);

// A paste's clip stays this long after its key before the next change of
// the guest's clip, a paste's or the host clipboard's (vm_input.h,
// ClipGate: a fixed time; nothing confirms that the field read it)
vmi::ClipGate g_clip(std::chrono::milliseconds(1000));

// Pastes text: into the guest's clipboard in its turn, and once its
// monitor read it, the paste key
int paste(const std::string& text, uint32_t timeout_ms)
{
    auto turn = g_clip.turn();
    android::clipboard_to_guest(text);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!android::clipboard_delivered()) {
        if (std::chrono::steady_clock::now() >= deadline) return -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::this_thread::sleep_for(kClipSettle);
    const int rc = key_press({vmi::kKeyPaste, false});
    g_clip.pasted(turn);
    return rc;
}

}  // namespace

VAN_VM_EXPORT int van_vm_create(const van_vm_options* options, const van_vm_callbacks* callbacks, van_vm** out,
                                char* error, size_t error_size)
{
    if (!options || options->size < sizeof(*options) || !out || !options->kernel || !options->instance ||
        !options->logs) {
        set_error(error, error_size, "bad options (kernel, instance and logs are needed)");
        return -1;
    }
    if (callbacks && callbacks->size < sizeof(*callbacks)) {
        set_error(error, error_size, "bad callbacks");
        return -1;
    }
    std::unique_lock lock(g_vm_mu);
    if (g_vm) {
        set_error(error, error_size, "a guest exists in this process");
        return -1;
    }
    auto* vm = new van_vm;
    vm->options = *options;
    vm->vcpus = options->vcpus ? options->vcpus : van_kernel_host_default_vcpus();
    if (vm->vcpus > VAN_BRIDGE_MAX_CPUS) {
        delete vm;
        set_error(error, error_size, "too many vCPUs");
        return -1;
    }
    if (callbacks) vm->callbacks = *callbacks;
    vm->kernel = van::runtime::absolute_path(options->kernel);
    vm->instance = options->instance;
    vm->native = std::make_unique<van::runtime::native::NativeCode>(
        van::runtime::absolute_path(options->instance), van::runtime::absolute_path(options->instance) + "/native",
        native_log);
    vm->logs = options->logs;
    if (options->gfx) vm->gfx = options->gfx;
    if (options->working_set) vm->working_set = options->working_set;
    for (const char* const* o = options->options; o && *o; o++) vm->option_lines.emplace_back(*o);
    // the extension's frames, clipboard and boot (kept by it for the process)
    android::set_embedder(&g_embedder);
    // made now: van_vm_audio_read() and _write() take no lock
    van::runtime::audio::host_audio();
    g_vm = vm;
    *out = vm;
    return 0;
}

VAN_VM_EXPORT int van_vm_start(van_vm* vm, char* error, size_t error_size)
{
    if (!vm) return -1;
    std::unique_lock lock(vm->mu);
    if (vm->booting) {
        set_error(error, error_size, "the guest runs");
        return -1;
    }
    if (vm->boot.joinable()) vm->boot.join();
    {
        // no key of an earlier run is down in this one's
        std::lock_guard keys(key_router_mu);
        key_router.reset();
    }
    van::runtime::InstanceOptions io;
    io.vm = vm->instance;
    io.logs = vm->logs;
    io.mem_mib = vm->options.ram_mib;
    io.adb_port = vm->options.adb_port;
    io.extensions = "android";
    if (!vm->gfx.empty()) {
        // host composition on (the renderer's default): HWC composes the
        // layers on the host and posts the result (gfx/README.md, Frames)
        io.ext.push_back("android.gfx=" + van::runtime::absolute_path(vm->gfx));
    }
    io.working_set = vm->working_set;
    io.option = vm->option_lines;
    // the host's network: the Wi-Fi access point's uplink (runtime/README.md,
    // The Wi-Fi), else the access point is off
    if (vm->has_host && vm->host.network) io.option.push_back("wifi.backend=slirp");
    // the modem's virtual SIM, its mobile data on virtio-net's own slirp
    // network (runtime/README.md, Host bridges), else no SIM card
    if (vm->has_host && vm->host.cellular) {
        io.option.push_back("net.backend=slirp");
        io.ext.push_back("android.sim=on");
    }
    van::runtime::InstancePlan plan;
    std::string why;
    if (!van::runtime::plan_instance(io, &plan, &why)) {
        set_error(error, error_size, why);
        vm->error = why;
        return -1;
    }
    std::string ram_note;
#if VAN_VM_MEMORY_LIMIT
    // guest RAM under the jetsam limit, with room for the renderer, the
    // engine and the host (instance.h, fit_guest_ram()); a start that gets
    // less than an earlier one keeps its window (van_kernel_host_run())
    const unsigned long long available = os_proc_available_memory() >> 20;
    const unsigned long long fit = van::runtime::fit_guest_ram(plan.mem_mib, available);
    if (!fit) {
        why = "the process may use " + std::to_string(available) + " MiB: too little for a guest (" +
              std::to_string(van::runtime::kMinGuestRamMiB) + " MiB and " +
              std::to_string(van::runtime::kGuestRamMarginMiB) + " MiB for the renderer, the engine and the host)";
        set_error(error, error_size, why);
        vm->error = why;
        return -1;
    }
    if (fit < plan.mem_mib) {
        ram_note = "van-vm: guest RAM " + std::to_string(fit) + " MiB of the " + std::to_string(plan.mem_mib) +
                   " MiB asked: the process may use " + std::to_string(available) + " MiB\n";
        io.mem_mib = fit;
        if (!van::runtime::plan_instance(io, &plan, &why)) {
            set_error(error, error_size, why);
            vm->error = why;
            return -1;
        }
    }
#endif
    // the run's display as the extension takes it (its defaults without one)
    van::runtime::Config cfg;
    vm->display_width = 720;
    vm->display_height = 1280;
    vm->display_dpi = 320;
    if (van::runtime::load_config(plan.option_file, cfg, &why)) {
        if (cfg.display.width && cfg.display.height) {
            vm->display_width = cfg.display.width;
            vm->display_height = cfg.display.height;
        }
        if (cfg.display.density) vm->display_dpi = cfg.display.density;
    }
    // a renderer whose GPU context was lost draws no more in this process
    if (std::string lost; !vm->gfx.empty() && android::gpu_lost(&lost)) {
        why = gpu_failure_text(lost);
        set_error(error, error_size, why);
        vm->error = why;
        return -1;
    }
    // a start the process's renderer cannot serve fails here, not in the
    // kernel's boot (the extension's start would refuse it there)
    if (!vm->gfx.empty() &&
        !android::renderer_serves(van::runtime::absolute_path(vm->gfx), vm->display_width, vm->display_height,
                                  vm->display_dpi, &why)) {
        why = "the display " + std::to_string(vm->display_width) + "x" + std::to_string(vm->display_height) +
              " cannot start: " + why;
        set_error(error, error_size, why);
        vm->error = why;
        return -1;
    }
    // a guest with a Vulkan driver on a kept renderer without Vulkan
    if (const auto it = cfg.androidboot.find("androidboot.hardware.vulkan");
        !vm->gfx.empty() && it != cfg.androidboot.end() && !android::renderer_serves_vulkan(it->second, &why)) {
        set_error(error, error_size, why);
        vm->error = why;
        return -1;
    }
    // the instance's lock for the runs of this start (images/README.md,
    // Snapshots: they refuse while it is held)
    const int instance_lock = van::runtime::lock_instance(plan.vm, &why);
    if (instance_lock < 0) {
        set_error(error, error_size, why);
        vm->error = why;
        return -1;
    }
    van::runtime::empty_logs(plan.logs);
    if (!ram_note.empty()) std::ofstream(plan.logs + "/runtime.log", std::ios::app) << ram_note;
    // the host's peripherals of every run of this start, and its keyboard
    // (van_vm_set_keyboard() changes it for the runs from then on)
    g_host = vm->host;
    g_embedder.host = vm->has_host ? &g_host : nullptr;
    // native code's signing identity for the runs of this start
    vm->native->set_identity(vm->has_host && vm->host.native_certificate
                                 ? std::make_shared<HostIdentity>(vm->host)
                                 : nullptr);
    android::set_keyboard(vm->has_host ? vm->host.keyboard : uint32_t{VAN_VM_KEYBOARD_DEFAULT});
    // and its outgoing calls (van_vm_modem_set_outgoing_calls() changes them)
    android::set_outgoing_calls(vm->has_host ? vm->host.outgoing_calls : uint32_t{VAN_VM_OUTGOING_SIMULATED});
    // and its notifications (van_vm_set_notifications() changes them)
    android::set_notifications(vm->has_host ? vm->host.notifications : uint32_t{VAN_VM_NOTIFICATIONS_DEFAULT});
    vm->stop_requested.store(false);
    vm->gpu_failed = false;
    vm->gpu_failure.clear();
    vm->booting = true;
    vm->boots = 0;
    vm->pauses = 0;
    vm->paused_ms = 0;
    vm->pause_held = false;
    vm->paused.store(false);
    vm->error.clear();
    vm->state = VAN_VM_STARTING;
    lock.unlock();
    if (vm->callbacks.state) vm->callbacks.state(vm->callbacks.opaque, VAN_VM_STARTING, 0);
    // the guest's runs are the freestanding kernel's, whose host reports a
    // fault of any other thread (van_kernel_host_run() sets this at each
    // run): the boot thread, which also calls the state callbacks between
    // runs, starts with the fault signals unblocked, as a fault with them
    // blocked would end the process unreported (Linux) or hang (Darwin)
    van::runtime::set_host_thread_faults(true);
    vm->boot = van::runtime::start_host_thread([vm, plan, instance_lock] { boot_loop(vm, plan, instance_lock); });
    return 0;
}

VAN_VM_EXPORT int van_vm_stop(van_vm* vm, uint32_t timeout_ms)
{
    if (!vm) return -1;
    std::unique_lock lock(vm->mu);
    if (!vm->booting) {
        if (vm->boot.joinable()) vm->boot.join();
        return 0;
    }
    if (!vm->stop_requested.exchange(true)) {
        vm->state = VAN_VM_STOPPING;
        lock.unlock();
        if (vm->callbacks.state) vm->callbacks.state(vm->callbacks.opaque, VAN_VM_STOPPING, 0);
        // a run in progress leaves the kernel; none (loading, rebooting):
        // the boot thread sees the request
        van_kernel_host_request_stop();
        lock.lock();
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (vm->booting) {
        // a run that was loading when the request came: ask again
        if (vm->cv.wait_until(lock, std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(200)),
                              [vm] { return !vm->booting; }))
            break;
        if (std::chrono::steady_clock::now() >= deadline) return -1;
        van_kernel_host_request_stop();
    }
    if (vm->boot.joinable()) vm->boot.join();
    return 0;
}

VAN_VM_EXPORT void van_vm_destroy(van_vm* vm)
{
    if (!vm) return;
    van_vm_adb_network_stop(vm);
    const bool stopped = van_vm_stop(vm, 30000) == 0;
    {
        std::unique_lock lock(g_vm_mu);
        if (g_vm == vm) g_vm = nullptr;
    }
    if (!stopped) {
        // its boot thread still runs: the guest's memory stays
        vm->boot.detach();
        return;
    }
    delete vm;
}

VAN_VM_EXPORT int van_vm_get_info(van_vm* vm, van_vm_info* info)
{
    if (!vm || !info || info->size < sizeof(*info)) return -1;
    const uint64_t size = info->size;
    std::memset(info, 0, sizeof(*info));
    info->size = size;
    {
        std::lock_guard lock(vm->mu);
        info->state = vm->state;
        info->boots = vm->boots;
        info->display_width = vm->display_width;
        info->display_height = vm->display_height;
        info->display_dpi = vm->display_dpi;
        info->exit_status = vm->exit_status;
        std::snprintf(info->error, sizeof(info->error), "%s", vm->error.c_str());
    }
    info->frames = vm->frames.load();
    {
        std::lock_guard lock(vm->mu);
        info->paused = vm->pause_held ? 1 : 0;
        info->pauses = vm->pauses;
        info->paused_ms = vm->paused_ms;
        if (vm->pause_held)
            info->paused_ms += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                         std::chrono::steady_clock::now() - vm->paused_at)
                                                         .count());
    }
    info->vcpus = static_cast<uint32_t>(vm->vcpus);
    van_kernel_host_stats st{};
    st.size = sizeof(st);
    if (van_kernel_host_get_stats(&st) == 0) {
        info->vcpus_started = static_cast<uint32_t>(st.vcpus_started);
        info->engine_runs = st.engine_runs;
    }
    std::snprintf(info->renderer, sizeof(info->renderer), "%s", android::renderer_name().c_str());
    with_runtime([&](Runtime& rt) {
        info->adb_port = rt.adb_port();
        info->loop_runs = rt.loop_runs();
        return 0;
    });
    return 0;
}

VAN_VM_EXPORT int van_vm_pause(van_vm* vm, uint32_t timeout_ms, char* error, size_t error_size)
{
    if (!vm) return -1;
    std::lock_guard calls(vm->pause_calls);
    {
        std::lock_guard lock(vm->mu);
        if (vm->pause_held) return 0;
        if (!vm->booting || vm->state == VAN_VM_STOPPED || vm->state == VAN_VM_FAILED) {
            set_error(error, error_size, "the guest does not run");
            return VAN_VM_PAUSE_E_NOT_RUNNING;
        }
        if (vm->state == VAN_VM_STOPPING || vm->stop_requested.load()) {
            set_error(error, error_size, "the guest is stopping");
            return VAN_VM_PAUSE_E_NOT_RUNNING;
        }
        if (vm->state == VAN_VM_STARTING || vm->state == VAN_VM_REBOOTING) {
            set_error(error, error_size, "the guest's kernel is loading");
            return VAN_VM_PAUSE_E_LOADING;
        }
    }
    char why[256] = {};
    const int kernel = van_kernel_host_pause(timeout_ms, why, sizeof(why));
    if (kernel != 0) {
        set_error(error, error_size, why);
        if (kernel == VAN_KERNEL_HOST_PAUSE_E_TIMEOUT) return VAN_VM_PAUSE_E_TIMEOUT;
        // the run ends or has not begun: a stop's (nothing to pause), else
        // a run's own end (a reboot; a halt or a failure is the state the
        // next ask finds) or the time between two runs or before one
        return vm->stop_requested.load() ? VAN_VM_PAUSE_E_NOT_RUNNING : VAN_VM_PAUSE_E_LOADING;
    }
    // no kernel code runs: the device loops hold too, if the runtime is
    // still the paused run's (a run's end clears the kernel's pause before
    // its runtime goes, and a later run's runtime comes after that; a
    // runtime that stopped holds nothing)
    with_runtime([](Runtime& rt) {
        if (van_kernel_host_paused()) rt.pause();
        return 0;
    });
    std::lock_guard lock(vm->mu);
    // a stop meanwhile ended the run and its pause (the run's end clears
    // the kernel's pause before the boot thread's end_pause())
    if (!van_kernel_host_paused()) {
        set_error(error, error_size, "the guest is stopping");
        return VAN_VM_PAUSE_E_NOT_RUNNING;
    }
    vm->pause_held = true;
    vm->native->set_paused(true);
    vm->paused.store(true, std::memory_order_release);
    vm->paused_at = std::chrono::steady_clock::now();
    vm->pauses++;
    return 0;
}

VAN_VM_EXPORT int van_vm_resume(van_vm* vm)
{
    if (!vm) return -1;
    std::lock_guard calls(vm->pause_calls);
    {
        std::lock_guard lock(vm->mu);
        if (!vm->pause_held) return 0;
    }
    // the loops first: the vCPUs' first device work finds them running
    with_runtime([](Runtime& rt) {
        rt.resume();
        return 0;
    });
    van_kernel_host_resume();
    end_pause(vm);
    return 0;
}

VAN_VM_EXPORT int van_vm_gpu_pause(van_vm* vm, uint32_t timeout_ms, char* error, size_t error_size)
{
    if (!vm) return -1;
    std::string why;
    const int rc = android::gpu_pause(timeout_ms, &why);
    if (rc != 0) set_error(error, error_size, why);
    return rc;
}

VAN_VM_EXPORT int van_vm_gpu_resume(van_vm* vm)
{
    if (!vm) return -1;
    return android::gpu_resume();
}

VAN_VM_EXPORT int van_vm_get_gpu_info(van_vm* vm, van_vm_gpu_info* info)
{
    if (!vm || !info || info->size < sizeof(*info)) return -1;
    const uint64_t size = info->size;
    std::memset(info, 0, sizeof(*info));
    info->size = size;
    const android::GpuInfo g = android::gpu_info();
    info->paused = g.paused ? 1 : 0;
    info->lost = g.lost ? 1 : 0;
    info->pauses = g.pauses;
    info->close_ms = g.close_ms;
    info->probe = g.probe ? 1 : 0;
    info->refused = g.refused;
    std::snprintf(info->reason, sizeof(info->reason), "%s", g.reason.c_str());
    return 0;
}

VAN_VM_EXPORT int van_vm_touch(van_vm* vm, const van_vm_touch_point* points, uint32_t count)
{
    if (!vm || (!points && count)) return -1;
    return with_runtime([&](Runtime& rt) {
        auto* ts = rt.board().touchscreen(1);
        if (!ts) return -1;
        const uint32_t w = vm->display_width ? vm->display_width : 720;
        const uint32_t h = vm->display_height ? vm->display_height : 1280;
        const auto& o = ts->options();
        std::vector<van::devices::virtio::TouchPoint> tp;
        for (uint32_t i = 0; i < count; i++) {
            const van_vm_touch_point& p = points[i];
            van::devices::virtio::TouchPoint t;
            t.slot = p.id;
            t.down = p.down != 0;
            t.x = vmi::touch_units(p.x, w, o.x_max);
            t.y = vmi::touch_units(p.y, h, o.y_max);
            t.pressure = p.pressure > 0 && p.pressure < 1 ? static_cast<int32_t>(p.pressure * o.pressure_max) : 0;
            tp.push_back(t);
        }
        return ts->touch(tp) ? 0 : -1;
    });
}

VAN_VM_EXPORT int van_vm_release_touches(van_vm* vm)
{
    if (!vm) return -1;
    return with_runtime([](Runtime& rt) {
        auto* ts = rt.board().touchscreen(1);
        return ts && ts->release_all() ? 0 : -1;
    });
}

VAN_VM_EXPORT int van_vm_key(van_vm* vm, uint32_t code, int down)
{
    if (!vm) return -1;
    return key_event(code, down != 0);
}

VAN_VM_EXPORT int van_vm_text(van_vm* vm, const char* utf8, size_t len, uint32_t timeout_ms)
{
    if (!vm || (!utf8 && len)) return -1;
    for (const vmi::TextStep& step : vmi::plan_text(std::string_view(utf8 ? utf8 : "", len))) {
        if (step.paste.empty() ? type_keys(step.keys, timeout_ms) != 0 : paste(step.paste, timeout_ms) != 0)
            return -1;
    }
    return 0;
}

VAN_VM_EXPORT int van_vm_paste(van_vm* vm, const char* utf8, size_t len, uint32_t timeout_ms)
{
    if (!vm || (!utf8 && len)) return -1;
    return paste(std::string(utf8 ? utf8 : "", len), timeout_ms);
}

VAN_VM_EXPORT int van_vm_clipboard_set(van_vm* vm, const char* utf8, size_t len)
{
    if (!vm || (!utf8 && len)) return -1;
    // in its turn: a paste's clip is not replaced while it is held
    auto turn = g_clip.turn();
    android::clipboard_to_guest(std::string_view(utf8 ? utf8 : "", len));
    return 0;
}

VAN_VM_EXPORT int van_vm_read_screen(van_vm* vm, uint8_t* rgba, size_t size, uint32_t* width, uint32_t* height)
{
    if (!vm) return -1;
    return android::read_screen(rgba, size, width, height);
}

VAN_VM_EXPORT int van_vm_set_host(van_vm* vm, const van_vm_host* host, char* error, size_t error_size)
{
    if (!vm) return -1;
    std::lock_guard lock(vm->mu);
    if (vm->booting) {
        set_error(error, error_size, "the guest runs");
        return -1;
    }
    if (!host) {
        vm->has_host = false;
        vm->host = van_vm_host{};
        return 0;
    }
    van_vm_host h{};
    std::string why;
    if (!vmi::copy_host(*host, &h, &why)) {
        set_error(error, error_size, why);
        return -1;
    }
#ifndef VAN_VM_SLIRP
    if (h.network) {
        set_error(error, error_size, "network: this build has no network (libslirp)");
        return -1;
    }
    if (h.cellular) {
        set_error(error, error_size, "cellular: this build has no network (libslirp) for the mobile data");
        return -1;
    }
#endif
    vm->host = h;
    vm->has_host = true;
    return 0;
}

// The pushes are dropped while the guest is paused (nothing reads them)
static bool pushes_dropped(van_vm* vm) { return vm->paused.load(std::memory_order_acquire); }

VAN_VM_EXPORT int van_vm_sensor_event(van_vm* vm, int32_t sensor, const float* values, uint32_t count)
{
    if (vm && pushes_dropped(vm)) return 0;
    return vm && android::sensor_event(sensor, values, count) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_location_update(van_vm* vm, const van_vm_location* fix)
{
    if (vm && fix && pushes_dropped(vm)) return 0;
    return vm && fix && android::location_update(*fix) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_camera_frame(van_vm* vm, uint32_t index, const uint8_t* nv21, size_t len, uint32_t width,
                                      uint32_t height, int64_t timestamp_ns)
{
    if (vm && nv21 && pushes_dropped(vm)) return 0;
    return vm && android::camera_frame(index, nv21, len, width, height, timestamp_ns) ? 0 : -1;
}

VAN_VM_EXPORT size_t van_vm_audio_read(van_vm* vm, int16_t* pcm, size_t frames, uint32_t channels)
{
    return vm ? van::runtime::audio::host_audio().host_read(pcm, frames, channels) : 0;
}

VAN_VM_EXPORT size_t van_vm_audio_write(van_vm* vm, const int16_t* pcm, size_t frames, uint32_t channels)
{
    return vm ? van::runtime::audio::host_audio().host_write(pcm, frames, channels) : 0;
}

VAN_VM_EXPORT int van_vm_battery_set(van_vm* vm, const van_vm_battery* battery)
{
    van_vm_battery b{};
    if (!vm || !battery || !vmi::copy_battery(*battery, &b)) return -1;
    android::battery_set(b);
    return 0;
}

VAN_VM_EXPORT int van_vm_fingerprint_touch(van_vm* vm, int32_t finger_id)
{
    return vm && android::fingerprint_touch(finger_id) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_set_keyboard(van_vm* vm, uint32_t keyboard)
{
    return vm && android::set_keyboard(keyboard) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_bluetooth_advertisement(van_vm* vm, const van_vm_bt_advertisement* advertisement)
{
    return vm && advertisement && android::bluetooth_advertisement(*advertisement) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_bluetooth_connected(van_vm* vm, uint64_t peripheral, const van_vm_bt_attribute* attributes,
                                             uint32_t count, uint32_t mtu)
{
    return vm && android::bluetooth_connected(peripheral, attributes, count, mtu) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_bluetooth_disconnected(van_vm* vm, uint64_t peripheral, int32_t reason)
{
    return vm && android::bluetooth_disconnected(peripheral, reason) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_bluetooth_gatt_result(van_vm* vm, uint64_t peripheral, uint64_t request, int32_t att_error,
                                               const uint8_t* value, size_t len)
{
    return vm && android::bluetooth_gatt_result(peripheral, request, att_error, value, len) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_bluetooth_notification(van_vm* vm, uint64_t peripheral, uint32_t attribute,
                                                const uint8_t* value, size_t len)
{
    return vm && android::bluetooth_notification(peripheral, attribute, value, len) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_modem_incoming_call(van_vm* vm, const char* number)
{
    return vm && android::modem_incoming_call(number ? number : "") ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_modem_handoff_state(van_vm* vm, uint32_t id, int32_t state)
{
    return vm && android::modem_handoff_state(id, state) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_modem_set_outgoing_calls(van_vm* vm, uint32_t outgoing)
{
    return vm && android::set_outgoing_calls(outgoing) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_set_notifications(van_vm* vm, uint32_t notifications)
{
    // on only where the start's host (or the next one's) takes them
    if (!vm || (notifications == VAN_VM_NOTIFICATIONS_ON && !(vm->has_host && vm->host.notification))) return -1;
    return android::set_notifications(notifications) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_notification_open(van_vm* vm, const char* key)
{
    return vm && key && *key && android::notification_open(key) ? 0 : -1;
}

// ---- adb on the network ----

namespace {

namespace adbnet = van::runtime::adbnet;

static_assert(static_cast<int>(adbnet::RequestEnd::Connected) == VAN_VM_ADB_REQUEST_CONNECTED);
static_assert(static_cast<int>(adbnet::RequestEnd::Denied) == VAN_VM_ADB_REQUEST_DENIED);
static_assert(static_cast<int>(adbnet::RequestEnd::Gone) == VAN_VM_ADB_REQUEST_GONE);
static_assert(static_cast<int>(adbnet::RequestEnd::Expired) == VAN_VM_ADB_REQUEST_EXPIRED);
static_assert(static_cast<int>(adbnet::Entry::TrustedKey) == VAN_VM_ADB_ENTRY_TRUSTED_KEY);
static_assert(static_cast<int>(adbnet::Entry::AllowedOnce) == VAN_VM_ADB_ENTRY_ALLOWED_ONCE);
static_assert(static_cast<int>(adbnet::Entry::AllowedAlways) == VAN_VM_ADB_ENTRY_ALLOWED_ALWAYS);
static_assert(sizeof(van_vm_adb_connection::comment) > van::runtime::adbnet::kMaxComment);

int start_error(adbnet::StartError e)
{
    switch (e) {
    case adbnet::StartError::Ports: return VAN_VM_ADB_NETWORK_E_PORTS;
    case adbnet::StartError::Address: return VAN_VM_ADB_NETWORK_E_ADDRESS;
    case adbnet::StartError::Keys: return VAN_VM_ADB_NETWORK_E_KEYS;
    case adbnet::StartError::None:
    case adbnet::StartError::Other: break;
    }
    return VAN_VM_ADB_NETWORK_E_OTHER;
}

std::shared_ptr<adbnet::Listener> adb_listener(van_vm* vm)
{
    std::lock_guard lock(vm->adb_mu);
    return vm->adb_network;
}

std::vector<std::string> key_lines(const char* const* keys)
{
    std::vector<std::string> out;
    for (const char* const* k = keys; k && *k; k++) out.emplace_back(*k);
    return out;
}

}  // namespace

VAN_VM_EXPORT int van_vm_adb_network_start(van_vm* vm, const van_vm_adb_network* options, char* error,
                                           size_t error_size)
{
    if (!vm) return -1;
    if (!options || options->version < 1 || options->version > VAN_VM_ADB_NETWORK_VERSION ||
        options->size < sizeof(*options)) {
        set_error(error, error_size, "bad options (size or version)");
        return VAN_VM_ADB_NETWORK_E_OTHER;
    }
    if (options->port > 65535 || (options->flags & ~VAN_VM_ADB_NETWORK_THIS_HOST)) {
        set_error(error, error_size, "bad options (port or flags)");
        return VAN_VM_ADB_NETWORK_E_OTHER;
    }
    van_vm_adb_network_stop(vm);
    const van_vm_adb_network cb = *options;
    adbnet::Listener::Options o;
    o.address = options->address ? options->address : "";
    if (options->port) o.first_port = o.last_port = static_cast<uint16_t>(options->port);
    o.refuse_this_host = !(options->flags & VAN_VM_ADB_NETWORK_THIS_HOST);
    o.upstream_port = [] {
        const int port = with_runtime([](Runtime& rt) { return static_cast<int>(rt.adb_port()); });
        return static_cast<uint16_t>(port > 0 ? port : 0);
    };
    o.trusted_keys = key_lines(options->trusted_keys);
    o.max_trusted_keys = VAN_VM_ADB_NETWORK_MAX_TRUSTED;
    if (cb.key_request) {
        o.key_request = [cb](const adbnet::KeyRequest& r) {
            const van_vm_adb_key_request q{r.id,
                                           r.key.c_str(),
                                           r.comment.c_str(),
                                           r.fingerprint_md5.c_str(),
                                           r.fingerprint_sha256.c_str(),
                                           r.peer.c_str()};
            cb.key_request(cb.opaque, &q);
        };
    }
    if (cb.request_ended) {
        o.request_ended = [cb](uint64_t id, adbnet::RequestEnd end) {
            cb.request_ended(cb.opaque, id, static_cast<int32_t>(end));
        };
    }
    if (cb.changed) o.changed = [cb] { cb.changed(cb.opaque); };
    if (cb.log) o.log = [cb](const std::string& line) { cb.log(cb.opaque, line.c_str()); };
    std::string why;
    adbnet::StartError code = adbnet::StartError::None;
    std::shared_ptr<adbnet::Listener> l = adbnet::Listener::start(std::move(o), &why, &code);
    if (!l) {
        set_error(error, error_size, why);
        return start_error(code);
    }
    // one started meanwhile by another thread is stopped outside the lock
    // (its callbacks take it)
    {
        std::lock_guard lock(vm->adb_mu);
        l.swap(vm->adb_network);
    }
    if (l) l->stop();
    return 0;
}

VAN_VM_EXPORT void van_vm_adb_network_stop(van_vm* vm)
{
    if (!vm) return;
    std::shared_ptr<adbnet::Listener> l;
    {
        std::lock_guard lock(vm->adb_mu);
        l.swap(vm->adb_network);
    }
    // its thread ends here: a callback's own reference is gone by then, so
    // this one is the last
    if (l) l->stop();
}

VAN_VM_EXPORT int van_vm_adb_network_answer(van_vm* vm, uint64_t id, int32_t answer)
{
    if (!vm) return -1;
    adbnet::Answer a;
    switch (answer) {
    case VAN_VM_ADB_DENY: a = adbnet::Answer::Deny; break;
    case VAN_VM_ADB_ALLOW_ONCE: a = adbnet::Answer::AllowOnce; break;
    case VAN_VM_ADB_ALLOW_ALWAYS: a = adbnet::Answer::AllowAlways; break;
    default: return -1;
    }
    const auto l = adb_listener(vm);
    return l && l->answer(id, a) ? 0 : -1;
}

VAN_VM_EXPORT int van_vm_adb_network_set_trusted(van_vm* vm, const char* const* keys, char* error,
                                                 size_t error_size)
{
    if (!vm) return -1;
    const auto l = adb_listener(vm);
    if (!l) {
        set_error(error, error_size, "no listener");
        return VAN_VM_ADB_NETWORK_E_OTHER;
    }
    std::string why;
    if (!l->set_trusted(key_lines(keys), &why)) {
        set_error(error, error_size, why);
        return VAN_VM_ADB_NETWORK_E_KEYS;
    }
    return 0;
}

VAN_VM_EXPORT int van_vm_adb_network_get_info(van_vm* vm, van_vm_adb_network_info* info)
{
    if (!vm || !info || info->size < sizeof(*info)) return -1;
    const uint64_t size = info->size;
    std::memset(info, 0, sizeof(*info));
    info->size = size;
    const auto l = adb_listener(vm);
    if (!l) return 0;
    const adbnet::Listener::Info i = l->info();
    info->listening = 1;
    info->port = i.port;
    std::snprintf(info->address, sizeof(info->address), "%s", i.address.c_str());
    info->connections = i.connections;
    info->handshakes = i.handshakes;
    info->accepted = i.accepted;
    info->refused = i.refused;
    return 0;
}

VAN_VM_EXPORT int van_vm_adb_network_connections(van_vm* vm, van_vm_adb_connection* out, uint32_t capacity,
                                                 size_t entry_size)
{
    if (!vm || entry_size < sizeof(van_vm_adb_connection) || (capacity && !out)) return -1;
    const auto l = adb_listener(vm);
    if (!l) return 0;
    const std::vector<adbnet::Connection> live = l->connections();
    for (size_t i = 0; i < live.size() && i < capacity; i++) {
        auto* e = reinterpret_cast<van_vm_adb_connection*>(reinterpret_cast<char*>(out) + i * entry_size);
        std::memset(e, 0, entry_size);
        e->id = live[i].id;
        e->entry = static_cast<int32_t>(live[i].entry);
        std::snprintf(e->peer, sizeof(e->peer), "%s", live[i].peer.c_str());
        std::snprintf(e->fingerprint_md5, sizeof(e->fingerprint_md5), "%s", live[i].fingerprint_md5.c_str());
        std::snprintf(e->comment, sizeof(e->comment), "%s", live[i].comment.c_str());
    }
    return static_cast<int>(live.size());
}

VAN_VM_EXPORT int van_vm_adb_network_disconnect(van_vm* vm, uint64_t id)
{
    if (!vm) return -1;
    const auto l = adb_listener(vm);
    return l && l->disconnect(id) ? 0 : -1;
}

// ---- native code (runtime/README.md, Native code) ----

namespace nc = van::runtime::native;

static_assert(int(nc::Activity::Off) == VAN_VM_NATIVE_OFF && int(nc::Activity::Idle) == VAN_VM_NATIVE_IDLE &&
              int(nc::Activity::Profiling) == VAN_VM_NATIVE_PROFILING &&
              int(nc::Activity::Generating) == VAN_VM_NATIVE_GENERATING &&
              int(nc::Activity::Loading) == VAN_VM_NATIVE_LOADING);
static_assert(int(nc::Problem::None) == VAN_VM_NATIVE_OK && int(nc::Problem::Unsupported) == VAN_VM_NATIVE_UNSUPPORTED &&
              int(nc::Problem::NoIdentity) == VAN_VM_NATIVE_NO_IDENTITY &&
              int(nc::Problem::IdentityExpired) == VAN_VM_NATIVE_IDENTITY_EXPIRED &&
              int(nc::Problem::IdentityInvalid) == VAN_VM_NATIVE_IDENTITY_INVALID &&
              int(nc::Problem::Refused) == VAN_VM_NATIVE_REFUSED && int(nc::Problem::Killed) == VAN_VM_NATIVE_KILLED &&
              int(nc::Problem::Disk) == VAN_VM_NATIVE_DISK && int(nc::Problem::Generator) == VAN_VM_NATIVE_GENERATOR &&
              int(nc::Problem::Io) == VAN_VM_NATIVE_IO && int(nc::Problem::NoImage) == VAN_VM_NATIVE_NO_IMAGE);

VAN_VM_EXPORT int van_vm_native_configure(van_vm* vm, const van_vm_native_config* config)
{
    if (!vm || !config || config->size < sizeof(*config) || config->enabled > 1) return -1;
    nc::Config c = vm->native->config();
    c.enabled = config->enabled != 0;
    c.budget = config->budget ? config->budget : nc::Config{}.budget;
    vm->native->configure(c);
    return 0;
}

VAN_VM_EXPORT int van_vm_native_get_status(van_vm* vm, van_vm_native_status* status)
{
    if (!vm || !status || status->size < sizeof(*status)) return -1;
    const uint64_t size = status->size;
    const nc::Status s = vm->native->status();
    std::memset(status, 0, sizeof(*status));
    status->size = size;
    status->enabled = s.enabled ? 1 : 0;
    status->activity = static_cast<int32_t>(s.activity);
    status->problem = static_cast<int32_t>(s.problem);
    status->packs = s.packs;
    status->packs_loaded = s.packs_loaded;
    status->units = s.units;
    status->bytes = s.bytes;
    status->budget = s.budget;
    status->last_generation = s.last_generation;
    status->identity_expiry = s.identity_expiry;
    status->samples = s.samples;
    status->samples_covered = s.samples_covered;
    status->hot_pages = s.hot_pages;
    status->region_entries = s.region_entries;
    status->sampling_ns = s.sampling_ns;
    status->pipeline_ns = s.pipeline_ns;
    std::snprintf(status->error, sizeof(status->error), "%s", s.error.c_str());
    return 0;
}

VAN_VM_EXPORT int van_vm_native_generate(van_vm* vm, char* error, size_t error_size)
{
    if (!vm) return -1;
    std::string why;
    if (!vm->native->generate_now(&why)) {
        set_error(error, error_size, why);
        return -1;
    }
    return 0;
}

VAN_VM_EXPORT int van_vm_native_forget(van_vm* vm, char* error, size_t error_size)
{
    if (!vm) return -1;
    std::string why;
    if (!vm->native->forget(&why)) {
        set_error(error, error_size, why);
        return -1;
    }
    return 0;
}
