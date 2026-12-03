// SPDX-License-Identifier: GPL-2.0-or-later
//
// What an embedder of the Android extension (the in-process guest of
// van/vm.h) gets from it beyond the option file: the frames, the guest's
// clipboard and its boot, the host side of the clipboard and the screen,
// and the host's peripherals (van_vm_host: sensors, location, cameras,
// audio, battery, fingerprint and its requests, Bluetooth LE, the modem's
// calls). The extension keeps the renderer for the
// life of the process (gfx/: one renderer per process), across guest
// reboots and boots in the same process, each run's display given to it
// before the run's guest runs; the rest is per run (runtime/README.md,
// Android extension and Host bridges).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "van/gfx/van_gfx.h"
#include "van/vm.h"

namespace van::runtime::android {

struct Embedder {
    void* opaque = nullptr;
    // Apple hosts: the surface of the last post (VanGfxConfig.present_surface)
    void (*surface)(void* opaque, const VanGfxSurfaceFrame* frame) = nullptr;
    // other hosts: the last post read back (VanGfxConfig.present)
    void (*frame)(void* opaque, const VanGfxFrame* frame) = nullptr;
    // the guest copied text (UTF-8); on the pipe services' thread with the
    // pipe lock held: never call back into the extension from it
    void (*clipboard)(void* opaque, const char* utf8, size_t len) = nullptr;
    // QemuMiscPipe reported the guest's boot completed
    void (*boot_completed)(void* opaque) = nullptr;
    // The host's peripherals (van/vm.h; checked as van_vm_set_host() checks
    // them: vm_host.h, copy_host()), copied at each run's init; null: none.
    // Their callbacks follow vm.h's rules: on the pipe services' thread with
    // the pipe lock held (the pushes below are allowed from them), vibrate
    // on the device models' event loop, fingerprint_request on the thread
    // that reads the guest's requests, the bluetooth_* callbacks on the
    // device models' event loop (bluetooth.h), each one still on called off when
    // the run stops, before its stop returns (unless the pipe lock stays
    // held 2 s: stop_host_peripherals()). With vibrate, the extension sets
    // the guest's vibrate_input_devices where its data never had it and
    // installs the keyboard haptics overlay; with the Wi-Fi's uplink
    // (network) or the virtual SIM's mobile data (cellular), it sets
    // captive_portal_mode 0, and with the Wi-Fi's uplink it joins the
    // Wi-Fi again where that had disabled it (runtime/README.md, Guest
    // settings). Its
    // keyboard is not read here: the embedder gives it to set_keyboard()
    // at its start.
    const van_vm_host* host = nullptr;
    // The renderer stays for the next run in this process (the in-process
    // guest, which runs the kernel again in it); false: it is torn down at
    // each stop, as without an embedder (a process that ends after its run)
    bool keep_renderer = true;
    // The renderer found its GPU context lost (gfx/README.md, The GPU
    // gate): on the renderer's probe thread, once per process, after the
    // run's log said so, and again at the start of each later run of the
    // renderer (on the run's thread, once the run can be stopped: a loss
    // between two runs); it must not block (it may ask the run to stop).
    // No run of this process can draw again (gpu_lost()).
    void (*gpu_lost)(void* opaque, const char* reason) = nullptr;
};

// Before the first run of the process (the renderer is created then, with
// the frame callbacks it needs); null: none. The pointer is kept.
void set_embedder(const Embedder* embedder);

// The host clipboard changed: to the guest's clipboard service, and to
// every later run's (any thread but the embedder's callbacks)
void clipboard_to_guest(std::string_view utf8);
// The guest's clipboard monitor is connected and has read every host text
// sent to it (it sets the guest's clip right after); false without a run
bool clipboard_delivered();
// van_gfx_read_screen() of the process's renderer; -1 without one
int read_screen(uint8_t* rgba, size_t size, uint32_t* width, uint32_t* height);
// The renderer's strings ("" without one)
std::string renderer_name();

// The renderer's GPU gate (van/vm.h, van_vm_gpu_pause(); gfx/README.md, The
// GPU gate), one call at a time, any thread but the embedder's callbacks.
// gpu_pause() closes it and waits at most timeout_ms for the renderer's GPU
// work to finish: 0, VAN_VM_GPU_E_BUSY (closed, the bound passed first) or
// VAN_VM_GPU_E_NONE (a renderer without the gate), with the reason; before
// the renderer exists it is held, and the renderer starts with it closed
// (0). gpu_resume() opens it (0). They hold for every later run until the
// next call.
int gpu_pause(uint32_t timeout_ms, std::string* why);
int gpu_resume();
struct GpuInfo {
    bool paused = false;  // gpu_pause() is in force (closed, or held for the renderer; none without the gate)
    bool lost = false;    // the GPU context was lost (for the process)
    std::string reason;
    uint64_t pauses = 0;     // closes of the renderer's gate
    uint32_t close_ms = 0;   // the last close's wait
    bool probe = false;      // the renderer's GPU probe has its context
    uint64_t refused = 0;    // readbacks and host decoders' pictures refused while closed
};
GpuInfo gpu_info();
// The renderer's GPU context was lost: no run of this process can draw
bool gpu_lost(std::string* reason);
// Whether a run of the renderer library gfx (its path as the option file
// gives it; empty: no renderer) with that display (dpi 0: 320) can start in
// this process, asked between runs (van_vm_start() before the boot): false
// with the reason for a display the renderer takes in no case (0, or over
// VAN_GFX_MAX_DISPLAY either way), and when the process's renderer was torn
// down, is another library, or cannot change its display while the run's
// differs (a library without van_gfx_set_display(), or guest connections
// of an earlier run still open). The run's start makes the same checks.
bool renderer_serves(const std::string& gfx, uint32_t width, uint32_t height, uint32_t dpi, std::string* why);
// Whether the process's renderer can serve a guest whose bootconfig names
// that Vulkan driver (androidboot.hardware.vulkan; "" none), asked between
// runs: false with the reason when the renderer runs already without Vulkan
// and the guest has a driver (runtime/README.md, Vulkan; a renderer not yet
// made takes Vulkan at the run's start, which refuses the run if it does
// not get it). The run's start makes the same check.
bool renderer_serves_vulkan(const std::string& driver, std::string* why);

// The guest's keyboard (van/vm.h, enum van_vm_keyboard) for the run in
// progress, at once (or once its boot completed), and for every later run
// until the next call: the run's worker (guest_keyboard.h) applies it to
// the guest's show_ime_with_hard_keyboard. Any thread, the host's
// callbacks included; never waits for the guest. False (nothing changed)
// for another value. The process starts with VAN_VM_KEYBOARD_DEFAULT.
bool set_keyboard(uint32_t keyboard);
uint32_t keyboard();

// The modem's calls (van/vm.h, van_vm_host version 7; runtime/README.md,
// Host bridges: calls). Any thread, the host's callbacks included; they
// never wait for the guest: the run's modem takes each on the device
// models' event loop (the runtime log says what it did).
// The guest's outgoing calls (enum van_vm_outgoing_calls) for the run in
// progress, at once, and for every later run until the next call; false
// for another value. The process starts with VAN_VM_OUTGOING_SIMULATED.
bool set_outgoing_calls(uint32_t outgoing);
uint32_t outgoing_calls();
// A simulated incoming call from number ("" unknown; else '+' and up to 20
// digits, or up to 20 digits): false without a run whose modem has the
// virtual SIM registered, or for a bad number
bool modem_incoming_call(std::string_view number);
// The host's call of hand-off id (enum van_vm_handoff_state): false
// without a run or for a bad state
bool modem_handoff_state(uint32_t id, int32_t state);
// Every simulated call's other side hangs up (a test host's): false
// without a run
bool modem_remote_hangup();

// The guest's notifications (van/vm.h, enum van_vm_notifications) for the
// run in progress, at once (or once its boot completed), and for every
// later run until the next call: the run's worker (guest_notifications.h)
// installs, allows or removes the notification helper, and with ON passes
// its notifications to the run's host's notification(). Any thread, the
// host's callbacks included; never waits for the guest. False for another
// value. The process starts with VAN_VM_NOTIFICATIONS_DEFAULT.
bool set_notifications(uint32_t notifications);
uint32_t notifications();
// A tap of the host's copy of the guest's notification key: to the run's
// helper channel; false without a run or a channel up
bool notification_open(std::string_view key);

// Pushes of the host's peripherals to the run in progress (van/vm.h): any
// thread, the host's callbacks included; never wait for the guest. False
// (dropped) without a run or for a bad value (vm_host.h's checks).
bool sensor_event(int32_t sensor, const float* values, uint32_t count);
bool location_update(const van_vm_location& fix);
// A frame of a camera the guest started (NV21, full range, its started
// size): into the camera's latest-frame buffer, which the guest reads
bool camera_frame(uint32_t index, const uint8_t* nv21, size_t len, uint32_t width, uint32_t height,
                  int64_t timestamp_ns);
// A camera's latest-frame buffer since the guest's start (vm_host.h,
// LatestFrame::Counts; all 0 for another index): frames the host pushed
// and dropped, frames the guest read and, of them, frames it had not read
// before (the host's frames that reached the guest)
struct CameraCounts {
    uint64_t pushed = 0;
    uint64_t dropped = 0;
    uint64_t read = 0;
    uint64_t fresh = 0;
};
CameraCounts camera_counts(uint32_t index);
bool fingerprint_touch(int32_t finger_id);
// The host's Bluetooth LE (van_vm_host.bluetooth; bluetooth.h): to the run's
// controller on the device models' event loop, copied (vm_host.h's
// to_advertisement(), to_database(), to_reason()); false without a run that
// has the host's Bluetooth, or for a bad value
bool bluetooth_advertisement(const van_vm_bt_advertisement& advertisement);
bool bluetooth_connected(uint64_t peripheral, const van_vm_bt_attribute* attributes, uint32_t count, uint32_t mtu);
bool bluetooth_disconnected(uint64_t peripheral, int32_t reason);
bool bluetooth_gatt_result(uint64_t peripheral, uint64_t request, int32_t att_error, const uint8_t* value, size_t len);
bool bluetooth_notification(uint64_t peripheral, uint32_t attribute, const uint8_t* value, size_t len);
// The host's battery (a checked van_vm_battery): to the run in progress
// and to every later run's board (after boot.json's)
void battery_set(const van_vm_battery& battery);
// The balanced off of a run that did not stop (van_kernel_host_run()
// failed with a vCPU still in the kernel, so the run's device runtime and
// its extension stay): every host enable still on is called off now and
// nothing more reaches the host, and the run's keyboard worker ends its
// decision and gets no change; nothing for a run that stopped. It waits
// at most 2 s for the pipe lock, which that vCPU may hold inside a
// callback: false (logged) when it could not call them off, with nothing
// more reaching the host either way.
bool stop_host_peripherals();

}  // namespace van::runtime::android
