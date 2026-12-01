/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The in-process guest (runtime/README.md, The in-process guest): a
 * prepared instance (the boot.json of vanimg prepare) booted by the
 * freestanding kernel inside this process, as an application that cannot
 * fork or exec runs it, with the Android extension and the renderer. The
 * library libvan_vm (a dylib on macOS) exports only these functions.
 *
 * One guest per process. A guest reboot runs the kernel again in this
 * process (an in-process reboot: the renderer stays, the device runtime and
 * the engine are made anew); a stop leaves the kernel at a safe point of
 * every vCPU (the guest gets no shutdown: a power cut for its file systems;
 * the host flushes the disks), the guest's RAM leaves the process's
 * footprint (the renderer stays), and a later van_vm_start() boots again in
 * the same process. A pause (van_vm_pause()) holds a run where it is, as a
 * phone's suspend to RAM, until van_vm_resume().
 *
 * Threads: the functions may be called from any thread (the guest's files
 * below: any but the callbacks' threads, as they wait for the guest). The callbacks run
 * on the guest's threads (the boot thread, the renderer's frame thread,
 * the pipe services' thread), with the synchronous fault signals (SIGSEGV,
 * SIGBUS, SIGILL, SIGFPE, SIGTRAP) unblocked; they must return quickly and
 * must not call van_vm_stop() or van_vm_destroy().
 *
 * Host peripherals (runtime/README.md, Host bridges): van_vm_host says what
 * the application's bridges offer the guest (sensors, location, cameras,
 * audio, network, vibration, keyboard, Bluetooth LE, the modem's SIM and
 * calls, notifications); van_vm_set_host() copies it while no run is in
 * progress, and each run takes it at its start (the guest lists its
 * cameras and sensors once per boot). The pushes (van_vm_sensor_event()
 * ...) feed the run in progress.
 *  - The van_vm_host callbacks run on the guest's threads: the pipe
 *    services' thread, which holds the services' pipe lock, the sound
 *    device's, (vibrate, bluetooth_*, call_handoff) the device models'
 *    event loop thread, (fingerprint_request) the runtime's thread that
 *    reads the guest's fingerprint requests, or (notification) the
 *    runtime's thread that reads the notification helper's channel. They
 *    must return at once: no I/O, no wait for another thread, no
 *    AVFoundation, Core Motion, Core Location, LocalAuthentication or Core
 *    Bluetooth call inline, no UIApplication.open (hop to a queue of the
 *    application's). They may call the pushes; they must not call
 *    van_vm_set_host(), van_vm_stop() or van_vm_destroy().
 *  - On and off are balanced: when a run ends (a stop, a failure, a guest
 *    reboot between two runs) every callback still on is called off
 *    (sensor_enable, location_enable and audio_stream with on = 0,
 *    camera_stop, vibrate(0, 0) for a vibration not yet at its end,
 *    fingerprint_request(VAN_VM_FINGERPRINT_NONE) for a request,
 *    bluetooth_scan with on = 0 for a scan, bluetooth_connect with on = 0
 *    for every peripheral asked for, call_handoff(VAN_VM_CALL_GUEST_ENDED)
 *    for a hand-off open) on a
 *    runtime thread, before the state callback reports
 *    VAN_VM_STOPPED, VAN_VM_FAILED or VAN_VM_REBOOTING. The one exception
 *    is a guest call into a callback that does not return (the services'
 *    pipe lock held for 2 s, as by a vCPU that stayed in the kernel): the
 *    run's end is then reported without the offs (the runtime log says
 *    so), and the host takes every one as off. No callback starts after
 *    that report either way (notification has no off: after the report
 *    no notification comes, and the guest's own are gone with its run).
 *  - The pushes: any thread; they never wait for the guest; without a run
 *    they are dropped (-1; van_vm_battery_set() is kept for every later
 *    run as well). van_vm_camera_frame() copies the frame into
 *    the runtime's latest-frame buffer of that camera under a short lock,
 *    and the guest's camera reads it from there: no application code runs
 *    for a frame. van_vm_audio_read() and van_vm_audio_write() are
 *    real-time safe (no lock, allocation or system call), one thread per
 *    direction, on rings of about 100 ms.
 *  - The guest's keyboard (van_vm_host.keyboard at the start,
 *    van_vm_set_keyboard() at any time): the host's (the guest's own input
 *    method stays hidden, as Android hides it while a hardware keyboard is
 *    there) or the guest's own, which then shows itself on a focused text
 *    field (a change during a run reaches the field that has the focus
 *    within seconds). The runtime applies it through a guest setting once
 *    the guest's boot completed, on a thread of its own (runtime/README.md,
 *    Guest settings); a call never waits for the guest.
 *  - Versions: van_vm_host.version is the caller's VAN_VM_HOST_VERSION and
 *    size its sizeof: the runtime takes every version from 1 to its own,
 *    each with at least that version's size, reads the fields a smaller
 *    version's struct lacks as 0 and does not read bytes past its own
 *    struct; a later version only appends fields. van_vm_battery,
 *    van_vm_bt_advertisement and van_vm_bt_gatt_request have a size only,
 *    at least their first version's.
 */
#ifndef VAN_VM_H
#define VAN_VM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 3: the host peripherals (van_vm_host and its pushes)
 * 4: the guest's files (van_vm_files_*, van_vm_install_apk)
 * 5: adb on the network (van_vm_adb_network_*)
 * 6: the keyboard (van_vm_set_keyboard)
 * 7: the guest paused and resumed (van_vm_pause, van_vm_resume)
 * 8: the guest's file lanes (quick operations beside a transfer, the
 *    transfers' queue: VAN_VM_FILES_QUEUED)
 * 9: Bluetooth LE (van_vm_bluetooth_*)
 * 10: the modem's calls (van_vm_modem_*)
 * 11: notifications (van_vm_set_notifications, van_vm_notification_open)
 * 12: the renderer's GPU gate (van_vm_gpu_pause, van_vm_gpu_resume,
 *     van_vm_get_gpu_info); a lost GPU context fails the run
 * 13: native code (van_vm_native_*; van_vm_host version 9's signing
 *     identity) */
#define VAN_VM_ABI_VERSION 13u

enum van_vm_state {
	VAN_VM_STOPPED = 0,	/* not running: before a start, after a stop or a halt (detail: the halt status) */
	VAN_VM_STARTING = 1,	/* the kernel is being loaded */
	VAN_VM_BOOTING = 2,	/* the kernel runs, the guest's boot has not completed (detail: the run, from 1) */
	VAN_VM_RUNNING = 3,	/* the guest reported its boot completed */
	VAN_VM_REBOOTING = 4,	/* the guest asked for a reboot: the kernel runs again in this process */
	VAN_VM_STOPPING = 5,	/* a stop was asked for */
	VAN_VM_FAILED = 6,	/* the kernel could not run (van_vm_info.error) */
};

/* A frame the guest posted (gfx/README.md, Frames): only after guest
 * posts, the last post always delivered, posts meanwhile coalesced */
typedef struct van_vm_frame {
	uint32_t width;
	uint32_t height;
	uint64_t frame_number;	/* guest posts that reached a frame so far */
	/* Apple hosts: an IOSurfaceRef of the renderer's ring, 'BGRA', row 0
	 * = top, written by the GPU only; retain it, and increment its use
	 * count while showing it (IOSurfaceIncrementUseCount), so the ring
	 * skips it. NULL elsewhere. */
	void *surface;
	uint32_t surface_index;
	uint32_t surface_count;
	/* other hosts: RGBA8, row 0 = top, valid during the callback; NULL on Apple hosts */
	const uint8_t *rgba;
	uint32_t stride;
	uint32_t reserved;
} van_vm_frame;

typedef struct van_vm_callbacks {
	uint64_t size;		/* sizeof(struct van_vm_callbacks) */
	void *opaque;		/* first argument of each */
	void (*state)(void *opaque, int state, int64_t detail);
	void (*frame)(void *opaque, const struct van_vm_frame *frame);
	/* the guest copied text (UTF-8, not NUL-terminated) */
	void (*clipboard)(void *opaque, const char *utf8, size_t len);
} van_vm_callbacks;

typedef struct van_vm_options {
	uint64_t size;		/* sizeof(struct van_vm_options) */
	const char *kernel;	/* the kernel package (Darwin) or the kernel ELF (Linux) */
	const char *instance;	/* the instance directory (boot.json) */
	/* the log directory: console.log, logcat.log, runtime.log, kernel.log
	 * (emptied at van_vm_start(), appended to across reboots), vanrt.conf */
	const char *logs;
	const char *gfx;	/* libvan_gfx; NULL: no renderer (the guest's graphics stop its boot) */
	/* 0: boot.json's; on iOS at most what the process may use
	 * (os_proc_available_memory()) less 1536 MiB, in 256 MiB steps
	 * (runtime/README.md, The in-process guest) */
	uint64_t ram_mib;
	uint32_t adb_port;	/* the adb forward on 127.0.0.1: 0 for a free port (van_vm_info.adb_port) */
	uint32_t reserved;
	uint64_t host_page;	/* the host page the bridge enforces: 0 for the system's */
	/* NULL: <instance>/working-set; "none": no working set */
	const char *working_set;
	/* NULL-terminated "<key>=<value>" lines added to the runtime's option
	 * file (wifi.backend is van_vm_host.network's, net.backend and
	 * ext.android.sim van_vm_host.cellular's: not among them) */
	const char *const *options;
	/* vCPUs offered to the kernel: 0 for the default, 4 where the host has
	 * at least 4 cores, else 1 (van/kernel_host.h,
	 * van_kernel_host_default_vcpus()) */
	uint64_t vcpus;
} van_vm_options;

