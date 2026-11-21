/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The host bridge between the User-Mode Linux kernel and the runtime: the C
 * ABI the kernel's host-side object (arch/arm64/um/os-Linux/van-host.c)
 * calls. The runtime owns the board (device models, the device tree, the
 * interrupt controller's state, device memory); the kernel owns physical
 * memory, its drivers and its irqchip. runtime/README.md states the
 * contract.
 *
 * Versioning: VAN_UM_HOST_ABI_VERSION changes whenever a function, a
 * structure layout or a meaning here changes. van_um_host_init() refuses a
 * caller of another version, and the kernel refuses a runtime whose
 * van_um_host_abi_version() differs, so a mismatched pair never boots.
 *
 * Threads: every function is called on the kernel's host thread (UML is
 * uniprocessor) with the kernel's signals disabled, except where noted.
 * None of them runs kernel code, and none waits for the guest; device
 * handlers may block briefly on a device lock held by a runtime thread.
 */
#ifndef VAN_UM_HOST_H
#define VAN_UM_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_UM_HOST_ABI_VERSION 2u

/* ---- lifecycle ---- */

/* van_um_host_init_args.mode: the kernel's userspace mode */
#define VAN_UM_MODE_ENGINE	0u
#define VAN_UM_MODE_PTRACE	1u
#define VAN_UM_MODE_SECCOMP	2u

struct van_um_host_init_args {
	uint32_t abi_version;	/* the caller's VAN_UM_HOST_ABI_VERSION */
	uint32_t size;		/* sizeof(struct van_um_host_init_args) */
	const char *options;	/* path of the runtime option file (vanrt=) */
	void *ram_host;		/* host address of guest-physical address 0 */
	uint64_t ram_size;	/* bytes of RAM from guest-physical 0 (physmem) */
	uint32_t page_size;	/* the guest page size */
	uint32_t mode;		/* VAN_UM_MODE_* */
};

/* The runtime's VAN_UM_HOST_ABI_VERSION. Any thread, any time. */
uint32_t van_um_host_abi_version(void);

/*
 * Reads the option file (and the boot.json it names), registers RAM with
 * the device models and builds the board and its device tree. Starts no
 * thread. Called once, early in setup_arch(), before the kernel's
 * allocator is up. Returns 0, or -1 with a NUL-terminated reason in error.
 */
int van_um_host_init(const struct van_um_host_init_args *args, char *error, size_t error_size);

/* The board's flattened device tree (version 17), valid until stop. */
const void *van_um_host_dtb(size_t *size);

/*
 * Starts the runtime's threads (device workers, host forwards). Called once
 * the kernel's allocator is up and before any driver probes. Returns 0 or
 * -1 with a reason.
 */
int van_um_host_start(char *error, size_t error_size);

/*
 * Clean shutdown: stops the threads, flushes and closes the backends,
 * destroys the board. Called from the kernel's exit path; idempotent.
 */
void van_um_host_stop(void);

/* ---- MMIO-call bus ---- */

struct van_um_host_region {
	uint64_t base;		/* guest-physical base of a device register window */
	uint64_t size;
	const char *name;	/* valid until stop */
};

/* The board's register windows, in ascending address order. */
uint32_t van_um_host_mmio_region_count(void);
int van_um_host_mmio_region(uint32_t index, struct van_um_host_region *out);

/*
 * ioremap(): a handle for [phys, phys + size) when the range lies inside
 * one register window (0), else -1. Accesses take an offset from phys.
 */
int van_um_host_mmio_map(uint64_t phys, uint64_t size, uint64_t *handle);

/*
 * readb/w/l/q, writeb/w/l/q: size is 1, 2, 4 or 8, values little-endian in
 * the low bytes. A bad handle, size or range reads all ones and drops the
 * write.
 */
uint64_t van_um_host_mmio_read(uint64_t handle, uint64_t offset, uint32_t size);
void van_um_host_mmio_write(uint64_t handle, uint64_t offset, uint32_t size, uint64_t value);

