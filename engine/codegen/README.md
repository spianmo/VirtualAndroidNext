# engine/codegen: the native-unit generator

`van_codegen` turns the bytes of one 4 KiB guest page and entry hints into a
native unit for the engine's region ABI (`VAN_UNIT_ABI_VERSION` 3;
`engine/README.md`, "Native units"): host code that keeps the guest
registers of its map in host registers, and the tables the engine's
`van_unit` description takes (entries, link slots, inline-cache slots,
exits). The code is position and VA independent and carries no guest words;
everything that depends on the page's VA is computed from the binding (host
x27) at run time. It never names x18.

## What it owns

| Path | Content |
| --- | --- |
| `include/van/codegen.h` | C API: generate, describe, arenas, the units tier |
| `src/a64enc.*` | the A64 host encoder: registers exist only as `Reg`, made by `R()`, which aborts for 18; labels, the hot, rare and stub streams laid out as a hot and a cold part with veneers and relocations between them, range checks |
| `src/descent.cc` | recursive descent over the page from the hints and landing pads with the engine's decoder; basic blocks and their charges; the rare blocks |
| `src/lower_int.cc` | integer data processing (the host instruction renamed), ADR/ADRP |
| `src/lower_branch.cc` | direct branches, links, BL/BLR/RET with the region ring, BR/BLR through the inline cache and the native target table |
| `src/lower_mem.cc` | integer loads and stores: page memo slots by where a base points, probe, SP check, same-base merging |
| `src/lower_atomic.cc` | LDXR/STXR with the engine's monitor, LSE atomics and CAS |
| `src/lower_sys.cc` | system registers, barriers, hints, DC, ISB, SVC |
| `src/lower_fp.cc` | FP/SIMD data processing and loads/stores; V registers held in host V registers within a basic block |
| `src/codegen.cc` | the driver: tables, stubs, polls, charges, the lint, placing the parts, the C API |
| `src/jit_memory.cc`, `src/tier.cc` | Mac and Linux only (never iOS): executable arenas, the units tier and its layout |
| `tools/` | `van_unit_pages` (page sets), `hotset_pages.h` (the pages of a hot set) |
| `tests/` | see Tests |

## Contract

- `van_codegen_version()` (`VAN_CODEGEN_VERSION`) is raised whenever the
  code emitted for the same page, hints, map and flags changes; a pack
  records it with `van_codegen_abi_version()`.
- `van_codegen_generate(page, hints, n, map, flags, &err)` makes the unit of
  the page: words reached by direct control flow inside the page from the
  hints and from the page's landing pads (BTI, PACIASP, PACIBSP: function
  starts an indirect call reaches, which a profile may not have seen;
  `VAN_CODEGEN_F_NO_PADS` leaves them out) are covered when their form is
  lowered (below), and every covered word is an entry (`entries[i]`).
  Descent stops at an uncovered word, at an indirect branch and at the page
  end. `VAN_UNIT_MAP_PINNED` keeps the 20
  guest registers of the map in host registers, `VAN_UNIT_MAP_STATE` keeps
  all of them in `van_cpu_state` (host x0-x15 are then scratch); both come
  from the same lowering. `VAN_CODEGEN_F_LINT` checks every emitted word with
  the engine's decoder (it decodes, no general-register field is 18).
