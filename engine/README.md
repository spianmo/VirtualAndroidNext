# engine: A64 EL0 execution engine

The engine runs guest AArch64 userspace (EL0) inside the host process with a
threaded gadget interpreter and a software MMU. It never runs kernel code:
system calls, faults, undefined instructions and pending interrupts return
from `van_run()` to the caller on the same host thread.

## What it owns

| Path | Content |
| --- | --- |
| `include/van/engine.h` | public C API: register file, exits, engine, address spaces, vCPUs |
| `include/van/cpu_profile.h` | the fixed guest CPU profile (HWCAPs, ID registers, CTR, DCZID, FPCR/FPSR masks) |
| `src/decode/a64.tbl` | decode table: one row per instruction form (pattern, class, status, emitter); `@fpsimd` stands for the forms of `gen/a64_fpsimd.py` |
| `gen/a64_fpsimd.py` | FP, Advanced SIMD and crypto forms: patterns, register roles, valid encodings |
| `gen/gen_decode.py` | table checker and generator of `decode_table.inc` |
| `gen/gen_gadgets.py` | gadget bank generator (`gadgets.S` with the FP/SIMD stub table, layout constants, gadget and FP tables) |
| `src/translate.cc` | block builder and the per-form emitters, fusions |
| `src/exec.cc` | run loop, block cache, chaining, TLB fills, slow paths, invalidation, C API |
| `src/decode.cc`, `src/profile.cc` | table lookup, DecodeBitMasks; EL0 ID-register rules |
| `src/codeid.cc` | code identity: the content hash, declared file mappings, the block profile, precompiled-code registrations and the block head that ties them to a translation |
| `src/region.cc` | native units: identity functions (page digest, map and profile hashes), registration, the frame cache, bindings and their kills, the region return ring, and the helpers region code calls (TLB fill, SP window, the link and indirect resolvers) |
| `codegen/` | `van_codegen`, the native-unit generator (both register maps), its Mac and Linux arenas and units tier; see [`codegen/README.md`](codegen/README.md) |
| `tools/` | `van_hotset` (library: the profile as a hot-set file, file ids of paths) and `van_hotset.py` (merges, shows and checks hot-set files) |
| `tests/` | unit, differential, stress, tooling and perf tests; `a64_inventory.tsv` |
| `harness/` | `van-user`, the Linux user-mode harness that runs real AArch64 programs (static binaries, busybox, the image's toybox through `linker64`) on the engine; see [`harness/README.md`](harness/README.md) |

Generated files live in the build tree only (`<build>/engine/gen/`); change
the generators, never their output.

## Contracts

### Run

- `van_run(cpu, state, budget, exit)` runs `state` in the vCPU's selected
  address space until an exit and returns its kind (`VAN_EXIT_*`).
  `van_cpu_state` begins with the layout of Linux `struct user_pt_regs`
  (`x0..x30, sp, pc, pstate`, NZCV in `pstate[31:28]`), followed by two
  zero-register slots, `tpidr_el0`, `tpidrro_el0` and the exclusive
  monitor; at 0x200 it has the layout of `struct user_fpsimd_state` (V
  registers, `fpsr`, `fpcr`, two ignored words; 0x410 bytes in all). The
  kernel keeps its task registers in this layout (`kernel/README.md`).
- Exits and the PC they leave in `state->pc` (also `exit->pc`):
  `SYSCALL` the instruction after the SVC; `PAGE_FAULT` the faulting
  instruction (`fault_addr` keeps the tag byte; `access` read, write or exec;
  `fault` translation or permission); `UNDEFINED` the instruction (`insn`;
  `imm` for UDF/HLT; `VAN_EXIT_F_UNIMPLEMENTED` when the form is valid in the
  profile but not implemented yet); `BREAKPOINT` the BRK (`imm`);
  `ALIGNMENT` the instruction; `PC_ALIGNMENT` the misaligned target;
  `SP_ALIGNMENT` the load or store whose base is SP while SP is not 16-byte
  aligned (`fault_addr` the SP); `IRQ` and `STOP` the next instruction to
  run, `pending` the bits seen; `BUDGET` the next instruction.
  `exit->esr` is an ESR_EL1-format syndrome (EC
  0x15/0x3c/0x00/0x20/0x22/0x24/0x26, ISS with WnR and the fault status
  code).
- Faults are precise and restartable: the faulting instruction has no effect,
  an access that crosses a page translates both pages before moving a byte,
  and `van_run` may be called again at any PC.
- The budget counts guest instructions per block entry: a block is entered
  only if its whole length fits in the remaining budget, except the first
  block of a call, which always runs. 0 means unlimited. Region code (native
  units) charges the guest instructions it executes and leaves at a poll at
  most 1024 instructions after the budget runs out; a head block's own
  charge is refunded when it enters its unit.
- `van_run_step()` executes exactly one instruction (one-instruction blocks
  without fusions, cached under their own key) and returns `BUDGET` with the
  next PC, or the exit that instruction raised; pending bits set at the call
  are reported before it runs.
- Out of memory while translating aborts the process with a message; there
  is no exit kind for it.
- `van_cpu_post()` is async-signal-safe and sets pending bits; they are
  polled at every block transition (direct link, return-ring hit, indirect
  table hit, dispatcher), so a running vCPU exits within one block, and by
  region code at its polls, so a vCPU in unit code exits within 1024 guest
  instructions. The engine never clears the embedder's pending bits; its own
  bit (`VAN_RGN_PENDING_KILL`, a binding of the selected space was killed)
  is never set, cleared or reported through `van_cpu_post()`,
  `van_cpu_clear()` or `van_cpu_pending()`: the run loop clears it and the
  vCPU's return rings.
- The guest FPCR (masked to AHP DN FZ RMode FZ16) and FPSR are installed in
  the host registers for the duration of `van_run` and the host values are
  restored on return; `MSR FPCR` installs the new value at once. FP/SIMD
  instructions execute as host instructions under them, so results, the
  cumulative FPSR flags (IOC DZC OFC UFC IXC IDC QC) and FPCR's rounding,
  flush-to-zero, default-NaN and alternative-half-precision modes are the
  host's, which implements the architecture.
- The exclusive monitor lives in the register file (`engine_reserved`) and
  is open after every exit and at every entry, like the local monitor after
  an exception return.
- `van_cpu_get_stats()` counts per vCPU: runs, dispatcher entries, the guest
  instructions of the blocks entered (`insns_entered`, as the budget charges
  them: a block's whole length at its entry), translations and their
  instructions, links patched, indirect misses, TLB fills and flushes, slow
  accesses, blocks invalidated, cache evictions, blocks copied from another
  address space (`blocks_cloned`), links patched at publication, unresolved
  links taken, address space switches, indirect misses whose target was
  translated already, address space selections without a TLB bank,
  dispatcher lookups that found a published block without the engine mutex
  (`blocks_found_unlocked`) and precompiled translations; profiling
  engines also count the time spent translating (`translate_ns`). A vCPU
  counts the blocks invalidated in the address space it has selected, so
  a block of a space several vCPUs have selected counts on each;
  `van_engine_blocks_invalidated()` counts each block dropped from a space
  that stays once (not those of destroyed spaces).

### Address spaces and memory

- The embedder's `van_mmu_ops.translate(ctx, va, access, page)` maps one
  4 KiB guest page (untagged, page aligned) to a host address and the
  permissions the engine may use. The engine caches the answer in TLBs and
  translations until the embedder calls `van_aspace_invalidate()`,
  `van_aspace_invalidate_all()`, `van_aspace_flush_tlb()` or
  `van_engine_invalidate_code()`. It is called on a vCPU's thread inside
  `van_run`, with no engine lock held and under the guest's FPCR/FPSR (so it
  should not use floating point), and must not call `van_*` functions; the
  same holds for `code_invalidated`.
- Invalidation ranges take tagged VAs (the tag is ignored) and are cut at the
  top of the 56-bit address space: `(0, UINT64_MAX)` is everything.
  `van_aspace_invalidate()` drops TLB entries and the translations whose PC
  is in the range (found through a per-page index, not a scan).
  `van_aspace_flush_tlb()` drops only TLB entries: translations in the range
  stay cached, their incoming links are reset, and the next entry first asks
  `translate(EXEC)` for the page, keeping them if it returns the same host
  page with execute permission and dropping them otherwise (mapping and
  permission changes that keep the code's frame cost no retranslation).
- Per vCPU: a read and a write TLB of 8192 direct-mapped `{tag, addend}`
  entries, indexed by the first byte's page and tagged by the last byte's
  page, so an access that crosses a page always takes the slow path. Top-byte
  ignore is always on for data addresses; branch targets take BranchAddr
  (sign extension from bit 55). A vCPU keeps the TLBs of the last four
  address spaces it selected (banks): selecting one of them again keeps its
  entries, selecting another takes the least recently used bank and drops
  the entries filled in it. Invalidations and TLB flushes of an address
  space drop its entries in every vCPU's banks; a flush of a whole address
  space (`van_aspace_flush_tlb()` or `van_aspace_invalidate()` of everything)
  also drops every other bank, a bank a vCPU has selected for another space
  at that vCPU's next run or selection, so an embedder that relies on a
  switch dropping a space's entries (device memory unmapped without a page
  table change) flushes the whole space it runs. A
  flush of more than 64 pages drops the entries the bank filled in the
  range (it logs up to 2048 filled entries; past that, all of them).
- Plain loads and stores (general and FP/SIMD) may be unaligned. LDAR, STLR,
  LDAPR, LDAPUR, STLUR, exclusives and LSE atomics fault with `ALIGNMENT` on
  any address not aligned to the access size (16 bytes for 2 x 64-bit pairs;
  the profile does not advertise USCAT). A load, store, exclusive or atomic
  with SP as its base (prefetches excepted) exits `SP_ALIGNMENT` before any
  effect when SP is not 16-byte aligned, as Linux's SCTLR_EL1.SA0 makes the
  hardware do: a block checks SP before its first such access and again
  after any instruction that may leave SP misaligned (a write to SP other
  than SP plus or minus a multiple of 16).
- Read-modify-write atomics and store-exclusives fault as writes (WnR set),
  load-exclusives as reads. An access that crosses a page translates both
  pages before any byte moves; a structure load or store that crosses one
  goes through a per-vCPU bounce buffer, so a fault leaves memory and the
  destination registers unchanged.
- Code identity is the provider's host page: `IC IVAU` translates the
  address and drops every translation read from that host page, in every
  address space, then calls `van_engine_config.code_invalidated`.
  `van_engine_invalidate_code()` does the same for a host range. A
  translation made concurrently from such a page (its code generation, one
  counter per bucket of host pages, changed meanwhile) runs once and is not
  cached.
- Instruction fetch keeps the architecture's rules for cross-modifying code
  (Arm ARM B2.2.5; the instruction-fetch model of Simner et al., ESOP 2020)
  and nothing stronger. A translation reads each instruction word once,
  single-copy atomically, when it is made. Once an IC IVAU of a page has
  completed, a vCPU ordered after it (it entered `van_run` after the IC IVAU
  returned, or it read a value stored after the DSB that follows the IC IVAU
  and then executed ISB) runs code no older than the stores to that page
  made before the IC IVAU. Without such ordering, fetches of one location
  are not coherent with each other (CoFF): a vCPU that ran version k of an
  instruction may run version k-1 again until an IC IVAU after the store of
  k completes. That happens when its own translation of k raced with another
  invalidation of the page and ran once uncached while another vCPU's
  translation of k-1 was cached; no vCPU runs code older than the last
  completed IC IVAU allows.
- DC CVAC, CVAU and CIVAC maintain nothing but translate their address as a
  read and fault like one (ESR CM and WnR set, `access` read), as IC IVAU
  does; DC ZVA writes and faults as a store.
- The translation cache holds at most `van_engine_config.cache_bytes`
  (default 256 MiB) over all address spaces; a translation that would pass
  it first drops every translation of the address spaces used least
  recently (selected or left by a vCPU; those no vCPU has selected first,
  the translating vCPU's own last) until the cache holds at most three
  quarters of the budget (`cache_evictions` counts them). A space no vCPU
  has selected is unpublished whole and retired in one generation, its
  blocks' links left as they are (they lead only to each other).

### Translation, chaining, threading

- A block starts at any PC and ends at an unconditional branch, an exception
  or undefined instruction, ISB, IC IVAU, the end of its 4 KiB page, or
  `max_block_insns` (default 256). Conditional branches leave through a link
  and fall through inline. Blocks are cached per address space, keyed by PC
  with the mode in the key's low two bits (1: single-step blocks).
- A block an address space needs is copied, not translated, when another
  address space has a live block with the same key whose PC maps the same
  host code page (the engine keeps the first one published per key and
  host page): the copy has the same stream, its own records and unresolved
  links, and the source's head (profile counter and precompiled entry).
  Copies are made under the engine mutex, never of single-step or exit
  blocks, never while precompiled code is registered, never of a source
  translated before the last registration or unregistration of native
  units, and in profiling engines only when neither address space declares
  files; a copied head block is bound to its unit in its own space. A zygote's children
  thus share the work of translating the code it ran.
- Chaining is data only: a link `{first gadget, &first operand}` is patched
  with one 16-byte store when its target is first reached; BL pushes
  `{return pc, return link}` on a 16-entry per-vCPU return ring that RET
  pops; BR/BLR/RET misses go through a 16384-entry per-address-space target
  table (direct-mapped by the target's bits 2 and up xor its bits 16 and
  up), then the dispatcher. A run starts at the block the table holds for
  its PC when there is one; the dispatcher enters a run's first block in
  the table when that block was cached already (a PC runs start at again,
  such as the one after a system call). A new block's links to blocks its
  address space has already are patched when it is published. Killing a
  block resets its own and its incoming links and its table entry. The
  return ring, pending word and TLBs are per vCPU; the register file is per
  task.
- The fault PC comes from a per-block map from instruction to stream word,
  so fused and multi-word entries need no special cases.
- Threading: a vCPU runs on one thread at a time; several vCPUs may run the
  same address space at once. Publication, kills and link patching hold the
  engine mutex; the dispatcher looks a block up without it (the block maps
  are open-addressing tables of atomic pointers that changes under the
  mutex keep readable: a lookup may miss a block a concurrent deletion
  moves, never returns one unpublished before its last quiescent point, and
  a replaced table is retired like a block). A published live block found
  that way is entered at once; the link that led there is patched and the
  target table entered only if the mutex is free (a later pass does it
  otherwise). A new block takes the mutex once, to be published or copied
  (the copy source is looked up without it first). Translation, provider
  calls and freeing retired blocks run without it; a link that several
  vCPUs resolve is patched once. A contended engine mutex spins a bounded
  while (128 tries) before its thread sleeps.
  - IC IVAU on any vCPU and `van_engine_invalidate_code()` from any thread
    may run while vCPUs run; those stop using the dropped translations at
    their next block transition (an ISB always ends a block).
  - `van_aspace_invalidate()`, `van_aspace_invalidate_all()` and
    `van_aspace_flush_tlb()` write the address space's TLB banks of every
    vCPU, selected or kept (a whole-space flush: every bank, see above),
    under the engine mutex. They run only while no vCPU inside `van_run`
    has the space selected and none can select it and enter `van_run`
    before they return (the embedder stops those runs and holds every
    vCPU out of new ones, like a TLB shootdown: a kept bank's entries are
    used again as soon as its vCPU selects the space); a vCPU inside
    `van_run` of another space keeps running, since its kept banks are not
    in use. `van_aspace_flush_tlb_deferred()` is the space's part of
    `van_aspace_flush_tlb()` alone (the translations in the range are
    verified again; no bank is written), under the same rule; the
    embedder then drops the range from each vCPU's bank of the space with
    `van_cpu_flush_tlb_range()`, on that vCPU's thread outside `van_run`,
    before it runs the space again (the freestanding kernel's host keeps a
    flush log per space for that, `runtime/README.md`).
    `van_cpu_flush_tlb()` drops one vCPU's entries of every space it keeps
    a bank of (device memory unmapped without a page table change), while
    it is not inside `van_run` (its own thread between runs). The count of
    full flushes, which other threads make too, is atomic.
- Reclamation: a killed block is retired (after it is unpublished from
  every structure a vCPU reads without the mutex) and freed once every vCPU
  inside `van_run` has passed a quiescent point since; a vCPU passes one
  whenever it selects a block to enter, and then clears its own return ring
  if anything was retired. Without the mutex (a run's first block, a block
  found without it) it marks itself running, then reads the retire
  generation (both sequentially consistent, so a concurrent free either saw
  it running or freed only what it can no longer reach), checks again that
  the block it enters is live, and clears its ring if the generation
  moved. Only the owner writes a vCPU's ring. The blocks of a destroyed
  address space are freed the same way.
  A vCPU that runs chained blocks without returning to the dispatcher
  delays freeing, not correctness. At the end of a run a vCPU frees what it
  held back only if the mutex is free (else the next quiescent point of
  any vCPU does).
- Interleaving points (`VAN_TEST_POINT` in `src/internal.h`): around a
  translation's read of the code and its publication, around IC IVAU's
  kill, in the dispatcher's lookup without the mutex (between its read
  of the block table and the probe, and between a block found live and the
  read of the retire generation), in a host invalidation between its blocks'
  kill and its bindings', and in the region resolvers after their lookup of
  a target's unit. Only `van_engine_hooked`, a test library built from the same sources
  with `VAN_ENGINE_TEST_HOOKS`, calls a hook there; `engine-code-race`,
  `engine-region-race` and `engine-code-stress-jitter` link it.

### Code identity, profile and precompiled code

- Content hash: `van_code_hash(words, n)` of a block's instruction words
  (32-bit values, from its first instruction), all arithmetic mod 2^64:
  `h = 0x56414e434f444531 ^ (n * 0x9e3779b97f4a7c15)`; per word `w`:
  `k = rotl(w * 0x87c37b91114253d5, 31) * 0x4cf5ad432745937f`,
  `h = rotl(h ^ k, 27) * 5 + 0x52dce729`; then `h ^= n` and murmur3's
  fmix64 (`h ^= h >> 33; h *= 0xff51afd7ed558ccd; h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53; h ^= h >> 33`). It identifies code across runs,
  processes and load addresses; matching always compares the words too.
- File identity: `van_aspace_map_file(as, va, len, file_id, offset)`
  declares a page-aligned range as a mapping of an opaque nonzero file id at
  a file offset; later declarations replace overlapping parts,
  `van_aspace_unmap_file()` removes them. Both drop the translations in the
  range (so a translation carries the identity declared when it was made)
  and may run while vCPUs run. The declarations live in the address space;
  the engine reads them only to label profile entries.
- Profile (`VAN_ENGINE_F_PROFILE` at engine creation; off by default): one
  entry per distinct `(hash, words, file id, file offset of the first
  instruction)`, shared across address spaces and living as long as the
  engine, counting entries into blocks with that key.
  `van_engine_profile_size/read/reset` read and zero it; entries are only
  appended. Counts are plain increments (concurrent entries into one block
  may lose some). Single-step blocks are not counted. Without the flag no
  block carries a counter, so the off state runs exactly the code it ran
  before profiling existed.
- Block head: a translated block (not a single-step one) starts with
  `count` (operand: the entry's counter) when the engine profiles, then
  `pre_call` (operand: the code; data: its context and the block's PC) when
  a precompiled registration matches the block's words; the block's own
  stream follows and is the fallback. The per-instruction map counts the
  head as part of the first instruction.
- Precompiled code: `van_engine_register_precompiled()` takes data only (the
  guest words, a per-instruction entry table, a context; the engine copies
  them and indexes the content hash of every suffix `words[i..n)` that has
  an entry). A new block whose words equal such a suffix enters `entries[i]`.
  Blocks cut differently (page end, `max_block_insns`) do not match and run
  on gadgets. Registration applies to translations made afterwards;
  unregistration drops the translations that use it (and makes translations
  in flight transient). Stale code needs nothing special: IC IVAU,
  `van_engine_invalidate_code()` and mapping changes drop the translation
  like any other, and the new words no longer match.
- Precompiled ABI (`engine.h` has the details): `fn(state, env, ctx)` is an
  AAPCS64 function called from `pre_call` with `state->pc` = the entry PC
  and NZCV in `state->pstate`; it calls no `van_*` function (a signal
  handler interrupting it may call `van_cpu_post()`). The guest's FPCR is in
  `state->fpcr` and the host FPCR (an MSR FPCR writes both), its FPSR only
  in the host FPSR (`state->fpsr` is written back when `van_run()` returns).
  It runs guest instructions on the register file and guest memory through the
  vCPU's TLBs in `env` (a hit needs the entry at the first byte's page
  tagged with the last byte's page, like the gadgets' probe) and returns
  `{pc, reason}` at an instruction boundary: `NEXT` continues at `pc` like an
  indirect branch (pending bits, budget, PC alignment checked there);
  `FALLBACK` means the instruction at `pc` must run on gadgets (TLB miss, a
  fault, an uncovered instruction, exclusives, system calls) with the state
  exactly as before it. FALLBACK at the entry PC runs the block's own stream;
  at another PC the engine continues there through the indirect table (the
  block there may enter the code again; a second fallback at its entry runs
  its stream), so faults are the gadget path's, precise and restartable.
  Budget: the block is charged as a whole on entry. The code returns within
  a bounded number of instructions.

### Native units

A native unit is host code for the guest code of one 4 KiB page that keeps
guest registers in host registers and stays native across branches (region
ABI version `VAN_UNIT_ABI_VERSION` 3, declared in `engine.h`; the embedder
owns the code, the engine never writes or frees it).

- Code: a unit's code is a hot part (`van_unit.code`, `code_size`) and a
  cold part (`cold`, `cold_size`, or none), each at most 256 KiB, anywhere in
  executable memory; its 1024 entries are signed 32-bit word offsets from
  the hot part's start that lead into either part (0: not covered). The
  embedder places the parts (the units tier puts every unit's hot part
  together and the cold parts after them).

- Identity: a unit matches a page by `van_code_hash()` of its 1024 words (the
  index) and `van_unit_digest()`, the first 16 bytes of SHA-256 of its 4096
  bytes (units carry no guest words, so the digest stands in for the word
  compare); an equal index with another digest matches nothing.
  `van_unit_profile_hash()` names the CPU profile a unit was made for.
- Register maps: `VAN_UNIT_MAP_PINNED` keeps guest x0-x4, x8-x11, x16,
  x19-x25, x29, x30 and SP in host registers (x0-x4, x8-x11, x19, x21, x22 as
  themselves; x16 in x5, x20 in x6, x23 in x7, x24 in x12, x25 in x13, x29 in
  x14, x30 in x15, SP in x28) and the other twelve in the register file, the
  twelve least used over an API 37.0 hot set; `VAN_UNIT_MAP_STATE` keeps all of
  them in the register file. `van_unit_map_hash()` is `van_code_hash()` of the
  ABI version and each guest register's host (0xff for the register file). An
  engine runs units of one map: the first registration fixes it.
- Layout: `gen/gen_gadgets.py` holds the map and the offsets region code uses
  (the vCPU block's region area from 0x180 and its SP window at 0x60, the page
  memo below the TLB arrays, bindings,
  the region return ring, the native target table, the tails) and writes them
  to `van_unit_abi.h`; the vCPU block is 2 KiB, aligned to 1 KiB for the ring.
  The region's gadgets and tails follow the stub table, so the rest of the
  bank keeps its layout.
- Registration (`van_engine_register_units()`) is data: the engine copies the
  descriptors and validates them (entries inside a part, the parts aligned
  and whole words, slot counts, every link's exit of mode BLOCK with the same
  target); it applies to translations
  made afterwards. Unregistration kills the bindings of its units and makes
  translations in flight that looked one up be made again.
- Frame cache: the first translation of a mode-0 or exit block from a host
  code page hashes the page (and computes the digest only when the index has
  candidates); the result is kept per frame until the frame's code is killed
  (IC IVAU, `van_engine_invalidate_code()`) or the registrations change, and
  each vCPU keeps a copy of its recent results that it uses without a lock
  while the frame's code-generation bucket stays. A kill raises the bucket's
  generation and erases the frame's entry in one hold of the cache's lock,
  so a lookup that read the raised generation hashes the page again. One
  match serves every address space mapping the frame.
- Bindings `(address space, page VA, unit)` hold the unit's per-space data
  region code reaches through host x27: the page VA, link slots
  `{native entry, binding}` (unresolved ones lead to the link resolver,
  targets without an entry to gadget code), inline-cache slots `{pc, entry
  record}` (filled once per life) and the exit links (the engine's links, to
  a mode-0 block or to an exit block). Only the engine looks them up, under
  its mutex. A binding dies with its page's code or mapping: IC IVAU and
  `van_engine_invalidate_code()` of its frame, `van_aspace_invalidate*()`,
  TLB flushes of its page (deferred ones too), file declarations of its page,
  eviction and destruction of its space, and unregistration of its unit. A
  kill resets its exit links, its slots, every slot and native-table entry
  that leads into it, kills its head blocks, retires it like a block and
  posts the internal pending bit to the vCPUs that have its space selected.
- Head blocks: a mode-0 block whose first word the frame's unit covers is the
  profile counter (profiling engines) and `rgn_enter`, which refunds the
  block's charge, loads the pinned registers and branches to the unit's entry
  for that word; its extent (instruction count, profile key) is the block the
  gadget path would make. Precompiled code is not consulted for it. Every
  covered word is an entry. The binding is found or made when the block is
  published (or copied into another space); a translation with a head that
  raced with an invalidation of its page (or of another page of its
  code-generation bucket) is made again without one and runs once, so the
  next dispatch there makes the head again.
- Exits continue at an instruction boundary: through an exit link and
  `van_follow` (an uncovered word, a target known when the unit was made),
  through the run loop into the exit block of the instruction (code 26: TLB
  misses the fill helper cannot satisfy, faults, page crossings,
  misalignment), at a poll (code 27: pending bits or budget, at the transfer
  not taken), at SVC (directly to `van_leave` as a system call), or into the
  gadget path's indirect branch. Exit blocks (key mode 2) never have a head and
  end before the next word the unit covers, with a link to the head block
  there, so faults are the gadget path's, precise and restartable.
- Calls push `{guest return pc, host return address, binding}` on a 32-entry
  per-vCPU region return ring that RET compares; the ring is cleared with the
  gadget ring (quiescent points after a retirement, selection changes) and
  when the vCPU sees the internal pending bit. Indirect branches try the
  site's inline cache (an empty one asks the resolver, which fills it),
  then the space's 8192-entry native target table
  (filled by the resolver, which only tries the engine mutex, and by the
  dispatcher when it enters a head block in the gadget table), then the
  gadget path. A mapped target no unit covers gets a record of its own (one
  per target and space, at most 65536, kept until the space is destroyed)
  that the resolver puts in the site's inline cache and the table: its entry
  takes the gadget path's indirect branch to the target, so later branches
  there skip the resolver.
- Memory: region code probes the TLBs as the gadgets do, with an invalid tag
  of `1 << 63` that no untagged page equals; the fill helper fills the TLB or
  refuses (fault, page crossing). The page memo (ABI 2): 32 entries
  `{untagged page, addend}` just below each TLB array of a bank (the read
  memo below the read TLB, the write memo below the write TLB, slot k at
  `-16 * (k + 1)` from it), one per guest base register (x0-x30, SP in slot
  31). Unit code checks an access's slot or the TLB and writes a slot only
  with a copy of an entry of the same TLB array it has just read, so a slot
  holds only a translation its bank's TLB held; every flush of a bank drops its memo (a
  range flush the slots of the range's pages), and a bank's memo goes with
  the bank across selections. The SP window caches the stack page's
  translation for SP-based accesses of units without the memo; every flush
  of a bank of the vCPU and every selection drops it.
- Threading: region code takes no lock; the link resolver takes the engine
  mutex, the indirect resolver only tries it; both call the provider without
  it. A vCPU running code of a killed binding leaves it at its next poll.
  `van_run_step()` and single-step blocks never enter unit code.
- Statistics (`van_stats.rgn_*`): entries, exits by kind, resolver and fill
  helper calls, bindings made and frames matched; hit paths are not counted.

### Hot-set files

Version 1, text (`tools/van_hotset.py`, `tools/hotset.h`):

```text
van-hotset 1
runs <n>
file <file id> <name>
block <count> <hash> <file id> <offset> <words>
```

Lines starting with `#` and empty lines are ignored; fields are separated by
one space and a file's name is the rest of its line. Ids and hashes are 16
lowercase hex digits, the offset is hex (`-` when the file id is 0), the
count decimal, and `<words>` the block's words as comma-separated 8-digit
hex, or `@<n>` (n words at the offset of the file; file-backed blocks only).
A block is identified by `(hash, file id, offset, word count)`; merging sums
counts and runs. Writers list files first and blocks by decreasing count.
`van_hotset.py merge -o OUT IN...` merges files (IN: files, or directories
of `*.hotset` files), `show` prints totals, coverage (blocks holding
50/90/99% of the executed instructions, counted as entries times words) and
the hottest blocks; both refuse a block whose words do not match its hash (a
damaged or cut-short file). `check [--root DIR]` lists those blocks and,
under a guest root, file-backed blocks whose words differ from the files. `van-user
--profile-dir DIR` writes one hot-set file per process image
([`harness/README.md`](harness/README.md), "Profiles").

### Exclusives and atomics

- LSE atomics (LD<op>, ST<op>, SWP, CAS, CASP, every A/L/AL variant and size)
  execute as the same host instruction, with the same ordering, on the
  translated host address; ST<op> is LD<op> into the zero register.
- LDXR/LDAXR/LDXP/LDAXP load with the host instruction of the same kind and
  record the monitor `{untagged VA, host address, size, value(s)}`; they
  probe the read TLB and fault as reads, the store-exclusive does the write
  check.
  STXR/STLXR succeed only when the monitor holds the same VA, host address
  and size, and then store with a host CAS (CASL for STLXR) of the observed
  value; STXP/STLXP of 2 x 64 bits use CASP, of 2 x 32 bits a 64-bit CAS.
  Every store-exclusive and CLREX opens the monitor. A store-exclusive whose
  monitor does not match reports failure without an access, so it never
  faults; the architecture leaves that order IMPLEMENTATION DEFINED.
- ABA: a store-exclusive also succeeds when other stores changed the memory
  and put the observed value back. The architecture would make it fail; the
  Linux arm64 user ABI and its users (futexes, ART's lock words, libc++
  atomics, CAS and fetch-op retry loops) rely only on what this provides: a
  store-exclusive that succeeds wrote atomically over the value its
  load-exclusive returned, and a failure is always allowed.
- ART's compare-and-swap loop, exactly `L: ld[a]xr Rt, [Xn]; cmp Rt, Re;
  b.ne F; st[l]xr Ws, Rv, [Xn]; cbnz Ws, L` (32 or 64 bits, Rt, Re, Rv, Xn
  distinct from each other where it matters, Ws not Xn or Rv), runs as one
  CAS gadget of the loop's ordering: on success Rt = Re, Ws = 0, NZCV of the
  compare, the monitor open, and execution continues after the CBNZ; on
  failure Rt holds the memory value, NZCV that compare, the monitor is set as
  after the load-exclusive and the branch to F is taken. A TLB miss or a
  misaligned address runs the unfused entries kept behind the head. Fetch-op
  and swap loops are not fused.

### FP and Advanced SIMD

- Every form of `gen/a64_fpsimd.py` has a stub per valid encoding (register
  fields excluded): the instruction with its registers renamed to host
  v0-v5 (general registers x9, address x12), then `ret`. A family gadget
  loads the guest V registers of the instruction from the register file,
  calls the stub, and stores the result; FCMP-class stubs run only from
  flag-setting families. FMOV immediate, MOVI/MVNI/ORR/BIC (vector,
  immediate) are constants computed at translation; FCCMP tests its
  condition in the gadget. One shared stub table, not per-encoding inline
  gadgets, keeps the bank small at the cost of a call per instruction.
- FP/SIMD LDR/STR/LDP/STP/LDNP/STNP (all sizes and modes, literal included)
  are host loads and stores of host v14/v15; LD1-LD4/ST1-ST4 (multiple
  structures, single lanes, replicate, post-index by immediate or register)
  run their stub on the translated address.
- Encodings of features outside the profile (FCMA, FHM, BF16, I8MM,
  FRINTTS, SM3/SM4, SVE, SME) have no row and exit `UNDEFINED`;
  `engine-llvm-profile` keeps the accepted set equal to LLVM's for the
  profile's features.

### Gadgets and host registers

- The bank is AArch64 assembly from `gen/gen_gadgets.py`, one source for
  Mach-O and ELF. A translated block is a stream of `{gadget, operand}`
  pairs (plus data words); every gadget ends with
  `ldp x16, x22, [x21], #16; br x16` or a branch to a shared tail. A
  gadget that takes a direct link (B, B.cond, BL, CBZ/CBNZ, TBZ/TBNZ, the
  fused compare-and-branch heads, a return-ring or indirect-table hit)
  carries its own copy of the link-follow sequence (poll the pending word,
  charge the budget, `br` to the target's first gadget), so each has its
  own indirect branch for the host's predictor; only the pending and
  budget exits are shared.
- Pinned: x20 `van_cpu_state*`, x21 stream cursor, x22 operand, x23/x24 read
  and write TLB, x25 the vCPU block (pending word, ring, exit record), x26
  remaining budget, x27 current block stream, x28 indirect table, x29 the
  frame pointer of `van_enter` (never written by gadgets). x18 is never
  named. x19 forwards a result: producer gadgets (integer loads, the
  add/sub, logic, shift, move and conditional-select families, constants)
  leave their result in x19 as well as in the register file on every path
  (after a slow path, from the register file), and when an instruction's
  first source is the register the instruction just before it wrote, both
  translated as one gadget each, the translator gives it the forward
  variant (`_f`: loads through their base, the same families, CBZ/CBNZ,
  TBZ/TBNZ, the fused compare-and-branch heads), which takes that source
  from x19 instead of the register file. Host v0-v5, v14 and v15 are FP/SIMD scratch; `van_enter` saves the
  callee-saved d8-d15. Guest NZCV stays in the host NZCV while the stream
  runs; only gadgets declared flag-setting contain flag-setting
  instructions. `engine-gadget-bank` checks these rules on the disassembled
  object.
- Guest registers live in the state; register 31 is resolved when a block is
  translated (slot 31 SP, slot 34 reads zero, slot 35 absorbs writes).
  Operand words use byte-wide register fields (`rd[7:0] rn[15:8] rm[23:16]
  a[31:24]`) with immediates at bit 24 (loads/stores) or bit 32. Gadget
  families are generic (registers decoded from the operand), except the
  loads and stores with SP as their base (immediate offset, pre- and
  post-index; integer, pair and FP/SIMD): their gadgets read SP at its
  fixed displacement, and the block's first such access folds in the SP
  alignment check (a `_sp_c` gadget instead of `sp_check` and the access;
  a misaligned SP leaves with the PC of the entry before the cursor).
- Gadget names exist only in the tests (`tests/gadget_names.h`); the library
  carries the gadget addresses.
- `pre_call` is the only gadget that calls code outside the engine: it
  spills NZCV to the register file, calls the precompiled entry through its
  operand (an AAPCS64 call; x19-x29 survive it, x19 holds the entry PC) and
  reloads NZCV, so it is declared flag-setting. The vCPU block holds the
  pointer to the vCPU's `van_precompiled_env` at `VC_PRE_ENV`.

### CPU profile

`AT_HWCAP = 0x32BFFF`, `AT_HWCAP2 = 0`, MIDR `0x000F0010`, CTR_EL0
`0x8444C004` (IDC = DIC = 0), DCZID `4` (64-byte DC ZVA). MRS of the ID space
follows Linux's EL0 emulation: MIDR, MPIDR and REVIDR at CRm 0; CRm 2..7 read
the profile's value or zero; anything else is undefined. TPIDR_EL0 (rw),
TPIDRRO_EL0 (ro), NZCV, FPCR, FPSR, CNTVCT_EL0, CNTVCTSS_EL0, CNTFRQ_EL0,
CTR_EL0 and DCZID_EL0 are served; other system registers are undefined.

## Instruction scope

Everything in the CPU profile is implemented (`a64_inventory.tsv` lists
every form and its tests; no form is "unimplemented"): all integer data
processing including flags, bitfield moves, CCMP/CCMN, the CSEL family,
multiplies, divides (by zero gives zero), CLZ/CLS/RBIT/REV*, CRC32/CRC32C;
every integer load and store (all sizes, signed, unscaled, unprivileged as
normal, pre/post-index, register offset, literal, pairs including LDPSW and
LDNP/STNP, LDAR/STLR/LDAPR, LDAPUR/STLUR, PRFM as a no-op without a gadget); exclusives
(LDXR/STXR/LDXP/STXP and their acquire/release forms), CLREX and every LSE
atomic; FP and Advanced SIMD (scalar and vector data processing, FP16,
conversions, compares, FCCMP/FCSEL, every load/store form), DotProd, RDM,
JSCVT, AES, PMULL/PMULL2 (8 and 64 bits), SHA1, SHA256, SHA512 and SHA3;
all branches; hints (including the PAC hint space and BTI) as no-ops without a gadget;
barriers; DC ZVA/CVAU/CVAC/CIVAC; IC IVAU; SVC, BRK, HLT and UDF exits.
Guest register 18 is an ordinary register (`guest_register_18` covers it as
a writeback, pair and atomic base and in ALU and FP/SIMD moves; the
differential harness never names it on the host).
LDAPUR/STLUR (FEAT_LRCPC2) are served although the profile advertises only
`lrcpc`, like CNTVCTSS_EL0.

Fusions: CMP/CMN/TST (register or immediate) + B.cond, ADRP + ADD,
ADRP + LDR (a TLB miss falls back to the unfused entries behind the head),
and ART's LDAXR/CMP/B.NE/STLXR/CBNZ loop into one CAS gadget.

Pair gadgets: the generator's `PAIRS` lists adjacent gadget pairs (the
hottest of an API 37.0 boot and UI session on 4 vCPUs whose first gadget
continues with the next entry); a pair gadget is the first gadget's body
with the second's inlined where the first continues (its slow paths and
exits are both gadgets' own). The translator replaces the first gadget of
such an adjacent pair, left to right, with the pair gadget after the block
is emitted; the second entry stays in the stream (the pair gadget steps
over it, a block entered there or a fault there needs nothing special),
so the per-instruction map, links and relocations are unchanged.
Single-step blocks have none. Pairs of FP/SIMD stub calls are not listed:
two stub calls in one gadget made the FMLA loop slower.

`gen/gen_gadgets.py --check` prints the gadget and stub counts of the bank,
and `engine-inventory` the form counts of the decode table.

## Build and test

```sh
cmake --preset host -B .build/engine -DVAN_ENABLE="engine;tests"
cmake --build .build/engine
ctest --test-dir .build/engine -L unit --output-on-failure
ctest --test-dir .build/engine -L tooling --output-on-failure
```

On the build server: `tools/dev/dgx --sync '<the same with -B ../build-engine>'`.
Benchmarks: configure with `--preset host-release -B .build/engine-rel`, then
`ctest --test-dir .build/engine-rel -L perf -V`.

| Test | Suite | What it checks |
| --- | --- | --- |
| `engine-unit` | unit | decoder and table, exits (SP alignment included), translation cache and its budget (the least recently used address space evicted first), its block maps (open addressing) against a reference map, copies of another address space's translations (same host page: copied with their own links; another host page: translated; host invalidation drops both), chaining, ring and table, a run started at the table's block without the engine mutex (another thread holds it; a killed block not entered that way), fusions, budget and pending, single step, TLB, TBI, invalidation ranges and TLB-only flushes, TLB banks across address space switches (kept, least recently used replaced, flushes of a space not running, whole-space flushes; three vCPUs on three spaces: flushes of a space while other vCPUs run theirs, and each vCPU's own flush, reach every kept bank; a space's deferred flush leaves each vCPU's bank to that vCPU's range flush, which keeps its bank of another space, and a remapped code page is translated again), the engine's count of invalidated blocks (once per block, whichever vCPUs have its space selected; none for a destroyed space), cache maintenance faults, guest register 18, system registers, FP values, FPCR modes and FPSR flags, constants, structure accesses across pages, the monitor model, atomics' faults and alignment, LSE values, the CAS-loop fusion, result forwarding (forward variants chosen, results with TLB misses, a block entered at the consumer), pair gadgets (chosen left to right, results cold and warm, an SP alignment exit and faults in either entry of a pair), the public headers and API from C; the content hash's fixed values, profile counts (chained entries, sharing by content across addresses and address spaces, file identity with split and removed declarations, reset, single steps uncounted, off by default); precompiled code with a test-only precompiled block (`tests/test_codeid.cc`, implementing a ten-instruction block natively through the TLBs; expected states worked out from the architecture, the gadget path compared as well): cold and warm TLBs, a forced return at every instruction boundary (NEXT and FALLBACK), entry at every PC of the block and at another address, an uncovered instruction, precise page and permission faults in the middle, IC IVAU, host invalidation and unregistration dropping its use, no match for blocks cut differently, profile counting, an interrupt (a signal) while the code runs and the budget around it; a second block entered through a chained link sees the NZCV and FPSR the gadget code before it set; native units: SHA-256 vectors (FIPS 180-4 and the padding boundaries), the page digest, the map hashes against a recomputation, the pinned profile hash, the vCPU block's 1 KiB alignment, what registration refuses (`VAN_UNIT_E_ABI`, `VAN_UNIT_E_INVALID`) and the map the first registration fixes |
| `engine-region` | unit | the region runtime with the hand-written units of `tests/rgn_units.S` (pinned and state map), each case against the gadget path from the same state (registers, NZCV, memory, exit): straight-line code, an uncovered word through its exit block, SVC, entries in the middle of a unit, loads and stores with cold TLBs and fills, page crossings, precise and restartable translation and permission faults, links between units (resolved once; to an unmapped page: the gadget path's instruction abort, native once mapped), calls and returns through the region ring and past its depth, an empty ring entry matched by a RET and the ring cleared by a selection, the SP window and SP misalignment, the inline cache (filled once, monomorphic), the native table (filled by the resolver and by the dispatcher), an uncovered indirect target, BR inside the page and misaligned, RET to another place, the budget's overshoot, pending bits from a thread and from a signal while a unit loops, single step, every kill (host invalidation, TLB flush, invalidation, unregistration, new code, translations made before a registration) and the link slot, inline cache and table entry it resets, a digest mismatch, copies bound in another address space and a unit at another VA, profiling, the indirect resolver while another thread holds the engine mutex, and bindings killed by host invalidations and IC IVAU of another vCPU while a vCPU loops in them |
| `engine-region-race` | unit | `tests/test_region.cc`'s hooked cases on `van_engine_hooked`: a vCPU's lookup of a page's unit paused between the raise of the page's code generation and the kill of its bindings by a host invalidation of the page, whose bytes changed (a head translation, the link resolver, the indirect resolver): the run entered before the invalidation returned runs the old code or the new, every run entered after it the new code on both vCPUs; and a head translation that raced with an invalidation of another page of its bucket runs once without its head, the next runs enter the unit |
| `codegen-unit`, `codegen-diff`, `codegen-tier`, `engine-unit-diff`, `codegen-llvm`, `codegen-hotset-diff` | unit, tooling, integration | the generator: its encoder, lowering and lint, generated units against the gadgets (on a stand-in runtime and registered with the engine) over engine-native-diff's classes, its code through llvm-objdump, the pages of a hot set ([`codegen/README.md`](codegen/README.md), Tests) |
| `engine-native-diff` | unit | sequences per class run natively and in the engine from the same state; X and V registers, SP, NZCV, FPCR, FPSR, memory and exits must match; every form the inventory attributes to a class must be reached by it. Classes: alu, fuzz, pcrel, branch, loop, ldst, fault, align (also with SP misaligned; the class must raise SP alignment faults), sys (including DC/IC on guard pages), exc, simd (random FP/SIMD with FPCR changes), simd_sweep (every valid FP/SIMD encoding once), simd_fuzz (random words of the FP/SIMD space), simd_ldst, simd_fault, atomic, atomic_fault, excl (LL/SC retry loops, failing store-exclusives, and ART's CAS loop, whose fused head the class must reach), pairs (every entry of the generator's `PAIRS` as the two instructions the translator pairs: forward variants reading the instruction before, branches and indirect branches to computed or loaded targets, SP accesses with and without the alignment check, an address from a load or a constant; the class must substitute every pair gadget in blocks that ran, on Darwin all but those that read TPIDR_EL0); on Linux also sys_tpidr and svc |
| `engine-atomic-stress` | unit | 8 threads, one vCPU each, on one address space with random interrupts: LDADDAL, the fused CAS loop, LDXR/STXR, a SWPA/STLR spinlock, CASP and LDXP/STXP counters must come out exact |
| `engine-code-stress` | unit | code invalidation while vCPUs of one address space run (ART JIT pattern): runners loop over chained blocks, BL/RET and BLR into a function a writer vCPU keeps rewriting, completing each version with DC CVAU/DSB/IC IVAU/DSB/ISB and then publishing its number, while synchronized runners read that number, execute ISB behind a control dependency and call the function through the table (BLR) and a direct link (BL), another vCPU loops on IC IVAU and a host thread calls `van_engine_invalidate_code()`; counts must be exact, a runner never runs a version older than the newest it ran minus one (calls that ran the previous version are counted, not failed), a synchronized runner never one older than the number it read, and the last version is seen at the end (run it, the jitter variant and `engine-code-race` under ASan and ThreadSanitizer too, see below) |
| `engine-code-stress-jitter` | unit | `engine-code-stress` on `van_engine_hooked` with random busy-wait delays by role at the interleaving points; a runner runs the previous version after a newer one (allowed, counted) in roughly one run in seven |
| `engine-code-race` | unit | fixed orderings of translation, a writer's store and IC IVAU, and unrelated invalidations on vCPUs paused at the interleaving points: the CoFF outcome of a raced translation, no code older than a completed IC IVAU after a newer version, raced translations never cached, the new version on `van_run` entry after IC IVAU completed and, inside one `van_run`, after a flag plus ISB through a patched BL link and through the indirect table; and the two orderings that keep the dispatcher's lookup without the mutex memory-safe: a block killed between the lookup and the vCPU's quiescent point is not entered (the vCPU translates the new code), and a block table replaced while a vCPU probes it is retired, not freed, until that vCPU's next quiescent point. Each case keeps three kinds of checks apart: the architecture's rules (`CHECK_EQ`, `ALLOWED` with every permitted outcome), that its ordering was reached (`REACHED`), and, where the architecture allows several outcomes, the one this engine produces (`ENGINE`, e.g. version 1 after 2 in the CoFF case); an engine with stronger fetch changes only the last |
| `engine-aspace-churn` | unit | address spaces destroyed as the kernel host destroys them: 4 vCPU threads run the processes of 6 address spaces (one shared code page, translations copied between the spaces; a data page each) under a small translation budget, sometimes wait idle with their space still selected and drop their TLBs; an ended process's space is destroyed by the vCPU thread that dropped its last reference or by another thread, while other vCPUs may still have it selected and select or run other spaces (a vCPU selects a space only when it differs from its last selection, a word the destroying thread clears first); every run must end at its SVC with its calls and its data word exact, at least 100 spaces destroyed and 10 deselected on another vCPU, and no ThreadSanitizer report |
| `engine-tsan-scope` | unit | ThreadSanitizer builds only: the built-in suppressions hide races on guest memory and nothing else. Two vCPUs race on the same guest bytes through every slow-path copy (GPR and vector accesses across a page, structure accesses through the bounce buffer, DC ZVA): no report may remain; two vCPUs miss the TLB on fresh pages whose provider bumps a plain counter: that race must be reported |
| `engine-bench` | unit, perf | ns per guest instruction for an ADD chain, a load-add-store loop, a branchy loop, a SIMD FMLA loop, a NEON copy, the CAS loop fused and unfused, a LDADDAL loop; ns per SVC round trip; checks its own results (`--profile`: the same with block counters) |
| `engine-hotset` | tooling | `tools/van_hotset.py` on files written by the engine and `van_hotset` (`engine_hotset_writer`): the content hash's fixed values, counts, file ids and offsets of a known loop, merging of runs, references and `--min-count`, `check` against a guest root (links followed inside it), malformed files refused |
| `engine-gadget-bank` | tooling | generator self-checks and invariants on the disassembled bank, including the stub table (one `<insn>; ret` per stub, only x9/x12, NZCV writes only in flag-writing forms), `rgn_enter`'s loads and the tails' write-back equal to the pinned map, and the hand-written units (no x18, never the host SP or x29) |
| `engine-inventory` | tooling | the inventory matches the decode table and names existing tests; every implemented form names a differential class (or `nodiff:profile`/`nodiff:clock` with a unit test) |
| `engine-llvm-profile` | tooling | over the FP/SIMD, load/store, integer data-processing and branch/system spaces, the encodings the engine runs are exactly those LLVM's disassembler decodes with the profile's features, except system forms EL0 cannot execute (listed in the script); needs llvm-objdump |

ThreadSanitizer (build server, clang 18): configure with
`-DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18
-DCMAKE_C_FLAGS=-fsanitize=thread -DCMAKE_CXX_FLAGS=-fsanitize=thread
-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread` and run
`ctest -R 'engine-(region|atomic-stress|code-|aspace-churn|tsan-scope)'`. The multi-threaded
tests carry their suppressions built in (`tests/tsan_suppressions.cc`; no
`TSAN_OPTIONS` needed): only the slow paths' copies to and from guest memory
(`van_guest_copy`, `van_guest_zero`), because a racing guest program races
on the host too.

On Linux the build also has `van-user` and its tests (`harness-unit`, and the
integration tests `harness-static`, `harness-busybox`,
`harness-android-toybox`, `harness-bench`), described in
[`harness/README.md`](harness/README.md).

`engine_native_diff --cases N --seed S --class NAME` runs longer campaigns
(`VAN_DIFF_TRACE=1` prints every case before it runs);
`engine_atomic_stress --threads T --iters N` and `engine_code_stress
--runners R --sync-runners S --iters N` (`engine_code_stress_jitter ...
--jitter` with the delays) longer stress runs. The differential harness maps the
code pages at the same guest VA as the native copy and the data window at
the same guest VA onto a separate host buffer (so data accesses use non-zero
TLB addends). Each case is bounded by a native watchdog and an engine
instruction budget; hitting either is a failure that names the case and
seed. It accepts
two host behaviours the architecture allows: a multi-register store that
faults on its second page may have written the first page natively, and a
faulting FP/SIMD load may have written some destination registers; the
engine changes neither. On Darwin, which reports alignment faults and
accesses to `PROT_NONE` pages both as `BUS_ADRALN`, an alignment exit at
an address of the `PROT_NONE` reservation around the data window (its
guards and their alignment slack) also matches; a `SIGSEGV` (an unmapped
address) is a page fault.
