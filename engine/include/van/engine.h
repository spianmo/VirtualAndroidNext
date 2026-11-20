/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A64 EL0 execution engine: public C interface.
 *
 * The engine runs guest AArch64 userspace with a threaded gadget interpreter
 * and a software MMU. It never runs kernel code: every system call, fault,
 * undefined instruction or pending interrupt makes van_run() return to its
 * caller on the same host thread, with all guest state in van_cpu_state.
 *
 * Objects:
 *   van_engine   one per process; owns the gadget bank and the code tables
 *   van_aspace   one per guest address space (mm); owns its translation
 *                cache, links and indirect-branch table; pages come from the
 *                embedder's van_mmu_ops
 *   van_cpu      one per virtual CPU; owns its TLBs, return ring and pending
 *                word, and runs one van_cpu_state at a time
 *
 * Threading: a van_cpu runs on one thread at a time; several vCPUs may run the
 * same address space at once on different threads (block lookup and chaining
 * are serialized inside the engine; guest atomics and exclusives are host
 * atomics on the shared memory).
 *   - IC IVAU (on any vCPU) and van_engine_invalidate_code() may run while
 *     any vCPU runs: a vCPU stops using the dropped translations at its next
 *     block transition, and their memory is freed only after every running
 *     vCPU has passed a block selection since.
 *   - van_aspace_invalidate(), van_aspace_invalidate_all() and
 *     van_aspace_flush_tlb() write the TLBs of the vCPUs that have the
 *     address space selected; they may run on any thread, but only while
 *     none of those vCPUs is inside van_run() (the embedder stops them, as a
 *     TLB shootdown would).
 * Callbacks (van_mmu_ops.translate, van_engine_config.code_invalidated) run
 * on a vCPU's thread inside van_run(), without engine locks, under the
 * guest's FPCR and FPSR; they must not call van_* functions and should not
 * use floating point (it would change the guest's cumulative FPSR flags).
 */
#ifndef VAN_ENGINE_H
#define VAN_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAN_GUEST_PAGE_SHIFT 12
#define VAN_GUEST_PAGE_SIZE (1u << VAN_GUEST_PAGE_SHIFT)

/*
 * Guest register file. The first 0x110 bytes have the layout of Linux arm64
 * struct user_pt_regs (x0..x30, sp, pc, pstate) and the 0x210 bytes at 0x200
 * that of struct user_fpsimd_state (V0..V31, fpsr, fpcr, two reserved words),
 * so a kernel can keep its task registers in this layout. pstate holds NZCV
 * in bits 31:28; the other bits are zero for EL0t. The register file is per
 * guest task; the engine keeps nothing about the task elsewhere.
 */
typedef struct van_cpu_state {
    uint64_t x[31];         /* 0x000 */
    uint64_t sp;            /* 0x0f8 */
    uint64_t pc;            /* 0x100 */
    uint64_t pstate;        /* 0x108 */
    uint64_t zero_slot;     /* 0x110 engine: XZR as a source, always 0 */
    uint64_t sink_slot;     /* 0x118 engine: XZR as a destination */
    uint64_t tpidr_el0;     /* 0x120 */
    uint64_t tpidrro_el0;   /* 0x128 */
    uint64_t engine_reserved[26]; /* 0x130 engine: exclusive monitor (open after every exit) */
    uint64_t v[32][2];      /* 0x200 V0..V31 */
    uint32_t fpsr;          /* 0x400 */
    uint32_t fpcr;          /* 0x404 */
    uint32_t fp_reserved[2];/* 0x408 user_fpsimd_state.__reserved; ignored */
} van_cpu_state;            /* 0x410 bytes */

/* Exit kinds returned by van_run(). */
enum {
    VAN_EXIT_SYSCALL = 1,     /* SVC; pc is the instruction after the SVC */
    VAN_EXIT_PAGE_FAULT = 2,  /* data or instruction abort; pc is the faulting instruction */
    VAN_EXIT_UNDEFINED = 3,   /* UDF, HLT, unallocated, out of profile, or unimplemented */
    VAN_EXIT_BREAKPOINT = 4,  /* BRK; pc is the BRK */
    VAN_EXIT_ALIGNMENT = 5,   /* misaligned ordered access; pc is the instruction */
    VAN_EXIT_PC_ALIGNMENT = 6,/* branch to a PC that is not 4-byte aligned; pc is that PC */
    VAN_EXIT_IRQ = 7,         /* VAN_PENDING_IRQ or VAN_PENDING_KICK at a block transition */
    VAN_EXIT_STOP = 8,        /* VAN_PENDING_STOP at a block transition */
    VAN_EXIT_BUDGET = 9,      /* instruction budget used up at a block transition */
    VAN_EXIT_SP_ALIGNMENT = 10 /* load/store with SP as its base while SP is not 16-byte
                                  aligned; pc is the instruction, fault_addr the SP */
};

/* van_exit.flags */
#define VAN_EXIT_F_UNIMPLEMENTED 0x1u /* Undefined: valid in the profile, not implemented yet
                                         (no form has this status at present) */

/* Access types (van_exit.access, van_mmu_ops.translate access argument). */
#define VAN_ACCESS_READ 0x1u
#define VAN_ACCESS_WRITE 0x2u
#define VAN_ACCESS_EXEC 0x4u

/* van_exit.fault */
#define VAN_FAULT_TRANSLATION 1u /* the page is not mapped */
#define VAN_FAULT_PERMISSION 2u  /* mapped, but the access is not allowed */

/* Pending bits (van_cpu_post); polled at every block transition. */
#define VAN_PENDING_IRQ 0x1u
#define VAN_PENDING_STOP 0x2u
#define VAN_PENDING_KICK 0x4u

typedef struct van_exit {
    uint32_t kind;        /* VAN_EXIT_* */
    uint32_t flags;       /* VAN_EXIT_F_* */
    uint64_t pc;          /* equals van_cpu_state.pc after the exit */
    uint64_t fault_addr;  /* PageFault/Alignment: faulting address, tag byte included */
    uint32_t access;      /* PageFault/Alignment: VAN_ACCESS_* of the faulting access */
    uint32_t fault;       /* PageFault: VAN_FAULT_* */
    uint32_t insn;        /* Syscall/Breakpoint/Undefined: the instruction word */
    uint32_t imm;         /* Syscall/Breakpoint/Undefined(HLT, UDF): imm16 */
    uint64_t esr;         /* ESR_EL1-format syndrome for the signal frame */
    uint32_t pending;     /* Irq/Stop: pending bits seen at the exit */
    uint32_t reserved;
} van_exit;

/* Page permissions returned by the provider. */
#define VAN_PROT_READ 0x1u
#define VAN_PROT_WRITE 0x2u
#define VAN_PROT_EXEC 0x4u

typedef struct van_page {
    void* host;     /* host address of the first byte of the 4 KiB guest page */
    uint32_t prot;  /* VAN_PROT_* the engine may use until the page is invalidated */
} van_page;

/*
 * Page-mapping provider. translate() maps the guest page that contains va
 * (untagged, page aligned) for the access that missed. It returns 0 and fills
 * *page, or nonzero when the page is not mapped. A returned page without the
 * permission for 'access' is a permission fault. The engine caches the answer
 * in its TLBs and translation cache until the embedder invalidates the range.
 * translate() runs on the vCPU's thread with no engine lock held (see
 * Threading above); it may take the embedder's own locks.
 */
typedef struct van_mmu_ops {
    int (*translate)(void* ctx, uint64_t va, uint32_t access, van_page* page);
} van_mmu_ops;

typedef struct van_engine_config {
    /* Longest block in guest instructions; 0 selects 256. At most 1024. */
    uint32_t max_block_insns;
    /* Optional notification after IC IVAU invalidated the translations of a
       guest code page (host_page is the provider's host address). */
    void (*code_invalidated)(void* ctx, uint64_t va, const void* host_page);
    void* hook_ctx;
    /* Translation cache budget in bytes over all address spaces; 0 selects
       256 MiB. Translating past it first drops every translation. */
    size_t cache_bytes;
} van_engine_config;

typedef struct van_engine van_engine;
typedef struct van_aspace van_aspace;
typedef struct van_cpu van_cpu;

/* Counters for tests and tuning (per vCPU, monotonic). */
typedef struct van_stats {
    uint64_t runs;              /* van_run calls */
    uint64_t dispatches;        /* block entries from the dispatcher */
    uint64_t blocks_translated; /* by this vCPU */
    uint64_t insns_translated;
    uint64_t links_patched;
    uint64_t indirect_misses;
    uint64_t tlb_fills;
    uint64_t tlb_flushes;       /* full flushes */
    uint64_t slow_accesses;     /* loads/stores completed by the slow path */
    uint64_t blocks_invalidated;/* in this vCPU's current address space */
} van_stats;

/* Engine. cfg may be NULL. Returns NULL on failure. */
van_engine* van_engine_create(const van_engine_config* cfg);
void van_engine_destroy(van_engine* e);

/* Address space. 'ops' is copied; 'ctx' is passed to ops->translate. */
van_aspace* van_aspace_create(van_engine* e, const van_mmu_ops* ops, void* ctx);
/* No vCPU may still have the address space selected. */
void van_aspace_destroy(van_aspace* as);
/* Guest VA ranges: va may be tagged (the tag is ignored); a range that runs
   past the top of the 56-bit address space is cut there, so len = UINT64_MAX
   from va = 0 means everything. */
/* Mappings of [va, va+len) changed: drops TLB entries of every vCPU that has
   the address space selected and the translations of code in the range. */
void van_aspace_invalidate(van_aspace* as, uint64_t va, uint64_t len);
void van_aspace_invalidate_all(van_aspace* as);
/* Mappings or permissions of [va, va+len) changed but code stays identified
   by its host page: drops the TLB entries like van_aspace_invalidate() and
   keeps the translations; a translation in the range is entered again only
   after translate(EXEC) of its page returned the same host page with
   execute permission, and is dropped otherwise. */
void van_aspace_flush_tlb(van_aspace* as, uint64_t va, uint64_t len);
/* Host memory [host, host+len) changed under the guest (frame freed, ptrace
   write, ...): drops translations of code read from it in every address
   space, including translations being made concurrently. */
void van_engine_invalidate_code(van_engine* e, const void* host, size_t len);

/* Virtual CPU. */
van_cpu* van_cpu_create(van_engine* e);
void van_cpu_destroy(van_cpu* c);
/* Selects the address space for the next van_run (NULL deselects); flushes
   the vCPU's TLBs and return ring when it changes. */
void van_cpu_set_aspace(van_cpu* c, van_aspace* as);
/* Async-signal-safe: atomically sets pending bits. */
void van_cpu_post(van_cpu* c, uint32_t bits);
void van_cpu_clear(van_cpu* c, uint32_t bits);
uint32_t van_cpu_pending(const van_cpu* c);
void van_cpu_get_stats(const van_cpu* c, van_stats* out);

/* Zeroes the register file (pc 0, NZCV clear, FPCR/FPSR 0). */
void van_cpu_state_init(van_cpu_state* st);

/*
 * Runs st on c in the selected address space until an exit. budget bounds the
 * guest instructions executed (0 = unlimited); it is checked when a block is
 * entered, and the first block of a call always runs. Returns the exit kind
 * and fills *exit (may be NULL). The engine aborts the process when it cannot
 * allocate memory for a translation.
 */
uint32_t van_run(van_cpu* c, van_cpu_state* st, uint64_t budget, van_exit* exit);
/*
 * Executes exactly the instruction at st->pc (single step) and returns
 * VAN_EXIT_BUDGET with pc at the next instruction, or the exit that
 * instruction raised (which then had no effect, except SVC). Pending bits
 * set at the call are reported first, before the instruction runs.
 */
uint32_t van_run_step(van_cpu* c, van_cpu_state* st, van_exit* exit);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* VAN_ENGINE_H */