- Lowered (covered) forms: all integer data processing the engine
  implements, as the host instruction with renamed registers (guest
  registers in the state through scratch x16, x17, x30; with the state map
  through host x0-x11), so results and NZCV are the host's; ADR/ADRP from
  the binding's page VA; B, B.cond, CBZ/CBNZ, TBZ/TBNZ (host branches inside
  the unit, link slots to other pages, exits to uncovered words); BL, BLR,
  RET, BR; every integer load and store form (immediate, pre/post-index,
  register offset, literal, pairs, LDAR/STLR/LDAPR, LDAPUR/STLUR, PRFM as
  nothing); LDXR/LDAXR, STXR/STLXR, CLREX; LSE LD<op>/ST<op>/SWP and CAS;
  MRS/MSR of TPIDR_EL0, TPIDRRO_EL0, NZCV, FPCR, FPSR, CNTVCT_EL0,
  CNTVCTSS_EL0, CNTFRQ_EL0; hints; DMB/DSB; ISB; DC ZVA/CVAC/CVAU/CIVAC; SVC;
  FP/SIMD data processing and FP/SIMD loads and stores (every form the
  engine has a stub or emitter for). Not lowered (the instruction runs on
  gadgets through an exit): LDXP/STXP, CASP, MRS of CTR, DCZID and the ID
  space, IC IVAU, BRK, HLT, UDF, unallocated and out-of-profile encodings,
  and the architecture's UNPREDICTABLE writeback and pair forms.
