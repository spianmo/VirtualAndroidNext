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
 * same address space at once on different threads (publication, kills and
 * link patching are serialized inside the engine; a vCPU looks published
 * blocks up without that serialization, and a lookup that misses a block a
 * concurrent change moves takes the serialized path, which decides; guest
 * atomics and exclusives are host atomics on the shared memory;
 * engine/README.md, Threading and Reclamation).
 *   - IC IVAU (on any vCPU) and van_engine_invalidate_code() may run while
 *     any vCPU runs: a vCPU stops using the dropped translations at its next
 *     block transition, and their memory is freed only after every running
 *     vCPU has passed a block selection since.
 *   - van_aspace_invalidate(), van_aspace_invalidate_all() and
 *     van_aspace_flush_tlb() write the address space's TLB banks of every
 *     vCPU (the selected one and those a vCPU keeps for a later
 *     selection); they and van_aspace_flush_tlb_deferred(), which writes
 *     none, may run on any thread, but only while no vCPU that has the
 *     space selected is inside van_run() and none selects it and enters
 *     van_run() before they return (the embedder stops and holds them, as
 *     a TLB shootdown would); vCPUs running other spaces may run.
 *     van_cpu_flush_tlb_range() writes one vCPU's bank, on its thread.
 *   - van_aspace_destroy() may run on any thread while other vCPUs run
 *     other spaces, and while a vCPU that still has the space selected is
 *     outside van_run() (between runs, or in van_cpu_set_aspace() or
 *     van_cpu_flush_tlb() on its own thread): it deselects the space there.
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
       256 MiB. Translating past it first drops every translation of the
       address spaces used least recently (the translating vCPU's own last)
       until the cache is at most three quarters of the budget. */
    size_t cache_bytes;
    /* VAN_ENGINE_F_*; 0 for none. */
    uint32_t flags;
    uint32_t reserved;
} van_engine_config;

/* van_engine_config.flags */
#define VAN_ENGINE_F_PROFILE 0x1u /* count block entries (van_engine_profile_read) */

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
    uint64_t blocks_invalidated;/* in this vCPU's current address space (a block of a space that
                                   several vCPUs have selected counts on each of them; the engine's
                                   own count is van_engine_blocks_invalidated()) */
    uint64_t blocks_precompiled;/* translations by this vCPU that enter precompiled code */
    uint64_t insns_entered;     /* guest instructions of the blocks entered (charged to the budget) */
    uint64_t translate_ns;      /* time spent translating (profiling engines only), host monotonic clock */
    uint64_t cache_evictions;   /* address spaces whose translations this vCPU dropped for the budget */
    uint64_t blocks_cloned;     /* blocks copied from another address space's translation (not counted
                                   in blocks_translated) */
    uint64_t links_prepatched;  /* exits patched when their block was published (not in links_patched) */
    uint64_t resolve_exits;     /* unresolved links taken (each a trip through the dispatcher) */
    uint64_t aspace_switches;   /* van_cpu_set_aspace() calls that changed the address space */
    uint64_t indirect_cached;   /* indirect misses whose target was translated already */
    uint64_t tlb_bank_misses;   /* address spaces selected without a TLB bank of their own */
    uint64_t blocks_found_unlocked; /* dispatcher lookups that found a published block without the engine
                                       mutex */
    /* Native units (region code; engine/README.md, Native units). Hit paths are not counted. */
    uint64_t rgn_enters;        /* head blocks that entered unit code */
    uint64_t rgn_exits;         /* exits to gadget code through exit links or gadget-target link slots */
    uint64_t rgn_steps;         /* exits that run one instruction on gadget code first (exit blocks) */
    uint64_t rgn_polls;         /* exits at a poll: pending bits or the budget */
    uint64_t rgn_indirect;      /* indirect branches left to the gadget path's table */
    uint64_t rgn_syscalls;      /* instruction exits (SVC) from unit code */
    uint64_t rgn_resolves;      /* link and indirect resolver calls */
    uint64_t rgn_fills;         /* TLB-fill and SP-window helper calls */
    uint64_t rgn_bindings;      /* bindings this vCPU made */
    uint64_t rgn_frames_matched;/* code pages this vCPU hashed that matched a unit */
} van_stats;

