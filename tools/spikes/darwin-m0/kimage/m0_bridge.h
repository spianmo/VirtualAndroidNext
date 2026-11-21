/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Spike M0: the call interface between the host loader (Darwin, Apple clang)
 * and the test kernel image (an ELF built by the kernel's toolchain). Every
 * member is 64 bits wide and every function slot takes and returns 64-bit
 * scalars only, as the bridge table of the freestanding kernel will; the two
 * probe slots break that rule on purpose to show what goes wrong.
 */
#ifndef M0_BRIDGE_H
#define M0_BRIDGE_H

#include <stdint.h>

#define M0_BRIDGE_ABI 1u
#define M0_KRESULT_MAGIC 0x4d304b494d414745ull /* "M0KIMAGE" */

/* m0_kresult.checks: one bit per check the image passed */
#define M0_CHECK_BSS_ZERO     0x01u /* .bss reads as zero at entry */
#define M0_CHECK_DATA_INIT    0x02u /* .data holds its initial values */
#define M0_CHECK_RODATA       0x04u /* .rodata checksum */
#define M0_CHECK_FN_TABLE     0x08u /* absolute function pointers in data */
#define M0_CHECK_STR_PTR      0x10u /* absolute pointer to a .rodata string */
#define M0_CHECK_RAM_WRITE    0x20u /* wrote the pattern to RAM */
#define M0_CHECK_FILL_TAIL    0x40u /* called the last instruction of the text */
#define M0_CHECK_DATA_WRITE   0x80u /* .data is writable */

struct m0_bridge {
    uint64_t abi;          /* M0_BRIDGE_ABI */
    uint64_t size;         /* sizeof(struct m0_bridge) */
    uint64_t ram_host;     /* host address of the RAM scratch area */
    uint64_t ram_size;     /* bytes of it */
    uint64_t work_iters;   /* iterations of each workload */
    uint64_t work_seed;
    /* Host functions. */
    uint64_t (*log)(uint64_t str, uint64_t len);
    uint64_t probe_u8;     /* host: uint64_t f(uint8_t index), a table lookup */
    uint64_t probe_va;     /* host: int64_t f(int64_t n, ...), sums n values */
};

struct m0_kresult {
    uint64_t magic;        /* M0_KRESULT_MAGIC */
    uint64_t checks;       /* M0_CHECK_* passed */
    uint64_t entry;        /* address of the entry point as the image sees it */
    uint64_t work_fixed;   /* workload built with -ffixed-x18 */
    uint64_t work_x18;     /* the same workload built without it */
    uint64_t probe_u8;     /* probe_u8 called with x0 = 0xdeadbeef000001ff */
    uint64_t probe_va;     /* probe_va(3, 10, 20, 30) through a variadic call */
    uint64_t indirect;     /* calls made through the function table */
};

/* The image's entry point (ELF e_entry). */
typedef uint64_t (*m0_kimage_entry_fn)(const struct m0_bridge* b, struct m0_kresult* r);

#endif
