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
 * the same process.
 *
 * Threads: the functions may be called from any thread. The callbacks run
 * on the guest's threads (the boot thread, the renderer's frame thread,
 * the pipe services' thread), with the synchronous fault signals (SIGSEGV,
 * SIGBUS, SIGILL, SIGFPE, SIGTRAP) unblocked; they must return quickly and
 * must not call van_vm_stop() or van_vm_destroy().
 */
#ifndef VAN_VM_H
#define VAN_VM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_VM_ABI_VERSION 2u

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
	/* NULL-terminated "<key>=<value>" lines added to the runtime's option file */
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
/* Boots on a thread of its own and returns at once; -1 when it runs already */
int van_vm_start(van_vm *vm, char *error, size_t error_size);
/* Stops the guest (see above), waiting up to timeout_ms: 0 when it is
 * stopped, -1 when it still runs (it stops later) */
int van_vm_stop(van_vm *vm, uint32_t timeout_ms);
/* Stops it (up to 30 s) and frees it; a guest that did not stop is left
 * to end on its own (its RAM goes when its run ends) */
void van_vm_destroy(van_vm *vm);
int van_vm_get_info(van_vm *vm, van_vm_info *info);

/* Input to the guest's virtio touchscreen and keyboard (-1 without a run
 * or for a key the stock layout does not have) */
int van_vm_touch(van_vm *vm, const van_vm_touch_point *points, uint32_t count);
/* Lifts every finger */
int van_vm_release_touches(van_vm *vm);
/* A Linux key code (KEY_*: the stock qwerty2.kl's) down (1) or up (0) */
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

#ifdef __cplusplus
}
#endif

#endif /* VAN_VM_H */