/* Engine. cfg may be NULL. Returns NULL on failure. */
van_engine* van_engine_create(const van_engine_config* cfg);
void van_engine_destroy(van_engine* e);

/* Address space. 'ops' is copied; 'ctx' is passed to ops->translate. */
van_aspace* van_aspace_create(van_engine* e, const van_mmu_ops* ops, void* ctx);
/* No vCPU that has the address space selected may be inside van_run() or
   enter it with the space still selected; a vCPU that has it selected is
   deselected (as by van_cpu_set_aspace(c, NULL); its bank of the space is
   dropped), also from another thread (see Threading above). */
void van_aspace_destroy(van_aspace* as);
/* Guest VA ranges: va may be tagged (the tag is ignored); a range that runs
   past the top of the 56-bit address space is cut there, so len = UINT64_MAX
   from va = 0 means everything. */
/* Mappings of [va, va+len) changed: drops TLB entries of every vCPU that
   keeps a TLB bank of the address space (selected or not) and the
   translations of code in the range. No vCPU that has the space selected
   may be inside van_run(). */
void van_aspace_invalidate(van_aspace* as, uint64_t va, uint64_t len);
void van_aspace_invalidate_all(van_aspace* as);
/* Mappings or permissions of [va, va+len) changed but code stays identified
   by its host page: drops the TLB entries like van_aspace_invalidate() and
   keeps the translations; a translation in the range is entered again only
   after translate(EXEC) of its page returned the same host page with
   execute permission, and is dropped otherwise. */
void van_aspace_flush_tlb(van_aspace* as, uint64_t va, uint64_t len);
/* The address space's part of van_aspace_flush_tlb(): the translations in
   the range are entered again only after the check van_aspace_flush_tlb()
   gives them, but no vCPU's TLB bank is written. The embedder drops the
   range from each vCPU's bank of the space with van_cpu_flush_tlb_range()
   before that vCPU runs the space again (a TLB shootdown that leaves the
   vCPUs not running the space to flush their own banks when they next
   run it). Same threading rule as van_aspace_flush_tlb(). */
void van_aspace_flush_tlb_deferred(van_aspace* as, uint64_t va, uint64_t len);
/* Host memory [host, host+len) changed under the guest (frame freed, ptrace
   write, ...): drops translations of code read from it in every address
   space, including translations being made concurrently. */
void van_engine_invalidate_code(van_engine* e, const void* host, size_t len);

/* Virtual CPU. */
van_cpu* van_cpu_create(van_engine* e);
void van_cpu_destroy(van_cpu* c);
/* Selects the address space for the next van_run (NULL deselects). When it
   changes, the vCPU's return ring is cleared and its TLBs become the
   space's bank: the one it kept for the space, with its entries, or the
   least recently used of its four banks, emptied (engine/README.md). */
void van_cpu_set_aspace(van_cpu* c, van_aspace* as);
/* Drops the vCPU's TLB entries of every address space it keeps a TLB bank
   of (the selected one and the others), keeping the translations; only
   while the vCPU is not inside van_run() (on its own thread between runs,
   or stopped). Other vCPUs' entries stay. */
void van_cpu_flush_tlb(van_cpu* c);
/* Drops the vCPU's TLB entries of [va, va+len) of as (va and len as for
   van_aspace_flush_tlb()), when it keeps a bank of as, selected or not;
   the translations stay. Only on the vCPU's own thread outside
   van_run(), or while it is stopped. Other vCPUs' entries stay. */
void van_cpu_flush_tlb_range(van_cpu* c, van_aspace* as, uint64_t va, uint64_t len);
/* Async-signal-safe: atomically sets pending bits. */
void van_cpu_post(van_cpu* c, uint32_t bits);
void van_cpu_clear(van_cpu* c, uint32_t bits);
uint32_t van_cpu_pending(const van_cpu* c);
void van_cpu_get_stats(const van_cpu* c, van_stats* out);
/* Translations dropped from address spaces that stay (invalidations of
   their code or mappings, evictions for the cache budget), each counted
   once whichever vCPUs have the space selected; not those of destroyed
   spaces. Monotonic; any thread. */
uint64_t van_engine_blocks_invalidated(const van_engine* e);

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