typedef struct van_vm_info {
	uint64_t size;		/* sizeof(struct van_vm_info), set by the caller */
	int32_t state;		/* enum van_vm_state */
	uint32_t boots;		/* kernel runs since the last van_vm_start() */
	uint32_t display_width;
	uint32_t display_height;
	uint32_t display_dpi;
	uint32_t adb_port;	/* of the run in progress; 0 without one */
	uint64_t frames;	/* frames delivered */
	int64_t exit_status;	/* the last run's (van_kernel_host_run()) */
	char error[256];	/* why it failed */
	char renderer[256];	/* GL_RENDERER of the renderer */
	uint32_t vcpus;		/* vCPUs the runs are offered */
	uint32_t vcpus_started;	/* of the run in progress or the last one, vCPU 0 included */
	/* 1 from van_vm_pause() to van_vm_resume() (or the run's end), else 0;
	 * the state stays the run's (BOOTING, RUNNING) meanwhile */
	uint32_t paused;
	uint32_t pauses;	/* pauses since van_vm_start() */
	uint64_t paused_ms;	/* their time, a pause in progress included */
	/* the vCPUs' engine runs of guest code in the run in progress (or the
	 * last): it does not move while paused */
	uint64_t engine_runs;
	/* the device loops' tasks and timer callbacks run in the run in
	 * progress (0 without one): it does not move while paused */
	uint64_t loop_runs;
} van_vm_info;

/* One finger: id 0..9; x, y in display pixels (0..width, 0..height);
 * pressure 0..1 (0: full). A finger is lifted with down = 0. */
typedef struct van_vm_touch_point {
	uint32_t id;
	int32_t down;
	float x;
	float y;
	float pressure;
} van_vm_touch_point;

typedef struct van_vm van_vm;

/* 0 with *out, or -1 with a reason (also: a guest exists in this process) */
int van_vm_create(const van_vm_options *options, const van_vm_callbacks *callbacks, van_vm **out,
		  char *error, size_t error_size);
/* Boots on a thread of its own and returns at once; -1 when it runs already
 * or the instance is in use (its lock, <instance>/instance.lock, held
 * elsewhere: a snapshot taken or restored; runtime/README.md). The start's
 * runs hold the lock until the boot thread ends. */
int van_vm_start(van_vm *vm, char *error, size_t error_size);
/* Stops the guest (see above), waiting up to timeout_ms: 0 when it is
 * stopped, -1 when it still runs (it stops later) */
int van_vm_stop(van_vm *vm, uint32_t timeout_ms);
/* Stops it (up to 30 s) and frees it; a guest that did not stop is left
 * to end on its own (its RAM goes when its run ends) */
void van_vm_destroy(van_vm *vm);
int van_vm_get_info(van_vm *vm, van_vm_info *info);

/* van_vm_pause()'s failures; the guest runs on as before */
#define VAN_VM_PAUSE_E_NOT_RUNNING (-2)	/* stopped, failed or stopping: no run to pause */
#define VAN_VM_PAUSE_E_LOADING (-3)	/* starting, a run's own end or between two runs (a reboot): ask again */
#define VAN_VM_PAUSE_E_TIMEOUT (-4)	/* not every vCPU parked at once within timeout_ms */

/*
 * Pauses the guest's run (runtime/README.md, The in-process guest): every
 * vCPU parks at a stop point of the kernel, waiting at most timeout_ms for
 * all of them, then the device loops hold; nothing of the guest runs and
 * the process's threads of it wait without waking up, until
 * van_vm_resume(). The guest's monotonic clock stands still meanwhile; at
 * the resume its boot and real-time clocks gain the time paused, as after
 * a suspend to RAM. The host peripherals' pushes (sensors, location,
 * camera frames) are dropped while paused (0); the frames already posted
 * stay (no frame comes until the resume); the adb forward and adb on the
 * network still listen, and what they pass to the guest waits. A stop
 * (van_vm_stop(), van_vm_destroy()) while paused ends the run as from
 * running; the run's end clears the pause. 0 once paused (also when it
 * was); a VAN_VM_PAUSE_E_* code with the reason in error, changing
 * nothing; -1 for a bad argument. Any thread, one pause or resume at a
 * time (they serialize); not from the callbacks.
 */
int van_vm_pause(van_vm *vm, uint32_t timeout_ms, char *error, size_t error_size);
/* Ends a pause: the device loops, then the vCPUs run on. 0, also when
 * nothing was paused; -1 for a bad argument */
int van_vm_resume(van_vm *vm);

/* van_vm_gpu_pause()'s failures (BUSY: the gate is closed all the same) */
#define VAN_VM_GPU_E_BUSY (-2)	/* the renderer's GPU work did not finish within timeout_ms */
#define VAN_VM_GPU_E_NONE (-3)	/* the renderer has no GPU gate (a host other than Apple's): nothing paused */

/*
 * The renderer's GPU gate (runtime/README.md, The in-process guest; gfx/
 * README.md, The GPU gate), independent of van_vm_pause(): an iOS
 * application must stop the GPU work of the guest before iOS stops its GPU
 * access (a command buffer iOS refuses loses the fence signals in it, and
 * the renderer's GPU context is then lost for the process). van_vm_gpu_pause()
 * closes the gate (no render thread takes another batch of the guest's
 * commands, the compositor waits, no frame and no readback,
 * van_vm_read_screen() fails, the host decoders' pictures are dropped) and
 * waits at most timeout_ms (0: the renderer's default, 2000 ms) for what
 * the GPU was given to finish: 0, or a VAN_VM_GPU_E_* code with the reason
 * in error. The guest runs on meanwhile (its graphics wait). van_vm_gpu_resume() opens the gate (0). They hold
 * across runs and before the renderer exists (it starts with the gate
 * closed); any thread, one at a time (they serialize), not from the
 * callbacks; -1 for a bad argument.
 *
 * A lost GPU context (the renderer's probe finds it reset) ends the run in
 * progress: VAN_VM_FAILED with van_vm_info.error "the renderer's GPU
 * context was lost (<reason>)...", and every later van_vm_start() in this
 * process fails with an error of the same start (the renderer cannot be
 * made again in the process).
 */
int van_vm_gpu_pause(van_vm *vm, uint32_t timeout_ms, char *error, size_t error_size);
int van_vm_gpu_resume(van_vm *vm);

typedef struct van_vm_gpu_info {
	uint64_t size;		/* sizeof(struct van_vm_gpu_info), set by the caller */
	uint32_t paused;	/* van_vm_gpu_pause() is in force: closed, or held for the renderer to come */
	uint32_t lost;		/* the GPU context was lost (for the process) */
	uint64_t pauses;	/* closes of the renderer's gate */
	uint32_t close_ms;	/* the last close's wait */
	uint32_t probe;		/* the renderer's GPU probe has its context: the closes wait for the GPU and a lost
				   context is found (0 before anything rendered, without the gate, or when it
				   could not be made: runtime.log says so, and it is tried each second) */
	uint64_t refused;	/* readbacks and host decoders' pictures refused while closed */
	char reason[256];	/* why the GPU context was found lost ("" when it was not) */
} van_vm_gpu_info;

int van_vm_get_gpu_info(van_vm *vm, van_vm_gpu_info *info);

/* Input to the guest's virtio touchscreen and keyboard (-1 without a run
 * or for a key the stock layout does not have) */
int van_vm_touch(van_vm *vm, const van_vm_touch_point *points, uint32_t count);
/* Lifts every finger */
int van_vm_release_touches(van_vm *vm);
/* A Linux key code (KEY_*: the stock qwerty2.kl's) down (1) or up (0); on
 * API 33 and 34 the press of KEY_DELETE, on API 33 also of KEY_COPY,
 * KEY_PASTE and KEY_CUT and of a letter while KEY_LEFTCTRL or KEY_RIGHTCTRL
 * is down (as Ctrl and the letter), goes through the guest's shell and
 * returns once Android dispatched it (runtime/README.md, Input) */
int van_vm_key(van_vm *vm, uint32_t code, int down);
/* Committed text (an input method's): characters of the US layout as key
 * presses, one stroke at a time (the next once the guest's driver passed
 * the last one on, up to timeout_ms, and 16 ms later), the rest through
 * the guest's clipboard and the paste key once the guest's clipboard
 * monitor read the text (up to timeout_ms each, then 300 ms for it to set
 * the clip); 0 when all of it went out, -1 otherwise (a key the device
 * dropped, a wait that timed out: what came before it went out). The
 * guest's clipboard keeps the pasted text. One change of the guest's
 * clipboard at a time (a paste, van_vm_clipboard_set()), each no sooner
 * than 1 s after the last paste key: a fixed time for the focused field
 * to read the clip, which nothing confirms. */
int van_vm_text(van_vm *vm, const char *utf8, size_t len, uint32_t timeout_ms);

/* Text into the guest's focused field at once: the guest's clipboard set
 * to it, then the paste key as van_vm_text() pastes; 0 or -1 */
int van_vm_paste(van_vm *vm, const char *utf8, size_t len, uint32_t timeout_ms);

/* The host's clipboard changed: to the guest (also to the next run's), in
 * its turn as van_vm_text() pastes (up to 1 s after a paste key) */
int van_vm_clipboard_set(van_vm *vm, const char *utf8, size_t len);
/* The last posted frame read back now: RGBA8, row 0 = top */
int van_vm_read_screen(van_vm *vm, uint8_t *rgba, size_t size, uint32_t *width, uint32_t *height);

/* ---- Host peripherals (see above; runtime/README.md, Host bridges) ---- */

/* 9: native code's signing identity (native_certificate, native_sign);
 * 8: notifications (notifications, notification); 7: calls
 * (outgoing_calls, call_handoff); 6: cellular (each version's struct is
 * the next one's up to the fields that version adds; 5: bluetooth; 4:
 * keyboard; 3: fingerprint_request; 2: vibrate) */
