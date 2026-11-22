// SPDX-License-Identifier: GPL-2.0-or-later
//
// A stand-in for the freestanding kernel (runtime-kernel-host): an image in
// the kernel's format (image.lds) whose entry point checks the bridge table
// the host passes and returns one bit per check that passed (CHECK_*).
// Freestanding: no C library, no system call, every host service through
// the table.
//
// With the word "stall" on its command line it instead arms the timer and
// spins in spin() for 1.5 s without taking the pending word (a kernel loop
// that never enables interrupts, for the host's stall watchdog), then
// takes it, and returns STALL_RAN, STALL_TAKEN when the timer's bit was
// pending, and spin()'s offset in the image in the low 32 bits.
//
// With the word "fill" it writes every 4 KiB of RAM's upper half (the
// image lies in the lower) and returns FILL_DONE and the MiB written in
// the low 32 bits.
#include <stdint.h>

#include "van/kernel_bridge.h"

#define CHECK_RELOCATED 0x01u     // a pointer in data was relocated to the image's address
#define CHECK_ALIAS 0x02u         // RAM mapped into the virtual area is the same memory
#define CHECK_MAP_4K_ADDR 0x04u   // mem_map at a 4 KiB offset of a host page succeeded
#define CHECK_MAP_4K_PHYS 0x08u   // mem_map of RAM at a 4 KiB offset succeeded
#define CHECK_MAP_4K_LEN 0x10u    // mem_map of 4 KiB succeeded
#define CHECK_PROTECT_4K 0x20u    // mem_protect of 4 KiB of RAM succeeded
#define CHECK_TIMER 0x40u         // the timer raised its pending bit and ended the idle wait
#define CHECK_FAULT 0x80u         // a fault in the virtual area reached the hook, which resumed

#define STALL_RAN (1ull << 40)
#define STALL_TAKEN (1ull << 41)
#define FILL_DONE (1ull << 42)

static const char message[] = "kernel-host test image\n";
// R_AARCH64_RELATIVE: the host relocates it when it loads the image
static const char* volatile message_ptr = message;

static volatile uint64_t hook_addr;

static int64_t fault_hook(struct van_bridge_fault* f)
{
    hook_addr = f->addr;
    f->x[0] = 0x5a5a;  // the faulting load's result
    f->pc += 4;        // resume after it
    return 0;
}

static uint64_t load_x0(uint64_t addr)
{
    uint64_t v;
    // x0 is the load's destination, which the hook sets
    __asm__ volatile("mov x0, #0\n\tldr x0, [%1]\n\tmov %0, x0" : "=r"(v) : "r"(addr) : "x0", "memory");
    return v;
}

// Whether the command line has the word w
static int has_word(const char* s, const char* w)
{
    while (s && *s) {
        while (*s == ' ') s++;
        const char* p = s;
        const char* q = w;
        while (*q && *p == *q) p++, q++;
        if (!*q && (*p == ' ' || !*p)) return 1;
        while (*s && *s != ' ') s++;
    }
    return 0;
}

// Spins for ns of the host's clock, never taking the pending word
__attribute__((noinline)) static uint64_t spin(const struct van_bridge* b, uint64_t ns)
{
    const uint64_t t0 = b->time_monotonic();
    volatile uint64_t n = 0;
    do {
        for (uint32_t i = 0; i < (1u << 16); i++) n = n + 1;
    } while (b->time_monotonic() - t0 < ns);
    return n;
}

static int64_t stall(const struct van_bridge* b)
{
    b->timer_set(b->time_monotonic() + 1000000, 0);
    spin(b, 1500000000ull);
    const uint64_t pending = __atomic_exchange_n(b->pending, 0, __ATOMIC_ACQ_REL);
    const uint64_t offset = (uint64_t)(uintptr_t)&spin - b->window_base;
    return (int64_t)(STALL_RAN | ((pending & VAN_BRIDGE_PENDING_TIMER) ? STALL_TAKEN : 0) | (offset & 0xffffffffu));
}