/*
 * Code identity, profiling and precompiled code.
 *
 * Content hash: van_code_hash() of a block's guest instruction words (the
 * words as they are in memory, little-endian, from its first instruction).
 * The function is fixed (engine/README.md gives it) so tools compute the same
 * value; it identifies code across runs, processes and load addresses.
 */
uint64_t van_code_hash(const uint32_t* words, size_t nwords);

/*
 * File identity: [va, va+len) (page aligned; len rounded up to pages) maps
 * file_id (opaque, nonzero; e.g. a hash of the path, or device and inode) at
 * file_offset (the offset of va). A declaration replaces the overlapping
 * parts of earlier ones; van_aspace_unmap_file() removes the declarations in
 * a range (any range, cut at the top like invalidations). Both drop the
 * translations whose PC is in the range, so every translation carries the
 * identity declared when it was made, and may run while vCPUs run (like IC
 * IVAU). Profile entries of blocks in a declared range carry the file and the
 * file offset of the block's first instruction. Returns 0, or -1 for a
 * misaligned va, file_id 0 or a range past the 56-bit address space.
 */
int van_aspace_map_file(van_aspace* as, uint64_t va, uint64_t len, uint64_t file_id,
                        uint64_t file_offset);
void van_aspace_unmap_file(van_aspace* as, uint64_t va, uint64_t len);

/*
 * Profile (engines created with VAN_ENGINE_F_PROFILE): one entry per distinct
 * block, keyed by its content hash, file id and file offset (blocks with the
 * same words in the same place of the same file share an entry across
 * address spaces), counting entries into the block. Entries are only
 * appended (indices are stable) and live as long as the engine. Counts are
 * plain increments: blocks that several vCPUs enter at once may lose counts,
 * and an increment racing with van_engine_profile_reset() may survive it.
 * Single-step blocks (van_run_step) are not counted. An engine without the
 * flag has no entries and its blocks carry no counter.
 */
typedef struct van_profile_entry {
    uint64_t hash;          /* van_code_hash(words, nwords) */
    uint64_t file_id;       /* 0: the block is not in a declared file mapping */
    uint64_t file_offset;   /* file offset of the block's first instruction */
    uint64_t count;         /* block entries */
    const uint32_t* words;  /* the block's guest words; valid until van_engine_destroy() */
    uint32_t nwords;        /* instructions in the block */
    uint32_t reserved;
} van_profile_entry;

/* Number of profile entries. */
size_t van_engine_profile_size(van_engine* e);
/* Copies entries [first, first+max) (as many as exist) to out; returns how many. */
size_t van_engine_profile_read(van_engine* e, size_t first, van_profile_entry* out, size_t max);
/* Zeroes every count. */
void van_engine_profile_reset(van_engine* e);

/*
 * Precompiled code. The embedder registers native code for guest code it
 * matches by content: a block (words[0..nwords), whose van_code_hash is
 * hash) with an entry for some of its instructions. When the engine
 * translates a block whose words equal words[i..nwords) and entries[i] is
 * set, entering that block calls entries[i] instead of interpreting it (the
 * engine's translation stays behind it as the fallback). Matching compares
 * the words, never only the hash. A registration applies to translations
 * made after it returns; van_engine_unregister_precompiled() drops the
 * translations that use it. The engine never generates or modifies code:
 * the registration is data, and the code and the tables it points to must
 * stay valid until van_engine_destroy().
 *
 * ABI: fn(st, env, ctx) is an AAPCS64 function. It runs on the vCPU's
 * thread inside van_run() and must not call van_* functions or name x18 (a
 * signal handler that interrupts it may call van_cpu_post()). On entry st
 * holds the guest state except FPSR: st->pc is the guest PC of the entry,
 * NZCV is in st->pstate bits 31:28. The guest's FPCR is in st->fpcr and in
 * the host FPCR (an MSR FPCR updates both); the guest's FPSR is only in the
 * host FPSR (st->fpsr is stale until van_run() returns, so MRS and MSR FPSR
 * and FP instructions use the host register). It executes guest
 * instructions from there, updating st (registers, NZCV in pstate), the
 * host FPCR and FPSR and guest memory exactly as the architecture does, and
 * returns {pc, reason} at an instruction boundary:
 *   VAN_PRECOMPILED_NEXT      every instruction before pc ran; the engine
 *                             continues at pc like after an indirect branch
 *                             to it (pending bits and the budget are checked,
 *                             a misaligned pc raises PC_ALIGNMENT there).
 *   VAN_PRECOMPILED_FALLBACK  every instruction before pc ran and the one at
 *                             pc must run on the gadget path (a TLB miss, an
 *                             access that would fault or is misaligned, an
 *                             instruction the code does not cover, an
 *                             exclusive, a system call ...). The state must
 *                             be exactly the state before that instruction.
 *                             The gadget path runs it, raising its exit if
 *                             it faults, and continues to the end of its
 *                             block.
 * Memory: the code may access guest memory only through the vCPU's TLBs in
 * env: for an access of size bytes at the untagged address ua (bits 55:0),
 * entry rtlb[(ua >> 12) & env->tlb_mask] (wtlb for writes) is a hit when its
 * tag equals (ua + size - 1) & ~0xfff, and the host address is then
 * ua + addend; anything else is a miss (FALLBACK). Read-modify-write
 * accesses need both. The code returns within a bounded number of
 * instructions (the engine polls pending bits only between calls); a loop
 * returns NEXT at its head when *env->pending is nonzero. The exclusive
 * monitor (engine_reserved) is the engine's: exclusives fall back. A block is
 * charged to the budget as a whole when it is entered, whatever the code
 * runs of it.
 */