#define VAN_VM_HOST_VERSION 9u

/* The guest's sensors (the stock emulator's qemud:sensors ids). Android's
 * units and axes: m/s^2, rad/s, uT, degrees, Celsius, cm, lux, hPa, %. A
 * calibrated sensor's events also set its uncalibrated twin (9, 10, 17).
 * The guest's sensor HAL has no rgbc light (15), heading (18) or off-body
 * detect (19): a host may not offer them. */
enum van_vm_sensor {
	VAN_VM_SENSOR_ACCELERATION = 0,			/* x y z */
	VAN_VM_SENSOR_GYROSCOPE = 1,			/* x y z */
	VAN_VM_SENSOR_MAGNETIC_FIELD = 2,		/* x y z */
	VAN_VM_SENSOR_ORIENTATION = 3,			/* azimuth pitch roll */
	VAN_VM_SENSOR_TEMPERATURE = 4,
	VAN_VM_SENSOR_PROXIMITY = 5,
	VAN_VM_SENSOR_LIGHT = 6,
	VAN_VM_SENSOR_PRESSURE = 7,
	VAN_VM_SENSOR_HUMIDITY = 8,
	VAN_VM_SENSOR_MAGNETIC_FIELD_UNCALIBRATED = 9,
	VAN_VM_SENSOR_GYROSCOPE_UNCALIBRATED = 10,
	VAN_VM_SENSOR_HINGE_ANGLE0 = 11,
	VAN_VM_SENSOR_HINGE_ANGLE1 = 12,
	VAN_VM_SENSOR_HINGE_ANGLE2 = 13,
	VAN_VM_SENSOR_HEART_RATE = 14,
	VAN_VM_SENSOR_RGBC_LIGHT = 15,			/* r g b c; not in the guest */
	VAN_VM_SENSOR_WRIST_TILT = 16,
	VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED = 17,
	VAN_VM_SENSOR_HEADING = 18,			/* degrees; not in the guest */
	VAN_VM_SENSOR_LOW_LATENCY_OFFBODY_DETECT = 19,	/* not in the guest */
	VAN_VM_SENSOR_COUNT = 20,
};

/* The keyboard the guest's text fields get (van_vm_host.keyboard,
 * van_vm_set_keyboard(); runtime/README.md, Guest settings). The runtime
 * writes the guest's Settings.Secure show_ime_with_hard_keyboard through
 * the guest's shell; the guest's own record of each value's last writer
 * tells its 1 from another writer's (root, an app holding
 * WRITE_SECURE_SETTINGS, or the guest's Settings on images that offer
 * the toggle; API 37.0's offers none), which it never undoes. A user's
 * own adb shell write is the shell's, as the runtime's. The guest's input
 * method selection (default_input_method, enabled_input_methods, ime
 * set) is never changed: an input method the user installs and picks
 * stays theirs. */
enum van_vm_keyboard {
	/* the host's, never chosen (also an earlier version's caller): the
	 * runtime neither reads nor writes the guest's setting. The runtime's
	 * default: which keyboard a device gets when its user did not choose
	 * is the embedder's decision (the app passes VAN_VM_KEYBOARD_GUEST) */
	VAN_VM_KEYBOARD_DEFAULT = 0,
	/* the host's (the application's input method, as van_vm_text()
	 * types), chosen: a 1 the runtime wrote goes back to 0, so the guest's
	 * own input method stays hidden, as Android hides it while a hardware
	 * keyboard (the board's virtio keyboard) is there; any other value or
	 * writer is left as it is */
	VAN_VM_KEYBOARD_HOST = 1,
	/* the guest's own input method (the image's: LatinIME on the stock
	 * images) shows itself on a focused field, inside the guest's display:
	 * the setting becomes 1 unless it is 1 already; the host's keyboard and
	 * van_vm_text() still type */
	VAN_VM_KEYBOARD_GUEST = 2,
};

enum van_vm_audio_dir {
	VAN_VM_AUDIO_OUT = 0,	/* the guest plays: van_vm_audio_read() */
	VAN_VM_AUDIO_IN = 1,	/* the guest records: van_vm_audio_write() */
};

/* Where the guest's outgoing calls go (van_vm_host.outgoing_calls,
 * van_vm_modem_set_outgoing_calls()); an emergency number's always goes to
 * the host, whatever this says (runtime/README.md, Host bridges: calls) */
enum van_vm_outgoing_calls {
	VAN_VM_OUTGOING_SIMULATED = 0,	/* simulated on the virtual SIM's network (also an earlier version's caller) */
	VAN_VM_OUTGOING_HOST = 1,	/* handed to the host (call_handoff): the host's phone calls */
};

/* A hand-off's event for the host (van_vm_host.call_handoff) */
enum van_vm_call_event {
	VAN_VM_CALL_DIAL = 0,		/* the guest dialled number: the host's phone calls it */
	VAN_VM_CALL_GUEST_ENDED = 1,	/* the guest ended its side (the host's call, if any, goes on) */
};

/* The host's call of a hand-off (van_vm_modem_handoff_state()) */
enum van_vm_handoff_state {
	VAN_VM_HANDOFF_DIALING = 0,	/* the host's call is being placed (its user asked, or it dials) */
	VAN_VM_HANDOFF_ACTIVE = 1,	/* it connected: the guest's call is active */
	VAN_VM_HANDOFF_ENDED = 2,	/* it ended, or never began (its user cancelled): the guest's call ends */
};

/* What the guest's fingerprint HAL waits for (van_vm_host.fingerprint_request) */
enum van_vm_fingerprint_request {
	VAN_VM_FINGERPRINT_NONE = 0,		/* nothing: no session listens for a finger */
	VAN_VM_FINGERPRINT_AUTHENTICATE = 1,	/* a finger to check (the lock screen, an app's prompt, Settings) */
	VAN_VM_FINGERPRINT_ENROLL = 2,		/* a finger to enrol: one touch per step until it ends */
};

/* The guest's notifications to the host (van_vm_host.notifications,
 * van_vm_set_notifications(); runtime/README.md, Host bridges and Guest
 * settings): the notification helper, an app of the runtime's that it
 * installs into the guest's data and allows as a notification listener
 * (no launcher icon; Android's Settings list it under Apps and on their
 * Notification access page) */
enum van_vm_notifications {
	/* never chosen (also an earlier version's caller): the runtime
	 * neither installs nor removes the helper */
	VAN_VM_NOTIFICATIONS_DEFAULT = 0,
	/* off: a helper the guest has is disallowed and uninstalled */
	VAN_VM_NOTIFICATIONS_OFF = 1,
	/* on: installed where the guest has none (or an older one), allowed
	 * where the guest's user never set its access (a turn-off in
	 * Android's Settings is kept), and the notifications Android shows go
	 * to van_vm_host.notification */
	VAN_VM_NOTIFICATIONS_ON = 2,
};

/* van_vm_notification.kind */
enum van_vm_notification_kind {
	/* a notification Android shows, new or updated (the same key): key,
	 * package, app, title, text, post_time_ms, flags */
	VAN_VM_NOTIFICATION_POSTED = 1,
	/* Android removed it: key, reason */
	VAN_VM_NOTIFICATION_REMOVED = 2,
	/* the helper's channel (re)connected and sent every notification
	 * Android showed then (each POSTED with VAN_VM_NOTIFICATION_HISTORY):
	 * count of them; a copy the host keeps of another key is gone */
	VAN_VM_NOTIFICATION_SYNCED = 3,
	/* van_vm_notification_open()'s outcome: key, detail ("sent": its
	 * content intent fired; "no-intent", "gone", "locked": the guest
	 * stayed locked, "canceled", "refused", "no answer", "the channel
	 * closed", "not started: ...", "failed: ...") */
	VAN_VM_NOTIFICATION_OPENED = 4,
	/* the helper's state changed: state, detail */
	VAN_VM_NOTIFICATION_STATE = 5,
};

/* van_vm_notification.flags of a POSTED one */
#define VAN_VM_NOTIFICATION_SILENT 1u		/* Android shows it without alerting */
#define VAN_VM_NOTIFICATION_HISTORY 2u		/* shown already when the channel connected */
#define VAN_VM_NOTIFICATION_ALERT_ONCE 4u	/* an update of it alerts once only */

/* van_vm_notification.conversation_flags of a POSTED one */
#define VAN_VM_NOTIFICATION_GROUP 1u		/* a group conversation */

/* van_vm_notification.state of a STATE one */
enum van_vm_notifications_state {
	VAN_VM_NOTIFICATIONS_STATE_NONE = 0,		/* no helper (off, or removed) */
	VAN_VM_NOTIFICATIONS_STATE_CONNECTED = 1,	/* notifications come */
	VAN_VM_NOTIFICATIONS_STATE_CONNECTING = 2,	/* installed and allowed, its channel not up yet or again */
	VAN_VM_NOTIFICATIONS_STATE_REVOKED = 3,		/* its access turned off in Android's Settings */
	VAN_VM_NOTIFICATIONS_STATE_UNAVAILABLE = 4,	/* not installed or allowed: detail says why */
};

/* van_vm_notification.image_kind of a POSTED one: where its image comes
 * from (the first Android has, in this order: picture, large icon,
 * sender, app icon; a notification's small icon, a status bar glyph,
 * never) */
enum van_vm_notification_image {
	VAN_VM_NOTIFICATION_IMAGE_NONE = 0,	/* none (also one that failed or did not fit) */
	VAN_VM_NOTIFICATION_IMAGE_LARGE = 1,	/* its large icon (a contact's photo, an avatar) */
	VAN_VM_NOTIFICATION_IMAGE_SENDER = 2,	/* a conversation's: its last message's sender's avatar */
	VAN_VM_NOTIFICATION_IMAGE_APP = 3,	/* the posting app's icon */
	VAN_VM_NOTIFICATION_IMAGE_PICTURE = 4,	/* a big-picture notification's picture */
};

