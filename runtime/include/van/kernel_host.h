/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The host of the freestanding kernel (runtime/README.md, "The
 * freestanding kernel"): loads the image into a window it reserves, fills
 * the bridge table (van/kernel_bridge.h) with the runtime's implementation
 * (memory, time, the engine, the device runtime) and runs the kernel on
 * vCPU threads of its own, one per vCPU. A C ABI, for the launcher
 * (van-kernel) and, later, the application.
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
};

/*
 * Runs the kernel once, in this process: returns the kernel's halt status
 * (0..255) or VAN_BRIDGE_REBOOT (256) when the guest asked for a reboot,
 * which needs a fresh process (the launcher executes itself again); -1
 * with a reason in error when the image cannot run. Called once per
 * process.
 */
int64_t van_kernel_host_run(const struct van_kernel_host_options *options,
			    char *error, size_t error_size);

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
};

/* Fills out with the counts so far (any thread); 0, or -1 for a bad size */
int van_kernel_host_get_stats(struct van_kernel_host_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* VAN_KERNEL_HOST_H */