#define VAN_PRECOMPILED_NEXT 0u
#define VAN_PRECOMPILED_FALLBACK 1u

typedef struct van_tlb_entry {
    uint64_t tag;     /* untagged page VA of the access's last byte; never a page VA when invalid */
    uint64_t addend;  /* host address = untagged VA + addend */
} van_tlb_entry;

typedef struct van_precompiled_env {
    const van_tlb_entry* rtlb;    /* read TLB (readable pages) */
    const van_tlb_entry* wtlb;    /* write TLB (writable pages) */
    const uint32_t* pending;      /* the vCPU's pending bits (VAN_PENDING_*) */
    uint64_t tlb_mask;            /* TLB entries - 1 */
    uint64_t reserved[4];
} van_precompiled_env;

typedef struct van_precompiled_ret {
    uint64_t pc;
    uint64_t reason;  /* VAN_PRECOMPILED_* */
} van_precompiled_ret;

typedef van_precompiled_ret (*van_precompiled_fn)(van_cpu_state* st, const van_precompiled_env* env,
                                                  void* ctx);

typedef struct van_precompiled_block {
    uint64_t hash;                     /* van_code_hash(words, nwords) */
    const uint32_t* words;             /* the guest words the code implements */
    uint32_t nwords;                   /* 1..1024 */
    uint32_t flags;                    /* 0 */
    const van_precompiled_fn* entries; /* nwords entries: entries[i] starts at words[i]; NULL: none */
    void* ctx;                         /* passed to every entry */
} van_precompiled_block;

/* Returns a nonzero handle, or 0 when blk is malformed (hash mismatch, no
   entry, bad size or flags). The engine copies words and entries. */
uint64_t van_engine_register_precompiled(van_engine* e, const van_precompiled_block* blk);
/* After it returns no translation made later uses the registration; the
   translations that use it are dropped (running vCPUs leave them at their
   next block transition). */
void van_engine_unregister_precompiled(van_engine* e, uint64_t handle);

/*
 * Native units (region ABI, engine/README.md "Native units").
 *
 * A unit is native host code for the guest code of one 4 KiB page, matched by
 * the page's bytes: van_code_hash() of its 1024 words as an index and
 * van_unit_digest() of its 4096 bytes. Its code keeps guest registers in host
 * registers (the register map, VAN_UNIT_MAP_*), links to other units through
 * data the engine owns per address space (bindings), and leaves for the gadget
 * path at an instruction boundary. The code is immutable, position independent
 * and carries no guest words; every VA-dependent value comes from the binding
 * at run time.
 *
 * The engine matches a unit to every host code page (frame) with the unit's
 * bytes when it translates code there, binds it per address space and page
 * (the binding holds the link and inline-cache slots and the exit links) and
 * enters it from the gadget blocks that start at a covered instruction. Unit
 * code leaves for gadget code at an instruction boundary: at an exit link, an
 * instruction it does not run (faults, TLB misses the fill helper cannot
 * satisfy, misalignment), a system call, an indirect branch it cannot resolve,
 * or a poll (pending bits, budget). IC IVAU, van_engine_invalidate_code(),
 * invalidations and TLB flushes of the page, eviction and unregistration kill
 * the bindings; a vCPU running a killed binding's code leaves it at its next
 * poll. van_run_step() never enters unit code.
 */