/* One of the guest's notifications, or the helper's state (strings UTF-8,
 * NUL-terminated, valid during the callback; "" where a kind has none).
 * size is the runtime's sizeof: a host reads a field only where size
 * covers it (fields are only appended; the conversation's, from sender on,
 * came with the notification helper's version 6, the ABI version and
 * van_vm_host's unchanged) */
typedef struct van_vm_notification {
	uint64_t size;			/* sizeof(struct van_vm_notification) */
	int32_t kind;			/* enum van_vm_notification_kind */
	int32_t state;			/* STATE: enum van_vm_notifications_state */
	uint32_t flags;			/* POSTED: VAN_VM_NOTIFICATION_* */
	int32_t reason;			/* REMOVED: Android's (NotificationListenerService.REASON_*) */
	int64_t post_time_ms;		/* POSTED: when the app posted it, the guest's clock (ms since 1970) */
	uint32_t count;			/* SYNCED */
	uint32_t reserved;
	const char *key;		/* Android's key of it (StatusBarNotification.getKey()) */
	const char *package;		/* POSTED: the app's package */
	const char *app;		/* POSTED: the app's name in the guest's language */
	const char *title;		/* POSTED: may be empty */
	const char *text;		/* POSTED: may be empty (not both) */
	const char *detail;		/* OPENED, STATE */
	/* POSTED: its image (enum van_vm_notification_image), valid during
	 * the callback, NULL and 0 for none: a picture as JPEG (at most 480
	 * px a side), an icon as PNG (at most 144 px a side, an adaptive one
	 * with its mask), at most 65535 bytes; the same image_id ("" for
	 * none), the same bytes */
	const uint8_t *image;
	uint64_t image_size;
	const char *image_id;
	uint32_t image_kind;
	uint32_t reserved2;
	/* POSTED, a conversation's (Android's MessagingStyle; "", NULL and 0
	 * for another notification): the name of the sender of its last
	 * message from another person, the conversation's title, Android's id
	 * of it (its shortcut's), the other senders' names (one per line, at
	 * most 8), VAN_VM_NOTIFICATION_GROUP for a group; the sender's avatar
	 * (its own picture, else one-to-one the notification's large icon) and
	 * the group's icon (the conversation's, else the large icon), each an
	 * icon as image's (PNG, at most 144 px a side and 65535 bytes) with its
	 * id; the same image may be image, avatar and group icon (one id) */
	const char *sender;
	const char *conversation;
	const char *conversation_id;
	const char *participants;
	const uint8_t *avatar;
	uint64_t avatar_size;
	const char *avatar_id;
	const uint8_t *group_icon;
	uint64_t group_icon_size;
	const char *group_icon_id;
	uint32_t conversation_flags;
	uint32_t reserved3;
} van_vm_notification;

#define VAN_VM_MAX_CAMERAS 2u
#define VAN_VM_CAMERA_MAX_DIM 1280u

typedef struct van_vm_camera_size {
	uint32_t width;
	uint32_t height;
} van_vm_camera_size;

typedef struct van_vm_camera {
	int32_t facing;			/* 0 back, 1 front */
	int32_t orientation_deg;	/* 0, 90, 180 or 270: the sensor's to the display's */
	/* the sizes the guest may start it at, up to the first 0x0; even,
	 * each side 2..VAN_VM_CAMERA_MAX_DIM */
	van_vm_camera_size sizes[16];
} van_vm_camera;

/* Bluetooth LE (van_vm_host version 5; runtime/README.md, Bluetooth): the
 * host's LE central (Core Bluetooth's CBCentralManager on Apple hosts)
 * behind the guest's Bluetooth controller. The host names each peripheral
 * with an id of its own (nonzero, the same peripheral the same id for the
 * start; never an address: the runtime gives each a random static address
 * of its own) and its GATT attributes with ids of their own. Only LE and
 * only the central role: the guest scans, connects and is a GATT client;
 * classic Bluetooth (BR/EDR) and the guest as a peripheral find nothing. */

/* A UUID as written (Core Bluetooth's CBUUID.data: big-endian): the first
 * size bytes, size 2, 4 or 16 */
typedef struct van_vm_bt_uuid {
	uint8_t bytes[16];
	uint32_t size;
} van_vm_bt_uuid;

typedef struct van_vm_bt_service_data {
	van_vm_bt_uuid uuid;
	const uint8_t *data;
	uint32_t len;
	uint32_t reserved;
} van_vm_bt_service_data;

/* An advertisement the host's scan received (advertisementData: Core
 * Bluetooth merges an advertisement and its scan response); the runtime
 * rebuilds the guest's advertising reports from it */
typedef struct van_vm_bt_advertisement {
	uint64_t size;			/* sizeof(struct van_vm_bt_advertisement) */
	uint64_t peripheral;		/* the host's id */
	int32_t rssi;			/* dBm; 127: unknown */
	int32_t connectable;		/* 1: connectable */
	const char *name;		/* the local name, UTF-8, name_len bytes; NULL: none */
	uint32_t name_len;
	int32_t tx_power;		/* dBm; 127: none */
	const van_vm_bt_uuid *services;	/* the advertised services */
	uint32_t service_count;
	uint32_t reserved1;
	const van_vm_bt_uuid *solicited;	/* the solicited services */
	uint32_t solicited_count;
	uint32_t reserved2;
	const uint8_t *manufacturer;	/* manufacturer data, company id first; NULL: none */
	uint32_t manufacturer_len;
	uint32_t reserved3;
	const van_vm_bt_service_data *service_data;
	uint32_t service_data_count;
	uint32_t reserved4;
} van_vm_bt_advertisement;

/* A GATT database's attributes, in the host's order: a service, its
 * includes, then each of its characteristics followed by that
 * characteristic's descriptors; then the next service */
enum van_vm_bt_kind {
	VAN_VM_BT_PRIMARY_SERVICE = 0,
	VAN_VM_BT_SECONDARY_SERVICE = 1,
	VAN_VM_BT_INCLUDE = 2,
	VAN_VM_BT_CHARACTERISTIC = 3,
	VAN_VM_BT_DESCRIPTOR = 4,
};

typedef struct van_vm_bt_attribute {
	uint32_t kind;		/* enum van_vm_bt_kind */
	/* the host's id, nonzero and unique in the database: of a
	 * characteristic or descriptor the requests name; of a service the
	 * includes name (0: none includes it) */
	uint32_t id;
	van_vm_bt_uuid uuid;	/* not for an include */
	uint32_t properties;	/* a characteristic's: CBCharacteristicProperties (the low 8 bits the Core's) */
	uint32_t include;	/* an include: the id of the service it includes */
} van_vm_bt_attribute;

/* What the guest's GATT client asks of the host's */
enum van_vm_bt_op {
	VAN_VM_BT_READ = 0,		/* a characteristic's or a descriptor's value (whole: a long value too) */
	VAN_VM_BT_WRITE = 1,		/* with a response (a long value whole) */
	VAN_VM_BT_WRITE_NO_RESPONSE = 2,	/* a characteristic's, without one: no result */
	VAN_VM_BT_NOTIFY_ON = 3,	/* a characteristic's notifications or indications on */
	VAN_VM_BT_NOTIFY_OFF = 4,
};

typedef struct van_vm_bt_gatt_request {
	uint64_t size;			/* sizeof(struct van_vm_bt_gatt_request) */
	uint64_t peripheral;
	uint64_t request;		/* van_vm_bluetooth_gatt_result()'s */
	uint32_t op;			/* enum van_vm_bt_op */
	uint32_t attribute;		/* van_vm_bt_attribute.id */
	const uint8_t *value;		/* a write's bytes, valid during the call */
	uint32_t len;
	uint32_t reserved;
} van_vm_bt_gatt_request;

/* Why a peripheral is not connected (van_vm_bluetooth_disconnected()) */
enum van_vm_bt_reason {
	VAN_VM_BT_LOCAL = 0,		/* the host ended it (asked to) */
	VAN_VM_BT_REMOTE = 1,		/* the peripheral ended it */
	VAN_VM_BT_TIMEOUT = 2,		/* the link was lost */
	VAN_VM_BT_FAILED = 3,		/* it could not be connected, or its database not read */
};

