// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: a stand-in for the freestanding kernel image. It is built like
// the kernel (gcc, -ffreestanding, -ffixed-x18, frame pointers, no libc) and
// linked either at a fixed address or as a PIE whose only dynamic
// relocations are R_AARCH64_RELATIVE in writable segments. The host loader
// aliases its executable segment from a signed Mach-O section and copies the
// rest; m0_kimage_entry() then checks every kind of data the kernel relies
// on and runs the workloads and ABI probes.
#include <stddef.h>
#include <stdint.h>

#include "m0_bridge.h"

uint64_t m0_work_fixed(uint64_t iters, uint64_t seed);
uint64_t m0_work_x18(uint64_t iters, uint64_t seed);
uint64_t m0_call_u8_dirty(uint64_t fn);   /* abi.S */
uint64_t m0_fill_tail(uint64_t v);        /* fill.S: the last instruction of the text */

/* gcc may emit calls to these even with -ffreestanding. */
void* memset(void* d, int c, size_t n);
void* memcpy(void* d, const void* s, size_t n);
void* memset(void* d, int c, size_t n)
{
    volatile uint8_t* p = d;
    while (n--)
        *p++ = (uint8_t)c;
    return d;
}
void* memcpy(void* d, const void* s, size_t n)
{
    volatile uint8_t* p = d;
    const uint8_t* q = s;
    while (n--)
        *p++ = *q++;
    return d;
}

static uint64_t f0(uint64_t v) { return v + 1; }
static uint64_t f1(uint64_t v) { return v * 3; }
static uint64_t f2(uint64_t v) { return v ^ 0xff; }
static uint64_t f3(uint64_t v) { return v << 4; }

/* Absolute addresses: relocated by the loader in the PIE build. */
static uint64_t (*const fn_table[4])(uint64_t) = {f0, f1, f2, f3};
static const char banner[] = "m0 kimage: entered";
static const char* const banner_ptr = banner;

static const uint64_t ro_table[64] = {
#define R4(i) (i) * 0x0101010101010101ull, ((i) + 1) * 0x0101010101010101ull, \
              ((i) + 2) * 0x0101010101010101ull, ((i) + 3) * 0x0101010101010101ull
    R4(0), R4(4), R4(8), R4(12), R4(16), R4(20), R4(24), R4(28),
    R4(32), R4(36), R4(40), R4(44), R4(48), R4(52), R4(56), R4(60),
#undef R4
};

static uint64_t data_table[16] = {
    1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377, 610, 987, 1597,
};
static uint64_t bss_area[2048];

static size_t str_len(const char* s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

__attribute__((noinline)) static uint64_t call_indirect(uint64_t (*const* t)(uint64_t), uint64_t v)
{
    for (int i = 0; i < 4; i++)
        v = t[i](v);
    return v;
}

uint64_t m0_kimage_entry(const struct m0_bridge* b, struct m0_kresult* r);

uint64_t m0_kimage_entry(const struct m0_bridge* b, struct m0_kresult* r)
{
    uint64_t checks = 0;
    if (b->abi != M0_BRIDGE_ABI || b->size != sizeof(*b))
        return 1;

    b->log((uint64_t)(uintptr_t)banner_ptr, str_len(banner_ptr));

    uint64_t bss_or = 0;
    for (size_t i = 0; i < sizeof(bss_area) / sizeof(bss_area[0]); i++)
        bss_or |= bss_area[i];
    if (bss_or == 0)
        checks |= M0_CHECK_BSS_ZERO;

    uint64_t fib_ok = 1;
    for (int i = 2; i < 16; i++)
        fib_ok &= data_table[i] == data_table[i - 1] + data_table[i - 2];
    if (fib_ok)
        checks |= M0_CHECK_DATA_INIT;

    uint64_t ro_sum = 0;
    for (int i = 0; i < 64; i++)
        ro_sum += ro_table[i];
    if (ro_sum == 2016ull * 0x0101010101010101ull)
        checks |= M0_CHECK_RODATA;

    /* ((((5 + 1) * 3) ^ 0xff) << 4) */
    if (call_indirect(fn_table, 5) == ((((5u + 1u) * 3u) ^ 0xffu) << 4))
        checks |= M0_CHECK_FN_TABLE;
    r->indirect = 4;

    if (banner_ptr == banner && banner_ptr[0] == 'm')
        checks |= M0_CHECK_STR_PTR;

    volatile uint64_t* ram = (volatile uint64_t*)(uintptr_t)b->ram_host;
    for (uint64_t i = 0; i < b->ram_size / 8; i += 512)
        ram[i] = 0x4d30000000000000ull | i;
    checks |= M0_CHECK_RAM_WRITE;

    data_table[0] = 0xd00d;
    bss_area[5] = 0xfeed;
    if (*(volatile uint64_t*)&data_table[0] == 0xd00d && *(volatile uint64_t*)&bss_area[5] == 0xfeed)
        checks |= M0_CHECK_DATA_WRITE;

    if (m0_fill_tail(41) == 42)
        checks |= M0_CHECK_FILL_TAIL;

    r->work_fixed = m0_work_fixed(b->work_iters, b->work_seed);
    r->work_x18 = m0_work_x18(b->work_iters, b->work_seed);
    r->probe_u8 = m0_call_u8_dirty(b->probe_u8);
    int64_t (*va)(int64_t, ...) = (int64_t (*)(int64_t, ...))(uintptr_t)b->probe_va;
    r->probe_va = (uint64_t)va(3, 10, 20, 30);

    r->entry = (uint64_t)(uintptr_t)&m0_kimage_entry;
    r->checks = checks;
    r->magic = M0_KRESULT_MAGIC;
    return 0;
}
