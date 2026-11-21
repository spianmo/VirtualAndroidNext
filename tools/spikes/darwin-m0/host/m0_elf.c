// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: ELF loader into a reserved window. Layout (UML's: the image is
// guest-physical 0 and RAM follows it):
//
//   window: [ image: aliased read-only and executable segments | image data,
//             .bss and RAM: one memory entry | vmalloc area (reserved) ]
//
// The executable segment and every other non-writable segment are mapped
// with vm_remap(copy=FALSE) from the signed Mach-O section, so they share
// its VM object and its code signature: no executable memory is created and
// no page is copied. Writable segments are copied into the memory entry at
// their link distance; a PIE's R_AARCH64_RELATIVE relocations are applied
// there and are refused anywhere else.
#include "m0_elf.h"

#include "m0.h"

#include <stdio.h>
#include <string.h>

#include <mach/vm_map.h>

#define ET_EXEC 2
#define ET_DYN 3
#define PT_LOAD 1
#define PT_DYNAMIC 2
#define DT_NULL 0
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_RELAENT 9
#define DT_TEXTREL 22
#define DT_FLAGS 30
#define DF_TEXTREL 4
#define DT_RELR 36
#define R_AARCH64_RELATIVE 1027

static uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

int m0_elf_parse(const uint8_t* d, uint64_t size, struct m0_elf* e, char* why, size_t n)
{
    memset(e, 0, sizeof(*e));
    if (size < 64 || memcmp(d, "\177ELF", 4) != 0 || d[4] != 2 || d[5] != 1) {
        snprintf(why, n, "not an ELF64 little-endian file");
        return -1;
    }
    e->file = d;
    e->size = size;
    e->type = rd16(d + 16);
    if (rd16(d + 18) != 183 || (e->type != ET_EXEC && e->type != ET_DYN)) {
        snprintf(why, n, "not an aarch64 executable or PIE");
        return -1;
    }
    e->entry = rd64(d + 24);
    uint64_t phoff = rd64(d + 32);
    uint16_t phentsize = rd16(d + 54), phnum = rd16(d + 56);
    if (phoff + (uint64_t)phentsize * phnum > size) {
        snprintf(why, n, "program headers outside the file");
        return -1;
    }
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t* ph = d + phoff + (uint64_t)i * phentsize;
        uint32_t type = rd32(ph);
        if (type == PT_LOAD) {
            if (e->nload == 16) {
                snprintf(why, n, "too many PT_LOAD segments");
                return -1;
            }
            struct m0_elf_load* l = &e->load[e->nload++];
            l->flags = rd32(ph + 4);
            l->off = rd64(ph + 8);
            l->vaddr = rd64(ph + 16);
            l->filesz = rd64(ph + 32);
            l->memsz = rd64(ph + 40);
            if (l->off + l->filesz > size || l->filesz > l->memsz) {
                snprintf(why, n, "PT_LOAD %u outside the file", i);
                return -1;
            }
        } else if (type == PT_DYNAMIC) {
            e->dyn_vaddr = rd64(ph + 16);
            e->dyn_size = rd64(ph + 32);
        }
    }
    if (e->nload == 0) {
        snprintf(why, n, "no PT_LOAD");
        return -1;
    }
    return 0;
}

static const struct m0_elf_load* seg_of(const struct m0_elf* e, uint64_t vaddr)
{
    for (int i = 0; i < e->nload; i++)
        if (vaddr >= e->load[i].vaddr && vaddr < e->load[i].vaddr + e->load[i].memsz)
            return &e->load[i];
    return NULL;
}

static vm_prot_t vm_prot_of(uint32_t f)
{
    return (vm_prot_t)(((f & M0_PF_R) ? VM_PROT_READ : 0) | ((f & M0_PF_W) ? VM_PROT_WRITE : 0) |
                       ((f & M0_PF_X) ? VM_PROT_EXECUTE : 0));
}