static int64_t fill(const struct van_bridge* b)
{
    const uint64_t page = b->host_page_size;
    const uint64_t lo = b->window_base + ((b->ram_end / 2) & ~(page - 1)), hi = b->window_base + b->ram_end;
    for (uint64_t p = lo; p < hi; p += 4096) *(volatile uint64_t*)p = p | 1;
    return (int64_t)(FILL_DONE | ((hi - lo) >> 20));
}

int64_t van_kernel_entry(const struct van_bridge* b);

int64_t van_kernel_entry(const struct van_bridge* b)
{
    if (b->magic != VAN_BRIDGE_MAGIC || b->abi_version != VAN_BRIDGE_ABI_VERSION || b->size < sizeof(*b))
        return -1;
    if (has_word(b->cmdline, "stall")) return stall(b);
    if (has_word(b->cmdline, "fill")) return fill(b);
    const uint64_t page = b->host_page_size, base = b->window_base;
    // the first host page of the virtual area (after the files area), and
    // RAM's last two pages
    const uint64_t vm = base + b->files_end;
    const uint64_t ram_last = b->ram_end - page, ram_prev = b->ram_end - 2 * page;
    uint64_t result = 0;

    b->log(message_ptr, sizeof(message) - 1);
    if (message_ptr == message) result |= CHECK_RELOCATED;

    // RAM aliased into the virtual area: one memory
    if (b->mem_map(vm, ram_last, page, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE) == 0) {
        volatile uint64_t* alias = (volatile uint64_t*)vm;
        volatile uint64_t* linear = (volatile uint64_t*)(base + ram_last);
        *alias = 0x1234;
        if (*linear == 0x1234) {
            *linear = 0x5678;
            if (*alias == 0x5678) result |= CHECK_ALIAS;
        }
    }
    // 4 KiB granularity: refused on a 16 KiB host
    if (b->mem_map(vm + 2 * page + 0x1000, ram_last, page, VAN_BRIDGE_PROT_READ) == 0)
        result |= CHECK_MAP_4K_ADDR;
    if (b->mem_map(vm + 4 * page, ram_last + 0x1000 - page, page, VAN_BRIDGE_PROT_READ) == 0)
        result |= CHECK_MAP_4K_PHYS;
    if (b->mem_map(vm + 6 * page, ram_last, 0x1000, VAN_BRIDGE_PROT_READ) == 0) result |= CHECK_MAP_4K_LEN;
    if (b->mem_protect(base + ram_prev, 0x1000, VAN_BRIDGE_PROT_READ) == 0) {
        result |= CHECK_PROTECT_4K;
        b->mem_protect(base + ram_prev, 0x1000, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE);
    }

    // the timer: a deadline 2 ms ahead ends an idle wait of up to 1 s
    const uint64_t t0 = b->time_monotonic();
    b->timer_set(t0 + 2000000, 0);
    uint64_t pending = 0;
    while (!pending && b->time_monotonic() - t0 < 1000000000ull) {
        b->idle_wait(t0 + 1000000000ull);
        pending = __atomic_exchange_n(b->pending, 0, __ATOMIC_ACQ_REL);
    }
    if ((pending & VAN_BRIDGE_PENDING_TIMER) && b->time_monotonic() - t0 < 900000000ull) result |= CHECK_TIMER;

    // a fault on a reserved page of the virtual area goes to the hook
    b->set_fault_hook(fault_hook);
    const uint64_t hole = vm + 8 * page + 8;
    if (load_x0(hole) == 0x5a5a && hook_addr == hole) result |= CHECK_FAULT;
    b->set_fault_hook(0);
    return (int64_t)result;
}

// The bridge ABI note the host checks before it loads the image
struct note {
    uint32_t namesz, descsz, type;
    char name[20];
    uint32_t desc;
};
__attribute__((section(".note.VirtualAndroidNext"), aligned(4), used)) static const struct note abi_note = {
    sizeof(VAN_BRIDGE_NOTE_NAME), 4, VAN_BRIDGE_NOTE_ABI, VAN_BRIDGE_NOTE_NAME, (uint32_t)VAN_BRIDGE_ABI_VERSION};