typedef struct van_vm_host {
	uint64_t size;			/* sizeof(struct van_vm_host) */
	uint32_t version;		/* VAN_VM_HOST_VERSION */
	uint32_t reserved0;
	void *opaque;			/* first argument of each callback */

	/* Sensors the host feeds with van_vm_sensor_event() (bit 1 << sensor;
	 * not 15, 18 or 19). The guest sees the stock set (0..10, 17) and
	 * these; a sensor nobody feeds keeps its value at rest (upright,
	 * 1013.25 hPa, ...). The guest started (on 1) or stopped one of them:
	 * period_ms is its fastest client's period (at least 10 ms). A
	 * calibrated sensor's clients include its uncalibrated twin's (9, 10,
	 * 17) unless the host feeds the twin itself. */
	uint64_t sensors;
	void (*sensor_enable)(void *opaque, int32_t sensor, int32_t on, uint32_t period_ms);

	/* 1: the host feeds van_vm_location_update() once location_enable() is
	 * on (the guest's GNSS HAL runs; fixes are repeated every second until
	 * the next) */
	uint32_t location;
	uint32_t reserved1;
	void (*location_enable)(void *opaque, int32_t on);

	/* Cameras the guest lists (its camera HAL's, at boot): 0..2; with none
	 * it shows its own test scene (the stock "fake camera") instead */
	uint32_t camera_count;
	uint32_t reserved2;
	van_vm_camera cameras[VAN_VM_MAX_CAMERAS];
	/* The guest opened camera index at one of its sizes (a start at a size
	 * the camera does not list fails without a call): push frames of that
	 * size with van_vm_camera_frame() until camera_stop(); 0, or -1 to fail
	 * the guest's open. NULL: always 0. */
	int32_t (*camera_start)(void *opaque, uint32_t index, uint32_t width, uint32_t height);
	void (*camera_stop)(void *opaque, uint32_t index);

	/* Audio (bit 0 the speaker, VAN_VM_AUDIO_OUT; bit 1 the microphone,
	 * VAN_VM_AUDIO_IN): the directions the host takes. The guest started
	 * (on 1) or stopped a stream of S16LE frames of channels interleaved
	 * samples at rate: pull what it plays with van_vm_audio_read(), push
	 * what it records with van_vm_audio_write(). A direction the host does
	 * not take plays to, or records, paced silence. (The guest's sound
	 * card, its virtio-snd, is on the board where the image's profile has
	 * one: API 33 and later.) */
	uint32_t audio;
	/* Network: 1 the guest's Wi-Fi reaches the host's network through a
	 * NAT (the access point "AndroidWifi" with the slirp network; a
	 * build without libslirp refuses it); 0 the guest's Wi-Fi finds no
	 * network (its radio is there, the access point is off). Images
	 * without the Wi-Fi device (API 30 and older) have no network
	 * either way. With 1 the runtime sets the guest's Settings.Global
	 * captive_portal_mode to 0 where the guest's data never had it,
	 * Android's network validation off, and, once per boot, joins the
	 * Wi-Fi's saved network "AndroidWifi" again where Android disabled it
	 * for no internet and the join changes nothing else of it
	 * (runtime/README.md, Guest settings). */
	uint32_t network;
	void (*audio_stream)(void *opaque, int32_t dir, int32_t on, uint32_t rate, uint32_t channels);

	/* Version 2. Haptics: the guest vibrates (Android's vibrations go to
	 * its input-device vibrator, the virtio keyboard's rumble). A
	 * vibration of duration_ms (UINT32_MAX: until the next call) at
	 * amplitude 1..255 starts now and replaces the one before it;
	 * vibrate(0, 0): the guest stopped it before its end. Called on the
	 * device models' event loop thread. NULL: the guest's vibrations go
	 * nowhere. With it, the runtime sets the guest's Settings.System
	 * vibrate_input_devices to 1 where the guest's data never had it (a
	 * user's 0 is kept) and installs the keyboard haptics overlay, whose
	 * key presses are 12 ms vibrations (runtime/README.md, Guest
	 * settings). */
	void (*vibrate)(void *opaque, uint32_t duration_ms, uint32_t amplitude);

	/* Version 3. The guest asks for a finger: its fingerprint HAL started
	 * an authenticate or an enroll (kind, enum van_vm_fingerprint_request),
	 * or ended it (VAN_VM_FINGERPRINT_NONE: a success, the enrolment's last
	 * step, a lockout, a cancel). Called on a change only, on the runtime's
	 * thread that reads the HAL's log (runtime/README.md, Host bridges:
	 * one filtered logcat through the guest's adbd from the guest's boot
	 * completion on), a few ms to a second after the HAL's own change; a
	 * failed attempt keeps the authenticate (the guest still listens).
	 * The host answers with van_vm_fingerprint_touch(). NULL: the guest's
	 * requests are not read. */
	void (*fingerprint_request)(void *opaque, int32_t kind);

	/* Version 4. The guest's keyboard at the start (enum van_vm_keyboard;
	 * VAN_VM_KEYBOARD_DEFAULT for an earlier version) for every run of the
	 * start, until van_vm_set_keyboard(). */
	uint32_t keyboard;
	uint32_t reserved4;

	/* Version 5. Bluetooth LE: 1, the host's LE central behind the guest's
	 * Bluetooth controller (the three callbacks, all of them); 0, the
	 * controller has no radio (Android's Bluetooth on, finding nothing).
	 * Called on the device models' event loop thread, one at a time, in
	 * order:
	 *  - bluetooth_scan: the guest's LE scan on (active: it takes scan
	 *    responses) or off; push each advertisement received with
	 *    van_vm_bluetooth_advertisement() while it is on.
	 *  - bluetooth_connect: connect the peripheral (on 1), then read its
	 *    whole GATT database and push it with van_vm_bluetooth_connected();
	 *    van_vm_bluetooth_disconnected() when it could not be; on 0: the
	 *    attempt cancelled or the link ended by the guest (disconnect it;
	 *    no push is needed). A peripheral that disconnects later is pushed
	 *    with van_vm_bluetooth_disconnected(); one whose database changes,
	 *    with van_vm_bluetooth_connected() again.
	 *  - bluetooth_gatt: a GATT operation on a connected peripheral (the
	 *    request valid during the call); push its result with
	 *    van_vm_bluetooth_gatt_result() (not for a write without response).
	 *    A peripheral's notifications and indications (while notify is on)
	 *    are pushed with van_vm_bluetooth_notification(). */
	uint32_t bluetooth;
	uint32_t reserved5;
	void (*bluetooth_scan)(void *opaque, int32_t on, int32_t active);
	void (*bluetooth_connect)(void *opaque, uint64_t peripheral, int32_t on);
	void (*bluetooth_gatt)(void *opaque, const van_vm_bt_gatt_request *request);

	/* Version 6. The guest's modem: 1 the virtual SIM (runtime/README.md,
	 * Host bridges: a SIM of a virtual network, registered at home over
	 * LTE; mobile data on the guest's eth0 through a slirp network of its
	 * own, the host's network as the Wi-Fi's; calls as version 7 says and
	 * SMS go nowhere; a build without libslirp refuses it); 0 (also an
	 * earlier version's caller) no SIM card ("No service"). With 1, as
	 * with network 1, the runtime sets the guest's Settings.Global
	 * captive_portal_mode to 0 where the guest's data never had it
	 * (runtime/README.md, Guest settings). */
	uint32_t cellular;
	uint32_t reserved6;

	/* Version 7. Calls (runtime/README.md, Host bridges: calls). The
	 * modem's outgoing calls at the start (enum van_vm_outgoing_calls;
	 * VAN_VM_OUTGOING_HOST needs call_handoff) for every run of the start,
	 * until van_vm_modem_set_outgoing_calls(). The guest's calls on the
	 * virtual SIM's network are simulated (an outgoing one dials, alerts
	 * and is answered; incoming ones from van_vm_modem_incoming_call();
	 * the other side is silent). call_handoff gets the calls handed to the
	 * host: event VAN_VM_CALL_DIAL with the hand-off's id, the dialled
	 * number (as Android dialled it: digits, a leading '+', * # A-D; valid
	 * during the call) and emergency 1 for an emergency number (one of
	 * 110 119 120 122 112 911 999 000 08 118, or any number Android dials
	 * as an emergency call), which always comes here, with the virtual SIM
	 * or without; the host answers with van_vm_modem_handoff_state() (the
	 * guest's call dials until then). VAN_VM_CALL_GUEST_ENDED: the guest
	 * ended its side, number NULL. Called on the device models' event loop
	 * thread. NULL: no call reaches the host, and an emergency call fails
	 * at once (it is never simulated). */
	uint32_t outgoing_calls;
	uint32_t reserved7;
	void (*call_handoff)(void *opaque, int32_t event, uint32_t id, const char *number, int32_t emergency);

	/* Version 8. The guest's notifications at the start (enum
	 * van_vm_notifications; VAN_VM_NOTIFICATIONS_DEFAULT for an earlier
	 * version) for every run of the start, until
	 * van_vm_set_notifications(). With VAN_VM_NOTIFICATIONS_ON,
	 * notification (not NULL) gets the notifications Android shows and
	 * the helper's state, on the runtime's thread that reads the helper's
	 * channel, from the guest's boot completion on; the host answers a
	 * tap with van_vm_notification_open(). */
	uint32_t notifications;
	uint32_t reserved8;
	void (*notification)(void *opaque, const struct van_vm_notification *notification);

	/* Version 9. Native code's signing identity (runtime/README.md, Native
	 * code): the packs the runtime makes are signed with it, so the system
	 * loads them (an iPhone: a development certificate of the application's
	 * provisioning profile). native_certificate copies the identity's leaf
	 * certificate (DER) into der (capacity *len), sets *len and returns 0,
	 * or returns -1 when there is none now. native_sign writes the
	 * RSASSA-PKCS1-v1_5 SHA-256 signature of message (digest: its SHA-256)
	 * with the identity's private key into signature (capacity
	 * *signature_len; exactly the key's size), sets *signature_len and
	 * returns 0, or -1. Both or neither. Called on the runtime's
	 * native-code thread (utility QoS) or the boot thread before a run,
	 * never a guest thread: they may take a moment (the keychain) but must
	 * not call van_vm_stop() or van_vm_destroy(). NULL: packs are signed
	 * ad hoc, which macOS loads (without the hardened runtime) and an
	 * iPhone does not. */
	int32_t (*native_certificate)(void *opaque, uint8_t *der, size_t *len);
	int32_t (*native_sign)(void *opaque, const uint8_t *message, size_t message_len, const uint8_t digest[32],
			       uint8_t *signature, size_t *signature_len);
} van_vm_host;

/* A fix as the guest's GNSS HAL shows it (API 37): latitude, longitude
 * and altitude; every fix with a 5 m accuracy whatever
 * horizontal_accuracy_m is (it sets only the NMEA's HDOP), and speed and
 * bearing as measured values, 0 when unknown */
typedef struct van_vm_location {
	double latitude_deg;		/* -90..90 */
	double longitude_deg;		/* -180..180 */
	double altitude_m;		/* NaN: unknown (0) */
	double speed_mps;		/* NaN or < 0: unknown (0) */
	double bearing_deg;		/* NaN or < 0: unknown (0) */
	double horizontal_accuracy_m;	/* NaN or <= 0: unknown (HDOP 1) */
} van_vm_location;