/* ---- interrupts (the van,uml-intc irqchip) ---- */

#define VAN_UM_IRQ_LEVEL	0u	/* DT flag 4: pending while asserted */
#define VAN_UM_IRQ_EDGE		1u	/* DT flag 1: latched until ack */

/* Lines of the controller (hwirq numbers are GIC INTIDs below this). */
uint32_t van_um_host_irq_count(void);

/*
 * The read end of the kick pipe (non-blocking). It becomes readable when a
 * line becomes pending while unmasked (from any runtime thread); the kernel
 * registers it as a SIGIO interrupt source.
 */
int van_um_host_irq_fd(void);

/* Empties the kick pipe; call before scanning for pending lines. */
void van_um_host_irq_drain(void);

/* Lowest pending unmasked line >= from, or -1. */
int32_t van_um_host_irq_next(uint32_t from);

void van_um_host_irq_mask(uint32_t line);
/* Unmasks; a line that is pending already kicks again. */
void van_um_host_irq_unmask(uint32_t line);
/* Clears an edge latch (level lines stay pending while asserted). */
void van_um_host_irq_ack(uint32_t line);
/*
 * Latches the line again (the kernel resends an edge it took while the
 * line was disabled); it kicks if unmasked. 0, or -1 for a bad line.
 */
int van_um_host_irq_retrigger(uint32_t line);
/* VAN_UM_IRQ_LEVEL or VAN_UM_IRQ_EDGE; 0, or -1 for a bad line or type. */
int van_um_host_irq_set_trigger(uint32_t line, uint32_t trigger);

/* ---- device memory (guest-physical memory outside RAM) ---- */

#define VAN_UM_PROT_READ	1u
#define VAN_UM_PROT_WRITE	2u
#define VAN_UM_PROT_EXEC	4u

struct van_um_host_devmem {
	void *host;		/* host address of the 4 KiB page that holds phys */
	uint64_t size;		/* bytes valid from host on (a page or more) */
	int32_t fd;		/* a file that backs it (for host processes), or -1 */
	uint32_t prot;		/* VAN_UM_PROT_* the device allows; 0: no block */
	uint64_t fd_offset;	/* offset of host in fd */
};

/*
 * The host memory behind the device-memory page holding phys: 0, or -1
 * when phys lies outside every device-memory area. Inside an area a page
 * that no block backs has prot 0 and host NULL; fd (when not -1) and
 * fd_offset then name a file mapping whose every access is SIGBUS, so a
 * host process that maps the page faults on it as the engine does. Host
 * memory without a file (a renderer's) has its host address and prot and
 * that same SIGBUS file: host processes cannot share it. A block's host
 * memory reads as zero when it is mapped and again once it is unmapped.
 */
int van_um_host_devmem_lookup(uint64_t phys, struct van_um_host_devmem *out);

/*
 * Increases whenever device memory is mapped or unmapped. A kernel that
 * cached translations of device memory (the engine's TLB, host mappings in
 * the ptrace and seccomp modes' processes, which may predate the block)
 * drops them when it changes, before userspace runs again. Any thread.
 */
uint64_t van_um_host_devmem_generation(void);

/*
 * Files that back device memory, block and fault backing alike, for host
 * processes that map it (UML's ptrace-mode stubs inherit them). Writes up
 * to max descriptors; returns how many there are.
 */
uint32_t van_um_host_devmem_fds(int32_t *fds, uint32_t max);

/*
 * Engine mode, around every run of userspace on the engine: enter() just
 * before it (page tables synced, the kernel's signals disabled) returns the
 * generation the run sees, and the kernel drops the engine's TLB when that
 * differs from the previous run's; leave() just after it. Host memory that
 * is not the runtime's (a renderer's) may be freed once it is removed: the
 * runtime's removal waits until no run that may still reach it through
 * the TLB is in progress. Kernel's thread only.
 */
uint64_t van_um_host_devmem_enter(void);
void van_um_host_devmem_leave(void);

#ifdef __cplusplus
}
#endif

#endif /* VAN_UM_HOST_H */