int m0_elf_load(const struct m0_elf* e, const uint8_t* section, const struct m0_load_opts* o,
                struct m0_loaded* L, char* why, size_t n)
{
    const uint64_t P = M0_HOST_PAGE;
    memset(L, 0, sizeof(*L));
    if ((uintptr_t)section % P != 0) {
        snprintf(why, n, "section at %p is not 16 KiB aligned", (const void*)section);
        return -1;
    }
    uint64_t lo = UINT64_MAX, hi = 0, first_w = UINT64_MAX, ro_end = 0;
    for (int i = 0; i < e->nload; i++) {
        const struct m0_elf_load* l = &e->load[i];
        if (l->memsz == 0)
            continue;
        if ((l->flags & M0_PF_W) && (l->flags & M0_PF_X)) {
            snprintf(why, n, "segment %d is writable and executable", i);
            return -1;
        }
        lo = l->vaddr < lo ? l->vaddr : lo;
        hi = l->vaddr + l->memsz > hi ? l->vaddr + l->memsz : hi;
        if (l->flags & M0_PF_W) {
            first_w = l->vaddr < first_w ? l->vaddr : first_w;
        } else {
            if (l->off % P != l->vaddr % P) {
                snprintf(why, n, "read-only segment %d: file offset and address differ mod 16 KiB", i);
                return -1;
            }
            uint64_t end = M0_ALIGN_UP(l->vaddr + l->memsz, P);
            ro_end = end > ro_end ? end : ro_end;
        }
    }
    lo = M0_ALIGN_DOWN(lo, P);
    hi = M0_ALIGN_UP(hi, P);
    first_w = first_w == UINT64_MAX ? hi : M0_ALIGN_DOWN(first_w, P);
    if (ro_end > first_w) {
        snprintf(why, n, "a read-only segment shares or follows the first writable page");
        return -1;
    }
    if (o->fixed && e->type != ET_EXEC) {
        snprintf(why, n, "a fixed window needs an ET_EXEC image");
        return -1;
    }
    if (!o->fixed && e->type != ET_DYN) {
        snprintf(why, n, "a window anywhere needs a PIE");
        return -1;
    }

    /* 1. The window, reserved once: image + RAM + vmalloc area. */
    uint64_t span = hi - lo;
    L->ram_size = M0_ALIGN_UP(o->ram_size, P);
    L->window_size = span + L->ram_size + M0_ALIGN_UP(o->vmalloc_size, P);
    uint64_t t0 = m0_now_ns();
    L->window = o->fixed ? lo : 0;
    kern_return_t kr = m0_reserve(&L->window, L->window_size, o->fixed, o->fixed ? 0 : (2u << 20) - 1);
    if (kr != KERN_SUCCESS) {
        snprintf(why, n, "reserve %#llx bytes at %#llx: %s", (unsigned long long)L->window_size,
                 (unsigned long long)(o->fixed ? lo : 0), m0_kr(kr));
        return -1;
    }
    L->base = L->window;
    L->bias = L->base - lo;
    L->text_end = L->base + (first_w - lo);
    L->ram_after = L->base + span;
    L->ns_reserve = m0_now_ns() - t0;

    /* 2. Aliases of the read-only and executable segments. */
    t0 = m0_now_ns();
    for (int i = 0; i < e->nload; i++) {
        const struct m0_elf_load* l = &e->load[i];
        if ((l->flags & M0_PF_W) || l->memsz == 0)
            continue;
        uint64_t dst = M0_ALIGN_DOWN(l->vaddr, P) + L->bias;
        uint64_t src = (uint64_t)(uintptr_t)section + M0_ALIGN_DOWN(l->off, P);
        uint64_t len = M0_ALIGN_UP(l->vaddr + l->filesz, P) - M0_ALIGN_DOWN(l->vaddr, P);
        if (l->memsz != l->filesz) {
            snprintf(why, n, "read-only segment %d has a zero-filled tail", i);
            goto fail;
        }
        vm_prot_t cur = 0, max = 0;
        kr = m0_alias(dst, src, len, o->copy_alias, &cur, &max);
        if (kr != KERN_SUCCESS) {
            snprintf(why, n, "vm_remap of segment %d: %s", i, m0_kr(kr));
            goto fail;
        }
        vm_prot_t want = vm_prot_of(l->flags);
        if ((max & want) != want) {
            snprintf(why, n, "alias of segment %d: max protection %#x lacks %#x", i, max, want);
            goto fail;
        }
        if (l->flags & M0_PF_X) {
            L->alias_cur = cur;
            L->alias_max = max;
            L->alias_exec_addr = dst;
            L->alias_exec_size = len;
            L->alias_exec_src = src;
        }
        /* Exactly the segment's permissions, and never more later. */
        kr = vm_protect(mach_task_self(), (vm_address_t)dst, (vm_size_t)len, TRUE, want);
        if (kr == KERN_SUCCESS)
            kr = vm_protect(mach_task_self(), (vm_address_t)dst, (vm_size_t)len, FALSE, want);
        if (kr != KERN_SUCCESS) {
            snprintf(why, n, "vm_protect of segment %d: %s", i, m0_kr(kr));
            goto fail;
        }
    }
    L->ns_alias = m0_now_ns() - t0;

