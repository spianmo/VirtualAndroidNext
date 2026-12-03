// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's Android extension ("android", runtime/README.md): the host
// services a stock image needs beside the board's models. It installs the
// AndroidPipe services of services/ (qemud, QemuMiscPipe, clipboard,
// multidisplay) on the board's pipe core, and loads the host renderer
// (libvan_gfx.so, gfx/) with dlopen(), wiring it to the pipe core,
// goldfish_sync and goldfish_address_space (DMA into the area's memory, the
// shared-slots allocator, the renderer's own memory in the area), and puts
// the Bluetooth controller on the console port "bluetooth" (bluetooth.h).
// Linked whole into the kernel's host bundle by kernel/scripts/build.sh
// --android-extension.
//
// Options (ext.android.<key>):
//   gfx                  path of libvan_gfx.so; absent or "none": no renderer
//   gfx_features         gfxstream feature overrides (VanGfxConfig.feature_overrides)
//   gfx_vulkan           the renderer's Vulkan library for a guest with a Vulkan
//                        driver (default: MoltenVK beside the renderer on Apple
//                        hosts); none: no Vulkan
//   gfx_log              error, warning (default), info or debug
//   screenshot           write the last posted frame of display 0 to this PNG
//   screenshot_period    seconds between checks for a new frame (default 30)
//   sensors_min_period   fastest sensor report period in ms (default 10)
//   sim                  on: the modem's virtual SIM (its virtual network,
//                        mobile data on eth0); off (default): no SIM card
//   webview_webgpu       off: WebGPU off in the guest's web views (WebView's
//                        command-line file written where it has an effect);
//                        on: the runtime's file removed; absent: neither
//
// Runs: the pipe services belong to one run (a Runtime: from init to its
// stop; destroyed at the next init, when that run's board is gone). The
// renderer belongs to the process (one per process): without an embedder
// (android_host.h), or with one that does not keep it, it is torn down
// when the run stops, as the process ends after it; with the in-process
// guest of van/vm.h, which runs the kernel again in the process, it is
// kept and serves the next run's board. Its callbacks reach the run in
// progress, or nothing between runs.
//
// Host signals: the kernel's host signals (SIGIO, SIGALRM, SIGCHLD,
// SIGSEGV of its own faults) must only reach the kernel's thread. Every
// thread the renderer starts inherits the mask of the thread that starts
// it (gfxstream's own threads block the other signals and keep the fault
// signals as inherited: gfx/patches/0006), so the renderer is created and
// torn down on a host thread
// (start_host_thread(): every signal blocked but, where the kernel's host
// reports them, the synchronous fault signals), and each of its pipe
// callbacks and goldfish_sync's trigger handler, which run on the kernel's
// thread, runs with that mask as well.
//
// Host peripherals (runtime/README.md, Host bridges): the embedder's
// van_vm_host (android_host.h), copied at each init, gives the services
// their sensor mask (the stock set and the host's), sensor and location
// enables (forwarded for what the host feeds), cameras (listed, started
// and stopped by the host, frames read from the runtime's latest-frame
// buffers that camera_frame() fills) and the audio directions
// (host_audio.h). Every enable still on is called off when the run stops,
// before the next run or the embedder's stop report, unless a guest call
// into the host's callbacks holds the pipe lock for kOffWait.
//
// Vibration: with the host's vibrate(), the keyboard's rumbles (Android's
// input-device vibrator) go to it from the device models' event loop
// (vm_host.h, Vibrator).
//
// Guest changes (runtime/README.md, Guest settings; each approved by the
// user): once the guest's boot completed, one job through the guest's adbd
// (guest_adb.h) on a thread of its own: Settings.Global
// captive_portal_mode 0 where the host gives the guest a network (the
// Wi-Fi's access point has an uplink, or the virtual SIM has its mobile
// data), then Settings.System vibrate_input_devices 1 where the host
// vibrates, each where the guest's data never had it
// (guest_settings_for(), ensure_guest_setting()); with webview_webgpu,
// WebView's command-line file written where the guest has none and it has
// an effect (off) or the runtime's removed (on) (ensure_webview_webgpu());
// with the Wi-Fi's uplink
// and the mode 0, the Wi-Fi's saved network joined again where its
// validation disabled it and the join changes nothing else of it
// (rejoin_wifi_if_disabled()); then, where
// the host vibrates, the keyboard haptics overlay installed and enabled
// where the guest has none (ensure_haptics_overlay()). The emulation
// overlays a boot names (Display cutout) are the cutout's thread's; each
// names only its own overlays, so neither changes the other's. The
// keyboard's Settings.Secure show_ime_with_hard_keyboard is its worker's
// (Keyboard, below), not this job's.
//
// Display cutout (guest_cutout.h): the overlays a boot names in its
// default overlays (the embedder's cutout) are kept in effect. A boot whose
// overlays the record (<instance>/guest-cutout) does not have for its data
// enables those that are off as soon as the guest's overlay service
// answers, records the ones in effect (one the service refused to change
// is tried again at the next boot), and boots the guest once more when one
// came too late for this boot (they take effect at the next); recorded
// overlays a boot no longer names are turned off early in it. Nothing else
// of the guest's overlays is changed. Once the boot of a run that names
// overlays and keeps them completed, the cutout the window manager and
// SystemUI have is checked, and a miss (the window manager's display
// listener dropped the cutout's change) is repaired once by applying the
// framework's overlays again, which persists nothing (cutout::Verify); so
// is a restart of the guest's framework in that boot, once it booted.
//
// Keyboard: the guest's keyboard (van/vm.h, enum van_vm_keyboard), the
// process's until the next set_keyboard() (android_host.h), is applied by
// each run's worker (guest_keyboard.h), which writes Settings.Secure
// show_ime_with_hard_keyboard through the guest's adbd once the guest's
// boot completed and at once on a change during the run: one of the
// guest settings the runtime changes, approved by the user only for the
// Android keyboard (runtime/README.md, Guest settings). The worker gets changes
// only from the end of an init that succeeded and stops at the run's stop
// (android_stop(), also at a reboot and after the kernel's panic, which
// end the run's runtime as a stop does).
//
// Fingerprint requests: with the host's fingerprint_request(), once the
// guest's boot completed, one long-lived logcat of the fingerprint HAL's,
// the power service's and the biometric framework's client lines through
// the guest's adbd (guest_adb.h, fingerprint_requests.h) on a thread of
// its own, again after a stream that ended (5 s, doubling up to 60 s);
// each change of the guest's request goes to the host (Settings'
// fingerprint list's identify is none), and a request still open is
// ended at the run's end.
// Once a stream's history is over the thread wakes for the guest's lines
// and 4 times a second for the stop.
//
// The userdata filesystem's grow (userdata_grow.h): where the instance
// has a pending grow of its userdata disk (<instance>/userdata-grow.json)
// with a try left, once the guest's boot completed, one job on a thread of
// its own grows /data online to the disk's size with the image's
// resize2fs through the guest's adbd, then deletes the record and the
// clone from before the grow, or records the try's failure.
//
// Notifications (guest_notifications.h): the guest's notifications (the
// process's until the next set_notifications(), android_host.h) are
// applied by each run's worker from the guest's boot completion on: the
// notification helper installed, allowed or removed through the guest's
// adbd (one of the guest changes the user approved: runtime/README.md,
// Guest settings), and while on its channel (adbd's localabstract: stream
// to the helper's socket) read and its notifications passed to the host's
// notification(), from init (with one) to the balanced off; a tap
// (notification_open()) goes back through the channel. The worker stops
// at the run's stop, as the keyboard's.
//
// Guest files (guest_files.h): from the run's start to its stop, the
// embedder's file operations through the guest's adbd. Each of these users
// of the guest's adbd opens its own vsock connections; none waits on
// another's.
//
// Console ports: at each init the extension adds the endpoints of the
// ports the stock HALs speak on (port_models.h), on the ports the board
// has: the radio HAL's modem on "modem", the UWB HAL's controller on "uwb".
//
// Calls (van_vm_host version 7): the modem's calls' timers run on the
// device models' event loop; its events for the host (a call handed to it,
// the guest's end of one) are posted there and reach the host's
// call_handoff in order; the host's pushes (an incoming call, a hand-off's
// state, the outgoing calls' choice) are posted there too and taken by the
// run's modem. A hand-off still open is ended at the run's end.
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "android_host.h"
#include "fingerprint_requests.h"
#include "guest_adb.h"
#include "guest_cutout.h"
#include "guest_files.h"
#include "guest_keyboard.h"
#include "guest_notifications.h"
#include "bluetooth.h"
#include "guest_vulkan.h"
#include "host_codecs.h"
#include "ring_vibration.h"
#include "userdata_grow.h"
#include "host_audio.h"
#include "json.h"
#include "port_models.h"
#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/address_space.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/goldfish/sync.h"
#include "van/gfx/van_gfx.h"
#include "van/runtime/runtime.h"
#include "van/services/services.h"
#include "vm_host.h"

namespace {

using van::runtime::Runtime;
namespace gf = van::devices::goldfish;
namespace svc = van::services;
namespace vmh = van::runtime::vm;
namespace audio = van::runtime::audio;
namespace cutout = van::runtime::android::cutout;

constexpr bool same(int a, int b) { return a == b; }
static_assert(same(VAN_VM_SENSOR_COUNT, VAN_SENSOR_COUNT) && same(VAN_VM_SENSOR_PRESSURE, VAN_SENSOR_PRESSURE) &&
                  same(VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED, VAN_SENSOR_ACCELERATION_UNCALIBRATED) &&
                  same(VAN_VM_SENSOR_HEADING, VAN_SENSOR_HEADING),
              "van/vm.h's sensor ids are the services'");
static_assert(same(VAN_VM_AUDIO_OUT, audio::kOut) && same(VAN_VM_AUDIO_IN, audio::kIn), "the audio directions");

class SignalsBlocked {
public:
    SignalsBlocked()
    {
        sigset_t all;
        van::runtime::host_thread_signal_mask(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old_);
    }
    ~SignalsBlocked() { pthread_sigmask(SIG_SETMASK, &old_, nullptr); }
    SignalsBlocked(const SignalsBlocked&) = delete;
    SignalsBlocked& operator=(const SignalsBlocked&) = delete;

private:
    sigset_t old_;
};

// ---- the renderer's pipe services, called with the host threads' mask ----

struct WrappedService {
    const AndroidPipeFuncs* funcs;
    void* opaque;
};

struct WrappedPipe {
    const AndroidPipeFuncs* funcs;
    void* pipe;
};

WrappedPipe* wp(void* pipe) { return static_cast<WrappedPipe*>(pipe); }

void* w_init(void* hwpipe, void* service_opaque, const char* args)
{
    auto* s = static_cast<WrappedService*>(service_opaque);
    void* p;
    {
        SignalsBlocked blocked;
        p = s->funcs->init(hwpipe, s->opaque, args);
    }
    return p ? new WrappedPipe{s->funcs, p} : nullptr;
}

void w_close(void* pipe)
{
    WrappedPipe* w = wp(pipe);
    {
        SignalsBlocked blocked;
        w->funcs->close(w->pipe);
    }
    delete w;
}

int w_send(void* pipe, const AndroidPipeBuffer* buffers, int count)
{
    SignalsBlocked blocked;
    return wp(pipe)->funcs->sendBuffers(wp(pipe)->pipe, buffers, count);
}

int w_recv(void* pipe, AndroidPipeBuffer* buffers, int count)
{
    SignalsBlocked blocked;
    return wp(pipe)->funcs->recvBuffers(wp(pipe)->pipe, buffers, count);
}

unsigned w_poll(void* pipe)
{
    SignalsBlocked blocked;
    return wp(pipe)->funcs->poll(wp(pipe)->pipe);
}

void w_wake_on(void* pipe, int flags)
{
    SignalsBlocked blocked;
    wp(pipe)->funcs->wakeOn(wp(pipe)->pipe, flags);
}

const AndroidPipeFuncs kWrappedFuncs = {w_init, w_close, w_send, w_recv, w_poll, w_wake_on, nullptr, nullptr};

// ---- state ----

struct Gfx {
    void* handle = nullptr;
    VanGfxInitFn init = nullptr;
    VanGfxRegisterPipeServicesFn register_services = nullptr;
    VanGfxGetInfoFn get_info = nullptr;
    VanGfxReadScreenFn read_screen = nullptr;
    VanGfxTeardownFn teardown = nullptr;
    VanGfxWritePngFn write_png = nullptr;
    VanGfxSetDisplayFn set_display = nullptr;  // null: a renderer that keeps its display
    // null: a renderer without host decoders' pictures (their colour
    // buffers stay as they are)
    VanGfxUpdateColorBufferFn update_color_buffer = nullptr;
    // null: a renderer without the GPU gate (gfx/README.md, The GPU gate)
    VanGfxSetGpuPausedFn set_gpu_paused = nullptr;
    VanGfxGetGpuStateFn get_gpu_state = nullptr;
    VanGfxSetGpuLostCallbackFn set_gpu_lost_callback = nullptr;
    bool up = false;
    bool down = false;  // torn down: the process cannot have another
};

// The run's host peripherals (the embedder's van_vm_host) and what of them
// the guest turned on; under the pipe lock (the services' callbacks hold
// it), but the host's struct, which is set at init only.
struct Bridges {
    bool have = false;  // the run has a host
    van_vm_host host{};
    uint64_t guest_sensors = 0;                      // the services' enables, by sensor id
    uint32_t guest_period_ms[VAN_VM_SENSOR_COUNT] = {};
    uint64_t sensors_on = 0;                         // the host's sensors told on
    uint32_t host_period_ms[VAN_VM_SENSOR_COUNT] = {};  // ... at this period
    bool location_on = false;
    unsigned camera_users[VAN_VM_MAX_CAMERAS] = {};  // the guest's starts, by camera
    uint32_t camera_width[VAN_VM_MAX_CAMERAS] = {};
    uint32_t camera_height[VAN_VM_MAX_CAMERAS] = {};
};

// The process's: the renderer and the run it serves. Never freed (the
// renderer's threads and the board's pipes may outlive every run).
struct Process {
    // the run whose board the renderer's callbacks reach: from the run's
    // start to its stop; held shared by every callback that uses it
    std::shared_mutex rt_mu;
    Runtime* rt = nullptr;
    Gfx gfx;
    std::string gfx_path;                     // the renderer's library
    uint32_t width = 0, height = 0, dpi = 0;  // its display
    std::string renderer_name;
    bool renderer_vulkan = false;  // VanGfxInfo.vulkan: the guest is offered Vulkan
    std::string vulkan_library;    // VanGfxConfig.vulkan_library it was given
    // gfxstream's goldfish_sync handler, registered on each run's device
    std::atomic<VanGfxTriggerWaitFn> trigger_wait{nullptr};
    const van::runtime::android::Embedder* embedder = nullptr;
    // The renderer's GPU gate (gpu_pause()): gpu_calls makes the pauses and
    // resumes one at a time; under gpu_mu what the embedder wants (a pause
    // asked before the renderer exists closes it at its start), whether the
    // renderer takes it, and its lost GPU context (for the process)
    std::mutex gpu_calls;
    std::mutex gpu_mu;
    bool gpu_paused = false;
    bool gpu_renderer = false;  // a renderer started (with the gate: gpu_ready)
    bool gpu_ready = false;
    bool gpu_lost = false;
    std::string gpu_lost_reason;
    // the pipe services of the last run (until the next init): held
    // exclusively only by init, which replaces them while no guest runs,
    // shared by every host call into them, the host's callbacks' pushes
    // under the pipe lock included
    std::shared_mutex services_mu;
    std::unique_ptr<svc::Services> services;
    // the host's clipboard for every run's (clip_order_mu: one host text
    // at a time, recorded and sent in the same order)
    std::mutex clip_order_mu;
    std::mutex clip_mu;
    bool host_clip_set = false;
    std::string host_clip;
    // the host's peripherals (under the pipe lock, Bridges), the cameras'
    // latest frames (their own locks), whether pushes reach a run (from
    // its init to its balanced off)
    Bridges bridges;
    // callbacks reach the host: from init to the balanced off (set under
    // the pipe lock, read by the callbacks under it, cleared without it)
    std::atomic<bool> forwarding{false};
    vmh::LatestFrame frames[VAN_VM_MAX_CAMERAS];
    std::atomic<bool> pushes_open{false};
    // the host's battery for every run's board
    std::mutex battery_mu;
    bool battery_set = false;
    van_vm_battery battery{};
    // the guest's vibrations to the host's vibrate(): from init (with a
    // vibrate) to the balanced off; under vib_mu
    std::timed_mutex vib_mu;
    bool vib_forwarding = false;
    void (*vib_fn)(void*, uint32_t, uint32_t) = nullptr;
    void* vib_opaque = nullptr;
    vmh::Vibrator vibrator;
    uint64_t vib_calls = 0;  // this run's
    uint64_t vib_hold = 0;   // the number of the vibrator's last hold (RingEnd)
    // the guest's keyboard for every run (set_keyboard()), and the worker
    // of the run in progress that applies it: from the end of an init that
    // succeeded to the run's stop (or stop_host_peripherals() of a run that
    // could not stop); under kbd_mu, which set_keyboard() holds only to
    // pass the change on (no I/O)
    std::mutex kbd_mu;
    uint32_t keyboard = VAN_VM_KEYBOARD_DEFAULT;
    van::runtime::android::GuestKeyboard* kbd_worker = nullptr;
    // the guest's fingerprint requests to the host's fingerprint_request():
    // from init (with one) to the balanced off; under fp_mu
    std::timed_mutex fp_mu;
    bool fp_forwarding = false;
    void (*fp_fn)(void*, int32_t) = nullptr;
    void* fp_opaque = nullptr;
    int32_t fp_reported = VAN_VM_FINGERPRINT_NONE;
    // the modem's calls: the guest's outgoing calls for every run
    // (set_outgoing_calls()), and the run's modem and runtime, whose event
    // loop takes the host's pushes (from add_port_models() to the balanced
    // off); under calls_state_mu, which the pushes hold only to post
    std::mutex calls_state_mu;
    uint32_t outgoing_calls = VAN_VM_OUTGOING_SIMULATED;
    std::shared_ptr<van::runtime::ModemEndpoint> modem;
    Runtime* calls_rt = nullptr;
    // the hand-offs to the host's call_handoff(): from init (with one) to
    // the balanced off, the hand-offs open (by id: emergency); under
    // calls_mu, which a delivery holds while it calls the host
    std::timed_mutex calls_mu;
    bool calls_forwarding = false;
    void (*call_fn)(void*, int32_t, uint32_t, const char*, int32_t) = nullptr;
    void* call_opaque = nullptr;
    std::map<uint32_t, bool> handoffs_open;
    // the guest's notifications for every run (set_notifications()), and
    // the worker of the run in progress that applies them, as the
    // keyboard's: under notif_mu, which set_notifications() and
    // notification_open() hold only to pass them on (no I/O)
    std::mutex notif_mu;
    uint32_t notifications = VAN_VM_NOTIFICATIONS_DEFAULT;
    van::runtime::android::GuestNotifications* notif_worker = nullptr;
    // the worker's deliveries to the host's notification(): from init
    // (with one) to the balanced off; under notif_fwd_mu
    std::timed_mutex notif_fwd_mu;
    bool notif_forwarding = false;
    void (*notif_fn)(void*, const van_vm_notification*) = nullptr;
    void* notif_opaque = nullptr;
};

Process& proc()
{
    static auto* p = new Process;
    return *p;
}

// The ring's end (ring_vibration.h, RingHolds; runtime/README.md, Host
// bridges: the ring's end): the holds of the host's vibration and their
// silences, under mu
struct RingEnd {
    std::mutex mu;
    std::condition_variable cv;
    van::runtime::android::RingHolds holds;
    // the silence in progress is not wanted: set where its hold ends
    // otherwise, cleared as the silence's thread takes the next
    std::atomic<bool> abort{false};
};

// One run's: its options and its screenshot thread
struct State {
    Runtime* rt = nullptr;
    std::string gfx_path;
    std::string gfx_features;
    // ext.android.gfx_vulkan (gfx_vulkan_set: given)
    std::string gfx_vulkan;
    bool gfx_vulkan_set = false;
    int gfx_log = VAN_GFX_LOG_WARNING;
    uint32_t width = 720;  // display 0
    uint32_t height = 1280;
    uint32_t dpi = 320;
    std::string screenshot;
    unsigned screenshot_period_s = 30;
    bool sim = false;  // the modem's virtual SIM (ext.android.sim)
    VanServicesHost services_host{};  // the services copy it
    // the host video decoders (host_codecs.h): what boot.json asks for,
    // and the run's from its start to its stop
    van::runtime::android::HostCodecsPlan codecs_plan;
    std::unique_ptr<van::runtime::android::HostCodecs> codecs;

