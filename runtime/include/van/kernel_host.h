/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The host of the freestanding kernel (runtime/README.md, "The
 * freestanding kernel"): loads the image into a window it reserves, fills
 * the bridge table (van/kernel_bridge.h) with the runtime's implementation
 * (memory, time, the engine, the device runtime) and runs the kernel on
 * vCPU threads of its own, one per vCPU. A C ABI, for the launchers
 * (van-kernel, van-run) and the in-process guest of an application
 * (van/vm.h).
 */
#ifndef VAN_KERNEL_HOST_H
#define VAN_KERNEL_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct van_kernel_host_options {
	uint64_t size;			/* sizeof(struct van_kernel_host_options) */
	const char *image;		/* path of the kernel image (ELF) */
	const char *cmdline;		/* the kernel command line */
	/*
	 * The host page size the bridge enforces: 0 for the host's own; a
	 * larger power of two (16384) makes the bridge refuse every mapping
	 * that is not in whole pages of that size, as an Apple host does.
	 */
	uint64_t host_page_size;
	uint64_t vmalloc_size;		/* bytes of kernel virtual area; 0: the default (4 GiB) */
	/*
	 * The stall watchdog's threshold in ms: 0 for the default (10 s),
	 * UINT64_MAX for no watchdog. A stall is an interrupt the host raised
	 * that the kernel has not taken (the pending word stayed nonzero), or
	 * a vCPU that has not called the clock, the timer, the idle wait or
	 * ended an engine run, for that long; the host logs it
	 * ("van-kernel: stall: ...") with samples of the vCPU's registers and
	 * frame chain, again every minute while it lasts.
	 */
	uint64_t stall_ms;
	/* vCPUs the bridge offers the kernel: 0 for 1, at most VAN_BRIDGE_MAX_CPUS */
	uint64_t vcpus;
	/*
	 * The host's and the kernel's log lines (the bridge's log, the host's
	 * "van-kernel: " lines), whole lines with their newline, from any
	 * thread, also from a vCPU's signal handler (the kernel's fault hook
	 * may log), and after the run returned while a vCPU of it still runs
	 * (van_kernel_host_running()): write them at once (write(2)), take no
	 * lock. NULL: standard error.
	 */
	void (*log)(void *opaque, const char *text, uint64_t len);
	void *log_opaque;
	/*
	 * Nonzero: the window below 2^39 as on an iPhone, whose address space
	 * ends there (from 2^38 up, 1 GiB aligned; the kernel's user address
	 * space ends at it: van/kernel_bridge.h), also where there is room from
	 * 1 TiB up. 0: from 1 TiB up, and below 2^39 only where the host has
	 * no room there (runtime/README.md, The freestanding kernel).
	 */
	uint64_t low_window;
	/*
	 * The in-process guest's native-code pipeline (a
	 * van::runtime::native::Hooks of runtime/src/native_hooks.h; README.md,
	 * Native code), or NULL: the host tells it the engine's creation, maps
	 * the guest pc of every IRQ and budget exit to its frame while it
	 * samples, and tells it frames the guest writes code in or the kernel
	 * frees or writes, and the run's end.
	 */
	void *native;
};

/*
 * The vCPU count a launcher offers by default: 4 where the host has at
 * least 4 cores of any kind (Darwin: its physical cores, hw.physicalcpu,
 * performance and efficiency cores alike; Linux: its online CPUs), else 1
 */
uint64_t van_kernel_host_default_vcpus(void);

/* van_kernel_host_run() of a kernel that left on van_kernel_host_request_stop() */
#define VAN_KERNEL_HOST_STOPPED 257ll