typedef struct van_vm_battery {
	uint64_t size;			/* sizeof(struct van_vm_battery) */
	int32_t percent;		/* 0..100; < 0: unknown (on external power, 100 %) */
	int32_t charging;		/* 1 charging */
	int32_t ac;			/* 1 on external power */
	int32_t reserved;
} van_vm_battery;

/* Copies host (NULL: no host peripherals) for the next van_vm_start(); -1
 * during a run, or for a version this runtime does not take, too small a
 * size or a bad value (the reason in error) */
int van_vm_set_host(van_vm *vm, const van_vm_host *host, char *error, size_t error_size);
/* A sensor's values (count of them, the sensor's own number at most); 0,
 * or -1 without a run or for a bad sensor */
int van_vm_sensor_event(van_vm *vm, int32_t sensor, const float *values, uint32_t count);
/* A location fix; 0, or -1 without a run or for a bad fix */
int van_vm_location_update(van_vm *vm, const van_vm_location *fix);
/* A frame of a started camera: NV21 in full range (JFIF), width x height
 * of its start (another size is dropped), len at least width * height *
 * 3 / 2; 0, or -1 (dropped) */
int van_vm_camera_frame(van_vm *vm, uint32_t index, const uint8_t *nv21, size_t len, uint32_t width,
			uint32_t height, int64_t timestamp_ns);
/* The frames moved, up to frames of channels samples each (the stream's,
 * as audio_stream() told them); 0 without a stream of that direction or
 * for other channels (OUT: the rest of pcm is the caller's to fill with
 * silence; IN: what the ring had no room for is dropped). A stream that
 * starts again never gets the last one's frames. */
size_t van_vm_audio_read(van_vm *vm, int16_t *pcm, size_t frames, uint32_t channels);
size_t van_vm_audio_write(van_vm *vm, const int16_t *pcm, size_t frames, uint32_t channels);
/* The host's battery: to the run in progress and to every later one (until
 * the first call the runs show boot.json's); 0, or -1 for a bad size */
int van_vm_battery_set(van_vm *vm, const van_vm_battery *battery);
/* finger_id > 0 touches the fingerprint sensor, 0 lifts the finger; 0, or
 * -1 without a run */
int van_vm_fingerprint_touch(van_vm *vm, int32_t finger_id);
/* The guest's keyboard (enum van_vm_keyboard) from now on: for the run in
 * progress, at once (or once its boot completed), and for its start's
 * later runs (a guest reboot); a later van_vm_start() takes
 * van_vm_host.keyboard again. It returns at once (any thread, a callback
 * too): a runtime thread reads and writes the guest setting, the last of
 * several calls winning, and a stop cancels a write in progress (so does
 * the end of a run that could not stop, FAILED with a vCPU left in the
 * kernel, which takes no change after it). 0, or -1 for another value */
int van_vm_set_keyboard(van_vm *vm, uint32_t keyboard);
/* The guest's notifications (enum van_vm_notifications) from now on: for
 * the run in progress, at once (or once its boot completed), and for its
 * start's later runs; a later van_vm_start() takes
 * van_vm_host.notifications again. ON needs the start's
 * van_vm_host.notification. It returns at once (any thread, a callback
 * too): a runtime thread installs, allows or removes the helper. 0, or -1
 * for another value or ON without the callback */
int van_vm_set_notifications(van_vm *vm, uint32_t notifications);
/* The user opened the host's copy of the guest's notification key (as
 * POSTED gave it): the guest is woken and the notification's content
 * intent fired as a tap in its shade fires it (a locked guest asks for the
 * unlock first); the outcome comes as VAN_VM_NOTIFICATION_OPENED. 0 when
 * it was passed to the helper's channel, -1 without a run, a channel or a
 * key */
int van_vm_notification_open(van_vm *vm, const char *key);

/* Bluetooth LE pushes (van_vm_host.bluetooth; ABI 9): any thread, copied,
 * never waiting for the guest; 0, or -1 without a run that has the host's
 * Bluetooth, or for a bad value. An advertisement of the scan (a size at
 * least this struct's; at most 31 bytes of name, UUIDs and data reach a
 * report and 31 its scan response: runtime/README.md, Bluetooth) */
int van_vm_bluetooth_advertisement(van_vm *vm, const van_vm_bt_advertisement *advertisement);
/* The peripheral connected (after bluetooth_connect on) with its whole GATT
 * database (count attributes, at most 65535) and its ATT MTU
 * (maximumWriteValueLength(.withoutResponse) + 3; 23..517); or, while
 * connected, its database changed */
int van_vm_bluetooth_connected(van_vm *vm, uint64_t peripheral, const van_vm_bt_attribute *attributes,
			       uint32_t count, uint32_t mtu);
/* The peripheral could not be connected, or its link ended (reason: enum
 * van_vm_bt_reason) */
int van_vm_bluetooth_disconnected(van_vm *vm, uint64_t peripheral, int32_t reason);
/* A GATT request's result: att_error 0, or the ATT error code (Core
 * Bluetooth's CBATTError codes; 0x0e, Unlikely Error, for any other
 * failure); a read's value (at most 512 bytes reach the guest) */
int van_vm_bluetooth_gatt_result(van_vm *vm, uint64_t peripheral, uint64_t request, int32_t att_error,
				 const uint8_t *value, size_t len);
/* A characteristic's notification or indication (the host confirmed it) */
int van_vm_bluetooth_notification(van_vm *vm, uint64_t peripheral, uint32_t attribute, const uint8_t *value,
				  size_t len);

/* The modem's calls (van_vm_host version 7; runtime/README.md, Host
 * bridges: calls). Any thread, a callback too; they return at once (the
 * modem takes them on the device models' event loop, the runtime log says
 * what it did). */
/* A simulated incoming call from number (NULL or "": an unknown caller; else
 * '+' and up to 20 digits, or up to 20 digits): it rings until the guest
 * answers or rejects it, or 30 s pass. 0 when it is passed to the modem
 * to ring, -1 without a run, without the virtual SIM registered
 * (van_vm_host.cellular 1, the guest's radio on), while another call rings
 * or is being set up, with 7 calls (the modem's state at this call), or
 * for a bad number; a change of the guest's in the moment before the
 * modem takes it still drops it (logged). */
int van_vm_modem_incoming_call(van_vm *vm, const char *number);
/* The host's call of hand-off id (enum van_vm_handoff_state): the guest's
 * call follows it; 0, or -1 without a run or for a bad state (an id the
 * guest has no call of is ignored, logged) */
int van_vm_modem_handoff_state(van_vm *vm, uint32_t id, int32_t state);
/* The guest's outgoing calls (enum van_vm_outgoing_calls) from now on: for
 * the run in progress at once and for its start's later runs (a later
 * van_vm_start() takes van_vm_host.outgoing_calls again); VAN_VM_OUTGOING_HOST
 * reaches the host only with the start's call_handoff (else the calls stay
 * simulated). 0, or -1 for another value */
int van_vm_modem_set_outgoing_calls(van_vm *vm, uint32_t outgoing);

/* ---- Native code (runtime/README.md, Native code) ---- */

/*
 * The runtime profiles the guest's hot code, makes native host code for its
 * pages (packs: Mach-O dylibs it signs with van_vm_host's native identity,
 * under <instance>/native), loads them and runs that code instead of the
 * engine's gadgets. Off by default. Any failure (no identity, a pack the
 * system refuses, low disk, a generator error) leaves the guest on gadgets
 * and is told in the status; none ends the run.
 */

/* van_vm_native_status.activity */
enum van_vm_native_activity {
	VAN_VM_NATIVE_OFF = 0,		/* off */
	VAN_VM_NATIVE_IDLE = 1,		/* on, no run in progress */
	VAN_VM_NATIVE_PROFILING = 2,	/* on, a run: its profile is collected, packs made when due */
	VAN_VM_NATIVE_GENERATING = 3,	/* a pack is being made */
	VAN_VM_NATIVE_LOADING = 4,	/* the packs are checked and loaded (before a run) */
};

/* van_vm_native_status.problem: the last failure (0: none) */
enum van_vm_native_problem {
	VAN_VM_NATIVE_OK = 0,
	VAN_VM_NATIVE_UNSUPPORTED = 1,		/* this build cannot load packs (the Simulator, Linux) */
	VAN_VM_NATIVE_NO_IDENTITY = 2,		/* no signing identity (an iPhone loads no ad hoc pack) */
	VAN_VM_NATIVE_IDENTITY_EXPIRED = 3,	/* the identity's certificate has expired */
	VAN_VM_NATIVE_IDENTITY_INVALID = 4,	/* its certificate cannot be read, or its key is not RSA */
	VAN_VM_NATIVE_REFUSED = 5,		/* the system refused a pack (its signature): deleted */
	VAN_VM_NATIVE_KILLED = 6,		/* loading a pack ended the process before: deleted */
	VAN_VM_NATIVE_DISK = 7,			/* not enough free disk */
	VAN_VM_NATIVE_GENERATOR = 8,		/* the generator or a pack's build failed */
	VAN_VM_NATIVE_IO = 9,			/* a pack could not be read or written */
	VAN_VM_NATIVE_NO_IMAGE = 10,		/* the instance's image cannot be read */
};

typedef struct van_vm_native_config {
	uint64_t size;		/* sizeof(struct van_vm_native_config) */
	uint32_t enabled;	/* 1 on, 0 off */
	uint32_t reserved;
	uint64_t budget;	/* bytes of packs per image, least recently used deleted past it; 0: 256 MiB */
} van_vm_native_config;