    /* 3. RAM: one memory entry from the first writable page to the end of RAM. */
    t0 = m0_now_ns();
    L->ram_entry_size = (hi - first_w) + L->ram_size;
    kr = m0_make_entry(L->ram_entry_size, &L->ram_entry);
    if (kr == KERN_SUCCESS) {
        uint64_t at = L->text_end;
        kr = m0_map_entry(&at, L->ram_entry_size, L->ram_entry, 0, 1, VM_PROT_READ | VM_PROT_WRITE);
    }
    if (kr != KERN_SUCCESS) {
        snprintf(why, n, "RAM entry of %#llx bytes: %s", (unsigned long long)L->ram_entry_size, m0_kr(kr));
        goto fail;
    }
    L->ns_ram = m0_now_ns() - t0;

    /* 4. Writable segments: copied at their link distance; .bss is already zero. */
    t0 = m0_now_ns();
    for (int i = 0; i < e->nload; i++) {
        const struct m0_elf_load* l = &e->load[i];
        if (l->flags & M0_PF_W)
            memcpy((void*)(uintptr_t)(l->vaddr + L->bias), e->file + l->off, l->filesz);
    }
    L->ns_copy = m0_now_ns() - t0;

    /* 5. Relocations (PIE): R_AARCH64_RELATIVE into writable segments only. */
    t0 = m0_now_ns();
    if (e->dyn_size) {
        uint64_t rela = 0, relasz = 0, relaent = 24;
        const uint8_t* dyn = NULL;
        for (int i = 0; i < e->nload; i++) {
            const struct m0_elf_load* l = &e->load[i];
            if (e->dyn_vaddr >= l->vaddr && e->dyn_vaddr + e->dyn_size <= l->vaddr + l->filesz)
                dyn = e->file + l->off + (e->dyn_vaddr - l->vaddr);
        }
        for (uint64_t off = 0; dyn && off + 16 <= e->dyn_size; off += 16) {
            int64_t tag = (int64_t)rd64(dyn + off);
            uint64_t val = rd64(dyn + off + 8);
            if (tag == DT_NULL)
                break;
            if (tag == DT_TEXTREL || (tag == DT_FLAGS && (val & DF_TEXTREL)) || tag == DT_RELR) {
                snprintf(why, n, "dynamic tag %lld is not supported", (long long)tag);
                goto fail;
            }
            if (tag == DT_RELA)
                rela = val;
            else if (tag == DT_RELASZ)
                relasz = val;
            else if (tag == DT_RELAENT)
                relaent = val;
        }
        const struct m0_elf_load* rs = relasz ? seg_of(e, rela) : NULL;
        for (uint64_t off = 0; rs && off + 24 <= relasz; off += relaent) {
            const uint8_t* r = e->file + rs->off + (rela - rs->vaddr) + off;
            uint64_t r_offset = rd64(r), r_info = rd64(r + 8);
            int64_t addend = (int64_t)rd64(r + 16);
            const struct m0_elf_load* t = seg_of(e, r_offset);
            if ((r_info & 0xffffffffu) != R_AARCH64_RELATIVE || !t || !(t->flags & M0_PF_W)) {
                snprintf(why, n, "relocation at %#llx: type %u outside a writable segment",
                         (unsigned long long)r_offset, (unsigned)(r_info & 0xffffffffu));
                goto fail;
            }
            uint64_t v = (uint64_t)addend + L->bias;
            memcpy((void*)(uintptr_t)(r_offset + L->bias), &v, 8);
            L->relocs++;
        }
    }
    L->ns_reloc = m0_now_ns() - t0;
    L->entry = e->entry + L->bias;
    return 0;
fail:
    m0_elf_unload(L);
    return -1;
}

void m0_elf_unload(struct m0_loaded* L)
{
    if (L->window_size) {
        /* Back to a plain reservation, then gone: this spike reserves per run. */
        m0_unreserve_range(L->window, L->window_size);
        vm_deallocate(mach_task_self(), (vm_address_t)L->window, (vm_size_t)L->window_size);
    }
    if (L->ram_entry != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), L->ram_entry);
    memset(L, 0, sizeof(*L));
}
