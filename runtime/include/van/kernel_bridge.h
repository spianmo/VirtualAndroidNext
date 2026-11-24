/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The bridge table of the freestanding kernel (CONFIG_UML_FREESTANDING):
 * the only interface between the kernel image and its host. The host (the
 * runtime's loader, runtime/README.md) maps the image into a window it
 * reserved, fills a struct van_bridge and calls the image's single entry
 * point, van_kernel_entry(), on the thread that becomes the kernel's vCPU
 * 0, which starts the other vCPUs through the table. The kernel links no C library and makes no system call; everything it
 * gets from the host goes through this table. The kernel side includes
 * this header too (arch/um/os-bridge/), so it uses no type but the
 * fixed-width integers.
 *
 * Darwin ABI rules hold for every slot, because the kernel is built for
 * AAPCS64 and the host may be Darwin: arguments and results are 64-bit
 * scalars or pointers (Darwin's caller extends arguments narrower than 32
 * bits to 32 bits and AAPCS64's does not, and in neither ABI are the upper
 * 32 bits of a 32-bit argument defined), never variadic (Darwin passes
 * variadic arguments on the stack), and every structure the table names
 * holds only 64-bit members. x18 belongs to the host. Errors are negative
 * Linux errno values.
 *
 * Versioning: VAN_BRIDGE_ABI_VERSION changes whenever a slot, a structure,
 * a constant or a meaning here changes. The kernel refuses a table of
 * another version or a smaller size, and the host refuses an image whose
 * van_bridge_abi note names another version.
 *
 * Threads: the kernel runs on the host's vCPU threads (carriers), one per
 * vCPU: van_kernel_entry() on vCPU 0's, vcpu_start() starts the others.
 * It calls every slot on one of them; a slot that takes a vCPU number cpu
 * acts on that vCPU and is called on its thread, unless the slot says
 * otherwise. The host calls into the kernel only through the callbacks
 * the kernel registers (the engine's page provider, inside engine_run(),
 * and the fault hook, from the host's handler of a synchronous fault in
 * kernel code), each on the thread of the vCPU it concerns and with that
 * vCPU's number, and never asynchronously: interrupts are bits the host
 * (or the kernel, for another vCPU) sets in the vCPU's pending word, which
 * the kernel polls (when it enables interrupts, in cpu_relax(), at
 * voluntary preemption points, after an engine run, after idle_wait()).
 */
#ifndef VAN_KERNEL_BRIDGE_H
#define VAN_KERNEL_BRIDGE_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_BRIDGE_ABI_VERSION	5ull
#define VAN_BRIDGE_MAGIC	0x4744495242524156ull	/* "VANBRIDG" */

/*
 * The image's ELF note (in a PT_NOTE segment): name VAN_BRIDGE_NOTE_NAME,
 * type VAN_BRIDGE_NOTE_ABI, a 4-byte descriptor holding the
 * VAN_BRIDGE_ABI_VERSION the kernel was built with.
 */
#define VAN_BRIDGE_NOTE_NAME	"VirtualAndroidNext"
#define VAN_BRIDGE_NOTE_ABI	1

/*
 * The kernel's user address space is [0, user top): the window's base
 * rounded down to VAN_BRIDGE_USER_TOP_ALIGN, at most VAN_BRIDGE_USER_TOP_MAX
 * (the 39-bit user address space of the stock arm64 Android kernels). A
 * window at or above 2^39 leaves userspace all of it; a host whose address
 * space ends lower (an iPhone's ends at 2^39) places the window below, at
 * or above VAN_BRIDGE_USER_TOP_MIN.
 */
#define VAN_BRIDGE_USER_TOP_MAX		(1ull << 39)
#define VAN_BRIDGE_USER_TOP_MIN		(1ull << 38)
#define VAN_BRIDGE_USER_TOP_ALIGN	(1ull << 30)

/* van_kernel_entry() results */
#define VAN_BRIDGE_REBOOT	256ll	/* the guest asked for a reboot */
/* 0..255: the guest halted or powered off with this exit status */
/* negative: the kernel refused the table (-errno) */

/*
 * Pending bits (host threads set them; the kernel takes them). The device
 * interrupt and the resume after a suspension go to vCPU 0, the timer bits
 * to the vCPU whose timer expired. Bits 16..31 belong to the kernel
 * (VAN_BRIDGE_PENDING_KERNEL): it raises its own interrupts between vCPUs
 * there and kicks the target; the host never sets or clears those bits and
 * treats them as its own (a nonzero word wakes the vCPU).
 */
#define VAN_BRIDGE_PENDING_TIMER	0x1ull	/* the timer expired */
#define VAN_BRIDGE_PENDING_TIMER_USER	0x2ull	/* ... while the vCPU ran guest code */
#define VAN_BRIDGE_PENDING_DEVICE	0x4ull	/* a device interrupt line became pending */
/* the host was suspended: time_suspended() grew */
#define VAN_BRIDGE_PENDING_RESUMED	0x8ull
#define VAN_BRIDGE_PENDING_KERNEL	0x00000000ffff0000ull	/* the low 32 bits hold every bit */

/*
 * vCPUs: the host offers ncpus of them (1 to VAN_BRIDGE_MAX_CPUS); vCPU n's
 * pending word is pending[n * VAN_BRIDGE_PENDING_STRIDE], a cache line of
 * an Apple core (128 bytes) apart from the next one's
 */
#define VAN_BRIDGE_MAX_CPUS		64ull
#define VAN_BRIDGE_PENDING_STRIDE	16ull

/*
 * vcpu_hint(): what the vCPU runs, for the host's scheduling of its thread
 * (on Darwin its QoS class). The nice value is in the low byte (nice + 20,
 * 0..39), then the scheduling policy and the class of the task's cpuset
 * (Android's cpusets, by name).
 */
#define VAN_BRIDGE_HINT_NICE_MASK		0xffull
#define VAN_BRIDGE_HINT_POLICY_SHIFT		8
#define VAN_BRIDGE_HINT_POLICY_MASK		(0xfull << VAN_BRIDGE_HINT_POLICY_SHIFT)
#define VAN_BRIDGE_HINT_POLICY_NORMAL		0ull	/* SCHED_NORMAL */
#define VAN_BRIDGE_HINT_POLICY_BATCH		1ull	/* SCHED_BATCH */
#define VAN_BRIDGE_HINT_POLICY_IDLE		2ull	/* SCHED_IDLE */
#define VAN_BRIDGE_HINT_POLICY_RT		3ull	/* SCHED_FIFO, SCHED_RR, SCHED_DEADLINE */
#define VAN_BRIDGE_HINT_CPUSET_SHIFT		12
#define VAN_BRIDGE_HINT_CPUSET_MASK		(0xfull << VAN_BRIDGE_HINT_CPUSET_SHIFT)
#define VAN_BRIDGE_HINT_CPUSET_NONE		0ull	/* the root cpuset or another name */
#define VAN_BRIDGE_HINT_CPUSET_TOP_APP		1ull	/* top-app */
#define VAN_BRIDGE_HINT_CPUSET_FOREGROUND	2ull	/* foreground, camera-daemon */
#define VAN_BRIDGE_HINT_CPUSET_BACKGROUND	3ull	/* background */
#define VAN_BRIDGE_HINT_CPUSET_SYSTEM_BACKGROUND 4ull	/* system-background */
#define VAN_BRIDGE_HINT_CPUSET_RESTRICTED	5ull	/* restricted */
#define VAN_BRIDGE_HINT_KTHREAD			(1ull << 16)	/* a kernel thread */
#define VAN_BRIDGE_HINT_IDLE			(1ull << 17)	/* the idle task: nothing to run */

/* Protections of window mappings */
#define VAN_BRIDGE_PROT_READ	0x1ull
#define VAN_BRIDGE_PROT_WRITE	0x2ull
#define VAN_BRIDGE_PROT_EXEC	0x4ull

/*
 * The engine's register file (engine/include/van/engine.h van_cpu_state):
 * the kernel's struct uml_pt_regs begins with it, and engine_run() runs it
 * in place. Both sides check their layout against these offsets.
 */
#define VAN_BRIDGE_CPU_SP	0x0f8ull
#define VAN_BRIDGE_CPU_PC	0x100ull
#define VAN_BRIDGE_CPU_PSTATE	0x108ull
#define VAN_BRIDGE_CPU_TPIDR	0x120ull
#define VAN_BRIDGE_CPU_TPIDRRO	0x128ull
#define VAN_BRIDGE_CPU_V	0x200ull
#define VAN_BRIDGE_CPU_FPSR	0x400ull
#define VAN_BRIDGE_CPU_FPCR	0x404ull
#define VAN_BRIDGE_CPU_SIZE	0x410ull

/* Engine exits (van_exit.kind) and its access and permission bits */
#define VAN_BRIDGE_EXIT_SYSCALL		1ull
#define VAN_BRIDGE_EXIT_PAGE_FAULT	2ull
#define VAN_BRIDGE_EXIT_UNDEFINED	3ull
#define VAN_BRIDGE_EXIT_BREAKPOINT	4ull
#define VAN_BRIDGE_EXIT_ALIGNMENT	5ull
#define VAN_BRIDGE_EXIT_PC_ALIGNMENT	6ull
#define VAN_BRIDGE_EXIT_IRQ		7ull
#define VAN_BRIDGE_EXIT_STOP		8ull
#define VAN_BRIDGE_EXIT_BUDGET		9ull
#define VAN_BRIDGE_EXIT_SP_ALIGNMENT	10ull
#define VAN_BRIDGE_EXIT_F_UNIMPLEMENTED	0x1ull
#define VAN_BRIDGE_ACCESS_READ		0x1ull
#define VAN_BRIDGE_ACCESS_WRITE		0x2ull
#define VAN_BRIDGE_ACCESS_EXEC		0x4ull

struct van_bridge_exit {
	uint64_t kind;		/* VAN_BRIDGE_EXIT_* */
	uint64_t flags;		/* VAN_BRIDGE_EXIT_F_* */
	uint64_t pc;
	uint64_t fault_addr;	/* tag byte included */
	uint64_t esr;		/* ESR_EL1 format */
	uint64_t access;	/* VAN_BRIDGE_ACCESS_* of a faulting access */
	uint64_t fault;		/* 1 translation, 2 permission */
	uint64_t insn;		/* the instruction word (syscall, breakpoint, undefined) */
	uint64_t imm;		/* its imm16 */
};

/*
 * The engine's page provider (the kernel's): the host page that holds the
 * guest page of va in the address space whose context is mm, and the
 * VAN_BRIDGE_PROT_* the engine may use until the next TLB flush of it.
 * 0, or nonzero for a fault. Called on the thread of vCPU cpu inside its
 * engine_run(), on that vCPU's engine stack; it does not sleep. Other
 * vCPUs may change the page tables it walks meanwhile: a TLB flush
 * (engine_flush_tlb()) waits until the walk has ended.
 */
typedef int64_t (*van_bridge_translate_fn)(uint64_t cpu, void *mm, uint64_t va, uint64_t access,
					   void **host, uint64_t *prot);

/*
 * A synchronous fault of kernel code, as the host's fault handler saw it:
 * the interrupted registers, which the hook may change (the host resumes
 * with them)
 */
struct van_bridge_fault {
	uint64_t pc;
	uint64_t addr;		/* the faulting data address (FAR) */
	uint64_t esr;		/* ESR_EL1 format, 0 when the host has none */
	uint64_t sp;
	uint64_t x[31];		/* x18 is the host's: its slot is not restored */
	uint64_t v[32][2];	/* V0-V31, little-endian halves */
	uint64_t fpsr;
	uint64_t fpcr;
	uint64_t cpu;		/* the vCPU whose thread faulted; the hook does not change it */
};

/*
 * The kernel's fault hook: 0 when the kernel handled the fault and the
 * thread resumes at f->pc with f->x (written by the hook: a fixup, an
 * emulated access, or the same pc to retry after mapping); nonzero when it
 * did not, and the host treats it as its own crash. Runs on the faulting
 * vCPU's signal stack with the kernel's interrupts as they were.
 */
typedef int64_t (*van_bridge_fault_fn)(struct van_bridge_fault *f);

struct van_bridge_region {
	uint64_t base;		/* guest-physical base of a device register window */
	uint64_t size;
	const char *name;	/* valid until dev_stop() */
};

struct van_bridge_devmem {
	void *host;		/* host address of the 4 KiB page that holds phys */
	uint64_t size;		/* bytes valid from host on */
	uint64_t prot;		/* VAN_BRIDGE_PROT_* the device allows; 0: no block */
};

struct van_bridge {
	uint64_t magic;			/* VAN_BRIDGE_MAGIC */
	uint64_t abi_version;		/* VAN_BRIDGE_ABI_VERSION */
	uint64_t size;			/* sizeof(struct van_bridge) */

	/*
	 * The window: [window_base, window_base + window_size), reserved by
	 * the host once per process. Guest-physical address P is host
	 * address window_base + P. [0, mem_start) is the image's read-only
	 * part (aliased from the signed image, never written); RAM is one
	 * host memory object from mem_start to ram_end: the image's data and
	 * BSS (loaded and relocated), then free RAM. [ram_end, files_end) is
	 * the files area: read-only host files the host maps there (the
	 * runtime's host windows of read-only disks), part of the kernel's
	 * physical memory but never given to its page allocator. Above
	 * files_end, to the end of the window, is the kernel's virtual area
	 * (vmalloc), reserved without access until mem_map() maps RAM there.
	 */
	/*
	 * 16384 on Apple hosts; every mapping is in these pages. A power of
	 * two from 4 KiB to 16 KiB (the kernel keeps its mappings apart in
	 * 16 KiB).
	 */
	uint64_t host_page_size;
	/*
	 * Host address of guest-physical 0, host-page aligned and at or above
	 * VAN_BRIDGE_USER_TOP_MIN (2^38): the kernel's user address space ends
	 * at it (VAN_BRIDGE_USER_TOP_*, at most at 2^39), and its own
	 * addresses must not lie there; the window ends at or below 2^48, the
	 * reach of the kernel's page tables (the kernel refuses another window)
	 */
	uint64_t window_base;
	uint64_t window_size;
	uint64_t mem_start;		/* guest-physical start of RAM (the first writable page) */
	uint64_t ram_end;		/* guest-physical end of RAM */
	uint64_t files_end;		/* guest-physical end of the files area (ram_end: none) */

	/* Boot inputs, valid until the entry returns */
	const char *cmdline;		/* the kernel command line, NUL-terminated */
	const void *initrd;		/* the initial ramdisk, or NULL */
	uint64_t initrd_size;

	/*
	 * The pending interrupts (VAN_BRIDGE_PENDING_*) of vCPU n at
	 * pending[n * VAN_BRIDGE_PENDING_STRIDE], for n below ncpus: host
	 * threads set bits with an atomic OR and then wake the vCPU (its
	 * idle_wait() returns, its engine run ends at the next block
	 * boundary); the kernel sets its own bits for another vCPU the same
	 * way and then calls vcpu_kick(); the vCPU takes them with an atomic
	 * exchange.
	 */
	uint64_t *pending;

	/* ---- the window (host-page aligned addresses, offsets, lengths) ---- */

	/*
	 * Map RAM [phys, phys + len) at host address addr of the kernel's
	 * virtual area with prot (VAN_BRIDGE_PROT_*), replacing what was
	 * there: the same memory as its linear mapping. -EINVAL for an
	 * address, offset or length that is not host-page aligned, or a range
	 * outside RAM (the files area included) or the virtual area.
	 */
	int64_t (*mem_map)(uint64_t addr, uint64_t phys, uint64_t len, uint64_t prot);
	/* Back to reserved without access (the virtual area only) */
	int64_t (*mem_unmap)(uint64_t addr, uint64_t len);
	/* Protection of a range of RAM's linear mapping or of the virtual area */
	int64_t (*mem_protect)(uint64_t addr, uint64_t len, uint64_t prot);
	/* RAM [phys, phys + len) may be dropped: it reads as zero afterwards */
	int64_t (*mem_discard)(uint64_t phys, uint64_t len);

	/* ---- time ---- */

	uint64_t (*time_monotonic)(void);	/* ns, any thread */
	uint64_t (*time_realtime)(void);	/* ns since 1970-01-01 UTC */
	/*
	 * Arm vCPU cpu's timer (each vCPU has its own): at monotonic time
	 * deadline (ns) the host sets VAN_BRIDGE_PENDING_TIMER in the vCPU's
	 * pending word (and VAN_BRIDGE_PENDING_TIMER_USER when the vCPU was
	 * running guest code); with a period it fires again every period
	 * ns. deadline 0 disarms it.
	 */
	void (*timer_set)(uint64_t cpu, uint64_t deadline, uint64_t period);
	/*
	 * Wait until vCPU cpu's pending word is nonzero or monotonic time
	 * reaches deadline (0: no deadline; the host still returns within a
	 * second). Returns at once when the word is nonzero.
	 */
	void (*idle_wait)(uint64_t cpu, uint64_t deadline);
	/*
	 * Time that time_monotonic() leaves out (ns, any thread): the host
	 * process suspended (stopped, or not run by its system, as an iOS
	 * application in the background) and the host's system asleep; the
	 * kernel adds it to its boot and real-time clocks as time asleep. It
	 * only grows; the host raises VAN_BRIDGE_PENDING_RESUMED when it
	 * does. time_monotonic() and the timer's deadlines never count it.
	 */
	uint64_t (*time_suspended)(void);

	/* ---- logging and entropy ---- */

	/* Text for the host's log (its standard error on Linux), any length */
	void (*log)(const char *text, uint64_t len);
	/* Fills buf with random bytes: len, or -errno */
	int64_t (*random)(void *buf, uint64_t len);

	/* ---- the engine (engine/include/van/engine.h) ---- */

	/* Creates the engine and every vCPU's engine state; 0 or -errno */
	int64_t (*engine_init)(van_bridge_translate_fn translate);
	/* An address space whose page provider context is mm, or NULL */
	void *(*engine_aspace_create)(void *mm);
	/* An address space no vCPU runs any more */
	void (*engine_aspace_destroy)(void *aspace);
	/*
	 * The mappings of [va, va + len) of aspace changed (len ~0: all of
	 * them); called on vCPU cpu and synchronous on every vCPU, as a TLB
	 * shootdown: the host stops the other vCPUs in a run of aspace (their
	 * runs end at the next block boundary, VAN_BRIDGE_EXIT_STOP) and
	 * waits until they left it; no run of aspace starts while it flushes,
	 * and every vCPU drops the range's entries from its TLB bank of
	 * aspace before its next run of aspace (a vCPU that does not run
	 * aspace is neither stopped nor held). On return no vCPU uses a TLB
	 * entry of the range made before the call.
	 */
	void (*engine_flush_tlb)(uint64_t cpu, void *aspace, uint64_t va, uint64_t len);
	/*
	 * The kernel freed or wrote host memory that may hold translated code;
	 * other vCPUs may run meanwhile
	 */
	void (*engine_invalidate_code)(void *host, uint64_t len);
	/*
	 * Drops vCPU cpu's own TLB entries (translations stay), between its
	 * runs: device memory changed under the address space it runs
	 */
	void (*engine_flush_cpu_tlb)(uint64_t cpu);
	/*
	 * Runs the registers at regs (VAN_BRIDGE_CPU_* layout) in aspace on
	 * vCPU cpu for at most budget instructions (step nonzero: exactly
	 * one), on the vCPU's engine stack, until an exit; returns the exit
	 * kind. A pending bit set before or during the run ends it at the
	 * next block boundary (VAN_BRIDGE_EXIT_IRQ), another vCPU's TLB
	 * shootdown ends it with VAN_BRIDGE_EXIT_STOP. While a shootdown of
	 * aspace is in progress a run starts only after it.
	 */
	uint64_t (*engine_run)(uint64_t cpu, void *aspace, void *regs, uint64_t budget, uint64_t step,
			       struct van_bridge_exit *exit);
	/*
	 * File identity of code, for the engine's profile: nonzero when the
	 * host wants the kernel's engine_map_file() and engine_unmap_file()
	 * calls (the kernel makes none otherwise)
	 */
	uint64_t engine_files;
	/*
	 * [va, va + len) of aspace (page aligned) maps the file at path
	 * (path_len bytes, without a NUL) from file offset offset: the
	 * engine's profile names code there by the file and its offset, which
	 * replaces what was declared in the range before. Any vCPU, while
	 * other vCPUs run.
	 */
	void (*engine_map_file)(void *aspace, uint64_t va, uint64_t len, uint64_t offset, const char *path,
				uint64_t path_len);
	/* [va, va + len) of aspace maps no file any more (any range) */
	void (*engine_unmap_file)(void *aspace, uint64_t va, uint64_t len);

	/* ---- the runtime's devices (runtime/include/van/um_host.h) ---- */

	/*
	 * Reads the option file, builds the board on RAM (guest-physical 0
	 * is the window's base); 0, or -errno with a reason in error.
	 * dev_init, dev_start, dev_stop and the register accesses run on the
	 * host's device stack.
	 */
	int64_t (*dev_init)(const char *options, uint64_t page_size, char *error, uint64_t error_size);
	const void *(*dev_dtb)(uint64_t *size);
	int64_t (*dev_start)(char *error, uint64_t error_size);
	void (*dev_stop)(void);
	uint64_t (*dev_region_count)(void);
	int64_t (*dev_region)(uint64_t index, struct van_bridge_region *out);
	int64_t (*dev_mmio_map)(uint64_t phys, uint64_t size, uint64_t *handle);
	uint64_t (*dev_mmio_read)(uint64_t handle, uint64_t offset, uint64_t size);
	void (*dev_mmio_write)(uint64_t handle, uint64_t offset, uint64_t size, uint64_t value);
	uint64_t (*dev_irq_count)(void);
	/*
	 * Clears the interrupt kick: a line that becomes pending while
	 * unmasked sets VAN_BRIDGE_PENDING_DEVICE once per kick, and the
	 * kernel's handler clears the kick here before it scans the lines.
	 */
	void (*dev_irq_drain)(void);
	int64_t (*dev_irq_next)(uint64_t from);
	void (*dev_irq_mask)(uint64_t line);
	void (*dev_irq_unmask)(uint64_t line);
	void (*dev_irq_ack)(uint64_t line);
	int64_t (*dev_irq_retrigger)(uint64_t line);
	int64_t (*dev_irq_set_trigger)(uint64_t line, uint64_t trigger);
	int64_t (*dev_devmem_lookup)(uint64_t phys, struct van_bridge_devmem *out);
	uint64_t (*dev_devmem_generation)(void);
	/*
	 * The start and end of vCPU cpu's engine run: the generation the run
	 * sees; memory the runtime takes back stays valid until every run
	 * that started before has ended
	 */
	uint64_t (*dev_devmem_enter)(uint64_t cpu);
	void (*dev_devmem_leave)(uint64_t cpu);

	/* ---- vCPUs ---- */

	uint64_t ncpus;			/* the vCPUs the host offers: 1..VAN_BRIDGE_MAX_CPUS */
	/*
	 * Starts vCPU cpu (1..ncpus-1, once): the host's carrier thread for
	 * it calls entry(cpu) on a stack of its own and ends when entry
	 * returns (the guest halts); 0, or -errno
	 */
	int64_t (*vcpu_start)(uint64_t cpu, void (*entry)(uint64_t cpu));
	/* Ends cpu's engine run at its next block boundary and its idle wait; any thread */
	void (*vcpu_kick)(uint64_t cpu);
	/*
	 * What cpu runs from now on (VAN_BRIDGE_HINT_*), called by that vCPU
	 * when it changes (at a context switch)
	 */
	void (*vcpu_hint)(uint64_t cpu, uint64_t hint);

	/* ---- faults and the end ---- */

	/* The hook for synchronous faults of kernel code (NULL: none) */
	void (*set_fault_hook)(van_bridge_fault_fn hook);
	/*
	 * The kernel cannot go on (a panic): the host writes reason to its
	 * log and ends the run (on a vCPU outside an engine run: the other
	 * vCPUs leave at their stop points, as on a stop request, and the
	 * run fails with the panic's message) or else the process. Does not
	 * return.
	 */
	void (*fatal)(const char *reason, uint64_t len);
};

/*
 * The image's entry point (ELF e_entry): boots the kernel on the calling
 * thread (vCPU 0) and returns once the guest halts (its exit status,
 * 0..255) or asks for a reboot (VAN_BRIDGE_REBOOT), after the entries of
 * the other vCPUs it started returned; -EPROTO, before it calls any slot,
 * when it refuses the table (another magic or ABI version, a smaller
 * size, no pending word, no vCPU or more than VAN_BRIDGE_MAX_CPUS, a host
 * page or window the comments above rule out, RAM off host pages or
 * empty, no virtual area, or a window_base that is not where the image
 * lies). Called once per process.
 */
typedef int64_t (*van_kernel_entry_fn)(const struct van_bridge *bridge);

#ifdef __cplusplus
}
#endif

#endif /* VAN_KERNEL_BRIDGE_H */