typedef struct van_vm_native_status {
	uint64_t size;			/* sizeof(struct van_vm_native_status), set by the caller */
	uint32_t enabled;
	int32_t activity;		/* enum van_vm_native_activity */
	int32_t problem;		/* enum van_vm_native_problem */
	uint32_t packs;			/* the image's packs on disk */
	uint32_t packs_loaded;		/* registered with the run in progress */
	uint32_t units;			/* guest pages with native code in the run in progress */
	uint64_t bytes;			/* the image's packs on disk */
	uint64_t budget;
	int64_t last_generation;	/* Unix s of the last pack made; 0: never */
	int64_t identity_expiry;	/* the signing certificate's end (Unix s); 0: none */
	uint64_t samples;		/* profile samples of the run in progress */
	uint64_t samples_covered;	/* of them, at a word native code covers */
	uint32_t hot_pages;		/* hot pages not covered yet */
	uint32_t reserved;
	uint64_t region_entries;	/* entries into native code of the run in progress */
	uint64_t sampling_ns;		/* the vCPUs' time taking profile samples in the run in progress */
	uint64_t pipeline_ns;		/* CPU time of the runtime's native-code thread in the run in progress */
	char error[256];		/* the last failure's reason (UTF-8; no name, no Team ID) */
} van_vm_native_status;

/* On or off, and the budget, from now on (on during a run: its packs load
 * and its profile starts at once; off: profiling and generation stop, the
 * native code loaded stays until the run ends); 0, or -1 for a bad config */
int van_vm_native_configure(van_vm *vm, const van_vm_native_config *config);
/* 0, or -1 for a size smaller than version 13's struct */
int van_vm_native_get_status(van_vm *vm, van_vm_native_status *status);
/* Makes a pack now from the run's profile so far (in the background; the
 * status follows it); -1 when off or without a run */
int van_vm_native_generate(van_vm *vm, char *error, size_t error_size);
/* Deletes the instance's packs (every image's); the run's native code is
 * unregistered (its code stays mapped until the run ends) */
int van_vm_native_forget(van_vm *vm, char *error, size_t error_size);

/* ---- The guest's files (runtime/README.md, The guest's files) ----
 *
 * The run's files through the guest's adbd over the board's vsock, as adb's
 * host side reaches them: adbd runs each operation as the shell user
 * (uid 2000), so it reaches what that user may read and write, the shared
 * storage (/storage/emulated/0, also named /sdcard) above all. Paths are
 * absolute guest paths in UTF-8 (the guest's bytes; "/sdcard" and below
 * name the storage; no "." or ".." components, at most 1024 bytes, a
 * push's folder somewhat less: adbd's limit holds its hidden file's path
 * and mode); the writes (push, mkdir, rename, remove) stay within the
 * storage, and the storage itself is never renamed or removed. Names the
 * storage refuses (" * : < > ? \ | and control characters) fail.
 *  - vm: the process's guest (one per process), not yet destroyed; the
 *    calls reach its run in progress.
 *  - A run in progress only: from the Android extension's start (its adbd
 *    answers once the guest's init started it: before that an operation
 *    fails with "the guest's adbd is not listening yet") to its stop, which
 *    cancels the operations in progress and the queued ones and waits for
 *    their end (they see the cancel within 50 ms; one that does not end
 *    within 10 s ends the process); without a run: -1, "the guest is not
 *    running" (a queued one then: "the guest stopped").
 *  - Two lanes per process (runtime/README.md, The guest's files: lanes).
 *    The quick operations (list, stat, space, mkdir, rename, the removal
 *    of anything but a folder) run at once, each on adb connections of its
 *    own, up to 4 at a time (another waits up to 30 s for a slot, then
 *    fails: "too many file operations of the guest at once"), never behind
 *    a transfer. The transfers (push, pull, install, the removal of a
 *    folder) run one at a time in the order of their calls (a removal
 *    takes its place at its call and gives it up once its lstat finds no
 *    folder): a later one waits for the ones before it (each bounded by
 *    its own waits), its progress called with VAN_VM_FILES_QUEUED while it
 *    waits; its cancel takes it out of the queue before it reached the
 *    guest. A transfer without progress (NULL, or a folder's removal) has
 *    no cancel and no deadline of its own in the queue: it waits as long
 *    as the ones ahead of it run, or until the run's stop.
 *  - The lanes are not ordered with each other: the caller keeps its quick
 *    operations off the paths of its running and queued transfers and the
 *    folders they are in. A rename of a push's folder (or of one above
 *    it) while it runs fails the push and leaves its hidden
 *    .van-partial-* file in the moved folder; an entry made at a push's
 *    target before its end is replaced by it (a folder there fails it).
 *  - Each wait for the guest is bounded: 30 s without progress (bytes or an
 *    answer; a long removal reports its progress), 30 minutes for pm
 *    install and for an install's copy of a guest file.
 *  - Threads: any but the callbacks' (van_vm_callbacks, van_vm_host); the
 *    calls wait for the guest. progress is called on the calling thread at
 *    least every 250 ms while the operation runs or waits in the
 *    transfers' queue, and once at its end; it
 *    must return at once (never wait for a thread that stops the guest);
 *    nonzero cancels the operation (a push's partial file and a pull's are
 *    removed; a file a push would replace stays as it was). A cancel
 *    during pm's install no longer waits for it: the guest's installer may
 *    still finish.
 *  - Errors: -1 and the reason (English) in error, which may be NULL.
 */

enum van_vm_file_type {
	VAN_VM_FILE_OTHER = 0,		/* a device, socket, pipe, a dangling link */
	VAN_VM_FILE_REGULAR = 1,
	VAN_VM_FILE_DIRECTORY = 2,
};

typedef struct van_vm_file {
	const char *name;	/* the entry's name, NUL-terminated (valid during the callback; stat: the last component) */
	uint32_t name_len;	/* its bytes */
	uint32_t type;		/* enum van_vm_file_type; a link's target's */
	uint32_t mode;		/* the entry's own st_mode (S_IFLNK for a link) */
	uint32_t symlink;	/* 1: a symbolic link (type, size and mtime its target's where the guest can stat it) */
	uint64_t size;		/* bytes */
	int64_t mtime;		/* seconds since 1970 */
} van_vm_file;

/* Phases of a long operation's progress */
enum van_vm_files_phase {
	VAN_VM_FILES_COPY = 0,		/* bytes copied of total */
	VAN_VM_FILES_INSTALL = 1,	/* pm install runs (no counts) */
	/* (ABI 8) a transfer waits for its turn: done the transfers ahead of
	 * it (the running one included), total 0; reported as soon as it has
	 * to wait, at each new place and every 250 ms */
	VAN_VM_FILES_QUEUED = 2,
};

/* Bytes done of total (0: unknown); nonzero cancels */
typedef int (*van_vm_files_progress)(void *opaque, uint32_t phase, uint64_t done, uint64_t total);

/* The folder's entries, without "." and "..", in the guest's order, each
 * to entry on the calling thread; a folder the shell user cannot read
 * fails with "no access" */
int van_vm_files_list(van_vm *vm, const char *dir, void (*entry)(void *opaque, const van_vm_file *file),
		      void *opaque, char *error, size_t error_size);
/* 1 with *out (links followed), 0 when nothing is at path, -1 */
int van_vm_files_stat(van_vm *vm, const char *path, van_vm_file *out, char *error, size_t error_size);
/* The bytes free for the shell user and in all on path's file system (df) */
int van_vm_files_space(van_vm *vm, const char *path, uint64_t *available, uint64_t *total, char *error,
		       size_t error_size);
/* A new folder; -1 when anything is at path or its parent is missing */
int van_vm_files_mkdir(van_vm *vm, const char *path, char *error, size_t error_size);
/* Renames or moves; -1 when anything is at to */
int van_vm_files_rename(van_vm *vm, const char *from, const char *to, char *error, size_t error_size);
/* Removes a file, or a folder with everything in it (a folder: a
 * transfer, in its turn) */
int van_vm_files_remove(van_vm *vm, const char *path, char *error, size_t error_size);
/* The host's file (host_path) to guest_path, created or replaced (its
 * folders made), with the host file's modification time: written to a
 * hidden .van-partial-* file in guest_path's folder and renamed over
 * guest_path at its end; a failed push removes it (also when the storage
 * refuses the name: "the storage refused the name"; one left by a run's
 * stop stays) */
int van_vm_files_push(van_vm *vm, const char *host_path, const char *guest_path, van_vm_files_progress progress,
		      void *opaque, char *error, size_t error_size);
/* The guest's file to host_path (written to host_path.partial, renamed
 * over host_path at its end) */
int van_vm_files_pull(van_vm *vm, const char *guest_path, const char *host_path, van_vm_files_progress progress,
		      void *opaque, char *error, size_t error_size);

/* flags of van_vm_install_apk(): this install's dexopt with the verify
 * compiler filter (pm install --dexopt-compiler-filter verify; before API
 * 35, which has no such option, pm compile -m verify -f after the install;
 * this package only, the guest's defaults unchanged): an install
 * whose dex2oat would not finish within installd's time limit on an
 * emulated CPU (runtime/README.md, The guest's files: big APKs). Before
 * API 35 it does not shorten the install itself, which takes the guest's
 * own filter: an install that compiles (an APK with a profile the level
 * reads) may still run to installd's limit (570 s) there */
#define VAN_VM_INSTALL_VERIFY 1u

typedef struct van_vm_install_result {
	uint64_t size;		/* sizeof(struct van_vm_install_result), set by the caller */
	char package[256];	/* the installed package (empty when it could not be told) */
	char version[128];	/* its versionName */
	char code[128];		/* the installer's failure code (INSTALL_FAILED_...), or empty */
	char message[1024];	/* pm install's text ("Success", "Failure [...]") or the runtime's reason */
	/* the installed package's dexopt status (pm art dump, on API 33 its
	 * dumpsys package: "verify", "speed-profile", ...; "run-from-apk":
	 * dex2oat did not finish), or empty */
	char dexopt[64];
} van_vm_install_result;