/*
 * Runs the kernel in this process until it ends: returns the kernel's halt
 * status (0..255), VAN_BRIDGE_REBOOT (256) when the guest asked for a
 * reboot, or VAN_KERNEL_HOST_STOPPED (257) after a stop request; -1 with a
 * reason in error when the image cannot run, and when the kernel ended in
 * its fatal end (a panic: "the kernel panicked: <its message>"; the run
 * ended as a stop ends it, and the process may run a kernel again; a fatal
 * end inside an engine run ends the process). When it returns, the device
 * runtime has stopped and is gone and the window's RAM is freed (none of
 * it in the process's footprint; the files area and the virtual area
 * reserved again), so it may be called again in the same process (an
 * in-process reboot, another boot after a stop), one run at a time: the
 * window is reused when the image, the host page and the placement
 * (low_window) are the same and its reservation holds the run's memory
 * layout (RAM, files area and virtual area from the window's base, together
 * no larger than the layout it was reserved for: less RAM keeps it), RAM
 * made anew and the image's writable segments placed again; a run whose
 * layout does not fit reserves a new window (the old one stays reserved).
 * The calling thread runs with the synchronous fault signals (SIGSEGV,
 * SIGBUS, SIGILL, SIGFPE, SIGTRAP) unblocked until the call returns, which
 * restores its signal mask.
 */
int64_t van_kernel_host_run(const struct van_kernel_host_options *options,
			    char *error, size_t error_size);

/*
 * On Darwin the host's reservations without access (each window and the
 * parts of it reserved again) carry this VM tag,
 * VM_MEMORY_APPLICATION_SPECIFIC_1 ("Application Specific 1" in vmmap),
 * so a count of the process's regions can tell them from the allocator's
 */
#define VAN_KERNEL_HOST_DARWIN_VM_TAG 240

/*
 * Asks the running kernel to stop (any thread): every vCPU parks at its
 * next idle wait, engine run or timer change, where it holds no host
 * lock, and once all of them are parked at once each leaves the kernel
 * (runtime/README.md, The freestanding kernel); the host then stops the
 * device runtime (Runtime::stop(): the extensions, the device threads, the
 * board, disk flushes); the guest gets no shutdown (a power cut for its
 * file systems). 0, or -1 when no kernel runs. The kernel's state is
 * discarded. A run whose vCPUs did not all leave within 30 s returns -1
 * and the process runs no kernel again.
 */
int van_kernel_host_request_stop(void);

/* van_kernel_host_pause()'s failures; the kernel runs on as before */
#define VAN_KERNEL_HOST_PAUSE_E_NO_RUN (-1)	/* no kernel runs (before a run, between two, after) */
#define VAN_KERNEL_HOST_PAUSE_E_STARTING (-2)	/* the run's kernel has not been entered yet */
#define VAN_KERNEL_HOST_PAUSE_E_STOPPING (-3)	/* a stop was asked for (a request, the kernel's fatal end) */
#define VAN_KERNEL_HOST_PAUSE_E_ENDING (-4)	/* the run ends by itself: its vCPUs left (a halt, a reboot) */
#define VAN_KERNEL_HOST_PAUSE_E_TIMEOUT (-5)	/* not every vCPU parked at once within timeout_ms */

/*
 * Pauses the running kernel (any thread): every vCPU parks at its next idle
 * wait, engine run or timer change, as for a stop, and once all of them are
 * parked at once they stay there, running no kernel code, until
 * van_kernel_host_resume() (runtime/README.md, The freestanding kernel);
 * meanwhile the guest's monotonic clock stands still, the platform timer is
 * disarmed and the heartbeat and the stall watchdog wait. Waits at most
 * timeout_ms for every vCPU to park: 0 once paused (also when it was
 * already); else a VAN_KERNEL_HOST_PAUSE_E_* code with the reason in error
 * ("no kernel runs", "the kernel has not started", "the kernel is
 * stopping", "the run ends by itself", "N of M vCPUs parked at once within
 * T ms"), and the kernel runs on as before. The device runtime is not
 * paused (its caller's: the in-process guest pauses its loops). A stop
 * request while paused ends the run as from running (the vCPUs leave at
 * their stop points). One call at a time with van_kernel_host_resume()
 * (they serialize).
 */