#define VAN_UNIT_ABI_VERSION 3u  /* 2: the page memo below the TLB arrays; 3: hot and cold code, 32-bit entries */

/* van_unit.map */
#define VAN_UNIT_MAP_PINNED 0u  /* the v1 register map: 20 guest registers in host registers */
#define VAN_UNIT_MAP_STATE 1u   /* every guest register in van_cpu_state */

/* van_unit_exit.mode */
#define VAN_UNIT_EXIT_STEP 0u   /* the target instruction runs on gadgets first */
#define VAN_UNIT_EXIT_BLOCK 1u  /* continue at the target like a branch to it */

/* van_engine_register_units() results */
#define VAN_UNIT_E_UNSUPPORTED (-1) /* this engine has no region runtime */
#define VAN_UNIT_E_ABI (-2)         /* ABI version, map, map hash or CPU profile differ */
#define VAN_UNIT_E_INVALID (-3)     /* malformed description */

/* An exit the code takes to the gadget path: the target is a byte offset from
   the start of the unit's page (4-byte aligned; may lie in another page). */
typedef struct van_unit_exit {
    int32_t target;
    uint32_t mode;  /* VAN_UNIT_EXIT_* */
} van_unit_exit;

/* A direct branch to another page: target as for exits; exit indexes the exit
   (mode VAN_UNIT_EXIT_BLOCK, same target) taken when the target page has no
   native entry there. */
typedef struct van_unit_link {
    int32_t target;
    uint32_t exit;
} van_unit_link;

typedef struct van_unit {
    uint32_t abi;               /* VAN_UNIT_ABI_VERSION */
    uint32_t map;               /* VAN_UNIT_MAP_* */
    uint64_t map_hash;          /* van_unit_map_hash(map) */
    uint64_t profile_hash;      /* van_unit_profile_hash() of the profile the code was made for */
    uint64_t index;             /* van_code_hash(page words, 1024) */
    uint8_t digest[16];         /* van_unit_digest(page) */
    const void* code;           /* hot code: 4-byte aligned, executable */
    uint64_t code_size;         /* its bytes, at most 256 KiB */
    const void* cold;           /* cold code, anywhere (null when cold_size is 0): 4-byte aligned, executable */
    uint64_t cold_size;         /* its bytes, at most 256 KiB */
    const int32_t* entries;     /* 1024 entries: word i starts at code + 4 * entries[i], inside the hot or
                                   the cold code; 0 = not covered */
    const van_unit_link* links; /* nlinks link slots */
    const van_unit_exit* exits; /* nexits exit links */
    uint32_t nlinks;            /* at most 4096 each */
    uint32_t nics;              /* indirect-branch inline-cache slots */
    uint32_t nexits;
    uint32_t flags;             /* 0 */
} van_unit;

/* Registers n units (all of one map) as one handle. The engine copies the
   descriptors and keeps the code and table pointers, which must stay valid
   and unchanged until van_engine_destroy(). The first registration fixes the
   engine's map; units of the other map are refused (VAN_UNIT_E_ABI). Applies
   to translations made after it returns (existing translations keep running
   on gadgets until they are made again). Returns 0 and sets *handle, or a
   VAN_UNIT_E_* code. */
int van_engine_register_units(van_engine* e, const van_unit* units, size_t n, uint64_t* handle);
/* Drops the translations and bindings that use the handle's units. */
void van_engine_unregister_units(van_engine* e, uint64_t handle);
/* Hash of a register map (VAN_UNIT_MAP_*): van_code_hash of the ABI version
   and the host register of each guest register (0xff: in the state); 0 for an
   unknown map. */
uint64_t van_unit_map_hash(uint32_t map);
/* Hash of the guest CPU profile (cpu_profile.h) units are generated for. */
uint64_t van_unit_profile_hash(void);
/* The first 16 bytes of SHA-256 (FIPS 180-4) of a guest page's 4096 bytes. */
void van_unit_digest(const void* page, uint8_t out[16]);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* VAN_ENGINE_H */
