/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * van_codegen: the generator of native units for the engine's region ABI
 * (engine/README.md, "Native units"). It turns the bytes of one guest page and
 * its entry points into a van_unit (engine.h) and its host code; the code
 * keeps the guest registers of the unit's map in host registers and never
 * names x18.
 *
 * A unit is generated from data only (the page's 4096 bytes and entry hints);
 * its code is position independent and VA independent. van_codegen_describe()
 * fills the van_unit the engine registers; the code goes wherever the caller
 * puts it (a MAP_JIT arena on the Mac and Linux, van_jit_*; a signed pack on
 * iOS).
 */
#ifndef VAN_CODEGEN_H
#define VAN_CODEGEN_H

#include <stddef.h>
#include <stdint.h>

#include "van/engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The VAN_UNIT_ABI_VERSION the generator emits units for. */
uint32_t van_codegen_abi_version(void);

/* The generator's version: raised whenever the code it emits for the same
   page, hints, map and flags changes (a pack records it and is made again
   when it differs). 1: phase 2 (page memo with warm slots, V registers held
   in a block, landing-pad entries); 2: an immediate shifted by 12 leaves the
   base's page memo slot. */
#define VAN_CODEGEN_VERSION 2u
uint32_t van_codegen_version(void);

/* Host register that holds guest register guest (0-30 for x0-x30, 31 for SP)
   in region code with map (VAN_UNIT_MAP_*); -1 when it lives in
   van_cpu_state or the map or register is unknown. */
int van_codegen_host_reg(uint32_t map, uint32_t guest);

/* van_codegen_generate() flags */
#define VAN_CODEGEN_F_LINT 1u   /* check every emitted word: it decodes, and names no x18 */
#define VAN_CODEGEN_F_NO_MERGE 2u  /* no same-base merging of memory accesses */
#define VAN_CODEGEN_F_NO_FP 4u  /* FP/SIMD instructions stay on gadgets */
#define VAN_CODEGEN_F_NO_MEMO 8u  /* no page memo: every access probes the TLB (SP: the SP window) */
/* for measurements and tests: */
#define VAN_CODEGEN_F_NARROW_MERGE 16u  /* merged runs hold only consecutive accesses */
#define VAN_CODEGEN_F_NO_PROV 32u  /* every base uses its own memo slot, loaded pointers too */
#define VAN_CODEGEN_F_NO_VCACHE 64u  /* every FP/SIMD instruction loads its V registers from the state */
#define VAN_CODEGEN_F_MEMO_ALL 128u  /* every access with a slot checks it first, written by this run or not */
#define VAN_CODEGEN_F_NO_PADS 256u  /* no entries at the page's landing pads (BTI, PACIxSP) beyond the hints */

/* van_codegen_generate() errors (*err) */
#define VAN_CODEGEN_E_EMPTY (-1)  /* no hint reaches a coverable instruction */
#define VAN_CODEGEN_E_SIZE (-2)   /* the code or a table would pass the ABI's limits */
#define VAN_CODEGEN_E_LINT (-3)   /* the lint rejected an emitted word (a generator bug) */
#define VAN_CODEGEN_E_ARG (-4)    /* unknown map or flags */

/* Per-class counts of a unit (descent and lowering). */
#define VAN_CODEGEN_CLASSES 11
typedef struct van_codegen_stats {
    uint32_t reached;        /* words the descent reached */
    uint32_t covered;        /* words with a native entry */
    uint32_t blocks;         /* basic blocks */
    uint32_t links, ics, exits;
    uint32_t hot_words;      /* host instructions in guest order */
    uint32_t cold_words;     /* stubs: entries inside blocks, misses, exits, polls */
    uint32_t covered_by_class[VAN_CODEGEN_CLASSES];
    uint32_t merged_accesses; /* accesses that shared another access's probe */
} van_codegen_stats;

typedef struct van_codegen_unit van_codegen_unit;

/* Generates the unit of the guest page `page` (4096 bytes) from entry hints
   (word indexes 0-1023, any order, duplicates allowed) with register map `map`.
   Returns the unit, or null and *err. */
van_codegen_unit* van_codegen_generate(const void* page, const uint16_t* hints, size_t nhints,
                                       uint32_t map, uint32_t flags, int* err);
void van_codegen_free(van_codegen_unit* u);

/* The host code: van_codegen_code_size() bytes, copied anywhere 4-byte aligned. */
size_t van_codegen_code_size(const van_codegen_unit* u);
const uint32_t* van_codegen_code(const van_codegen_unit* u);
/* Fills *out for registration; code is where the caller placed the code. The
   entry, link and exit tables point into u, which must outlive the registration. */
void van_codegen_describe(const van_codegen_unit* u, const void* code, van_unit* out);
const van_codegen_stats* van_codegen_unit_stats(const van_codegen_unit* u);
/* State of guest word i: 0 not reached, 1 reached and on gadgets, 2 covered. */
int van_codegen_word_state(const van_codegen_unit* u, uint32_t i);
/* Word offset in the code of guest word i's entry (0 = not covered). */
uint32_t van_codegen_entry(const van_codegen_unit* u, uint32_t i);
/* Host instructions of guest word i in the hot section (its block's charge
   counted with the block's first word); 0 = not covered. */
uint32_t van_codegen_word_size(const van_codegen_unit* u, uint32_t i);

/* Executable memory for units on the Mac and Linux (development and
   measurement; never built for iOS). Code is written with place() and becomes
   executable with seal(); a sealed range is never written again. */
typedef struct van_jit_arena van_jit_arena;
van_jit_arena* van_jit_arena_create(size_t bytes);
/* Copies the code of u into the arena; returns its address or null (full). */
void* van_jit_arena_place(van_jit_arena* a, const void* code, size_t bytes);
/* Makes everything placed so far executable (and the instruction cache coherent). */
int van_jit_arena_seal(van_jit_arena* a);
size_t van_jit_arena_used(const van_jit_arena* a);
void van_jit_arena_destroy(van_jit_arena* a);

/* The units tier (Mac and Linux only): units for every page of a page-set
   file (engine/codegen/README.md, "Page sets"), generated with map, placed in
   one arena and registered with e as one handle. Destroy it after
   van_engine_destroy(). Returns null and a message in err on failure. */
#define VAN_CODEGEN_PAGESET_MAGIC "VANPGS01"
typedef struct van_codegen_tier van_codegen_tier;
typedef struct van_codegen_tier_info {
    uint32_t pages;       /* pages in the file */
    uint32_t bad_pages;   /* pages whose words do not match their recorded index */
    uint32_t failed;      /* pages the generator refused (a limit) */
    uint32_t units;       /* units registered */
    uint64_t covered_words;
    uint64_t code_bytes;
} van_codegen_tier_info;
van_codegen_tier* van_codegen_tier_load(van_engine* e, const char* path, uint32_t map, char* err, size_t errlen);
const van_codegen_tier_info* van_codegen_tier_info_of(const van_codegen_tier* t);
void van_codegen_tier_destroy(van_codegen_tier* t);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* VAN_CODEGEN_H */