    std::mutex mu;
    std::condition_variable cv;
    bool stopping = false;
    std::thread screenshot_thread;
    // the guest's keyboard's worker (guest_keyboard.h), made at init
    std::unique_ptr<van::runtime::android::GuestKeyboard> keyboard;
    // the guest's notifications' worker (guest_notifications.h), made at init
    std::unique_ptr<van::runtime::android::GuestNotifications> notifications;
    // the guest changes this run makes once the boot completed (set at
    // init): the settings it keeps, whether it sees to the Wi-Fi's saved
    // network and to the keyboard haptics overlay
    std::vector<van::runtime::android::GuestSettingSpec> settings;
    // WebGPU in the guest's web views (ext.android.webview_webgpu): unset,
    // the file neither written nor removed
    std::optional<van::runtime::android::WebViewWebGpu> webview_webgpu;
    bool wifi_rejoin = false;
    bool haptics_overlay = false;
    std::thread settings_thread;
    std::atomic<bool> settings_cancel{false};  // the overlays' thread's too
    // the guest's fingerprint requests, read once the boot completed while
    // the host takes them
    std::thread requests_thread;
    std::atomic<bool> requests_cancel{false};
    // the ring's vibration (ring_vibration.h): Telecom's lines read on
    // ring_thread once the boot completed while the host vibrates, the
    // holds' silences sent on ring_silence_thread
    std::thread ring_thread;
    std::thread ring_silence_thread;
    std::atomic<bool> ring_cancel{false};
    RingEnd ring;
    // the boot's default overlays, the display cutout (guest_cutout.h; set at init)
    cutout::Decision cutout;
    std::string cutout_record;    // <instance>/guest-cutout
    std::string cutout_userdata;  // the userdata the record is of
    bool cutout_verify = false;   // the boot names overlays: checked after the boot
    bool booted = false;          // the guest's boot completed (under mu)
    int restarts = 0;             // starts of the guest's framework after it (under mu)
    std::thread cutout_thread;
    // the userdata filesystem's grow (userdata_grow.h; planned at init):
    // whether this run grows it, the instance, its record, the userdata
    // disk's name in the guest and its size
    bool grow = false;
    std::string grow_instance;
    std::string grow_record;
    std::string grow_disk;
    uint64_t grow_disk_bytes = 0;
    std::thread grow_thread;
};

State* g = nullptr;

uint64_t now_ms()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

// ---- vibration (the host's vibrate()) ----

void ring_replaced(uint64_t hold);

// A rumble of the guest's keyboard, on the device models' event loop: to
// the host while the run forwards them
void deliver_rumble(Runtime* rt, const van::devices::virtio::InputRumble& r, uint64_t at_ms)
{
    Process& p = proc();
    uint64_t replaced = 0;
    {
        std::lock_guard lock(p.vib_mu);
        if (!p.vib_forwarding) return;
        const uint64_t before = p.vibrator.replaced();
        const std::optional<vmh::Vibrator::Call> c = p.vibrator.rumble(r, at_ms);
        if (p.vibrator.replaced() != before) {
            replaced = p.vib_hold;
            rt->log("android: ring vibration: the host's vibration released (a vibration of another shape replaced "
                    "the ring's; %llu plays held back this run)",
                    static_cast<unsigned long long>(p.vibrator.held_plays()));
        }
        if (c) {
            p.vib_calls++;
            rt->debug("android: host vibrate %u ms, amplitude %u", c->duration_ms, c->amplitude);
            p.vib_fn(p.vib_opaque, c->duration_ms, c->amplitude);
        }
    }
    if (replaced) ring_replaced(replaced);
}

// ---- the guest changes (guest_adb.h: the settings, the Wi-Fi, the overlay) ----

constexpr int kSettingTries = 3;
constexpr auto kSettingTimeout = std::chrono::seconds(60);
constexpr auto kSettingRetry = std::chrono::seconds(5);
// The Wi-Fi's saved network read again this long after the boot that
// wrote the captive portal mode (a network joined just before the write
// is disabled once its validation, about 20 s, fails)
constexpr auto kWifiRecheck = std::chrono::seconds(45);

// At init, after the options: the settings this run keeps (the captive
// portal mode where the host gives the guest a network: the Wi-Fi's
// access point has an uplink, or the virtual SIM its mobile data, eth0
// with a network; the vibration's where the host vibrates), whether it
// sees to the Wi-Fi's saved network (the Wi-Fi's uplink) and to the
// haptics overlay (the host vibrates)
void plan_guest_settings(Runtime& rt)
{
    const auto* wifi = rt.wifi();
    const auto& cfg = rt.config();
    van::runtime::android::HostNetworks networks;
    networks.wifi_uplink = wifi && wifi->config().access_point;
    networks.sim = g->sim;
    networks.eth0_network = cfg.net && !cfg.net_backend.empty();
    const bool vibrates = proc().vib_fn != nullptr;
    g->settings = van::runtime::android::guest_settings_for(networks, vibrates);
    g->wifi_rejoin = networks.wifi_uplink;
    g->haptics_overlay = vibrates;
}

using GuestShell = van::runtime::android::GuestShell;

// Waits d unless the run stops (false then)
template <typename D>
bool settings_pause(State* s, D d)
{
    std::unique_lock lock(s->mu);
    s->cv.wait_for(lock, d, [s] { return s->settings_cancel.load(); });
    return !s->settings_cancel.load();
}

// The captive portal mode as the guest has it after the settings: unset
// where this run does not keep it or it failed
struct PortalMode {
    std::optional<std::string> value;
    bool written = false;  // by this boot
};

// Each setting up to kSettingTries tries, kSettingRetry apart
PortalMode keep_settings(Runtime* rt, State* s, const GuestShell& shell)
{
    namespace ga = van::runtime::android;
    using Outcome = ga::GuestSetting::Outcome;
    PortalMode mode;
    for (const ga::GuestSettingSpec& spec : s->settings) {
        std::optional<ga::GuestSetting> got;
        for (int i = 0; i < kSettingTries && !got && !s->settings_cancel.load(); i++) {
            if (i && !settings_pause(s, kSettingRetry)) break;
            const auto r = ga::ensure_guest_setting(shell, spec);
            if (r.outcome == Outcome::Set) {
                rt->log("android: guest setting %s = %s (the guest's data had %s)", spec.key, spec.value,
                        r.detail == "null" ? "none" : r.detail.c_str());
                got = r;
            } else if (r.outcome == Outcome::Kept) {
                rt->log("android: guest setting %s: the guest's data has %s, kept", spec.key, r.detail.c_str());
                got = r;
            } else {
                rt->log("android: guest setting %s: try %d: %s", spec.key, i + 1, r.detail.c_str());
            }
        }
        if (s->settings_cancel.load()) return mode;
        if (!got) rt->log("android: guest setting %s: not set after %d tries", spec.key, kSettingTries);
        if (got && std::strcmp(spec.key, ga::kCaptivePortalMode.key) == 0) {
            mode.written = got->outcome == Outcome::Set;
            mode.value = mode.written ? std::string(spec.value) : got->detail;
        }
    }
    return mode;
}

// With the mode 0: the saved network joined again where its validation
// disabled it; each read up to kSettingTries tries, kSettingRetry apart,
// the join sent once
void rejoin_wifi(Runtime* rt, State* s, const GuestShell& shell, const PortalMode& mode)
{
    namespace ga = van::runtime::android;
    if (!mode.value) return;
    if (*mode.value != ga::kCaptivePortalMode.value) {
        rt->log("android: guest Wi-Fi: captive_portal_mode is %s, not %s: %s left as it is", mode.value->c_str(),
                ga::kCaptivePortalMode.value, ga::kWifiSsid);
        return;
    }
    const auto w = ga::rejoin_wifi_if_disabled(
        shell, mode.written, [s] { return settings_pause(s, kWifiRecheck); }, kSettingTries,
        [s] { return settings_pause(s, kSettingRetry); });
    if (w.outcome == ga::WifiRejoin::Outcome::Rejoined) {
        rt->log("android: guest Wi-Fi: %s was disabled (%s): joined again (%s)", ga::kWifiSsid, w.detail.c_str(),
                w.command.c_str());
    } else if (w.outcome == ga::WifiRejoin::Outcome::Left) {
        rt->log("android: guest Wi-Fi: %s is disabled (%s), left as it is", ga::kWifiSsid, w.detail.c_str());
    } else if (w.outcome == ga::WifiRejoin::Outcome::Enabled) {
        rt->log("android: guest Wi-Fi: %s not disabled", ga::kWifiSsid);
    } else if (w.outcome == ga::WifiRejoin::Outcome::NotSaved) {
        rt->log("android: guest Wi-Fi: %s is not among the saved networks (%s)", ga::kWifiSsid, w.detail.c_str());
    } else if (!s->settings_cancel.load()) {
        rt->log("android: guest Wi-Fi: %s", w.detail.c_str());
    }
}

// WebView's command-line file up to kSettingTries tries, kSettingRetry apart
void webview_webgpu(Runtime* rt, State* s, const GuestShell& shell)
{
    namespace ga = van::runtime::android;
    using Outcome = ga::GuestWebView::Outcome;
    const char* file = ga::kWebViewCommandLine;
    const ga::WebViewWebGpu want = *s->webview_webgpu;
    const auto r = ga::keep_webview_webgpu(
        shell, want, kSettingTries, [s] { return settings_pause(s, kSettingRetry); },
        [rt, s](int n, const ga::GuestWebView& f) {
            if (!s->settings_cancel.load()) rt->log("android: guest WebView: try %d: %s", n, f.detail.c_str());
        });
    switch (r.outcome) {
    case Outcome::Written:
        rt->log("android: guest WebView: %s written (%s; %s is one of %u to %u: WebGPU off in web views)", file,
                ga::kWebViewNoWebGpu, r.detail.c_str(), ga::kWebViewFirstAffectedMajor, ga::kWebViewFixedMajor - 1);
        break;
    case Outcome::Kept:
        rt->log("android: guest WebView: %s has the runtime's line (%s), kept", file, ga::kWebViewNoWebGpu);
        break;
    case Outcome::KeptOther:
        rt->log("android: guest WebView: %s is not the runtime's (%s), kept as it is", file, r.detail.c_str());
        break;
    case Outcome::Removed:
        rt->log("android: guest WebView: the runtime's %s removed (WebGPU in web views as WebView has it)", file);
        break;
    case Outcome::Absent:
        rt->log("android: guest WebView: no %s, nothing to remove", file);
        break;
    case Outcome::Skipped:
        rt->log("android: guest WebView: %s not written: %s", file, r.detail.c_str());
        break;
    case Outcome::Failed:
        if (!s->settings_cancel.load())
            rt->log("android: guest WebView: %s: nothing done after %d tries", file, kSettingTries);
        break;
    }
}

// The overlay up to kSettingTries tries, kSettingRetry apart; once a try
// sent the install, the later ones enable the overlay they find disabled
void haptics_overlay(Runtime* rt, State* s, const GuestShell& shell)
{
    using Outcome = van::runtime::android::GuestOverlay::Outcome;
    const char* name = van::runtime::android::kHapticsOverlay;
    bool installing = false;
    for (int i = 0; i < kSettingTries && !s->settings_cancel.load(); i++) {
        if (i && !settings_pause(s, kSettingRetry)) break;
        const auto r = van::runtime::android::ensure_haptics_overlay(shell, installing);
        installing = installing || r.install_sent;
        switch (r.outcome) {
        case Outcome::Installed:
            if (r.detail.empty()) {
                rt->log("android: guest overlay %s installed and enabled (the guest's data had none)", name);
            } else {
                rt->log("android: guest overlay %s installed and enabled (the guest's data had version %s)", name,
                        r.detail.c_str());
            }
            return;
        case Outcome::Enabled:
            rt->log("android: guest overlay %s enabled (installed, not enabled)", name);
            return;
        case Outcome::Kept:
            rt->log("android: guest overlay %s: enabled in the guest's data, kept", name);
            return;
        case Outcome::Disabled:
            rt->log("android: guest overlay %s: version %s, disabled in the guest's data, kept", name,
                    r.detail.c_str());
            return;
        case Outcome::Skipped:
            rt->log("android: guest overlay %s not installed: %s", name, r.detail.c_str());
            return;
        case Outcome::Failed:
            rt->log("android: guest overlay %s: try %d: %s", name, i + 1, r.detail.c_str());
            break;
        }
    }
    if (!s->settings_cancel.load())
        rt->log("android: guest overlay %s: not installed after %d tries", name, kSettingTries);
}

// On its own thread, after the boot completed: the settings, WebView's
// command-line file, the Wi-Fi's saved network, then the overlay, through
// the guest's adbd where the guest's data calls for them (guest_adb.h);
// bounded, cancelled by the run's stop
void guest_settings_job(Runtime* rt, State* s)
{
    auto* vsock = rt->board().vsock();
    if (!vsock) {
        rt->log("android: guest changes: no vsock, none made");
        return;
    }
    const uint32_t port = rt->config().adb_port;
    auto shell = [vsock, port, s](const std::string& command, std::string* out, std::string* why) {
        return van::runtime::android::guest_shell(*vsock, port, command, kSettingTimeout, s->settings_cancel, out,
                                                  why);
    };
    const PortalMode mode = keep_settings(rt, s, shell);
    if (s->webview_webgpu && !s->settings_cancel.load()) webview_webgpu(rt, s, shell);
    if (s->wifi_rejoin && !s->settings_cancel.load()) rejoin_wifi(rt, s, shell, mode);
    if (s->haptics_overlay && !s->settings_cancel.load()) haptics_overlay(rt, s, shell);
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// settings' thread, started from the device models' event loop
void start_guest_settings(Runtime& rt)
{
    if (!g || (g->settings.empty() && !g->webview_webgpu)) return;
    Runtime* r = &rt;
    State* s = g;
    rt.loop().post([r, s] {
        std::lock_guard lock(s->mu);
        if (s->stopping || s->settings_thread.joinable()) return;
        s->settings_thread = van::runtime::start_host_thread([r, s] { guest_settings_job(r, s); });
    });
}

// ---- the guest's fingerprint requests (fingerprint_requests.h) ----

constexpr auto kRequestsOpen = std::chrono::seconds(60);
// the stream's thread once its history is over: woken by the guest's lines,
// else 4 times a second (the stop's cancel)
constexpr auto kRequestsIdle = std::chrono::milliseconds(250);
constexpr auto kRequestsRetry = std::chrono::seconds(5);
constexpr auto kRequestsRetryMax = std::chrono::seconds(60);

const char* request_name(int32_t kind)
{
    switch (kind) {
    case VAN_VM_FINGERPRINT_AUTHENTICATE: return "authenticate";
    case VAN_VM_FINGERPRINT_ENROLL: return "enroll";
    default: return "none";
    }
}

// A change of the guest's request, to the host while the run forwards them
void report_request(Runtime* rt, int32_t kind)
{
    Process& p = proc();
    std::lock_guard lock(p.fp_mu);
    if (!p.fp_forwarding || kind == p.fp_reported) return;
    p.fp_reported = kind;
    rt->log("android: fingerprint request %s", request_name(kind));
    p.fp_fn(p.fp_opaque, kind);
}

// On its own thread, from the boot's completion to the run's stop: the
// guest's log stream, made again when it ends
void fingerprint_requests_job(Runtime* rt, State* s)
{
    namespace a = van::runtime::android;
    auto* vsock = rt->board().vsock();
    if (!vsock) {
        rt->log("android: fingerprint requests: no vsock, not read");
        return;
    }
    a::FingerprintRequestStream stream;
    uint64_t identifies = 0;  // the list's identifies read and logged
    auto retry = kRequestsRetry;
    for (unsigned connection = 1; !s->requests_cancel.load(); connection++) {
        stream.connected(now_ms());
        bool told = false;
        auto deliver = [&] {
            if (const std::optional<int32_t> kind = stream.report(now_ms())) report_request(rt, *kind);
            if (!told && !stream.in_history()) {
                told = true;
                identifies = stream.requests().identifies();  // the history's: not new
                rt->log("android: fingerprint requests: the guest's log read (connection %u: request %s, %s)",
                        connection, request_name(stream.requests().request()),
                        stream.requests().awake() ? "awake" : "asleep");
            }
            if (!stream.in_history() && stream.requests().identifies() != identifies) {
                identifies = stream.requests().identifies();
                rt->log("android: fingerprint requests: Settings' fingerprint list listens to identify a touch: "
                        "no request");
            }
        };
        a::ShellStream opts;
        opts.open_timeout = kRequestsOpen;
        opts.on_output = [&](std::string_view piece) {
            stream.feed(piece, now_ms());
            deliver();
        };
        // ticks until the history is over (its end is a quiet time); then
        // only the lines change the request
        opts.on_tick = [&] {
            deliver();
            return stream.in_history();
        };
        opts.idle_slice = kRequestsIdle;
        std::string why;
        const uint64_t t0 = now_ms();
        const bool ended = a::guest_shell_stream(*vsock, rt->config().adb_port, a::kRequestsCommand, opts,
                                                 s->requests_cancel, &why);
        if (s->requests_cancel.load()) break;
        // a stream that ran a while starts the backoff again
        if (now_ms() - t0 >= 60000) retry = kRequestsRetry;
        rt->log("android: fingerprint requests: the guest's log stream %u ended (%s); again in %lld s", connection,
                ended ? "the command ended" : why.c_str(), static_cast<long long>(retry.count()));
        std::unique_lock lock(s->mu);
        if (s->cv.wait_for(lock, retry, [s] { return s->requests_cancel.load(); })) break;
        retry = std::min(retry * 2, kRequestsRetryMax);
    }
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// requests' thread, started from the device models' event loop
void start_fingerprint_requests(Runtime& rt)
{
    if (!g || !proc().fp_fn) return;
    Runtime* r = &rt;
    State* s = g;
    rt.loop().post([r, s] {
        std::lock_guard lock(s->mu);
        if (s->stopping || s->requests_thread.joinable()) return;
        s->requests_thread = van::runtime::start_host_thread([r, s] { fingerprint_requests_job(r, s); });
    });
}

// ---- the ring's vibration (ring_vibration.h) ----

constexpr auto kRingOpen = std::chrono::seconds(60);
// the stream's thread: woken by Telecom's lines, else 4 times a second
// (the stop's cancel)
constexpr auto kRingIdle = std::chrono::milliseconds(250);
constexpr auto kRingRetry = std::chrono::seconds(5);
constexpr auto kRingRetryMax = std::chrono::seconds(60);
// the root's check before API 35: tries of at most 60 s, kRingRetry apart
// and doubling
constexpr auto kRingRootTimeout = std::chrono::seconds(60);
constexpr int kRingRootTries = 5;
// the silence: sent this long after the stop (a vibration that comes
// meanwhile, the missed call's notification's, replaces the ring's loop
// itself and ends the hold, and the silence is not sent), then tries of at
// most 10 s, a second apart (RingHolds: 3 that count, at most 20; a
// paused guest answers none, the next try waits for the resume)
constexpr auto kSilenceDelay = std::chrono::seconds(1);
constexpr auto kSilenceTimeout = std::chrono::seconds(10);
constexpr auto kSilenceRetry = std::chrono::seconds(1);
// the silence's thread: woken by a hold, a resume and the stop, else once
// a second
constexpr auto kSilenceSlice = std::chrono::seconds(1);

// On the device models' event loop, at Telecom's stop of a call's ring
// (at_ms; the hold's number): the host's vibration held, a vibration not
// yet at its end stopped; no hold where a vibration of another shape
// replaced the ring's loop already
void hold_vibration(Runtime* rt, uint64_t at_ms, uint64_t hold, const std::string& call)
{
    Process& p = proc();
    bool replaced = false;
    {
        std::lock_guard lock(p.vib_mu);
        p.vib_hold = hold;
        const uint64_t before = p.vibrator.replaced();
        const std::optional<vmh::Vibrator::Call> c = p.vibrator.hold(at_ms);
        replaced = p.vibrator.replaced() != before;
        const bool stop = c && p.vib_forwarding;
        if (replaced) {
            rt->log("android: ring vibration: %s stopped ringing; a vibration of another shape replaced the ring's "
                    "already, the host's vibration not held",
                    call.c_str());
        } else {
            rt->log("android: ring vibration: %s stopped ringing, the host's vibration held%s", call.c_str(),
                    stop ? " (the one playing stopped)" : "");
        }
        if (stop) {
            p.vib_calls++;
            p.vib_fn(p.vib_opaque, c->duration_ms, c->amplitude);
        }
    }
    if (replaced) ring_replaced(hold);
}

// On the device models' event loop: the guest's plays reach the host again
// once the hold's silence was sent (or failed)
void release_vibration(Runtime* rt, uint64_t hold, const char* why)
{
    Process& p = proc();
    std::lock_guard lock(p.vib_mu);
    if (!p.vibrator.held() || p.vib_hold != hold) return;
    p.vibrator.release();
    rt->log("android: ring vibration: the host's vibration released (%s; %llu plays held back this run)", why,
            static_cast<unsigned long long>(p.vibrator.held_plays()));
}

// On the device models' event loop: a call rings (at_ms), which ends a hold
void ring_started(Runtime* rt, uint64_t at_ms)
{
    Process& p = proc();
    std::lock_guard lock(p.vib_mu);
    const bool held = p.vibrator.held();
    p.vibrator.ring(at_ms);
    if (held)
        rt->log("android: ring vibration: the host's vibration released (a call rings; %llu plays held back this run)",
                static_cast<unsigned long long>(p.vibrator.held_plays()));
}

// On the device models' event loop: a vibration of another shape than the
// ring's replaced hold's loop in the guest (vm_host.h, Vibrator::hold()):
// the hold ends, its silence not sent, or cancelled, where it was not yet
// done
void ring_replaced(uint64_t hold)
{
    if (!g) return;
    RingEnd& r = g->ring;
    {
        std::lock_guard lock(r.mu);
        if (!r.holds.replaced(hold)) return;
        r.abort.store(true);
    }
    r.cv.notify_all();
}

// A pause or resume of the guest (the runtime's pause handler)
void ring_paused(State* s, bool paused)
{
    RingEnd& r = s->ring;
    {
        std::lock_guard lock(r.mu);
        r.holds.pause(paused);
    }
    r.cv.notify_all();
}

// On the reader's thread (it must not block): Telecom's start or stop of a
// call's ring. A stop while no hold is in effect holds the host's
// vibration at once, its silence due on the silence's thread; a start
// ends a hold (the next call's ring replaces the loop)
void ring_event(Runtime* rt, State* s, const van::runtime::android::RingLine& l)
{
    RingEnd& r = s->ring;
    const uint64_t at = now_ms();
    if (l.event == van::runtime::android::RingEvent::Stop) {
        uint64_t hold = 0;
        {
            std::lock_guard lock(r.mu);
            hold = r.holds.stop(l.call);
        }
        if (!hold) return;
        r.cv.notify_all();
        rt->loop().post([rt, at, hold, call = l.call] { hold_vibration(rt, at, hold, call); });
        return;
    }
    {
        std::lock_guard lock(r.mu);
        if (r.holds.start()) r.abort.store(true);
    }
    r.cv.notify_all();
    rt->log("android: ring vibration: %s rings", l.call.c_str());
    rt->loop().post([rt, at] { ring_started(rt, at); });
}

// A hold's silence, kSilenceDelay after the stop: the input devices'
// vibrators silenced (the ring's loop replaced), up to RingHolds::kTries
// tries that count; then the host's vibration released, also when it
// failed (the guest's ring may then vibrate on, logged). Not sent, or
// cancelled, once the hold ended otherwise.
void silence_ring(Runtime* rt, State* s, van::devices::virtio::VirtioVsock& vsock, const std::string& command,
                  const van::runtime::android::RingHolds::Due& due)
{
    namespace a = van::runtime::android;
    RingEnd& r = s->ring;
    const uint64_t n = due.hold;
    const auto at = std::chrono::steady_clock::now() + kSilenceDelay;
    // the guest's pauses from the hold on (its silence was taken at once)
    uint64_t pauses0 = 0;
    {
        std::unique_lock lock(r.mu);
        pauses0 = r.holds.pauses();
        r.cv.wait_until(lock, at, [&] { return !r.holds.wanted(n); });
    }
    uint64_t t0 = 0;
    int tries = 0;
    bool ok = false;
    std::string why, out;
    for (int counted = 0; counted < a::RingHolds::kTries && tries < a::RingHolds::kTriesMax;) {
        uint64_t pauses = 0;
        {
            std::unique_lock lock(r.mu);
            while (r.holds.wanted(n) && r.holds.paused()) r.cv.wait_for(lock, kSilenceSlice);
            if (!r.holds.wanted(n)) break;
            pauses = r.holds.pauses();
        }
        if (!tries) t0 = now_ms();
        tries++;
        out.clear();
        ok = a::guest_shell(vsock, rt->config().adb_port, command, kSilenceTimeout, r.abort, &out, &why);
        if (ok) break;
        std::unique_lock lock(r.mu);
        if (r.holds.counts(pauses)) counted++;
        if (r.cv.wait_for(lock, kSilenceRetry, [&] { return !r.holds.wanted(n); })) break;
    }
    // the command says nothing when the service took the vibration
    const size_t end = out.find_first_of("\r\n");
    const std::string said = out.substr(0, std::min<size_t>(end, 200));
    const bool silenced = ok && said.empty();
    bool in_effect = false;
    std::string ended;
    uint64_t paused = 0;
    {
        std::lock_guard lock(r.mu);
        in_effect = r.holds.finish(n);
        ended = r.holds.ended();
        paused = r.holds.pauses() - pauses0;
    }
    if (!in_effect) {
        rt->log("android: ring vibration: %s: the silence %s (%s)", due.call.c_str(),
                !tries ? "not sent" : ok ? "done after the hold's end" : "cancelled", ended.c_str());
        return;
    }
    if (silenced) {
        rt->log("android: ring vibration: the guest's input-device vibrators silenced in %llu ms (tries %d, the "
                "guest's pauses since the stop %llu)",
                static_cast<unsigned long long>(now_ms() - t0), tries, static_cast<unsigned long long>(paused));
    } else {
        rt->log("android: ring vibration: the silence failed (%s; tries %d, the guest's pauses since the stop "
                "%llu): the guest's ring may vibrate on",
                ok ? ("it said: " + said).c_str() : why.c_str(), tries, static_cast<unsigned long long>(paused));
    }
    rt->loop().post([rt, n, silenced] { release_vibration(rt, n, silenced ? "silenced" : "the silence failed"); });
}

// On its own thread, from the reader's start to the run's stop: each
// hold's silence once it is due
void ring_silence_job(Runtime* rt, State* s, van::devices::virtio::VirtioVsock* vsock)
{
    const std::string command = van::runtime::android::ring_silence_command(rt->config().api_level);
    RingEnd& r = s->ring;
    for (;;) {
        std::optional<van::runtime::android::RingHolds::Due> due;
        {
            std::unique_lock lock(r.mu);
            while (!r.holds.stopped() && !(due = r.holds.take_due())) r.cv.wait_for(lock, kSilenceSlice);
            if (!due) return;
            r.abort.store(false);
        }
        silence_ring(rt, s, *vsock, command, *due);
    }
}

// Waits d unless the ring's threads stop (false then)
template <typename D>
bool ring_pause(State* s, D d)
{
    std::unique_lock lock(s->mu);
    s->cv.wait_for(lock, d, [s] { return s->ring_cancel.load(); });
    return !s->ring_cancel.load();
}

// Before API 35 the silence runs as root: whether su gives it (a user
// build, the Play Store images, has no su)
bool ring_root(Runtime* rt, State* s, van::devices::virtio::VirtioVsock& vsock)
{
    namespace a = van::runtime::android;
    std::string out, why;
    auto retry = kRingRetry;
    for (int t = 1; t <= kRingRootTries; t++) {
        out.clear();
        if (a::guest_shell(vsock, rt->config().adb_port, a::kRingRootCommand, kRingRootTimeout, s->ring_cancel, &out,
                           &why)) {
            if (a::ring_root_answer(out)) return true;
            const size_t end = out.find_first_of("\r\n");
            rt->log("android: ring vibration: not read: before API 35 the ring's end needs root, which this "
                    "image does not give (su 0 said: %s)",
                    out.substr(0, std::min<size_t>(end, 200)).c_str());
            return false;
        }
        if (!ring_pause(s, retry)) return false;
        retry = std::min(retry * 2, kRingRetryMax);
    }
    rt->log("android: ring vibration: not read: the check for root did not run (%s)", why.c_str());
    return false;
}

// On its own thread, from the boot's completion to the run's stop:
// Telecom's log stream, made again when it ends; the silences' thread
// started with it
void ring_vibration_job(Runtime* rt, State* s)
{
    namespace a = van::runtime::android;
    auto* vsock = rt->board().vsock();
    if (!vsock) {
        rt->log("android: ring vibration: no vsock, Telecom's log not read");
        return;
    }
    if (a::ring_silence_needs_root(rt->config().api_level) && !ring_root(rt, s, *vsock)) return;
    {
        std::lock_guard lock(s->mu);
        if (s->stopping) return;
        s->ring_silence_thread = van::runtime::start_host_thread([rt, s, vsock] { ring_silence_job(rt, s, vsock); });
    }
    auto retry = kRingRetry;
    for (unsigned connection = 1; !s->ring_cancel.load(); connection++) {
        a::RingStream stream;
        bool told = false;
        a::ShellStream opts;
        opts.open_timeout = kRingOpen;
        // the lines' events only: the silence is sent on its own thread
        opts.on_output = [&](std::string_view piece) {
            const std::vector<a::RingLine> lines = stream.feed(piece);
            if (!told && stream.ready()) {
                told = true;
                rt->log("android: ring vibration: Telecom's log read (connection %u)", connection);
            }
            for (const a::RingLine& l : lines) ring_event(rt, s, l);
        };
        opts.idle_slice = kRingIdle;
        std::string why;
        const uint64_t t0 = now_ms();
        const bool ended =
            a::guest_shell_stream(*vsock, rt->config().adb_port, a::kRingCommand, opts, s->ring_cancel, &why);
        if (s->ring_cancel.load()) break;
        // a stream that ran a while starts the backoff again
        if (now_ms() - t0 >= 60000) retry = kRingRetry;
        rt->log("android: ring vibration: Telecom's log stream %u ended (%s); again in %lld s", connection,
                ended ? "the command ended" : why.c_str(), static_cast<long long>(retry.count()));
        if (!ring_pause(s, retry)) break;
        retry = std::min(retry * 2, kRingRetryMax);
    }
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// ring's thread where the host vibrates and the guest forwards vibrations
// to its input devices, started from the device models' event loop
void start_ring_vibration(Runtime& rt)
{
    if (!g || !proc().vib_fn || !van::runtime::android::ring_silence_applies(rt.config().api_level)) return;
    Runtime* r = &rt;
    State* s = g;
    rt.loop().post([r, s] {
        std::lock_guard lock(s->mu);
        if (s->stopping || s->ring_thread.joinable()) return;
        s->ring_thread = van::runtime::start_host_thread([r, s] { ring_vibration_job(r, s); });
    });
}

// ---- the guest's default overlays: the display cutout (guest_cutout.h) ----

// a try of at most 30 s, one a second, for at most 30 minutes from the
// run's start (a boot takes up to 15); the guest booted again 3 s after
// the check, so the overlay service has written its settings
constexpr auto kCutoutTry = std::chrono::seconds(30);
constexpr auto kCutoutPoll = std::chrono::seconds(1);
constexpr auto kCutoutLimit = std::chrono::minutes(30);
constexpr auto kCutoutSettle = std::chrono::seconds(3);

// A file of at most limit bytes (more: false)
bool read_small_file(const std::string& path, std::string& out, size_t limit = 1 << 20)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[4096];
    out.clear();
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0 && out.size() <= limit) out.append(buf, static_cast<size_t>(n));
    close(fd);
    return n == 0 && out.size() <= limit;
}

bool write_small_file(const std::string& path, const std::string& text)
{
    const std::string tmp = path + ".tmp";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ok = fsync(fd) == 0 && ok;
    ok = close(fd) == 0 && ok;
    return ok && rename(tmp.c_str(), path.c_str()) == 0;
}

// The instance's userdata disk (boot.json's role "userdata") as
// "<device>:<inode>": a data reset (vanimg prepare --reset-data) makes a
// new file, so the record of the old one is dropped
std::string userdata_identity(const std::string& boot_json)
{
    std::string text, why;
    van::runtime::json::Value root;
    if (!read_small_file(boot_json, text) || !van::runtime::json::parse(text, root, &why)) return "unknown";
    const auto* disks = root.find("disks");
    if (!disks || !disks->is_array()) return "unknown";
    for (const auto& d : disks->items()) {
        const auto* role = d.find("role");
        const auto* path = d.find("path");
        if (!role || !path || !role->is_string() || !path->is_string() || role->as_string() != "userdata") continue;
        struct stat st{};
        if (stat(path->as_string().c_str(), &st) != 0) return "missing";
        return std::to_string(static_cast<unsigned long long>(st.st_dev)) + ":" +
               std::to_string(static_cast<unsigned long long>(st.st_ino));
    }
    return "none";
}

// The instance's userdata disk (boot.json's role "userdata") was never
// mounted (cutout::never_mounted)
bool userdata_fresh(const std::string& boot_json)
{
    std::string text, why;
    van::runtime::json::Value root;
    if (!read_small_file(boot_json, text) || !van::runtime::json::parse(text, root, &why)) return false;
    const auto* disks = root.find("disks");
    if (!disks || !disks->is_array()) return false;
    for (const auto& d : disks->items()) {
        const auto* role = d.find("role");
        const auto* path = d.find("path");
        if (!role || !path || !role->is_string() || !path->is_string() || role->as_string() != "userdata") continue;
        const int fd = open(path->as_string().c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        std::string sb(0x40, '\0');
        const ssize_t n = pread(fd, sb.data(), sb.size(), 1024);
        close(fd);
        if (n != static_cast<ssize_t>(sb.size())) return false;
        return cutout::never_mounted(sb);
    }
    return false;
}

std::string joined(const std::vector<std::string>& list)
{
    std::string s;
    for (const auto& o : list) s += (s.empty() ? "" : " ") + o;
    return s;
}

// At init: what this run does with the boot's overlays, by boot.json's
// androidboot properties, the instance's record and its userdata
void plan_guest_cutout(Runtime& rt)
{
    const auto& cfg = rt.config();
    g->cutout = cutout::Decision{};
    if (cfg.boot_json.empty()) return;
    const size_t slash = cfg.boot_json.rfind('/');
    g->cutout_record = (slash == std::string::npos ? std::string(".") : cfg.boot_json.substr(0, slash)) +
                       "/guest-cutout";
    const auto it = cfg.androidboot.find(cutout::kProperty);
    const std::vector<std::string> named = it == cfg.androidboot.end() ? std::vector<std::string>{}
                                                                         : cutout::overlays(it->second);
    const std::string userdata = userdata_identity(cfg.boot_json);
    g->cutout_userdata = userdata;
    g->cutout_verify = !named.empty();
    std::string had;
    if (!read_small_file(g->cutout_record, had)) had.clear();
    g->cutout = cutout::plan(named, had, userdata, userdata_fresh(cfg.boot_json));
    if (g->cutout.forget) {
        unlink(g->cutout_record.c_str());
        rt.log("android: guest overlays: the record is another userdata's, dropped");
    }
    switch (g->cutout.plan) {
    case cutout::Plan::None:
        if (!named.empty()) rt.log("android: guest overlays %s: named, in effect since an earlier boot",
                                   joined(named).c_str());
        break;
    case cutout::Plan::Check:
        rt.log("android: guest overlays %s: named, not yet in effect for this %sdata: checked once the guest's "
               "overlay service answers%s%s",
               joined(named).c_str(), g->cutout.fresh ? "new " : "", g->cutout.disable.empty() ? "" : "; turned off: ",
               joined(g->cutout.disable).c_str());
        break;
    case cutout::Plan::Disable:
        rt.log("android: guest overlays %s: no longer named, turned off once the guest's overlay service answers",
               joined(g->cutout.disable).c_str());
        break;
    }
}

// A wait of the overlays' thread: false when the run stops first
bool cutout_wait(State* s, std::chrono::milliseconds d)
{
    std::unique_lock lock(s->mu);
    s->cv.wait_for(lock, d, [s] { return s->settings_cancel.load(); });
    return !s->settings_cancel.load();
}

// The plan's check and changes through the guest's adbd as soon as its
// overlay service answers, then the record of the overlays in effect
// written, or dropped when none is (cutout::in_effect), and the guest
// booted once more when an overlay was enabled too late for this boot
// (cutout::reboot); bounded, cancelled by the run's stop. True when the
// boot keeps its overlays (no reboot asked for)
bool guest_overlays(Runtime* rt, State* s, van::devices::virtio::VirtioVsock* vsock,
                    std::chrono::steady_clock::time_point deadline)
{
    const std::string command = cutout::command(s->cutout.check, s->cutout.disable);
    const auto wait = [s](std::chrono::seconds d) { return cutout_wait(s, d); };
    std::string out, why;
    for (int tries = 1; !s->settings_cancel.load() && std::chrono::steady_clock::now() < deadline; tries++) {
        if (tries > 1 && !wait(kCutoutPoll)) break;
        out.clear();
        if (!van::runtime::android::guest_shell(*vsock, rt->config().adb_port, command, kCutoutTry,
                                                s->settings_cancel, &out, &why))
            continue;
        const cutout::Answer a = cutout::answer(out);
        if (a.wait) continue;
        for (const auto& [overlay, state] : a.overlays)
            rt->log("android: guest overlay %s: %s (try %d)", overlay.c_str(), cutout::name(state), tries);
        const std::vector<std::string> kept = cutout::in_effect(s->cutout, a);
        if (kept.empty()) {
            unlink(s->cutout_record.c_str());
        } else if (!write_small_file(s->cutout_record, cutout::record_line(kept, s->cutout_userdata))) {
            rt->log("android: guest overlays: cannot record them in %s", s->cutout_record.c_str());
        }
        if (s->cutout.plan == cutout::Plan::Disable || !cutout::reboot(a, s->cutout.fresh)) return true;
        // the window manager and SystemUI lay out with them from the next boot
        if (!wait(kCutoutSettle)) return false;
        rt->log("android: guest overlays: enabled too late for this boot, the guest boots once more");
        van::runtime::android::guest_shell(*vsock, rt->config().adb_port, "svc power reboot", kCutoutTry,
                                           s->settings_cancel, &out, &why);
        return false;
    }
    if (!s->settings_cancel.load()) rt->log("android: guest overlays: the guest's overlay service did not answer");
    return false;
}

// The cutout's steps over the guest's adbd (cutout::Io), cancelled by
// the run's stop; stale once the guest's framework started again after
// `seen` restarts
cutout::Io cutout_io(Runtime* rt, State* s, van::devices::virtio::VirtioVsock* vsock, int seen)
{
    cutout::Io io;
    io.shell = [rt, s, vsock](const std::string& command, std::string& out, std::string& why) {
        return van::runtime::android::guest_shell(*vsock, rt->config().adb_port, command, kCutoutTry,
                                                  s->settings_cancel, &out, &why);
    };
    io.wait = [s](std::chrono::milliseconds d) { return cutout_wait(s, d); };
    io.log = [rt](const std::string& line) { rt->log("android: %s", line.c_str()); };
    io.stopped = [s] { return s->settings_cancel.load(); };
    io.stale = [s, seen] {
        std::lock_guard lock(s->mu);
        return s->restarts != seen;
    };
    return io;
}

// On its own thread from the run's start: the plan's overlays
// (guest_overlays), then, when the boot names overlays and keeps them, the
// check once the boot completed (cutout::run_verify), and again after each
// restart of the guest's framework in this boot, once it booted
// (cutout::await_framework); each bounded, all cancelled by the run's stop
void guest_cutout_job(Runtime* rt, State* s)
{
    auto* vsock = rt->board().vsock();
    if (!vsock) {
        rt->log("android: guest overlays: no vsock, not checked");
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + kCutoutLimit;
    if (s->cutout.plan == cutout::Plan::Check || s->cutout.plan == cutout::Plan::Disable) {
        if (!guest_overlays(rt, s, vsock, deadline)) return;
    }
    if (!s->cutout_verify) return;
    int seen = 0;
    {
        std::unique_lock lock(s->mu);
        s->cv.wait_until(lock, deadline, [s] { return s->settings_cancel.load() || s->booted; });
        if (s->settings_cancel.load()) return;
        if (!s->booted) {
            rt->log("android: guest cutout: the boot did not complete, not checked");
            return;
        }
        seen = s->restarts;
    }
    cutout::run_verify(cutout_io(rt, s, vsock, seen), "the boot completed");
    // the guest's framework started again in this boot (a crash, its
    // watchdog, am restart): no second boot completed comes, and the
    // window manager's display listener may drop the cutout again
    for (;;) {
        {
            std::unique_lock lock(s->mu);
            s->cv.wait(lock, [s, seen] { return s->settings_cancel.load() || s->restarts != seen; });
            if (s->settings_cancel.load()) return;
            seen = s->restarts;
        }
        rt->log("android: guest cutout: the guest's framework started again (its clipboard monitor connected after "
                "the boot completed): checked once its window manager enabled the screen");
        const cutout::Io io = cutout_io(rt, s, vsock, seen);
        switch (cutout::await_framework(io)) {
        case cutout::Await::Booted:
            cutout::run_verify(io, "the restarted framework enabled the screen");
            break;
        case cutout::Await::Restarted:
            break;
        case cutout::Await::Stopped:
            return;
        case cutout::Await::TimedOut:
            rt->log("android: guest cutout: the restarted framework did not enable the screen within %lld s, not "
                    "checked",
                    static_cast<long long>(cutout::kFrameworkPolls * cutout::kFrameworkPoll.count() / 1000));
            break;
        }
    }
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// overlays' thread told, from the device models' event loop
void guest_cutout_booted(Runtime& rt)
{
    if (!g || !g->cutout_verify) return;
    State* s = g;
    rt.loop().post([s] {
        {
            std::lock_guard lock(s->mu);
            s->booted = true;
        }
        s->cv.notify_all();
    });
}

// The guest's clipboard monitor connected (on a vCPU or the vsock
// executor with the pipe lock held): after the boot completed, a start of
// the guest's framework, told to the overlays' thread from the device
// models' event loop
void guest_cutout_clipboard(Runtime& rt)
{
    if (!g || !g->cutout_verify) return;
    State* s = g;
    rt.loop().post([s] {
        {
            std::lock_guard lock(s->mu);
            if (!s->booted) return;
            s->restarts++;
        }
        s->cv.notify_all();
    });
}

// At the run's start (once it started): the overlays' thread when the plan
// checks or changes them, or the boot names overlays (checked after the boot)
void start_guest_cutout(Runtime& rt)
{
    if (!g || g->cutout_thread.joinable()) return;
    if (g->cutout.plan != cutout::Plan::Check && g->cutout.plan != cutout::Plan::Disable && !g->cutout_verify)
        return;
    Runtime* r = &rt;
    State* s = g;
    g->cutout_thread = van::runtime::start_host_thread([r, s] { guest_cutout_job(r, s); });
}

// ---- the userdata filesystem's grow (userdata_grow.h) ----

// The instance's userdata disk from boot.json: its path and its slot
// (its name in the guest)
bool userdata_disk(const std::string& boot_json, std::string* path, std::string* slot)
{
    std::string text, why;
    van::runtime::json::Value root;
    if (!read_small_file(boot_json, text) || !van::runtime::json::parse(text, root, &why)) return false;
    const auto* disks = root.find("disks");
    if (!disks || !disks->is_array()) return false;
    for (const auto& d : disks->items()) {
        const auto* role = d.find("role");
        const auto* p = d.find("path");
        const auto* s = d.find("slot");
        if (!role || !p || !s || !role->is_string() || !p->is_string() || !s->is_string() ||
            role->as_string() != "userdata")
            continue;
        *path = p->as_string();
        *slot = s->as_string();
        return true;
    }
    return false;
}

// At init: whether this run grows the filesystem after the boot (the
// instance's record, a try left)
void plan_userdata_grow(Runtime& rt)
{
    namespace gr = van::runtime::android::grow;
    g->grow = false;
    const auto& cfg = rt.config();
    if (cfg.boot_json.empty()) return;
    const size_t slash = cfg.boot_json.rfind('/');
    g->grow_instance = slash == std::string::npos ? std::string(".") : cfg.boot_json.substr(0, slash);
    g->grow_record = g->grow_instance + "/" + gr::kRecordName;
    std::string text, why;
    if (!read_small_file(g->grow_record, text, 1 << 16)) return;
    gr::Record r;
    if (!gr::parse_record(text, &r, &why)) {
        rt.log("android: userdata grow: %s: %s, not used", g->grow_record.c_str(), why.c_str());
        return;
    }
    std::string path;
    struct stat st{};
    if (!userdata_disk(cfg.boot_json, &path, &g->grow_disk) || stat(path.c_str(), &st) != 0) {
        rt.log("android: userdata grow: boot.json names no userdata disk, not grown");
        return;
    }
    g->grow_disk_bytes = static_cast<uint64_t>(st.st_size);
    switch (gr::plan(true, r)) {
    case gr::Plan::None: return;
    case gr::Plan::GivenUp:
        rt.log("android: userdata grow: given up after %d tries (%s); the app retries or cancels it", r.attempts,
               r.error.c_str());
        return;
    case gr::Plan::Grow:
        g->grow = true;
        rt.log("android: userdata grow: /data grows to the disk's %llu bytes after the boot (try %d of %d)",
               static_cast<unsigned long long>(g->grow_disk_bytes), r.attempts + 1, gr::kMaxAttempts);
        return;
    }
}

// On its own thread, after the boot completed: one try of the grow
// (grow::run_job()) through the guest's adbd; bounded, cancelled by the
// run's stop
void userdata_grow_job(Runtime* rt, State* s)
{
    namespace gr = van::runtime::android::grow;
    auto* vsock = rt->board().vsock();
    if (!vsock) {
        rt->log("android: userdata grow: no vsock, not grown");
        return;
    }
    // the record as the app left it (it cannot change it while the run
    // holds the disk)
    std::string text, why;
    gr::Record r;
    if (!read_small_file(s->grow_record, text, 1 << 16) || !gr::parse_record(text, &r, &why)) {
        rt->log("android: userdata grow: the record is gone or unreadable (%s), not grown", why.c_str());
        return;
    }
    const uint32_t port = rt->config().adb_port;
    gr::JobHost host;
    host.shell = [vsock, port, s](const std::string& command, std::chrono::milliseconds timeout, std::string* out,
                                  std::string* failure) {
        return van::runtime::android::guest_shell(*vsock, port, command, timeout, s->settings_cancel, out, failure);
    };
    host.cancelled = [s] { return s->settings_cancel.load(); };
    host.pause = [s](std::chrono::milliseconds d) { return settings_pause(s, d); };
    host.save = [rt, s](const std::string& record) {
        if (write_small_file(s->grow_record, record)) return true;
        rt->log("android: userdata grow: cannot write %s", s->grow_record.c_str());
        return false;
    };
    host.finish = [rt, s](const std::string& backup) {
        if (!backup.empty()) {
            const std::string path = s->grow_instance + "/" + backup;
            if (unlink(path.c_str()) != 0 && errno != ENOENT)
                rt->log("android: userdata grow: cannot delete %s: %s", path.c_str(), std::strerror(errno));
        }
        if (unlink(s->grow_record.c_str()) != 0 && errno != ENOENT)
            rt->log("android: userdata grow: cannot delete %s: %s", s->grow_record.c_str(), std::strerror(errno));
    };
    host.log = [rt](const std::string& line) { rt->log("android: userdata grow: %s", line.c_str()); };
    gr::run_job(std::move(r), s->grow_disk_bytes, s->grow_disk, host);
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// grow's thread where this run grows the filesystem, started from the
// device models' event loop
void start_userdata_grow(Runtime& rt)
{
    if (!g || !g->grow) return;
    Runtime* r = &rt;
    State* s = g;
    rt.loop().post([r, s] {
        std::lock_guard lock(s->mu);
        if (s->stopping || s->grow_thread.joinable()) return;
        s->grow_thread = van::runtime::start_host_thread([r, s] { userdata_grow_job(r, s); });
    });
}

// ---- the guest's keyboard (guest_keyboard.h) ----

// At init: the run's worker, with the process's keyboard; it gets no
// change before publish_keyboard()
void make_keyboard(Runtime& rt)
{
    namespace ga = van::runtime::android;
    Process& p = proc();
    Runtime* r = &rt;
    const uint32_t port = rt.config().adb_port;
    ga::GuestKeyboard::Options o;
    o.shell = [r, port](const std::string& command, std::chrono::milliseconds timeout,
                        const std::atomic<bool>& cancel, std::string* output, std::string* why) {
        auto* vsock = r->board().vsock();
        if (!vsock) {
            *why = "no vsock";
            return false;
        }
        return ga::guest_shell(*vsock, port, command, timeout, cancel, output, why);
    };
    o.log = [r](const std::string& line) { r->log("android: %s", line.c_str()); };
    o.start_thread = [](std::function<void()> body) { return van::runtime::start_host_thread(std::move(body)); };
    uint32_t k;
    {
        std::lock_guard lock(p.kbd_mu);
        k = p.keyboard;
    }
    const ga::Keyboard keyboard = ga::keyboard_from(k).value_or(ga::Keyboard::unset);
    g->keyboard = std::make_unique<ga::GuestKeyboard>(std::move(o), keyboard);
    rt.log("android: guest keyboard: %s", ga::keyboard_name(keyboard));
}

// At the end of an init that succeeded: changes reach the run's worker,
// the one made at init with the keyboard of the latest change
void publish_keyboard()
{
    namespace ga = van::runtime::android;
    Process& p = proc();
    std::lock_guard lock(p.kbd_mu);
    g->keyboard->set(ga::keyboard_from(p.keyboard).value_or(ga::Keyboard::unset));
    p.kbd_worker = g->keyboard.get();
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// worker's thread, started from the device models' event loop
void start_guest_keyboard(Runtime& rt)
{
    if (!g || !g->keyboard) return;
    State* s = g;
    rt.loop().post([s] {
        std::lock_guard lock(s->mu);
        if (!s->stopping) s->keyboard->ready();
    });
}

// ---- the guest's notifications (guest_notifications.h) ----

// One of the worker's messages to the host while the run forwards them
void deliver_notification(const van::runtime::android::HostNotification& n)
{
    Process& p = proc();
    std::lock_guard lock(p.notif_fwd_mu);
    if (!p.notif_forwarding) return;
    van_vm_notification v{};
    v.size = sizeof(v);
    v.kind = static_cast<int32_t>(n.kind);
    v.state = n.state;
    v.flags = n.flags;
    v.reason = n.reason;
    v.post_time_ms = n.post_time_ms;
    v.count = n.count;
    v.key = n.key.c_str();
    v.package = n.package.c_str();
    v.app = n.app.c_str();
    v.title = n.title.c_str();
    v.text = n.text.c_str();
    v.detail = n.detail.c_str();
    v.image = n.image.empty() ? nullptr : reinterpret_cast<const uint8_t*>(n.image.data());
    v.image_size = n.image.size();
    v.image_id = n.image_id.c_str();
    v.image_kind = static_cast<uint32_t>(n.image_kind);
    v.sender = n.sender.c_str();
    v.conversation = n.conversation.c_str();
    v.conversation_id = n.conversation_id.c_str();
    v.participants = n.participants.c_str();
    v.avatar = n.avatar.empty() ? nullptr : reinterpret_cast<const uint8_t*>(n.avatar.data());
    v.avatar_size = n.avatar.size();
    v.avatar_id = n.avatar_id.c_str();
    v.group_icon = n.group_icon.empty() ? nullptr : reinterpret_cast<const uint8_t*>(n.group_icon.data());
    v.group_icon_size = n.group_icon.size();
    v.group_icon_id = n.group_icon_id.c_str();
    v.conversation_flags = n.group ? VAN_VM_NOTIFICATION_GROUP : 0u;
    p.notif_fn(p.notif_opaque, &v);
}

// At init: the run's worker, with the process's notifications; it gets
// no change before publish_notifications()
void make_notifications(Runtime& rt)
{
    namespace ga = van::runtime::android;
    Process& p = proc();
    Runtime* r = &rt;
    const uint32_t port = rt.config().adb_port;
    ga::GuestNotifications::Options o;
    o.shell = [r, port](const std::string& command, std::chrono::milliseconds timeout,
                        const std::atomic<bool>& cancel, std::string* output, std::string* why) {
        auto* vsock = r->board().vsock();
        if (!vsock) {
            *why = "no vsock";
            return false;
        }
        return ga::guest_shell(*vsock, port, command, timeout, cancel, output, why);
    };
    o.stream = [r, port](const std::string& service, const ga::ServiceStream& stream,
                         const std::atomic<bool>& cancel, std::string* why) {
        auto* vsock = r->board().vsock();
        if (!vsock) {
            *why = "no vsock";
            return false;
        }
        return ga::guest_service_stream(*vsock, port, service, stream, cancel, why);
    };
    o.deliver = deliver_notification;
    o.log = [r](const std::string& line) { r->log("%s", line.c_str()); };
    o.start_thread = [](std::function<void()> body) { return van::runtime::start_host_thread(std::move(body)); };
    uint32_t n;
    {
        std::lock_guard lock(p.notif_mu);
        n = p.notifications;
    }
    {
        std::lock_guard lock(p.notif_fwd_mu);
        p.notif_fn = p.bridges.have ? p.bridges.host.notification : nullptr;
        p.notif_opaque = p.bridges.host.opaque;
        p.notif_forwarding = p.notif_fn != nullptr;
    }
    const ga::NotificationMode mode = ga::notification_mode_from(n).value_or(ga::NotificationMode::untouched);
    g->notifications = std::make_unique<ga::GuestNotifications>(std::move(o), mode);
    static const char* names[] = {"untouched", "off", "on"};
    rt.log("android: guest notifications: %s", names[static_cast<int>(mode)]);
}

// At the end of an init that succeeded: changes and taps reach the run's
// worker, the one made at init with the latest change
void publish_notifications()
{
    namespace ga = van::runtime::android;
    Process& p = proc();
    std::lock_guard lock(p.notif_mu);
    g->notifications->set(ga::notification_mode_from(p.notifications).value_or(ga::NotificationMode::untouched));
    p.notif_worker = g->notifications.get();
}

// The guest's boot completed (on a vCPU with the pipe lock held): the
// worker's thread, started from the device models' event loop
void start_guest_notifications(Runtime& rt)
{
    if (!g || !g->notifications) return;
    State* s = g;
    rt.loop().post([s] {
        std::lock_guard lock(s->mu);
        if (!s->stopping) s->notifications->ready();
    });
}

const std::string* option(const Runtime& rt, const char* key)
{
    const auto& opts = rt.config().extension_options;
    auto it = opts.find(std::string("android.") + key);
    return it == opts.end() ? nullptr : &it->second;
}

bool parse_unsigned(const std::string& s, unsigned lo, unsigned hi, unsigned& out)
{
    if (s.empty() || s.size() > 9) return false;
    unsigned v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<unsigned>(c - '0');
    }
    if (v < lo || v > hi) return false;
    out = v;
    return true;
}

// ---- services host (opaque: the run's Runtime, which outlives the
// services' transports) ----

void guest_event(void* opaque, VanGuestEvent event)
{
    auto* rt = static_cast<Runtime*>(opaque);
    switch (event) {
    case VAN_GUEST_EVENT_BOOT_PROPERTIES:
        rt->log("android: guest read its boot properties");
        break;
    case VAN_GUEST_EVENT_HEARTBEAT:
        rt->debug("android: guest heartbeat");
        break;
    case VAN_GUEST_EVENT_BOOT_COMPLETED:
        rt->log("android: guest boot completed");
        rt->guest_boot_completed();
        if (const auto* e = proc().embedder; e && e->boot_completed) e->boot_completed(e->opaque);
        start_guest_settings(*rt);
        start_fingerprint_requests(*rt);
        start_ring_vibration(*rt);
        guest_cutout_booted(*rt);
        start_guest_keyboard(*rt);
        start_userdata_grow(*rt);
        start_guest_notifications(*rt);
        break;
    case VAN_GUEST_EVENT_CLIPBOARD_CONNECTED:
        rt->debug("android: guest clipboard monitor connected");
        guest_cutout_clipboard(*rt);
        break;
    }
}

void clipboard_from_guest(void*, const char* utf8, size_t len)
{
    if (const auto* e = proc().embedder; e && e->clipboard) e->clipboard(e->opaque, utf8, len);
}

// Into one allocation of the area (services/README.md): the area's blocks
// are adjacent host memory, so both ends being backed proves nothing.
bool address_space_write(void* opaque, uint64_t offset, const void* data, size_t len)
{
    auto* rt = static_cast<Runtime*>(opaque);
    gf::GoldfishAddressSpace* as = rt->board().address_space();
    const uint64_t base = van::devices::ranchu::kAddressSpaceAreaBase;
    if (!as || len == 0 || offset > UINT64_MAX - base) return false;
    void* host = as->host_range(base + offset, len);
    if (!host) return false;
    std::memcpy(host, data, len);
    return true;
}

// ---- the host's peripherals (opaque: the run's Runtime; the state is the
// Process's Bridges, under the pipe lock the services hold) ----

uint32_t sensor_mask(void*)
{
    return svc::kDefaultSensorsMask | static_cast<uint32_t>(proc().bridges.host.sensors);
}

// The services' enables are by the guest's sensor id; the host's by the
// sensor it feeds (vm_host.h, host_sensor_for(): an uncalibrated twin's
// clients are its calibrated sensor's too), on while any of its guest ids
// is, at their fastest period
void sensor_set_enabled(void* opaque, VanSensor sensor, bool on, uint32_t period_ms)
{
    Process& p = proc();
    Bridges& b = p.bridges;
    const int id = static_cast<int>(sensor);
    const int host_id = vmh::host_sensor_for(b.host.sensors, id);
    if (!p.forwarding.load() || host_id < 0) return;
    if (on) {
        b.guest_sensors |= uint64_t{1} << id;
        b.guest_period_ms[id] = period_ms;
    } else {
        b.guest_sensors &= ~(uint64_t{1} << id);
        b.guest_period_ms[id] = 0;
    }
    bool want = false;
    uint32_t period = 0;
    for (int g = 0; g < VAN_VM_SENSOR_COUNT; g++) {
        if (!((b.guest_sensors >> g) & 1) || vmh::host_sensor_for(b.host.sensors, g) != host_id) continue;
        period = want ? std::min(period, b.guest_period_ms[g]) : b.guest_period_ms[g];
        want = true;
    }
    const uint64_t bit = uint64_t{1} << host_id;
    const bool was = (b.sensors_on & bit) != 0;
    if (want == was && (!want || period == b.host_period_ms[host_id])) return;
    if (want) b.sensors_on |= bit;
    else b.sensors_on &= ~bit;
    b.host_period_ms[host_id] = want ? period : 0;
    // on, off and every period change go to the host; the log has on and off
    if (want != was) static_cast<Runtime*>(opaque)->log("android: host sensor %d %s", host_id, want ? "on" : "off");
    if (b.host.sensor_enable) b.host.sensor_enable(b.host.opaque, host_id, want ? 1 : 0, want ? period : 0);
}

void location_set_enabled(void* opaque, bool on)
{
    Process& p = proc();
    Bridges& b = p.bridges;
    if (!p.forwarding.load() || !b.host.location || on == b.location_on) return;
    b.location_on = on;
    static_cast<Runtime*>(opaque)->log("android: host location %s", on ? "on" : "off");
    if (b.host.location_enable) b.host.location_enable(b.host.opaque, on ? 1 : 0);
}

int camera_count(void*) { return static_cast<int>(proc().bridges.host.camera_count); }

bool camera_info(void*, int index, VanCameraInfo* out)
{
    const van_vm_host& h = proc().bridges.host;
    if (index < 0 || static_cast<uint32_t>(index) >= h.camera_count) return false;
    const van_vm_camera& c = h.cameras[index];
    *out = VanCameraInfo{};
    out->facing = c.facing == 1 ? VAN_CAMERA_FRONT : VAN_CAMERA_BACK;
    out->orientation_deg = c.orientation_deg;
    for (size_t i = 0; i < std::size(c.sizes) && (c.sizes[i].width || c.sizes[i].height); i++) {
        out->sizes[i] = {static_cast<int>(c.sizes[i].width), static_cast<int>(c.sizes[i].height)};
    }
    return true;
}

bool camera_start(void* opaque, int index, int width, int height)
{
    Process& p = proc();
    Bridges& b = p.bridges;
    auto* rt = static_cast<Runtime*>(opaque);
    if (!p.forwarding.load() || index < 0 || static_cast<uint32_t>(index) >= b.host.camera_count || width <= 0 ||
        height <= 0) {
        return false;
    }
    const auto w = static_cast<uint32_t>(width), h = static_cast<uint32_t>(height);
    // only at a size the host listed (the guest's list; a start names any)
    if (!vmh::camera_size_listed(b.host.cameras[index], w, h)) {
        rt->log("android: host camera %d has no size %ux%u: the guest's start fails", index, w, h);
        return false;
    }
    if (b.camera_users[index]) {
        // another guest client has it at a size of its own: the host has one
        if (w != b.camera_width[index] || h != b.camera_height[index]) return false;
        b.camera_users[index]++;
        return true;
    }
    p.frames[index].start(w, h);
    if (b.host.camera_start && b.host.camera_start(b.host.opaque, static_cast<uint32_t>(index), w, h) != 0) {
        p.frames[index].stop();
        rt->log("android: host camera %d refused to start at %ux%u", index, w, h);
        return false;
    }
    b.camera_users[index] = 1;
    b.camera_width[index] = w;
    b.camera_height[index] = h;
    rt->log("android: host camera %d started at %ux%u", index, w, h);
    return true;
}

// Stops camera index for the host (it was on); under the pipe lock
void stop_camera(Runtime& rt, int index, const char* why)
{
    Process& p = proc();
    Bridges& b = p.bridges;
    b.camera_users[index] = 0;
    if (b.host.camera_stop) b.host.camera_stop(b.host.opaque, static_cast<uint32_t>(index));
    p.frames[index].stop();
    const vmh::LatestFrame::Counts n = p.frames[index].counts();
    rt.log("android: host camera %d stopped%s: %llu frames pushed (%llu dropped), %llu read (%llu new)", index, why,
           static_cast<unsigned long long>(n.pushed), static_cast<unsigned long long>(n.dropped),
           static_cast<unsigned long long>(n.read), static_cast<unsigned long long>(n.fresh));
}

void camera_stop(void* opaque, int index)
{
    Process& p = proc();
    Bridges& b = p.bridges;
    if (!p.forwarding.load() || index < 0 || static_cast<uint32_t>(index) >= b.host.camera_count ||
        !b.camera_users[index]) {
        return;
    }
    if (--b.camera_users[index]) return;
    stop_camera(*static_cast<Runtime*>(opaque), index, "");
}

bool camera_read_frame(void*, int index, uint8_t* nv21, size_t len, int64_t* timestamp_ns)
{
    return index >= 0 && index < static_cast<int>(VAN_VM_MAX_CAMERAS) &&
           proc().frames[index].read(nv21, len, timestamp_ns);
}

// The sound device's stream changes (host_audio.h), on its thread
void audio_stream(void* opaque, audio::Direction dir, bool on, uint32_t rate, uint32_t channels)
{
    const van_vm_host& h = static_cast<Process*>(opaque)->bridges.host;
    if (h.audio_stream) h.audio_stream(h.opaque, dir, on ? 1 : 0, rate, channels);
}

VanServicesHost services_host(Runtime& rt)
{
    VanServicesHost h{};
    h.abi_version = VAN_SERVICES_HOST_ABI_VERSION;
    h.opaque = &rt;
    h.guest_event = guest_event;
    h.address_space_write = address_space_write;
    h.clipboard_from_guest = clipboard_from_guest;
    if (const Bridges& b = proc().bridges; b.have) {
        h.sensor_available_mask = sensor_mask;
        h.sensor_set_enabled = sensor_set_enabled;
        h.location_set_enabled = location_set_enabled;
        if (b.host.camera_count) {
            // a host camera: the services set qemu.sf.fake_camera=none
            h.camera_count = camera_count;
            h.camera_info = camera_info;
            h.camera_start = camera_start;
            h.camera_stop = camera_stop;
            h.camera_read_frame = camera_read_frame;
        }
    }
    return h;
}

// The run's host peripherals from the embedder's van_vm_host; false with
// the reason for one copy_host() refuses
bool take_host(Runtime& rt, std::string* error)
{
    Process& p = proc();
    gf::PipeLockGuard guard(gf::PipeCore::global());
    Bridges& b = p.bridges;
    b = Bridges{};
    if (!p.embedder || !p.embedder->host) return true;
    std::string why;
    if (!vmh::copy_host(*p.embedder->host, &b.host, &why)) {
        if (error) *error = "android: the host's peripherals: " + why;
        return false;
    }
    b.have = true;
    rt.log("android: host peripherals: sensors 0x%llx, location %u, %u cameras, audio 0x%x, network %u, vibrate %s, "
           "fingerprint requests %s, bluetooth %u",
           static_cast<unsigned long long>(b.host.sensors), b.host.location, b.host.camera_count, b.host.audio,
           b.host.network, b.host.vibrate ? "yes" : "no", b.host.fingerprint_request ? "yes" : "no",
           b.host.bluetooth);
    return true;
}

// A modem reply for the log: its CRs as \r
std::string visible_reply(std::string_view reply)
{
    std::string s;
    for (char c : reply) {
        if (c == '\r') s += "\\r";
        else if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) s += '?';
        else s += c;
    }
    return s;
}

// ---- the modem's calls (van_vm_host version 7) ----

// A modem event for the host, on the device models' event loop: to its
// call_handoff while the run forwards them (no number in the log)
void deliver_call_event(Runtime* rt, const van::devices::modem::Calls::Event& e)
{
    using Kind = van::devices::modem::Calls::Event::Kind;
    Process& p = proc();
    std::lock_guard lock(p.calls_mu);
    if (!p.calls_forwarding) return;
    if (e.kind == Kind::Dial) {
        p.handoffs_open[e.id] = e.emergency;
        rt->log("android: call hand-off %u: the guest dialled%s, to the host", e.id,
                e.emergency ? " an emergency number" : "");
        p.call_fn(p.call_opaque, VAN_VM_CALL_DIAL, e.id, e.number.c_str(), e.emergency ? 1 : 0);
    } else {
        const auto it = p.handoffs_open.find(e.id);
        if (it == p.handoffs_open.end()) return;  // the host ended it first
        const bool emergency = it->second;
        p.handoffs_open.erase(it);
        rt->log("android: call hand-off %u: the guest ended its side", e.id);
        p.call_fn(p.call_opaque, VAN_VM_CALL_GUEST_ENDED, e.id, nullptr, emergency ? 1 : 0);
    }
}

// A host push for the run's modem, posted to its event loop: false
// without a run's modem
bool post_to_modem(std::function<void(Runtime&, van::runtime::ModemEndpoint&)> fn)
{
    Process& p = proc();
    std::lock_guard lock(p.calls_state_mu);
    if (!p.modem || !p.calls_rt) return false;
    Runtime* rt = p.calls_rt;
    std::shared_ptr<van::runtime::ModemEndpoint> modem = p.modem;
    rt->loop().post([rt, modem, fn = std::move(fn)] { fn(*rt, *modem); });
    return true;
}

// The host ends of the stock HALs' console ports on the ports the board
// has (runtime/README.md, Android extension): the radio HAL's modem on
// "modem" (with sim the virtual SIM; with log.level debug each command and
// its reply in the log), the UWB HAL's controller on "uwb". A port the
// option file gives a sink keeps it (logged).
void add_port_models(Runtime& rt, bool sim)
{
    auto log = [&rt](const std::string& line) { rt.log("android: %s", line.c_str()); };
    van::runtime::ModemEndpoint::Trace trace;
    if (rt.config().log_debug) {
        trace = [&rt](std::string_view line, std::string_view reply) {
            rt.debug("android: modem: %.*s -> %s", static_cast<int>(line.size()), line.data(),
                     visible_reply(reply).c_str());
        };
    }
    van::devices::modem::AtModem::Options modem;
    modem.sim = sim;
    Process& p = proc();
    {
        // the calls: to the host where it takes them (its call_handoff),
        // every outgoing one there with its choice
        std::lock_guard calls(p.calls_mu);
        modem.call_host = p.calls_forwarding;
    }
    {
        std::lock_guard state(p.calls_state_mu);
        modem.outgoing_to_host = modem.call_host && p.outgoing_calls == VAN_VM_OUTGOING_HOST;
    }
    van::runtime::ModemEndpoint::CallHooks hooks;
    hooks.scheduler = &rt.loop();
    Runtime* r = &rt;
    hooks.events = [r](const van::devices::modem::Calls::Event& e) {
        r->loop().post([r, e] { deliver_call_event(r, e); });
    };
    auto modem_endpoint = std::make_shared<van::runtime::ModemEndpoint>(log, modem, std::move(trace), hooks);
    const std::pair<const char*, std::shared_ptr<van::runtime::PortEndpoint>> models[] = {
        {"modem", modem_endpoint},
        {"uwb", std::make_shared<van::runtime::UwbEndpoint>(log)},
    };
    std::string names;
    for (const auto& [name, endpoint] : models) {
        const auto* c1 = rt.board().console();
        const auto* c2 = rt.board().console2();
        if (!(c1 && c1->find_port(name)) && !(c2 && c2->find_port(name))) continue;
        std::string why;
        if (rt.add_port_endpoint(name, endpoint, &why)) {
            names += std::string(" ") + name;
            if (std::string_view(name) == "modem") {
                std::lock_guard state(p.calls_state_mu);
                p.modem = modem_endpoint;
                p.calls_rt = &rt;
                rt.log("android: modem: calls %s; %s",
                       !sim                     ? "none without a SIM"
                       : modem.outgoing_to_host ? "simulated, the outgoing ones to the host"
                                                : "simulated",
                       modem.call_host ? "emergency numbers to the host"
                                       : "no host takes calls (an emergency call fails at once)");
            }
            if (std::string_view(name) == "modem" && sim) {
                using AtModem = van::devices::modem::AtModem;
                const auto& cfg = rt.config();
                const std::string data = cfg.net && !cfg.net_backend.empty()
                                             ? "mobile data on eth0 through net.backend " + cfg.net_backend
                                             : std::string("no mobile data (virtio-net has no network: net.backend none)");
                rt.log("android: modem: virtual SIM on network %.*s (%.*s), %s",
                       static_cast<int>(AtModem::kOperatorNumeric.size()), AtModem::kOperatorNumeric.data(),
                       static_cast<int>(AtModem::kOperatorLong.size()), AtModem::kOperatorLong.data(), data.c_str());
            }
        } else {
            rt.log("android: %s", why.c_str());
        }
    }
    if (!names.empty()) rt.log("android: console port endpoints%s", names.c_str());
}

// How long the balanced off waits for the pipe lock: a guest call into the
// host's callbacks (which return at once) that holds it longer does not
// return (a vCPU stuck in it)
constexpr auto kOffWait = std::chrono::seconds(2);

// The run ends: pushes stop reaching it, and every enable still on is
// called off (the host's callbacks in the guest's order: streams, cameras,
// location, sensors), on the stopping thread. No callback reaches the host
// after it; when the pipe lock stays held for kOffWait, what is still on is
// not called off (false, logged).
bool balanced_off(Runtime& rt)
{
    Process& p = proc();
    p.pushes_open.store(false);
    audio::host_audio().detach();
    if (p.bridges.have && (p.bridges.host.audio & (1u << audio::kOut))) {
        const audio::OutStats o = audio::host_audio().out_stats();
        rt.log("android: host speaker: %llu frames read, %llu short, calls of %u frames at most; fill %.1f ms "
               "(mean, last stream; target %.1f ms), %.1f ms at most; %llu frames of silence skipped, %llu cut "
               "(resync); %llu frames dropped, %llu repeated (0.1 %%)",
               static_cast<unsigned long long>(o.frames), static_cast<unsigned long long>(o.short_frames),
               o.max_call_frames, o.fill_us / 1000.0, o.target_us / 1000.0, o.max_fill_us / 1000.0,
               static_cast<unsigned long long>(o.silence_skipped), static_cast<unsigned long long>(o.resync_frames),
               static_cast<unsigned long long>(o.dropped), static_cast<unsigned long long>(o.repeated));
    }
    // vibration: nothing more forwarded; a vibration not at its end stopped
    if (p.vib_mu.try_lock_for(kOffWait)) {
        if (p.vib_forwarding) {
            p.vib_forwarding = false;
            if (p.vibrator.off(now_ms())) {
                rt.log("android: host vibration off at the run's end");
                p.vib_fn(p.vib_opaque, 0, 0);
            }
            rt.log("android: host vibrate calls this run: %llu", static_cast<unsigned long long>(p.vib_calls));
        }
        p.vib_mu.unlock();
    } else {
        rt.log("android: the host's vibrate() did not return for %lld s: its vibration is not stopped",
               static_cast<long long>(kOffWait.count()));
    }
    // Bluetooth LE: no push reaches the run; the scan and every connection
    // asked for off
    van::runtime::android::bluetooth_off(rt);
    // the guest's fingerprint requests: nothing more forwarded; one still
    // open ended
    if (p.fp_mu.try_lock_for(kOffWait)) {
        if (p.fp_forwarding) {
            p.fp_forwarding = false;
            if (p.fp_reported != VAN_VM_FINGERPRINT_NONE) {
                p.fp_reported = VAN_VM_FINGERPRINT_NONE;
                rt.log("android: fingerprint request none at the run's end");
                p.fp_fn(p.fp_opaque, VAN_VM_FINGERPRINT_NONE);
            }
        }
        p.fp_mu.unlock();
    } else {
        rt.log("android: the host's fingerprint_request() did not return for %lld s: its request is not ended",
               static_cast<long long>(kOffWait.count()));
    }
    // the modem's calls: no push reaches the run's modem, nothing more
    // reaches the host; a hand-off still open is ended (the guest's side
    // goes with the run)
    {
        std::lock_guard lock(p.calls_state_mu);
        p.modem.reset();
        p.calls_rt = nullptr;
    }
    if (p.calls_mu.try_lock_for(kOffWait)) {
        if (p.calls_forwarding) {
            p.calls_forwarding = false;
            for (const auto& [id, emergency] : p.handoffs_open) {
                rt.log("android: call hand-off %u ended at the run's end", id);
                p.call_fn(p.call_opaque, VAN_VM_CALL_GUEST_ENDED, id, nullptr, emergency ? 1 : 0);
            }
            p.handoffs_open.clear();
        }
        p.calls_mu.unlock();
    } else {
        rt.log("android: the host's call_handoff() did not return for %lld s: its hand-offs are not ended",
               static_cast<long long>(kOffWait.count()));
    }
    // the guest's notifications: nothing more delivered
    if (p.notif_fwd_mu.try_lock_for(kOffWait)) {
        p.notif_forwarding = false;
        p.notif_fwd_mu.unlock();
    } else {
        rt.log("android: the host's notification() did not return for %lld s",
               static_cast<long long>(kOffWait.count()));
    }
    // a guest call that comes after this forwards nothing; one in progress
    // holds the pipe lock, so its enable is seen below
    if (!p.forwarding.exchange(false)) return true;
    gf::PipeCore& core = gf::PipeCore::global();
    if (!core.try_lock_for(kOffWait)) {
        rt.log("android: the pipe lock stayed held for %lld s (a guest call into the host did not return): the "
               "host's enables still on are not called off",
               static_cast<long long>(kOffWait.count()));
        return false;
    }
    Bridges& b = p.bridges;
    for (int i = 0; i < static_cast<int>(VAN_VM_MAX_CAMERAS); i++) {
        if (b.camera_users[i]) stop_camera(rt, i, " at the run's end");
    }
    if (b.location_on) {
        b.location_on = false;
        rt.log("android: host location off at the run's end");
        if (b.host.location_enable) b.host.location_enable(b.host.opaque, 0);
    }
    if (b.sensors_on) rt.log("android: host sensors 0x%llx off at the run's end",
                             static_cast<unsigned long long>(b.sensors_on));
    for (int s = 0; s < VAN_VM_SENSOR_COUNT; s++) {
        b.guest_period_ms[s] = 0;
        b.host_period_ms[s] = 0;
        if (!((b.sensors_on >> s) & 1)) continue;
        b.sensors_on &= ~(uint64_t{1} << s);
        if (b.host.sensor_enable) b.host.sensor_enable(b.host.opaque, s, 0, 0);
    }
    b.guest_sensors = 0;
    core.unlock();
    return true;
}

// The host's battery on this run's board (under battery_mu)
void apply_battery(Runtime& rt)
{
    Process& p = proc();
    if (!p.battery_set) return;
    if (auto* battery = rt.board().battery()) battery->update(vmh::battery_state(p.battery));
}

// ---- renderer host (opaque: the Process; the run in progress, if any) ----

void gfx_add_type(void* opaque, const char* name, void* service_opaque, const AndroidPipeFuncs* funcs)
{
    (void)opaque;
    // Registered once per process and never removed (PipeCore has no removal).
    auto* s = new WrappedService{funcs, service_opaque};
    android_pipe_add_type(name, s, &kWrappedFuncs);
}

void gfx_lock(void* opaque) { static_cast<gf::PipeCore*>(opaque)->lock(); }
void gfx_unlock(void* opaque) { static_cast<gf::PipeCore*>(opaque)->unlock(); }

// The run's board for a renderer callback, under rt_mu held shared
template <typename Fn, typename R>
R with_board(R none, Fn&& fn)
{
    Process& p = proc();
    std::shared_lock lock(p.rt_mu);
    return p.rt ? fn(p.rt->board()) : none;
}

uint64_t sync_create_timeline(void*)
{
    return with_board(uint64_t{0}, [](auto& b) { return b.sync() ? b.sync()->create_timeline() : uint64_t{0}; });
}
int sync_create_fence(void*, uint64_t timeline, uint32_t point)
{
    return with_board(-1, [&](auto& b) { return b.sync() ? b.sync()->create_fence(timeline, point) : -1; });
}
void sync_timeline_inc(void*, uint64_t timeline, uint32_t count)
{
    with_board(0, [&](auto& b) {
        if (b.sync()) b.sync()->timeline_inc(timeline, count);
        return 0;
    });
}
void sync_destroy_timeline(void*, uint64_t timeline)
{
    with_board(0, [&](auto& b) {
        if (b.sync()) b.sync()->destroy_timeline(timeline);
        return 0;
    });
}

// gfxstream's handler on a run's device, called with the host threads' mask
void register_trigger_wait(gf::GoldfishSync& sync, VanGfxTriggerWaitFn fn)
{
    if (!fn) {
        sync.register_trigger_wait(nullptr);
        return;
    }
    sync.register_trigger_wait([fn](uint64_t glsync, uint64_t thread, uint64_t timeline) {
        SignalsBlocked blocked;
        fn(glsync, thread, timeline);
    });
}

void sync_register_trigger_wait(void*, VanGfxTriggerWaitFn fn)
{
    Process& p = proc();
    std::shared_lock lock(p.rt_mu);
    p.trigger_wait.store(fn);
    if (p.rt && p.rt->board().sync()) register_trigger_wait(*p.rt->board().sync(), fn);
}

// goldfish_address_space memory for the renderer: allocator blocks, shared
// slots and its own memory are host memory the guest maps (the engine and
// the ptrace-mode stubs alike): the renderer reads and writes them in place,
// never more than the one allocation that holds [gpa, gpa + size).
void* dma_host_addr(void*, uint64_t gpa, uint64_t size)
{
    return with_board(static_cast<void*>(nullptr), [&](auto& b) {
        return b.address_space() ? b.address_space()->host_range(gpa, size) : nullptr;
    });
}

int map_user_memory(void*, uint64_t gpa, void* host, uint64_t size)
{
    return with_board(-1, [&](auto& b) {
        return b.address_space() && b.address_space()->map_user_memory(gpa, host, size) ? 0 : -1;
    });
}

void unmap_user_memory(void*, uint64_t gpa, uint64_t)
{
    with_board(0, [&](auto& b) {
        if (b.address_space()) b.address_space()->unmap_user_memory(gpa);
        return 0;
    });
}

void gfx_log(void*, int level, const char* message)
{
    const char* what = level <= VAN_GFX_LOG_ERROR     ? "error"
                       : level == VAN_GFX_LOG_WARNING ? "warning"
                       : level == VAN_GFX_LOG_INFO    ? "info"
                                                      : "debug";
    Process& p = proc();
    std::shared_lock lock(p.rt_mu);
    if (p.rt) p.rt->log("gfx: %s: %s", what, message);
    else std::fprintf(stderr, "van-rt: gfx: %s: %s\n", what, message);
}

void present_surface(void*, const VanGfxSurfaceFrame* frame)
{
    if (const auto* e = proc().embedder; e && e->surface) e->surface(e->opaque, frame);
}

void present(void*, const VanGfxFrame* frame)
{
    if (const auto* e = proc().embedder; e && e->frame) e->frame(e->opaque, frame);
}

template <typename Fn>
bool resolve(void* handle, const char* name, Fn& out, std::string* error)
{
    out = reinterpret_cast<Fn>(dlsym(handle, name));
    if (!out) {
        if (error) *error = std::string("android: ") + name + " is missing from the renderer";
        return false;
    }
    return true;
}

// androidboot.hardware.vulkan of the run's bootconfig (the instance's,
// made by prepare): the guest's Vulkan driver, "" for none
std::string guest_vulkan_driver(const Runtime& rt)
{
    const auto& boot = rt.config().androidboot;
    const auto it = boot.find("androidboot.hardware.vulkan");
    return it == boot.end() ? std::string() : it->second;
}

// The guest's Vulkan driver against the renderer's Vulkan (guest_vulkan.h):
// false with the reason when the driver would wait forever (the run does
// not start)
bool check_guest_vulkan(const Runtime& rt, const Process& p, bool fresh, std::string* error)
{
    const std::string driver = guest_vulkan_driver(rt);
    if (!van::runtime::android::guest_vulkan_waits(driver, p.renderer_vulkan)) return true;
    std::string why;
    if (!fresh)
        why = "this process's renderer started without Vulkan; a guest with Vulkan starts with the process";
    else if (p.vulkan_library.empty())
        why = "no Vulkan library for the renderer (ext.android.gfx_vulkan)";
    else
        why = "the renderer's Vulkan on " + p.vulkan_library + " did not start (the renderer's log says why)";
    if (error)
        *error = "android: the guest's Vulkan driver (androidboot.hardware.vulkan=" + driver +
                 ") needs the renderer's Vulkan: " + why + "; prepare the instance without Vulkan";
    return false;
}

// Whether this process's renderer can serve a run of the renderer library
// gfx with that display (renderer_serves()): what van_gfx_init() and
// van_gfx_set_display() would refuse is refused here
bool serves(const std::string& gfx, uint32_t width, uint32_t height, uint32_t dpi, std::string* why)
{
    const Process& p = proc();
    if (gfx.empty()) return true;
    if (!dpi) dpi = 320;  // as the renderer reads it
    if (!width || !height || width > VAN_GFX_MAX_DISPLAY || height > VAN_GFX_MAX_DISPLAY) {
        if (why)
            *why = "the renderer takes no display of " + std::to_string(width) + "x" + std::to_string(height) +
                   " (1 to " + std::to_string(VAN_GFX_MAX_DISPLAY) + " pixels each way)";
        return false;
    }
    if (p.gfx.down) {
        if (why) *why = "this process's renderer was torn down; it starts again with the process";
        return false;
    }
    if (!p.gfx.up) return true;
    if (p.gfx_path != gfx) {
        if (why) *why = "this process's renderer is another library (" + p.gfx_path + ")";
        return false;
    }
    if (p.width == width && p.height == height && p.dpi == dpi) return true;
    if (!p.gfx.set_display) {
        if (why)
            *why = "this process's renderer keeps its display of " + std::to_string(p.width) + "x" +
                   std::to_string(p.height) + " at " + std::to_string(p.dpi) +
                   " dpi; another display starts with the process";
        return false;
    }
    // the display changes between guests only (van_gfx_set_display())
    VanGfxInfo info{};
    info.struct_size = sizeof(info);
    if (p.gfx.get_info(&info) == 0) {
        const uint32_t open = info.opengles_pipes + info.process_pipes + info.refcount_pipes;
        if (open) {
            if (why)
                *why = "guest connections of an earlier run are still open to this process's renderer (" +
                       std::to_string(open) + ")";
            return false;
        }
    }
    return true;
}

// The renderer found its GPU context lost (the probe's thread; once): the
// run's log says so, the embedder ends the run (vm.cpp), and no run starts
// again in this process (gpu_lost())
void gfx_gpu_lost(void* opaque, const char* reason)
{
    auto* p = static_cast<Process*>(opaque);
    const std::string why = reason && *reason ? reason : "no reason given";
    {
        std::lock_guard lock(p->gpu_mu);
        if (p->gpu_lost) return;
        p->gpu_lost = true;
        p->gpu_lost_reason = why;
    }
    {
        std::shared_lock lock(p->rt_mu);
        if (p->rt) p->rt->log("android: the renderer's GPU context was lost (%s): the renderer cannot draw again "
                              "in this process", why.c_str());
    }
    if (p->embedder && p->embedder->gpu_lost) p->embedder->gpu_lost(p->embedder->opaque, why.c_str());
}

// On a host thread (start_host_thread()): the library's static
// constructors and every renderer thread inherit its mask.
bool start_renderer(State& s, std::string* error)
{
    Runtime& rt = *s.rt;
    Process& p = proc();
    Gfx& x = p.gfx;
#ifdef __linux__
    // Mesa's llvmpipe JIT resolves the math functions its shaders call
    // (powf, exp2f, ...) with dlsym(RTLD_DEFAULT): the C library's libm must
    // be in the process's global scope, which the kernel's link does not
    // put it in (the host bundle carries the libm.a functions it uses).
    if (!dlopen("libm.so.6", RTLD_NOW | RTLD_GLOBAL)) {
        if (error) *error = std::string("android: cannot load libm.so.6: ") + dlerror();
        return false;
    }
#endif
    x.handle = dlopen(s.gfx_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!x.handle) {
        if (error) *error = std::string("android: cannot load ") + s.gfx_path + ": " + dlerror();
        return false;
    }
    if (!resolve(x.handle, "van_gfx_init", x.init, error) ||
        !resolve(x.handle, "van_gfx_register_pipe_services", x.register_services, error) ||
        !resolve(x.handle, "van_gfx_get_info", x.get_info, error) ||
        !resolve(x.handle, "van_gfx_read_screen", x.read_screen, error) ||
        !resolve(x.handle, "van_gfx_teardown", x.teardown, error) ||
        !resolve(x.handle, "van_gfx_write_png", x.write_png, error)) {
        return false;
    }
    x.set_display = reinterpret_cast<VanGfxSetDisplayFn>(dlsym(x.handle, "van_gfx_set_display"));
    x.update_color_buffer =
        reinterpret_cast<VanGfxUpdateColorBufferFn>(dlsym(x.handle, "van_gfx_update_color_buffer"));
    x.set_gpu_paused = reinterpret_cast<VanGfxSetGpuPausedFn>(dlsym(x.handle, "van_gfx_set_gpu_paused"));
    x.get_gpu_state = reinterpret_cast<VanGfxGetGpuStateFn>(dlsym(x.handle, "van_gfx_get_gpu_state"));
    x.set_gpu_lost_callback =
        reinterpret_cast<VanGfxSetGpuLostCallbackFn>(dlsym(x.handle, "van_gfx_set_gpu_lost_callback"));
    const auto& cfg = rt.config();
    VanGfxConfig c{};
    c.struct_size = sizeof(c);
    c.abi_version = VAN_GFX_ABI_VERSION;
    c.display_width = s.width;
    c.display_height = s.height;
    c.display_dpi = s.dpi;
    c.refresh_hz = cfg.display.vsync ? cfg.display.vsync : 60;
    c.guest_api_level = static_cast<uint32_t>(cfg.api_level);
    c.feature_overrides = s.gfx_features.empty() ? nullptr : s.gfx_features.c_str();
    gf::PipeCore& core = gf::PipeCore::global();
    c.pipe.opaque = &core;
    c.pipe.add_type = gfx_add_type;
    c.pipe.host_close = android_pipe_host_close;
    c.pipe.host_signal_wake = android_pipe_host_signal_wake;
    c.pipe.lock = gfx_lock;
    c.pipe.unlock = gfx_unlock;
    if (rt.board().sync()) {
        c.sync.opaque = &p;
        c.sync.create_timeline = sync_create_timeline;
        c.sync.create_fence = sync_create_fence;
        c.sync.timeline_inc = sync_timeline_inc;
        c.sync.destroy_timeline = sync_destroy_timeline;
        c.sync.register_trigger_wait = sync_register_trigger_wait;
    }
    if (rt.board().address_space()) {
        c.dma_host_addr = dma_host_addr;
        c.dma_opaque = &p;
        c.shared_slots = 1;
        c.map_user_memory = map_user_memory;
        c.unmap_user_memory = unmap_user_memory;
        c.memory_opaque = &p;
    }
    if (p.embedder && p.embedder->surface) c.present_surface = present_surface;
    if (p.embedder && p.embedder->frame) c.present = present;
    c.log = gfx_log;
    c.log_opaque = &p;
    c.min_log_level = s.gfx_log;
    // Vulkan for a guest with a Vulkan driver (guest_vulkan.h)
    p.vulkan_library = van::runtime::android::renderer_vulkan_library(guest_vulkan_driver(rt),
                                                                      s.gfx_vulkan_set ? &s.gfx_vulkan : nullptr);
    c.vulkan_library = p.vulkan_library.empty() ? nullptr : p.vulkan_library.c_str();
    if (x.init(&c) != 0) {
        if (error) *error = "android: the renderer did not start (van_gfx_init)";
        return false;
    }
    if (x.register_services() != 0) {
        if (error) *error = "android: the renderer's pipe services did not register";
        return false;
    }
    VanGfxInfo info{};
    info.struct_size = sizeof(info);
    if (x.get_info(&info) == 0) {
        p.renderer_name = info.renderer;
        p.renderer_vulkan = info.vulkan != 0;
        rt.log("android: renderer %s (%s), GLES %d.%d, display %ux%u at %u dpi, read color buffer DMA %s, "
               "Vulkan %s",
               info.renderer, info.vendor, info.gles_major, info.gles_minor, c.display_width, c.display_height,
               c.display_dpi, info.read_color_buffer_dma ? "on" : "off",
               info.vulkan ? (info.vulkan_device[0] ? info.vulkan_device : "on") : "off");
    }
    p.gfx_path = s.gfx_path;
    p.width = s.width;
    p.height = s.height;
    p.dpi = s.dpi;
    // the GPU gate, where the renderer's state says it has one (Apple
    // hosts; the functions are there on every host): a pause the embedder
    // asked before the renderer existed closes it now, before the guest
    // runs (nothing is inside: at once)
    if (x.set_gpu_lost_callback) x.set_gpu_lost_callback(gfx_gpu_lost, &p);
    bool gate = false;
    if (x.set_gpu_paused && x.get_gpu_state) {
        VanGfxGpuState st{};
        st.struct_size = sizeof(st);
        gate = x.get_gpu_state(&st) == 0 && st.gate == 1;
    }
    {
        std::lock_guard lock(p.gpu_mu);
        if (gate && p.gpu_paused) {
            const int rc = x.set_gpu_paused(1, 1000);
            rt.log("android: the renderer starts with its GPU gate closed (%d)", rc);
        }
        p.gpu_renderer = true;
        p.gpu_ready = gate;
    }
    x.up = true;
    return true;
}

void screenshot_loop(State* s)
{
    Gfx& x = proc().gfx;
    std::vector<uint8_t> rgba;
    uint64_t last_sum = 0;
    bool have_last = false;
    std::unique_lock lock(s->mu);
    while (!s->stopping) {
        s->cv.wait_for(lock, std::chrono::seconds(s->screenshot_period_s), [s] { return s->stopping; });
        if (s->stopping) break;
        lock.unlock();
        uint32_t w = 0, h = 0;
        rgba.resize(static_cast<size_t>(s->width) * s->height * 4);
        if (x.read_screen(rgba.data(), rgba.size(), &w, &h) == 0) {
            uint64_t sum = 1469598103934665603ull;  // FNV-1a over the frame
            for (size_t i = 0; i < static_cast<size_t>(w) * h * 4; i += 61) sum = (sum ^ rgba[i]) * 1099511628211ull;
            if (!have_last || sum != last_sum) {
                const std::string tmp = s->screenshot + ".tmp";
                if (x.write_png(tmp.c_str(), rgba.data(), w, h, w * 4) == 0 &&
                    std::rename(tmp.c_str(), s->screenshot.c_str()) == 0) {
                    s->rt->log("android: screenshot %s (%ux%u)", s->screenshot.c_str(), w, h);
                }
                last_sum = sum;
                have_last = true;
            }
        }
        lock.lock();
    }
}

// ---- host video decoders ----

// The media sub-device's host for the run, when boot.json switches the
// guest's goldfish decoders on (android_init() checked the board has the
// device); before the guest runs
void start_host_codecs(Runtime& rt, VanGfxUpdateColorBufferFn update)
{
    const auto& plan = g->codecs_plan;
    if (!plan.wanted()) return;
    Runtime* r = &rt;
    g->codecs = std::make_unique<van::runtime::android::HostCodecs>(
        plan, [update] { return update; }, [r](const std::string& line) { r->log("%s", line.c_str()); });
    rt.board().address_space()->set_media_host(&g->codecs->service());
    std::string families = plan.h264 ? "H.264" : "";
    if (plan.hevc) families += families.empty() ? "HEVC" : ", HEVC";
    std::string hardware;
#ifdef __APPLE__
    namespace media = van::services::media;
    if (plan.decoder == "videotoolbox") {
        hardware = std::string(" (in hardware: H.264 ") + (media::videotoolbox_hardware(media::Codec::H264) ? "yes" : "no") +
                   ", HEVC " + (media::videotoolbox_hardware(media::Codec::Hevc) ? "yes" : "no") + ")";
    }
#endif
    rt.log("android: host video decoding of %s with %s%s, pictures to colour buffers %s", families.c_str(),
           g->codecs->service().factory().name(), hardware.c_str(),
           update ? "through the renderer" : "nowhere (no renderer with van_gfx_update_color_buffer)");
    if (plan.decoder == "none") {
        rt.log("android: warning: this host has no video decoder: the guest's c2.goldfish decoders give black "
               "pictures");
    }
    // the decoders' host sessions go while the guest is paused (an iOS
    // application in the background loses them anyway)
    van::runtime::android::HostCodecs* codecs = g->codecs.get();
    rt.add_pause_handler([codecs, r](bool paused) {
        if (!paused) return;
        codecs->suspend();
        r->log("android: host video decoding: the decoders' sessions released for the pause");
    });
}

// Before the renderer goes: the device calls the service no more (at most
// 2 s for the requests in progress), every decoder goes, the uploads end;
// a request still running keeps the service (finish_host_codecs())
void stop_host_codecs(Runtime& rt)
{
    if (!g->codecs) return;
    auto* as = rt.board().address_space();
    const bool detached = !as || as->set_media_host(nullptr);
    Runtime* r = &rt;
    van::runtime::android::finish_host_codecs(std::move(g->codecs), detached,
                                              [r](const std::string& line) { r->log("%s", line.c_str()); });
}

// ---- extension ----

bool android_init(Runtime& rt, std::string* error)
{
    Process& p = proc();
    {
        // no change reaches the last run's worker, which goes with its state
        std::lock_guard lock(p.kbd_mu);
        p.kbd_worker = nullptr;
    }
    {
        std::lock_guard lock(p.notif_mu);
        p.notif_worker = nullptr;
    }
    // the last run's: stopped, its board gone
    delete g;
    g = new State;
    g->rt = &rt;
    if (const auto* v = option(rt, "gfx"); v && *v != "none") g->gfx_path = *v;
    if (const auto* v = option(rt, "gfx_features")) g->gfx_features = *v;
    if (const auto* v = option(rt, "gfx_vulkan")) {
        if (v->empty()) {
            if (error) *error = "android: gfx_vulkan is a library or none";
            return false;
        }
        g->gfx_vulkan = *v;
        g->gfx_vulkan_set = true;
    }
    if (const auto* v = option(rt, "gfx_log")) {
        if (*v == "error") g->gfx_log = VAN_GFX_LOG_ERROR;
        else if (*v == "warning") g->gfx_log = VAN_GFX_LOG_WARNING;
        else if (*v == "info") g->gfx_log = VAN_GFX_LOG_INFO;
        else if (*v == "debug") g->gfx_log = VAN_GFX_LOG_DEBUG;
        else {
            if (error) *error = "android: gfx_log is error, warning, info or debug";
            return false;
        }
    }
    if (const auto* v = option(rt, "sim")) {
        if (*v != "on" && *v != "off") {
            if (error) *error = "android: sim is on or off";
            return false;
        }
        g->sim = *v == "on";
    }
    if (const auto* v = option(rt, "webview_webgpu")) {
        if (*v != "on" && *v != "off") {
            if (error) *error = "android: webview_webgpu is on or off";
            return false;
        }
        g->webview_webgpu = *v == "off" ? van::runtime::android::WebViewWebGpu::Off
                                        : van::runtime::android::WebViewWebGpu::On;
    }
    if (const auto* v = option(rt, "screenshot")) g->screenshot = *v;
    if (const auto* v = option(rt, "screenshot_period")) {
        if (!parse_unsigned(*v, 1, 86400, g->screenshot_period_s)) {
            if (error) *error = "android: screenshot_period is 1..86400 seconds";
            return false;
        }
    }
    const auto& cfg = rt.config();
    if (!van::runtime::android::plan_host_codecs(cfg.androidboot, option(rt, "host_codecs"), g->codecs_plan,
                                                 error)) {
        return false;
    }
    if (g->codecs_plan.wanted() && !rt.board().address_space()) {
        if (error) *error = "android: androidboot.qemu.hwcodec.* asks for host video decoding without a "
                            "goldfish_address_space";
        return false;
    }
    if (cfg.display.width && cfg.display.height) {
        g->width = cfg.display.width;
        g->height = cfg.display.height;
    }
    if (cfg.display.density) g->dpi = cfg.display.density;
    svc::Config sc;
    if (const auto* v = option(rt, "sensors_min_period")) {
        unsigned ms = 0;
        if (!parse_unsigned(*v, 1, 10000, ms)) {
            if (error) *error = "android: sensors_min_period is 1..10000 ms";
            return false;
        }
        sc.sensors_min_period_ms = ms;
    }
    // The stock host's list, then the instance's qemud properties (boot.json).
    sc.boot_properties = svc::default_boot_properties();
    for (const auto& [name, value] : cfg.qemud_props) {
        bool replaced = false;
        for (auto& bp : sc.boot_properties) {
            if (bp.name == name) {
                bp.value = value;
                replaced = true;
            }
        }
        if (!replaced) sc.boot_properties.push_back({name, value});
    }
    sc.use_default_boot_properties = false;
    if (cfg.display.density) {
        for (auto& bp : sc.boot_properties) {
            if (bp.name == "qemu.sf.lcd_density") bp.value = std::to_string(cfg.display.density);
        }
    }
    if (auto it = cfg.androidboot.find("androidboot.timezone"); it != cfg.androidboot.end()) {
        sc.timezone = it->second;
    }
    if (auto it = cfg.androidboot.find("androidboot.qemu.camera_protocol_ver"); it != cfg.androidboot.end()) {
        sc.camera_protocol = std::atoi(it->second.c_str());
    }
    if (cfg.display.width && cfg.display.height) {
        sc.primary_display.width = cfg.display.width;
        sc.primary_display.height = cfg.display.height;
        sc.primary_display.dpi = cfg.display.density ? cfg.display.density : sc.primary_display.dpi;
    }
    // the host's peripherals of this run (the embedder's, taken now)
    if (!take_host(rt, error)) return false;
    {
        // the guest's vibrations to the host: the keyboard's rumbles, on
        // the device models' event loop
        std::lock_guard lock(p.vib_mu);
        p.vib_fn = p.bridges.have ? p.bridges.host.vibrate : nullptr;
        p.vib_opaque = p.bridges.host.opaque;
        p.vib_forwarding = p.vib_fn != nullptr;
        p.vibrator = vmh::Vibrator{};
        p.vib_calls = 0;
    }
    if (auto* kbd = rt.board().keyboard()) {
        Runtime* r = &rt;
        if (p.vib_fn) {
            kbd->set_rumble_handler([r](const van::devices::virtio::InputRumble& rumble) {
                const uint64_t at = now_ms();
                r->loop().post([r, rumble, at] { deliver_rumble(r, rumble, at); });
            });
        } else {
            kbd->set_rumble_handler(nullptr);
        }
    }
    plan_guest_settings(rt);
    {
        // the guest's fingerprint requests to the host, from the boot's
        // completion on
        std::lock_guard lock(p.fp_mu);
        p.fp_fn = p.bridges.have ? p.bridges.host.fingerprint_request : nullptr;
        p.fp_opaque = p.bridges.host.opaque;
        p.fp_forwarding = p.fp_fn != nullptr;
        p.fp_reported = VAN_VM_FINGERPRINT_NONE;
    }
    {
        // the calls handed to the host (the modem's, add_port_models())
        std::lock_guard lock(p.calls_mu);
        p.call_fn = p.bridges.have ? p.bridges.host.call_handoff : nullptr;
        p.call_opaque = p.bridges.host.opaque;
        p.calls_forwarding = p.call_fn != nullptr;
        p.handoffs_open.clear();
    }
    plan_guest_cutout(rt);
    plan_userdata_grow(rt);
    make_keyboard(rt);
    make_notifications(rt);
    g->services_host = services_host(rt);
    {
        std::unique_lock lock(p.services_mu);
        // the last run's services first (their names stubbed), then this run's
        p.services.reset();
        p.services = std::make_unique<svc::Services>(gf::PipeCore::global(), &g->services_host, sc, &rt.loop());
        if (!p.services->install(svc::kTransportVsock | svc::kTransportGoldfishPipe)) {
            if (error) *error = "android: the pipe services did not install";
            return false;
        }
        {
            std::lock_guard clip(p.clip_mu);
            if (p.host_clip_set) p.services->clipboard_from_host(p.host_clip);
        }
        std::string names;
        for (const auto& n : p.services->installed()) names += (names.empty() ? "" : " ") + n;
        rt.log("android: pipe services %s", names.c_str());
    }
    {
        gf::PipeLockGuard guard(gf::PipeCore::global());
        p.forwarding.store(p.bridges.have);
    }
    p.pushes_open.store(true);
    add_port_models(rt, g->sim);
    // the Bluetooth controller on the console port "bluetooth", with the
    // host's LE central where the host has one
    van::runtime::android::add_bluetooth(rt, p.bridges.have ? &p.bridges.host : nullptr);
    if (!g->gfx_path.empty() && !p.gfx.up) {
        // The renderer's environment, before any thread reads it (gfx/README.md).
        setenv("ANDROID_EMU_HEADLESS", "1", 0);
        setenv("EGL_PLATFORM", "surfaceless", 0);
    }
    publish_keyboard();
    publish_notifications();
    return true;
}

bool android_start(Runtime& rt, std::string* error)
{
    Process& p = proc();
    {
        // the ring's silence waits for a paused guest
        State* s = g;
        rt.add_pause_handler([s](bool paused) { ring_paused(s, paused); });
    }
    {
        std::unique_lock lock(p.rt_mu);
        p.rt = &rt;
    }
    // the guest's files through its adbd (guest_files.h), until the stop
    van::runtime::android::files::run_started(rt.board().vsock(), rt.config().adb_port, &rt);
    {
        // the host's battery, after boot.json's
        std::lock_guard lock(p.battery_mu);
        if (p.battery_set) {
            apply_battery(rt);
            rt.log("android: host battery %d%%%s%s", p.battery.percent, p.battery.charging ? ", charging" : "",
                   p.battery.ac ? ", external power" : "");
        }
    }
    if (p.bridges.have) audio::host_audio().attach(p.bridges.host.audio, audio_stream, &p);
    if (g->gfx_path.empty()) {
        rt.log("android: no renderer (ext.android.gfx); the guest's graphics pipes are refused");
        start_host_codecs(rt, nullptr);
        start_guest_cutout(rt);
        return true;
    }
    if (std::string why; !serves(g->gfx_path, g->width, g->height, g->dpi, &why)) {
        if (error) *error = "android: " + why;
        return false;
    }
    // an earlier run's renderer has Vulkan for this run's guest, or the run
    // does not start (before anything changes)
    if (p.gfx.up && !check_guest_vulkan(rt, p, false, error)) return false;
    if (p.gfx.up) {
        // an earlier run's renderer serves this run's board, with this
        // run's display (none of the last run's guest connections is open:
        // its board is gone)
        if (p.width != g->width || p.height != g->height || p.dpi != g->dpi) {
            int rc = -1;
            van::runtime::start_host_thread([&] { rc = p.gfx.set_display(g->width, g->height, g->dpi); }).join();
            if (rc != 0) {
                if (error)
                    *error = "android: the renderer did not take the display " + std::to_string(g->width) + "x" +
                             std::to_string(g->height) + " (van_gfx_set_display)";
                return false;
            }
            rt.log("android: renderer %s of an earlier run, display %ux%u at %u dpi (was %ux%u at %u dpi)",
                   p.renderer_name.c_str(), g->width, g->height, g->dpi, p.width, p.height, p.dpi);
            p.width = g->width;
            p.height = g->height;
            p.dpi = g->dpi;
        } else {
            rt.log("android: renderer %s of an earlier run, display %ux%u", p.renderer_name.c_str(), p.width,
                   p.height);
        }
        {
            std::shared_lock lock(p.rt_mu);
            if (const VanGfxTriggerWaitFn fn = p.trigger_wait.load(); fn && rt.board().sync())
                register_trigger_wait(*rt.board().sync(), fn);
        }
        // its GPU context was lost before this run (between two runs the
        // embedder could not stop one): told again now, while this run
        // can be stopped
        bool was_lost = false;
        std::string lost;
        {
            std::lock_guard lock(p.gpu_mu);
            was_lost = p.gpu_lost;
            lost = p.gpu_lost_reason;
        }
        if (was_lost) {
            rt.log("android: the renderer's GPU context was lost before this run (%s): the embedder is told again",
                   lost.c_str());
            if (p.embedder && p.embedder->gpu_lost) p.embedder->gpu_lost(p.embedder->opaque, lost.c_str());
        }
    }
    if (!p.gfx.up) {
        bool ok = false;
        std::string why;
        van::runtime::start_host_thread([&] { ok = start_renderer(*g, &why); }).join();
        if (!ok) {
            if (error) *error = why;
            return false;
        }
        // its Vulkan, as the guest's driver needs it (it stays for the
        // process either way)
        if (!check_guest_vulkan(rt, p, true, error)) return false;
    }
    start_host_codecs(rt, p.gfx.up ? p.gfx.update_color_buffer : nullptr);
    if (!g->screenshot.empty()) g->screenshot_thread = van::runtime::start_host_thread([] { screenshot_loop(g); });
    start_guest_cutout(rt);
    return true;
}

void android_stop(Runtime& rt)
{
    if (!g) return;
    Process& p = proc();
    // first, while the board may still serve guest pipes: the host's
    // enables still on are called off, and nothing more reaches the host
    balanced_off(rt);
    stop_host_codecs(rt);
    {
        std::lock_guard lock(g->mu);
        g->stopping = true;
        g->settings_cancel.store(true);
        g->requests_cancel.store(true);
        g->ring_cancel.store(true);
    }
    g->cv.notify_all();
    {
        std::lock_guard lock(g->ring.mu);
        g->ring.holds.stopping();
        g->ring.abort.store(true);
    }
    g->ring.cv.notify_all();
    // the file operations end while the board's vsock is still there
    van::runtime::android::files::run_stopping();
    if (g->screenshot_thread.joinable()) g->screenshot_thread.join();
    // the guest settings', the requests', the ring's two and the cutout's threads wait for
    // the guest in slices that see the cancel (guest_adb.h), and the board,
    // whose vsock they use, is still there
    if (g->settings_thread.joinable()) g->settings_thread.join();
    if (g->requests_thread.joinable()) g->requests_thread.join();
    if (g->ring_thread.joinable()) g->ring_thread.join();
    if (g->ring_silence_thread.joinable()) g->ring_silence_thread.join();
    if (g->cutout_thread.joinable()) g->cutout_thread.join();
    if (g->grow_thread.joinable()) g->grow_thread.join();
    {
        // no change reaches the keyboard's worker; its command in progress
        // is cancelled (it sees the cancel within 50 ms) while the board,
        // whose vsock it uses, is still there
        std::lock_guard lock(p.kbd_mu);
        if (p.kbd_worker == g->keyboard.get()) p.kbd_worker = nullptr;
    }
    if (g->keyboard) g->keyboard->stop();
    {
        // the notifications' worker the same way
        std::lock_guard lock(p.notif_mu);
        if (p.notif_worker == g->notifications.get()) p.notif_worker = nullptr;
    }
    if (g->notifications) g->notifications->stop();
    {
        // the renderer's callbacks reach no run from here on
        std::unique_lock lock(p.rt_mu);
        if (p.rt == &rt && rt.board().sync()) rt.board().sync()->register_trigger_wait(nullptr);
        p.rt = nullptr;
    }
    if (p.gfx.up && !(p.embedder && p.embedder->keep_renderer)) {
        // On a host thread: the renderer may start threads to stop itself
        // (gfx/README.md), which inherit its mask.
        int rc = 0;
        van::runtime::start_host_thread([&] { rc = p.gfx.teardown(5000); }).join();
        if (rc != 0) rt.log("android: the renderer did not stop within 5 s");
        p.gfx.up = false;
        p.gfx.down = true;
    }
    // The services stay until the next init: the board, destroyed after
    // the extensions stop, may still hold guest pipes on them
    // (services/README.md).
}

const van::runtime::Extension kAndroid = {"android", android_init, android_start, android_stop};
const van::runtime::Extension* const kList[] = {&kAndroid, nullptr};

}  // namespace

extern "C" const van::runtime::Extension* const* van_runtime_extensions(void) { return kList; }

namespace van::runtime::android {

void set_embedder(const Embedder* embedder) { proc().embedder = embedder; }

void clipboard_to_guest(std::string_view utf8)
{
    Process& p = proc();
    // one at a time: the text the next run gets is the one the guest got
    // last (clip_mu stays short: init takes it under services_mu)
    std::lock_guard order(p.clip_order_mu);
    {
        std::lock_guard lock(p.clip_mu);
        p.host_clip.assign(utf8);
        p.host_clip_set = true;
    }
    std::shared_lock lock(p.services_mu);
    if (p.services) p.services->clipboard_from_host(utf8);
}

bool clipboard_delivered()
{
    Process& p = proc();
    std::shared_lock lock(p.services_mu);
    return p.services && p.services->clipboard_delivered();
}

bool sensor_event(int32_t sensor, const float* values, uint32_t count)
{
    if (!vmh::valid_sensor_event(sensor, values, count)) return false;
    Process& p = proc();
    if (!p.pushes_open.load()) return false;
    std::shared_lock lock(p.services_mu);
    if (!p.services) return false;
    p.services->sensor_event(sensor, values, static_cast<int>(count));
    return true;
}

bool location_update(const van_vm_location& fix)
{
    if (!vmh::valid_location(fix)) return false;
    Process& p = proc();
    if (!p.pushes_open.load()) return false;
    const VanLocation l{fix.latitude_deg, fix.longitude_deg, fix.altitude_m,
                        fix.speed_mps,    fix.bearing_deg,   fix.horizontal_accuracy_m};
    std::shared_lock lock(p.services_mu);
    if (!p.services) return false;
    p.services->location_update(l);
    return true;
}

bool camera_frame(uint32_t index, const uint8_t* nv21, size_t len, uint32_t width, uint32_t height,
                  int64_t timestamp_ns)
{
    Process& p = proc();
    return index < VAN_VM_MAX_CAMERAS && p.pushes_open.load() &&
           p.frames[index].push(nv21, len, width, height, timestamp_ns);
}

CameraCounts camera_counts(uint32_t index)
{
    if (index >= VAN_VM_MAX_CAMERAS) return {};
    const vmh::LatestFrame::Counts n = proc().frames[index].counts();
    return CameraCounts{n.pushed, n.dropped, n.read, n.fresh};
}

bool fingerprint_touch(int32_t finger_id)
{
    Process& p = proc();
    if (finger_id < 0 || !p.pushes_open.load()) return false;
    std::shared_lock lock(p.services_mu);
    if (!p.services) return false;
    p.services->fingerprint_touch(finger_id);
    return true;
}

void battery_set(const van_vm_battery& battery)
{
    Process& p = proc();
    std::lock_guard lock(p.battery_mu);
    p.battery = battery;
    p.battery_set = true;
    std::shared_lock run(p.rt_mu);
    if (p.rt) apply_battery(*p.rt);
}

bool stop_host_peripherals()
{
    Process& p = proc();
    {
        // no change reaches the run's keyboard worker, and its decision
        // ends (a command in progress cancelled); a run that stopped
        // unpublished and stopped its own
        std::lock_guard lock(p.kbd_mu);
        if (p.kbd_worker) p.kbd_worker->cancel();
        p.kbd_worker = nullptr;
    }
    {
        std::lock_guard lock(p.notif_mu);
        if (p.notif_worker) p.notif_worker->cancel();
        p.notif_worker = nullptr;
    }
    Runtime* rt = nullptr;
    {
        std::shared_lock lock(p.rt_mu);
        rt = p.rt;
    }
    // a run that stopped cleared it after its own balanced off; one that
    // could not stop keeps its runtime for the life of the process
    return !rt || balanced_off(*rt);
}

int read_screen(uint8_t* rgba, size_t size, uint32_t* width, uint32_t* height)
{
    Gfx& x = proc().gfx;
    return x.up && x.read_screen ? x.read_screen(rgba, size, width, height) : -1;
}

std::string renderer_name() { return proc().renderer_name; }

int gpu_pause(uint32_t timeout_ms, std::string* why)
{
    Process& p = proc();
    std::lock_guard calls(p.gpu_calls);
    {
        std::lock_guard lock(p.gpu_mu);
        p.gpu_paused = true;
        // before the renderer: it starts closed (start_renderer())
        if (!p.gpu_ready) {
            if (p.gpu_renderer) {
                if (why) *why = "the renderer has no GPU gate (a host other than Apple's, or an older renderer)";
                return VAN_VM_GPU_E_NONE;
            }
            return 0;
        }
        if (p.gpu_lost) return 0;  // nothing to hold any more
    }
    const int rc = p.gfx.set_gpu_paused(1, timeout_ms);
    if (rc == VAN_GFX_GPU_E_BUSY) {
        if (why) *why = "the renderer's GPU work did not finish within " + std::to_string(timeout_ms) + " ms";
        return VAN_VM_GPU_E_BUSY;
    }
    if (rc != 0) {
        if (why) *why = "the renderer is down";
        return VAN_VM_GPU_E_NONE;
    }
    return 0;
}

int gpu_resume()
{
    Process& p = proc();
    std::lock_guard calls(p.gpu_calls);
    {
        std::lock_guard lock(p.gpu_mu);
        p.gpu_paused = false;
        if (!p.gpu_ready) return 0;
    }
    (void)p.gfx.set_gpu_paused(0, 0);
    return 0;
}

GpuInfo gpu_info()
{
    Process& p = proc();
    GpuInfo out;
    VanGfxGetGpuStateFn get = nullptr;
    {
        std::lock_guard lock(p.gpu_mu);
        // in force: closed, or held for the renderer to come (one without
        // the gate holds nothing)
        out.paused = p.gpu_paused && (p.gpu_ready || !p.gpu_renderer);
        out.lost = p.gpu_lost;
        out.reason = p.gpu_lost_reason;
        if (p.gpu_ready) get = p.gfx.get_gpu_state;
    }
    VanGfxGpuState st{};
    st.struct_size = sizeof(st);
    if (get && get(&st) == 0) {
        out.pauses = st.closes;
        out.close_ms = st.last_close_ms;
        out.refused = st.refused;
        out.probe = st.probe == 1;
    }
    return out;
}

bool gpu_lost(std::string* reason)
{
    Process& p = proc();
    std::lock_guard lock(p.gpu_mu);
    if (p.gpu_lost && reason) *reason = p.gpu_lost_reason;
    return p.gpu_lost;
}

bool renderer_serves(const std::string& gfx, uint32_t width, uint32_t height, uint32_t dpi, std::string* why)
{
    return serves(gfx, width, height, dpi, why);
}

bool renderer_serves_vulkan(const std::string& driver, std::string* why)
{
    const Process& p = proc();
    if (!p.gfx.up || !van::runtime::android::guest_vulkan_waits(driver, p.renderer_vulkan)) return true;
    if (why)
        *why = "the guest's Vulkan driver (androidboot.hardware.vulkan=" + driver +
               ") needs the renderer's Vulkan: this process's renderer started without Vulkan; a guest with "
               "Vulkan starts with the process";
    return false;
}

bool set_keyboard(uint32_t keyboard)
{
    const std::optional<Keyboard> k = keyboard_from(keyboard);
    if (!k) return false;
    Process& p = proc();
    std::lock_guard lock(p.kbd_mu);
    p.keyboard = keyboard;
    if (p.kbd_worker) p.kbd_worker->set(*k);
    return true;
}

uint32_t keyboard()
{
    Process& p = proc();
    std::lock_guard lock(p.kbd_mu);
    return p.keyboard;
}

bool set_outgoing_calls(uint32_t outgoing)
{
    if (outgoing > VAN_VM_OUTGOING_HOST) return false;
    Process& p = proc();
    {
        std::lock_guard lock(p.calls_state_mu);
        if (p.outgoing_calls == outgoing) return true;
        p.outgoing_calls = outgoing;
    }
    post_to_modem([outgoing](Runtime& rt, van::runtime::ModemEndpoint& modem) {
        Process& q = proc();
        bool host = false;
        {
            std::lock_guard lock(q.calls_mu);
            host = q.calls_forwarding && outgoing == VAN_VM_OUTGOING_HOST;
        }
        modem.set_outgoing_to_host(host);
        rt.log("android: modem: outgoing calls %s from now on", host ? "to the host" : "simulated");
    });
    return true;
}

uint32_t outgoing_calls()
{
    Process& p = proc();
    std::lock_guard lock(p.calls_state_mu);
    return p.outgoing_calls;
}

bool modem_incoming_call(std::string_view number)
{
    std::string_view digits = number;
    if (!digits.empty() && digits[0] == '+') {
        digits.remove_prefix(1);
        if (digits.empty()) return false;
    }
    if (digits.size() > 20) return false;
    for (char c : digits)
        if (c < '0' || c > '9') return false;
    Process& p = proc();
    {
        // refused now where the modem would drop it (its state at this
        // call; a change before the modem takes it still drops it, logged)
        std::lock_guard lock(p.calls_state_mu);
        if (!p.modem || !p.modem->registered()) return false;
        if (!p.modem->can_take_incoming_call()) {
            if (p.calls_rt) p.calls_rt->log("android: modem: the host's incoming call refused (a call rings or is "
                                            "being set up, or 7 calls)");
            return false;
        }
    }
    return post_to_modem([n = std::string(number)](Runtime& rt, van::runtime::ModemEndpoint& modem) {
        const bool ok = modem.incoming_call(n);
        rt.log("android: modem: the host's incoming call %s", ok ? "rings" : "dropped (a call rings or is being set "
                                                                          "up, 7 calls, or no network)");
    });
}

bool modem_handoff_state(uint32_t id, int32_t state)
{
    using HostState = van::devices::modem::Calls::HostState;
    if (state < VAN_VM_HANDOFF_DIALING || state > VAN_VM_HANDOFF_ENDED) return false;
    return post_to_modem([id, state](Runtime& rt, van::runtime::ModemEndpoint& modem) {
        static const char* const kNames[] = {"dialling", "active", "ended"};
        if (state == VAN_VM_HANDOFF_ENDED) {
            // ended by the host: no end of the guest's to report at the run's end
            Process& q = proc();
            std::lock_guard lock(q.calls_mu);
            q.handoffs_open.erase(id);
        }
        const int rc = modem.handoff_state(id, static_cast<HostState>(state));
        if (rc < 0) {
            rt.log("android: call hand-off %u: the host's %s ignored (the guest has no such call)", id,
                   kNames[static_cast<size_t>(state)]);
        } else {
            rt.log("android: call hand-off %u: the host's call %s", id, kNames[static_cast<size_t>(state)]);
        }
    });
}

bool modem_remote_hangup()
{
    return post_to_modem([](Runtime& rt, van::runtime::ModemEndpoint& modem) {
        const bool ended = modem.remote_hangup();
        rt.log("android: modem: the other side hung up%s", ended ? "" : " (no simulated call)");
    });
}

bool set_notifications(uint32_t notifications)
{
    const auto mode = notification_mode_from(notifications);
    if (!mode) return false;
    Process& p = proc();
    std::lock_guard lock(p.notif_mu);
    p.notifications = notifications;
    if (p.notif_worker) p.notif_worker->set(*mode);
    return true;
}

uint32_t notifications()
{
    Process& p = proc();
    std::lock_guard lock(p.notif_mu);
    return p.notifications;
}

bool notification_open(std::string_view key)
{
    Process& p = proc();
    std::lock_guard lock(p.notif_mu);
    return p.notif_worker && p.notif_worker->open(std::string(key));
}

}  // namespace van::runtime::android
