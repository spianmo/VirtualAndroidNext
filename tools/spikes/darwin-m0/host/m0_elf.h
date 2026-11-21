/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Spike M0: the parts of an ELF64 image the loader reads (Darwin has no
 * <elf.h>), and the loader itself: executable and read-only segments are
 * aliased from the signed section, writable ones copied into RAM.
 */
#ifndef M0_ELF_H
#define M0_ELF_H

#include <stdint.h>

#include <mach/mach.h>

#define M0_PF_X 1u
#define M0_PF_W 2u
#define M0_PF_R 4u

struct m0_elf_load {
    uint32_t flags;
    uint64_t off, vaddr, filesz, memsz;
};

struct m0_elf {
    const uint8_t* file;
    uint64_t size;
    uint16_t type;        /* 2 ET_EXEC, 3 ET_DYN */
    uint64_t entry;
    struct m0_elf_load load[16];
    int nload;
    uint64_t dyn_vaddr, dyn_size;
};

int m0_elf_parse(const uint8_t* file, uint64_t size, struct m0_elf* out, char* why, size_t why_size);

struct m0_loaded {
    uint64_t window;        /* reservation base */
    uint64_t window_size;
    uint64_t base;          /* host address of the image's lowest page (guest-physical 0) */
    uint64_t bias;          /* host address minus link address */
    uint64_t text_end;      /* host address where the aliased part ends and RAM begins */
    uint64_t ram_entry_size;/* bytes of the RAM memory entry (image data + RAM) */
    mach_port_t ram_entry;
    uint64_t ram_after;     /* host address of the RAM after the image */
    uint64_t ram_size;
    uint64_t entry;         /* host address of the entry point */
    uint64_t relocs;        /* R_AARCH64_RELATIVE applied */
    vm_prot_t alias_cur, alias_max; /* what vm_remap reported for the executable segment */
    uint64_t alias_exec_addr, alias_exec_size, alias_exec_src; /* src: in the section */
    uint64_t ns_reserve, ns_alias, ns_ram, ns_copy, ns_reloc;
};

struct m0_load_opts {
    int fixed;              /* reserve at the link address (ET_EXEC) */
    int copy_alias;         /* vm_remap copy=TRUE instead of sharing */
    uint64_t ram_size;
    uint64_t vmalloc_size;  /* reserved, unmapped tail of the window */
};

int m0_elf_load(const struct m0_elf* e, const uint8_t* section, const struct m0_load_opts* o,
                struct m0_loaded* out, char* why, size_t why_size);
void m0_elf_unload(struct m0_loaded* l);

#endif