/* Installs an APK, replacing an installed version of it (pm install -r
 * -t): the host's file (host_path; pushed to /data/local/tmp) or a file of
 * the guest's (guest_path; copied there in the guest), one of them NULL;
 * the copy is removed either way. A host file with a baseline profile
 * that matches its code (assets/dexopt/baseline.prof) goes with the dex
 * metadata (.dm) made of it, for the guest's ART version, in one install
 * session, so the install's dexopt compiles its startup code
 * (speed-profile; with VAN_VM_INSTALL_VERIFY the guest's later background
 * dexopt does, and before API 35 the APK goes without it); a .dm the
 * guest refuses is left out (runtime/README.md,
 * The guest's files: baseline profiles). 0 when it installed, -1
 * otherwise (result->message says why, result->code is pm's code) */
int van_vm_install_apk(van_vm *vm, const char *host_path, const char *guest_path, uint32_t flags,
		       van_vm_files_progress progress, void *opaque, van_vm_install_result *result);

/* ---- adb on the network (runtime/README.md, adb on the network) ----
 *
 * A listener on a network address for computers on the same network
 * (adb connect <address>:<port>). The guest's adbd asks for no
 * authentication (the image sets ro.adb.secure=0), so the listener does
 * adb's authentication itself before a computer reaches it: a computer
 * whose key is trusted (trusted_keys, or allowed always since the start) is
 * in once it signed adb's token with that key; an unknown computer's key
 * is the host's to allow (key_request, then van_vm_adb_network_answer():
 * once, always, or deny), and once allowed the computer must sign a token
 * with that key as well. Only then its connection is relayed to the run's
 * adb forward (van_vm_options.adb_port). Connections from this host's own
 * addresses are refused (the guest's own network leaves through them)
 * unless the flags allow them; a denied computer, one whose question had
 * no answer within 120 s (EXPIRED), and an address with 5 failed attempts
 * within 60 s, is refused for 60 s; one key request at a time: another
 * unknown computer waits for its turn (one question per address, at most
 * 120 s) and is asked once the one before ended. While no run is in
 * progress connections are refused.
 *
 * The listener is the process's guest's, independent of its runs: started
 * any time after van_vm_create(), stopped by van_vm_adb_network_stop()
 * or van_vm_destroy(). Its callbacks run on its own thread and must return
 * at once; they may call van_vm_adb_network_answer(), _set_trusted() and
 * _get_info(), not _start() or _stop(). The strings they get are valid
 * during the call. No callback runs once van_vm_adb_network_stop()
 * returned; a key request in progress then ends (GONE) before it does. */

/* 1: the first */
#define VAN_VM_ADB_NETWORK_VERSION 1u

/* The most trusted keys van_vm_adb_network.trusted_keys and
 * van_vm_adb_network_set_trusted() take */
#define VAN_VM_ADB_NETWORK_MAX_TRUSTED 64u

/* van_vm_adb_network_start()'s and _set_trusted()'s failures */
#define VAN_VM_ADB_NETWORK_E_OTHER (-1)	/* a bad option, no listener, a system call */
#define VAN_VM_ADB_NETWORK_E_PORTS (-2)	/* no free port (5555..5585, or the port asked for) */
#define VAN_VM_ADB_NETWORK_E_ADDRESS (-3)	/* the address is not one of this host's */
#define VAN_VM_ADB_NETWORK_E_KEYS (-4)	/* a bad trusted key, or more than VAN_VM_ADB_NETWORK_MAX_TRUSTED */

/* van_vm_adb_network.flags */
/* also take computers at this host's own addresses (a test on this host) */
#define VAN_VM_ADB_NETWORK_THIS_HOST 1u

enum van_vm_adb_answer {
	VAN_VM_ADB_DENY = 0,
	VAN_VM_ADB_ALLOW_ONCE = 1,	/* this connection */
	VAN_VM_ADB_ALLOW_ALWAYS = 2,	/* and its later ones, until the listener stops (the host keeps the key) */
};

enum van_vm_adb_request_end {
	VAN_VM_ADB_REQUEST_CONNECTED = 0,	/* allowed, and the computer signed with the key: it is in */
	VAN_VM_ADB_REQUEST_DENIED = 1,	/* its address is refused for 60 s */
	VAN_VM_ADB_REQUEST_GONE = 2,	/* the computer left or did not sign, or the listener stopped */
	VAN_VM_ADB_REQUEST_EXPIRED = 3,	/* no answer within 120 s: its address is refused for 60 s, as after a denial */
};

/* How a computer that is in got in (van_vm_adb_connection.entry) */
enum van_vm_adb_entry {
	VAN_VM_ADB_ENTRY_TRUSTED_KEY = 0,	/* a trusted key (trusted_keys, or allowed always earlier) */
	VAN_VM_ADB_ENTRY_ALLOWED_ONCE = 1,	/* allowed for this connection */
	VAN_VM_ADB_ENTRY_ALLOWED_ALWAYS = 2,	/* allowed always with this connection */
};

typedef struct van_vm_adb_key_request {
	uint64_t id;			/* for van_vm_adb_network_answer() */
	const char *key;		/* base64, as adbkey.pub's first word */
	const char *comment;		/* the computer's "user@host" (printable ASCII, others '?'; up to 128 bytes; may be empty) */
	const char *fingerprint_md5;	/* "AB:CD:...", the key's MD5 as Android's prompt shows it */
	const char *fingerprint_sha256;	/* 64 lower-case hex digits */
	const char *peer;		/* "<IPv4>:<port>" of the computer */
} van_vm_adb_key_request;

typedef struct van_vm_adb_network {
	uint64_t size;			/* sizeof(struct van_vm_adb_network) */
	uint32_t version;		/* VAN_VM_ADB_NETWORK_VERSION */
	uint32_t flags;			/* VAN_VM_ADB_NETWORK_* */
	/* the IPv4 address to listen on (the Wi-Fi's); NULL or "0.0.0.0": every interface */
	const char *address;
	/* 0: 5555, or the next free port up to 5585; else this port */
	uint32_t port;
	uint32_t reserved;
	/* NULL-terminated keys the host trusts, as adbkey.pub's lines (a
	 * comment after the key is ignored); NULL: none */
	const char *const *trusted_keys;
	void *opaque;			/* first argument of each callback */
	/* an unknown computer asks: answer later from any thread. NULL: deny every one */
	void (*key_request)(void *opaque, const van_vm_adb_key_request *request);
	/* the request ended (enum van_vm_adb_request_end) */
	void (*request_ended)(void *opaque, uint64_t id, int32_t end);
	/* connections came or went (van_vm_adb_network_get_info()) */
	void (*changed)(void *opaque);
	/* a line of the listener's log (no newline); NULL: none */
	void (*log)(void *opaque, const char *line);
} van_vm_adb_network;

typedef struct van_vm_adb_network_info {
	uint64_t size;			/* sizeof(struct van_vm_adb_network_info), set by the caller */
	int32_t listening;		/* 1 while started */
	uint32_t port;
	char address[64];		/* the address it listens on ("0.0.0.0": every interface) */
	uint32_t connections;		/* computers in (relayed to adbd) */
	uint32_t handshakes;		/* computers authenticating, waiting for an answer, or denied */
	uint64_t accepted;		/* since the start */
	uint64_t refused;
} van_vm_adb_network_info;

/* A computer that is in (van_vm_adb_network_connections()) */
typedef struct van_vm_adb_connection {
	uint64_t id;			/* for van_vm_adb_network_disconnect() */
	int32_t entry;			/* enum van_vm_adb_entry */
	uint32_t reserved;
	char peer[32];			/* "<IPv4>:<port>" */
	char fingerprint_md5[48];	/* "AB:CD:..." */
	char comment[132];		/* its "user@host" when it asked (as van_vm_adb_key_request.comment); "" for a trusted key */
} van_vm_adb_connection;

/* Starts the listener (stopping one that runs): 0, or a negative
 * VAN_VM_ADB_NETWORK_E_* with the reason */
int van_vm_adb_network_start(van_vm *vm, const van_vm_adb_network *options, char *error, size_t error_size);
/* Stops it: every computer's connection closes */
void van_vm_adb_network_stop(van_vm *vm);
/* The answer to a key request (enum van_vm_adb_answer); 0, or -1 when it
 * is not the request in progress (it ended, or was answered) */
int van_vm_adb_network_answer(van_vm *vm, uint64_t id, int32_t answer);
/* Replaces the trusted keys (as van_vm_adb_network.trusted_keys): a
 * computer let in by a key no longer among them is disconnected; 0, or a
 * negative VAN_VM_ADB_NETWORK_E_* with the reason (nothing changed;
 * E_OTHER without a listener) */
int van_vm_adb_network_set_trusted(van_vm *vm, const char *const *keys, char *error, size_t error_size);
/* 0 (listening 0 without a listener), or -1 for a bad size */
int van_vm_adb_network_get_info(van_vm *vm, van_vm_adb_network_info *info);
/* The computers in, in the order they came: up to `capacity` entries of
 * entry_size (sizeof(van_vm_adb_connection)) bytes into `out`; their
 * count (0 without a listener; it may be more than capacity), or -1 for a
 * bad entry_size */
int van_vm_adb_network_connections(van_vm *vm, van_vm_adb_connection *out, uint32_t capacity, size_t entry_size);
/* Disconnects a computer that is in; 0, or -1 when none has the id */
int van_vm_adb_network_disconnect(van_vm *vm, uint64_t id);

#ifdef __cplusplus
}
#endif

#endif /* VAN_VM_H */