- Memory: every access untags its address. Its page memo slot (of the read
  or write memo) is chosen by where the base points, from the unit's control
  flow (`plan_memo`): the slot of the register its value came from through
  ADD/SUB, logical immediates and MOV (SP's slot 31 for SP and frame pointers
  made from it; not through an immediate shifted by 12, which leaves the
  page, as ART's stack overflow probe `sub x16, sp, #0x2000` does), else the
  base's own slot (a register offset's access: the index register's, since
  its page follows the index, as in strcmp's `[x0, x10]` with
  `x10 = x1 - x0`); a register that gets a new
  pointer (a load, an ADR, any other result, a join of different origins)
  takes its own slot, and registers that used that slot take theirs. SP's
  slot (the stack's page, written by the caller's accesses as well), and a
  slot the run has written on every path to the access (`Gen::warm`: an
  earlier access through it in this unit, not across a call except SP's,
  not across an SVC, not at a call's target or where the unit is entered
  from outside; a loop's head takes what its backward edges write, so only
  a loop's first iteration may miss), are checked first: one `ldp` from x23
  or x24 that does not depend on the address, then the access hits when its first and last byte lie in
  the slot's page (`((va ^ page) + size - 1) >> 12 == 0`); a miss probes the
  TLB out of line. Any other access probes the read or write TLB inline
  (index by the first byte's page, accept when the entry's tag is the last
  byte's page). A TLB probe copies the entry it read to the slot (one `stp`
  before its compare) when some access of the unit checks that slot warm; a
  TLB miss calls the fill helper and retries, or leaves through X2 at the
  instruction with nothing done. Literal loads probe the TLB only. Only
  speed depends on the choices: every slot is checked.
  `VAN_CODEGEN_F_NO_MEMO` makes the v1 code (the TLB probe inline, the SP
  window for SP), `VAN_CODEGEN_F_NO_PROV` gives every base its own slot and
  checks every slot first, `VAN_CODEGEN_F_MEMO_ALL` checks every slot first.
  SP-based accesses check SP's alignment once per basic block and after
  anything that may misalign SP. Ordered, exclusive and atomic
  accesses check their alignment first. A run of loads or stores with one
  unchanged base in one basic block whose window fits 256 bytes is probed
  once (`VAN_CODEGEN_F_NO_MERGE` turns it off); data-processing instructions
  between its members belong to it when they neither write the base nor use
  the scratch registers (`VAN_CODEGEN_F_NARROW_MERGE`: consecutive accesses
  only). An entry inside the run probes the window again. A window the fill
  helper refuses (it crosses a page) runs the run's words from that one on
  one by one, each access with its own probe, out of line, so only a member
  whose own access is refused leaves through X2.
- FP/SIMD: guest vN is host vN. Within a basic block a V register an
  instruction reads is loaded from `van_cpu_state` once and then held (at
  most 12, the least recently used dropped); every write goes to the state at
  once (write-through), so exits need nothing; after a helper call (the fill
  helper, RH_SPW) and in an entry stub inside the block the held registers
  are loaded again. A guest call needs nothing: it ends its block and the
  block after it holds nothing (the callee writes the state, not the
  caller's host registers). The instruction runs as the host instruction
  with its general-register fields renamed and its V fields unchanged; an
  LDP of one register goes through v0/v1. `VAN_CODEGEN_F_NO_VCACHE` loads
  every instruction's V registers from the state (phase 1).
- Control: a poll (`ldr w16, [x25, #VC_PENDING]; orr x16, x16, x26, lsr
  #63; cbnz x16, X3`) before every backward branch, call, return, indirect
  branch, link to another page and after ISB; it exits at the transfer
  instruction, which has not run, or at word 1024 for the fall-through at the
  page end and the word after an ISB, which have. A basic block is charged at
  its end (before its last instruction when that one transfers control); an
  entry inside a block credits the words before it through the unit's one
  credit routine (`movz x16, #words; bl credit`, x30 being free at an
  entry), saturating (an
  unlimited budget is INT64_MAX: a credit that would turn a non-negative
  budget negative is skipped); region code leaves within 1024 guest
  instructions of a pending bit or the budget's end.
- Calls push the region ring and set guest x30 from the binding's page VA;
  RET compares the ring's top, pops, and returns with host `ret` or takes
  the native table, the resolver and X5 with BranchAddr(Xn). BR/BLR take
  their site's inline cache first; on a miss an empty cache asks the
  resolver (which fills it), a filled one the native table, then the
  resolver and X5. Every site keeps its own branch.
- Layout: a unit's code is a hot part and a cold part. The hot part is a
  header word (`brk #0xc0de`, never an entry) and, in page order, the basic
  blocks that are not rare; the cold part holds the rare blocks and every
  stub (entries inside a block, TLB misses, fill calls, exits, polls, the
  out-of-line paths of returns and indirect branches, merged runs member by
  member). Rare are, with `VAN_CODEGEN_F_EVERY_START` (the hints are every
  block start a complete profile saw: the units tier), the blocks outside
  the straight-line extents of the hints' blocks (the engine's block: to an
  unconditional branch, a call, an exception or ISB, at most 256
  instructions), else (sampled hints: the on-device pipeline) the blocks the
  descent reaches only from landing pads; `VAN_CODEGEN_F_NO_RARE` makes
  none. Control between the two parts goes by B and BL only: a conditional
  branch, CBZ or TBZ into the other part goes to a veneer (`b target`, one
  per target and part) at the end of its own part, and a block that falls
  through into a block of the other part ends with a B. These B and BL are
  the unit's relocations (`van_codegen_relocs()`): as made, the cold part
  follows the hot part (`van_codegen_code()`, the first
  `van_codegen_hot_size()` bytes hot) and the code runs as one piece
  (`van_codegen_describe()`); `van_codegen_place()` copies the parts to be
  run anywhere within B's +-128 MiB of each other and links the relocations
  for that, and `van_codegen_describe_split()` describes the unit placed so.
  A target with nothing after it in its stream is refused (`VAN_CODEGEN_E_SIZE`).
- Limits: at most 4096 link slots, IC slots and exits each, each part below
  256 KiB (`VAN_CODEGEN_E_SIZE`). A unit whose conditional branches to its
  stubs do not reach is made again with the long forms.
- `van_codegen_describe(u, code, &unit)` fills the `van_unit` for code placed
  at `code`; `u` owns the tables and must outlive the registration.
  `van_codegen_word_state()`, `van_codegen_entry()` and
  `van_codegen_word_size()` (host instructions of a word in its part) and
  `van_codegen_word_cold()` (whether a word is in the cold part)
  are for tools and tests.

## Page sets

The units tier's input: a page set holds pages of guest code and their entry
hints, version 1, little endian: the magic `VANPGS01`, a u32 page count and a
u32 0; per page the u64 `van_code_hash()` of its 1024 words, a u32 hint count,
a u32 0, the u16 hints padded to 8 bytes, and the page's 4096 bytes. Pages are
matched by content (index and digest), so no file identity is kept. It holds
image bytes: it stays out of the repository (generate it from the image's
own files).

```sh
van_unit_pages --hotset <hot set> --root <guest root> --out <file> [--share 0.999] \
    [--copies <name>:<first>:<n>:<stride>]... [--no-auto-copies]
```

writes the pages that hold the hot set's hottest `share` of executed words
(entries x words) with their block starts. A file may hold code in several
copies of which a run uses one, so a profile sees only that one: every page
of a file of the set whose words equal a set page's with the immediates of
pc-relative forms cleared (B, BL, B.cond, CBZ/CBNZ, TBZ/TBNZ, ADR/ADRP,
literal loads; not a page that is mostly one repeated word) and whose bytes
differ is added with that page's hints, after the set's own pages (pages of
equal bytes share a unit by content already; `--no-auto-copies` turns the
rule off). `--copies` names copies the rule does not find (a copy's pages
that border other code): code a file holds in `n` copies `stride` bytes
apart from `first` (hex, page multiples); a page of the set inside them
brings the same page of every other copy with its hints. ART's libart has
four copies of nterp's handlers and a boot uses one of them (for API 37.0's
libart `libart.so:718000:4:5000`, from the symbols
`artNterpAsmInstructionStart` and `nterp1_op_nop`..`nterp3_op_nop` of its
MiniDebugInfo); the rule finds 12 of the 15 pages that names for the UI
training set, and 9 other pages. `van_codegen_tier_load(engine,
file, map, ...)` generates and registers their units (Mac and Linux only),
with `VAN_CODEGEN_F_EVERY_START` (a page set's hints are its hot set's block
starts), in one arena in segments of at most 120 MiB of code: a segment's
units' hot parts in the file's order (the hottest page first), then their
cold parts; the freestanding kernel's host does it with `engine_units =
<file>` (`runtime/README.md`).

## Tests

| Test | Suite | What it checks |
| --- | --- | --- |
| `codegen-unit` | unit | the register map against the engine's hash; the encoder (every emitter's form and fields through the engine's decoder, labels and ranges, the two parts (veneers for conditional branches and TBZ between them, one per target; B and BL between them as relocations; an ADR between them and a target at a stream's end refused), a rare block in the cold part (its charge, its fall-through into the hot block after it by a relocated B, the hot block's branch to it through a veneer; none without `VAN_CODEGEN_F_EVERY_START`), every logical immediate round-tripped through DecodeBitMasks, constants and `add_any` computed by an interpreter, `R(18)` aborts); descent and lowering against expected instruction lists (abi.md §19's sequences with both maps and without the memo, the memo's hit and miss paths for loads, stores and SP, warm and cold slots (a slot written on every path, the TLB probe's copy only to a slot some access checks warm, a loop's head from its backward edges whether the loop is entered at its head or from a block before it, a register offset on its index's slot, ART's stack overflow probe off SP's slot), the slot of a derived base, a loaded base on the TLB, a run across data processing, V registers held within a block and loaded again after the fill helper and in an entry stub, every LSE form covered (LD<op>, ST<op>, SWP, CAS in all sizes and orderings, both maps) and CASP not, landing pads covered and entries (none with `VAN_CODEGEN_F_NO_PADS`), entry stubs, links, inline caches (a miss on an empty one goes to the resolver before the native table), exits, 600 link slots); the lint over units of random pages |
| `codegen-diff` | unit | units on a test-only stand-in of the region runtime (`tests/standin.*`; each unit's parts placed 256 KiB apart, the cold part first for every other unit; the pinned map's units made with `VAN_CODEGEN_F_EVERY_START`, so the guest code after a case's first transfer is rare and runs in the cold part, and the run fails without rare code) against the gadgets over engine-native-diff's classes and `vcall` (`tests/unit_classes.h`: V registers written, a BL or ADR + BLR into an in-page callee that writes the same registers and loads through the bases, the registers read and stored after the return), both maps: warm, every entry with empty TLBs, a pending bit and a budget at the first poll, a random covered entry; the stand-in's helpers clobber the host V registers an AAPCS64 callee may (`tests/vclobber.h`: v0-v7, v16-v31, the upper halves of v8-v15) |
| `codegen-tier` | unit | the units tier from a page-set file (both maps; the units' hot parts placed before their cold parts): a page's unit registered and entered with the gadgets' result, a page whose words differ from its recorded index counted and skipped, a file cut short, another magic and a missing file refused |
| `engine-unit-diff` | unit | (every unit's parts placed 2 MiB apart, `tests/split_place.h`, the cold part first for every other page; the pinned map's units with `VAN_CODEGEN_F_EVERY_START`, so rare code runs) the page memo across address spaces (two spaces mapping one VA to other memory, switched between runs; six spaces through a vCPU's four banks, each bank reused), a remap with `van_aspace_flush_tlb()`, with the deferred flush and the vCPU's range flush, a flush of 128 pages by the bank's log and the same after the log overflowed (the whole bank), `van_aspace_invalidate()` while another space is selected, `van_aspace_invalidate_all()` while no space is selected (the stale bank) and while another is, flushes of other pages (SP's slot kept) and of the vCPU, stores to a read-only page through SP's slot and a base's warm slot after loads put the page in the read memo (a permission fault, the page unchanged), both maps; units registered with the engine against an engine without units over engine-native-diff's classes, `vcall` (as in codegen-diff) and four of its own (`monitor`: store-exclusives without, after or across load-exclusives of other sizes and addresses, plain accesses between; `spedge`: SP and another base at a page edge, merged runs across it; `edgerun`: merged runs whose window holds a page edge, with data processing between members, every page mapped, which must leave through no X2 before the case's end; `pageend`: instructions that are not idempotent falling through a page end of the code), both maps: X and V registers, SP, PC, NZCV, FPCR, FPSR, TPIDR_EL0, the data window, the exit and its record; warm from the start and from covered words with the case's budget and an unlimited one (a `BUDGET` exit then fails), in budget slices with the TLBs dropped between them, with each data page the run used refused in turn, with each data page the run wrote read-only in turn; the provider clobbers the host V registers as in codegen-diff |
| `codegen-unit-pages` | tooling | `van_unit_pages` on a synthetic guest root: the hot pages with their block starts as hints, a block whose words differ counted and left out, `--copies` adding the same page of every other copy after the set's own (none twice), bad `--copies` values refused, a copy found by its words (pc-relative immediates cleared) added with the page's hints and one of equal bytes not, `--no-auto-copies` |
| `codegen-llvm` | tooling | the code of units of random pages (both maps, with and without merging) through llvm-objdump: every word decodes with the profile's features, none names x18, every non-PC-relative instruction assembles back to its word or, for a renamed guest encoding, an equivalent one |
| `codegen-hotset-diff` | integration | with `VAN_CODEGEN_HOTSET` and `VAN_CODEGEN_ROOT` (a hot set and the guest root its words match): every page of the set's hottest 99.9 %, generated with both maps from its block starts (`VAN_CODEGEN_F_EVERY_START`, as the units tier), its parts placed 2 MiB apart, and registered with an engine of its own, against the gadgets from random states (warm and cold TLBs; registers and memory mostly pointers into the data windows; the pages its pc-relative forms name mapped as data, and a page a gadget run faults on mapped and the run made again: data, or code from the page's file at the same distance); every run from a covered word must enter the unit; the provider clobbers the host V registers as in codegen-diff; weighted coverage, code size, host instructions per guest instruction, and the compared runs' lengths (charged instructions) and ends |

`codegen_hotset_diff --shards N --shard I` splits the hot set's pages for
parallel runs; `VAN_HOTSET_TRACE=1` names each page.