int van_kernel_host_pause(uint64_t timeout_ms, char *error, size_t error_size);

/*
 * Ends a pause (any thread): the time since the pause is suspended time,
 * which the guest's monotonic clock leaves out and the kernel adds to its
 * boot and real-time clocks (VAN_BRIDGE_PENDING_RESUMED), the timer is
 * armed again and the vCPUs run on. 0, also when nothing was paused.
 */
int van_kernel_host_resume(void);

/* Nonzero while the kernel is paused (any thread) */
int van_kernel_host_paused(void);

/*
 * Nonzero while a run is in progress, and for the rest of the process after
 * a run that returned with a vCPU that never left the kernel (any thread):
 * that vCPU's carrier may still run kernel code and call the run's log sink
 * (options.log with log_opaque), and no kernel runs again. 0 otherwise:
 * every carrier of the last run ended, and nothing calls its log sink.
 */
int van_kernel_host_running(void);

/*
 * The window calls of the kernel (the bridge's mem_map, mem_unmap,
 * mem_protect and mem_discard) and how many of them the host refused (an
 * address, offset or length not in whole host pages, or outside its
 * range: a kernel bug). The host logs each of the first 16 refusals as it
 * happens ("van-kernel: refused <call>(...)") and the totals when the
 * kernel returns ("van-kernel: window calls: N map, N unmap, N protect,
 * N discard; N refused").
 */
struct van_kernel_host_stats {
	uint64_t size;			/* sizeof(struct van_kernel_host_stats), set by the caller */
	uint64_t maps;
	uint64_t unmaps;
	uint64_t protects;
	uint64_t discards;
	uint64_t refused;
	uint64_t stalls;		/* stalls the watchdog reported */
	/*
	 * The image offset (link address) of the innermost kernel frame of
	 * the last stall's first sample, or UINT64_MAX
	 */
	uint64_t stall_pc;
	/*
	 * Suspensions of the host process the guest's clock left out (each a
	 * gap of more than a second in the host's monotonic clock that no
	 * thread of the process saw), and the bridge's time_suspended in ns:
	 * those and the host system's sleep, which the kernel adds to its
	 * boot and real-time clocks as time asleep
	 */
	uint64_t suspensions;
	uint64_t suspended_ns;
	/*
	 * vCPU 0's last hint (VAN_BRIDGE_HINT_*; UINT64_MAX before one) and
	 * how often the vCPU threads' scheduling classes changed for one
	 */
	uint64_t vcpu_hint;
	uint64_t qos_changes;
	/*
	 * The host system's sleep in suspended_ns (its growth in the host's
	 * continuous clock less the monotonic one, which does not count it):
	 * how many steps were found and their total in ns
	 */
	uint64_t sleeps;
	uint64_t slept_ns;
	/*
	 * vCPUs: how many the bridge offered and the kernel started (vCPU 0
	 * included); TLB shootdowns (engine_flush_tlb() calls) and the engine
	 * runs of other vCPUs they stopped
	 */
	uint64_t vcpus;
	uint64_t vcpus_started;
	uint64_t shootdowns;
	uint64_t shootdown_stops;
	/*
	 * Pauses (van_kernel_host_pause() to its resume or the run's end) of
	 * the process and their host time in ns (in suspended_ns); the vCPUs'
	 * engine runs of guest code in the run in progress or the last one
	 */
	uint64_t pauses;
	uint64_t paused_ns;
	uint64_t engine_runs;
	/*
	 * The vCPUs parked at their stop points for a pause now (every vCPU
	 * in the kernel while paused)
	 */
	uint64_t pause_parked;
};

/*
 * Fills out with the counts of the run in progress or the last one (the
 * suspensions and the system's sleep: of the process) (any thread); 0, or
 * -1 for a bad size
 */
int van_kernel_host_get_stats(struct van_kernel_host_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* VAN_KERNEL_HOST_H */
