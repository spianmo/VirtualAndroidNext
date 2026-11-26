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
// With the word "smp" (and more than one vCPU) it starts the other vCPUs,
// raises a kernel bit in each one's pending word, lets each arm its own
// timer, runs a guest loop on the engine on vCPU 1 and changes the page
// that loop loads from 200 times with a TLB shootdown from vCPU 0, and
// returns the SMP_* bits of the checks that passed. With three vCPUs or
// more, vCPU 2 meanwhile loads from that page in a run of the same address
// space after each shootdown and then runs another address space, so its
// TLB bank of the first is kept, not in use, at the next shootdown.
//
// With the word "fill" it writes every 4 KiB of RAM's upper half (the
// image lies in the lower) and returns FILL_DONE and the MiB written in
// the low 32 bits.
//
// With the word "stop" (and more than one vCPU) it never returns: it fills
// RAM's upper half like "fill", starts the other vCPUs and runs a guest
// loop on the engine on vCPU 0; vCPU 1 takes a lock (a kernel spinlock) and
// holds it across its timer changes and idle waits, vCPU 2 spins for that
// lock and then for an answer of vCPU 3 (an IPI's wait) without any bridge
// call, and vCPU 3 answers between its idle waits; the host's stop request
// must make them all leave (the vCPUs there are, up to four).
//
// With the word "stuck" (and more than one vCPU) it starts vCPU 1, and
// both spin forever once vCPU 1 runs, with no bridge call that is a stop
// point: a stop request can never make them leave. vCPU 1 reads the clock
// and logs "van-kernel-test: vCPU 1 still spins" every 5 s, also after the
// run gave up on it.
//
// With the word "end" (and more than one vCPU) the run ends by itself
// 1 s after its start, with no bridge call that is a stop point on the
// way (a guest's halt or reboot while a pause waits for its vCPUs): vCPU
// 1 spins for 1 s of the clock and its entry returns, vCPU 0 spins for
// 1 s, waits for vCPU 1, then returns VAN_BRIDGE_REBOOT with the word
// "reboot" as well, else 0.
//
// With the word "fatal" it panics as the kernel does: the line "Kernel
// panic - not syncing: van-kernel-test: the stand-in panics on vCPU <n>"
// to the log, then the bridge's fatal(), which does not return. On one
// vCPU vCPU 0 panics; with more, vCPU 0 starts vCPU 1, which panics, and
// idles meanwhile (its idle waits are stop points), as the kernel's vCPU 0
// does once a panic of another one stopped it.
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

#define SMP_STARTED 0x01u        // every other vCPU started and ran its entry
#define SMP_START_REFUSED 0x02u  // starts of vCPU 0, of one beyond ncpus and a second start were refused
#define SMP_IPI 0x04u            // a kernel bit in another vCPU's word, with a kick, ended its idle wait
#define SMP_TIMERS 0x08u         // each vCPU's own timer raised its bit in its own word
#define SMP_SHOOTDOWN 0x10u      // after every engine_flush_tlb() the running guest loaded from the new page
#define SMP_STOPPED 0x20u        // the shootdowns ended the guest's runs with STOP, and no other exit came
#define SMP_RETURNED 0x40u       // every other vCPU's entry returned
#define SMP_KEPT 0x80u           // vCPU 2, which kept a bank of the space while it ran another, loaded from the new page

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
    b->timer_set(0, b->time_monotonic() + 1000000, 0);
    spin(b, 1500000000ull);
    const uint64_t pending = __atomic_exchange_n(b->pending, 0, __ATOMIC_ACQ_REL);
    const uint64_t offset = (uint64_t)(uintptr_t)&spin - b->window_base;
    return (int64_t)(STALL_RAN | ((pending & VAN_BRIDGE_PENDING_TIMER) ? STALL_TAKEN : 0) | (offset & 0xffffffffu));
}

// ---- the smp mode ----

static const struct van_bridge* volatile g_b;
static volatile uint64_t alive[VAN_BRIDGE_MAX_CPUS], got_ipi[VAN_BRIDGE_MAX_CPUS],
    got_timer[VAN_BRIDGE_MAX_CPUS], returned[VAN_BRIDGE_MAX_CPUS];
static volatile int quit;
static volatile uint64_t run_stops, run_bad;
static void* volatile g_as;
// vCPU 2's probes: a request number, the last one done, the value it
// loaded from G_DATA in g_as, the exits that were not the probe's SVC
static void* volatile g_as2;
static volatile uint64_t probe_req, probe_done, probe_value, probe_bad;

// The guest's pages: its code, two pages its load may map to, the page it
// stores to, and the data page of the second address space
static uint8_t gpages[5][4096] __attribute__((aligned(4096)));
static uint8_t* volatile data_page;
#define G_CODE 0x10000ull
#define G_DATA 0x20000ull
#define G_OUT 0x30000ull

static uint64_t* pending_word(const struct van_bridge* b, uint64_t cpu)
{
    return b->pending + cpu * VAN_BRIDGE_PENDING_STRIDE;
}

static uint64_t take(const struct van_bridge* b, uint64_t cpu)
{
    return __atomic_exchange_n(pending_word(b, cpu), 0, __ATOMIC_ACQ_REL);
}

// The page provider of the guest's address spaces (mm: gpages for the
// first, gpages[4] for the second, whose G_DATA is that page)
static int64_t translate(uint64_t cpu, void* mm, uint64_t va, uint64_t access, void** host, uint64_t* prot)
{
    (void)cpu, (void)access;
    switch (va & ~0xfffull) {
    case G_CODE:
        *host = gpages[0];
        *prot = VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_EXEC;
        return 0;
    case G_DATA:
        *host = mm == gpages[4] ? gpages[4] : __atomic_load_n(&data_page, __ATOMIC_ACQUIRE);
        *prot = VAN_BRIDGE_PROT_READ;
        return 0;
    case G_OUT:
        *host = gpages[3];
        *prot = VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE;
        return 0;
    }
    return 1;
}

// Waits (idle) until a bit of want is pending on cpu, for at most 5 s
static uint64_t wait_bits(const struct van_bridge* b, uint64_t cpu, uint64_t want)
{
    const uint64_t t0 = b->time_monotonic();
    uint64_t got = 0;
    while (!(got & want) && b->time_monotonic() - t0 < 5000000000ull) {
        b->idle_wait(cpu, t0 + 5000000000ull);
        got |= take(b, cpu);
    }
    return got;
}

// The guest loop of vCPU 1, until quit: x1 = [G_DATA]; [G_OUT] = x1;
// [G_OUT + 8] = ++x3 (a release store)
static void guest_loop(const struct van_bridge* b)
{
    static uint64_t regs[VAN_BRIDGE_CPU_SIZE / 8] __attribute__((aligned(16)));
    struct van_bridge_exit ex;
    regs[0] = G_DATA;
    regs[2] = G_OUT;
    regs[4] = G_OUT + 8;
    regs[VAN_BRIDGE_CPU_PC / 8] = G_CODE;
    while (!quit) {
        take(b, 1);
        const uint64_t kind = b->engine_run(1, g_as, regs, 1u << 20, 0, &ex);
        if (kind == VAN_BRIDGE_EXIT_STOP) {
            run_stops = run_stops + 1;
        } else if (kind != VAN_BRIDGE_EXIT_IRQ && kind != VAN_BRIDGE_EXIT_BUDGET) {
            run_bad = kind;
            break;
        }
    }
}

// vCPU 2, until quit: for each request a probe (x1 = [G_DATA]; svc) in
// g_as, its value published, then one in g_as2, which selects that space
// and keeps the bank of g_as
static uint64_t probe(const struct van_bridge* b, void* as)
{
    static uint64_t regs[VAN_BRIDGE_CPU_SIZE / 8] __attribute__((aligned(16)));
    struct van_bridge_exit ex;
    for (int tries = 0; tries < 1000; tries++) {
        for (unsigned i = 0; i < VAN_BRIDGE_CPU_SIZE / 8; i++) regs[i] = 0;
        regs[0] = G_DATA;
        regs[VAN_BRIDGE_CPU_PC / 8] = G_CODE + 0x100;
        take(b, 2);
        const uint64_t kind = b->engine_run(2, as, regs, 1u << 20, 0, &ex);
        if (kind == VAN_BRIDGE_EXIT_SYSCALL) return regs[1];
        if (kind != VAN_BRIDGE_EXIT_IRQ && kind != VAN_BRIDGE_EXIT_STOP) break;
    }
    probe_bad = probe_bad + 1;
    return ~0ull;
}

static void probe_loop(const struct van_bridge* b)
{
    uint64_t done = 0;
    while (!quit) {
        const uint64_t req = __atomic_load_n(&probe_req, __ATOMIC_ACQUIRE);
        if (req == done) {
            b->idle_wait(2, b->time_monotonic() + 1000000);
            continue;
        }
        probe_value = probe(b, g_as);
        if (probe(b, g_as2) != 0x5157) probe_bad = probe_bad + 1;
        done = req;
        __atomic_store_n(&probe_done, done, __ATOMIC_RELEASE);
    }
}

// Asks vCPU 2 for a probe and waits for it, for at most 2 s: its value, or
// ~0 when it did not come
static uint64_t ask_probe(const struct van_bridge* b)
{
    const uint64_t req = probe_req + 1;
    __atomic_store_n(&probe_req, req, __ATOMIC_RELEASE);
    b->vcpu_kick(2);
    const uint64_t t0 = b->time_monotonic();
    while (__atomic_load_n(&probe_done, __ATOMIC_ACQUIRE) != req)
        if (b->time_monotonic() - t0 >= 2000000000ull) return ~0ull;
    return probe_value;
}

static void secondary(uint64_t cpu)
{
    const struct van_bridge* b = g_b;
    alive[cpu] = 1;
    if (wait_bits(b, cpu, VAN_BRIDGE_PENDING_KERNEL) & VAN_BRIDGE_PENDING_KERNEL) got_ipi[cpu] = 1;
    b->timer_set(cpu, b->time_monotonic() + 2000000, 0);
    if (wait_bits(b, cpu, VAN_BRIDGE_PENDING_TIMER) & VAN_BRIDGE_PENDING_TIMER) got_timer[cpu] = 1;
    if (cpu == 1) guest_loop(b);
    if (cpu == 2) probe_loop(b);
    while (!quit) b->idle_wait(cpu, b->time_monotonic() + 100000000ull);
    returned[cpu] = 1;
}

// Waits until *flag is set for every vCPU 1.., for at most 5 s
static int all_set(const struct van_bridge* b, volatile uint64_t* flags)
{
    const uint64_t t0 = b->time_monotonic();
    for (;;) {
        int all = 1;
        for (uint64_t i = 1; i < b->ncpus; i++) all &= flags[i] != 0;
        if (all) return 1;
        if (b->time_monotonic() - t0 >= 5000000000ull) return 0;
        b->idle_wait(0, b->time_monotonic() + 1000000);
    }
}

// The guest's store counter, read with acquire: the value stored before
// it is at least as new
static uint64_t guest_count(void) { return __atomic_load_n((uint64_t*)(gpages[3] + 8), __ATOMIC_ACQUIRE); }

static int wait_count(const struct van_bridge* b, uint64_t above)
{
    const uint64_t t0 = b->time_monotonic();
    while (guest_count() <= above)
        if (b->time_monotonic() - t0 >= 2000000000ull) return 0;
    return 1;
}

static int64_t smp(const struct van_bridge* b)
{
    // ldr x1, [x0]; str x1, [x2]; add x3, x3, #1; stlr x3, [x4]; b .-16
    static const uint32_t code[] = {0xf9400001u, 0xf9000041u, 0x91000463u, 0xc89ffc83u, 0x17fffffcu};
    // at +0x100, vCPU 2's probe: ldr x1, [x0]; svc #0
    static const uint32_t probe_code[] = {0xf9400001u, 0xd4000001u};
    uint64_t result = 0;

    g_b = b;
    if (b->ncpus < 2) return -1;
    for (unsigned i = 0; i < sizeof(code) / sizeof(code[0]); i++) ((volatile uint32_t*)gpages[0])[i] = code[i];
    for (unsigned i = 0; i < 2; i++) ((volatile uint32_t*)(gpages[0] + 0x100))[i] = probe_code[i];
    *(volatile uint64_t*)gpages[1] = 1;
    *(volatile uint64_t*)gpages[4] = 0x5157;
    data_page = gpages[1];
    if (b->engine_init(translate) != 0) return -2;
    g_as = b->engine_aspace_create(gpages);
    g_as2 = b->engine_aspace_create(gpages[4]);
    if (!g_as || !g_as2) return -3;

    // vCPU 0, a vCPU beyond ncpus and a second start are refused
    int refused = b->vcpu_start(0, secondary) != 0 && b->vcpu_start(b->ncpus, secondary) != 0;
    int started = 1;
    for (uint64_t i = 1; i < b->ncpus; i++) started &= b->vcpu_start(i, secondary) == 0;
    refused &= b->vcpu_start(1, secondary) != 0;
    if (refused) result |= SMP_START_REFUSED;
    if (started && all_set(b, alive)) result |= SMP_STARTED;

    // a kernel bit in another vCPU's word and a kick end its idle wait
    for (uint64_t i = 1; i < b->ncpus; i++) {
        __atomic_fetch_or(pending_word(b, i), (uint64_t)1 << 16, __ATOMIC_ACQ_REL);
        b->vcpu_kick(i);
    }
    if (all_set(b, got_ipi)) result |= SMP_IPI;
    // every vCPU's own timer; vCPU 0's, never armed, raised nothing
    if (all_set(b, got_timer) && !(take(b, 0) & VAN_BRIDGE_PENDING_TIMER)) result |= SMP_TIMERS;

    // TLB shootdowns while vCPU 1 runs the guest: after each one its
    // loads come from the page G_DATA maps to now, and the page it mapped
    // before may be reused at once
    int shot = wait_count(b, 1000);
    const int probes = b->ncpus > 2;
    int kept = probes && ask_probe(b) == 1;
    for (uint64_t k = 2; shot && k < 202; k++) {
        uint8_t* old = data_page;
        uint8_t* next = old == gpages[1] ? gpages[2] : gpages[1];
        *(volatile uint64_t*)next = k;
        __atomic_store_n(&data_page, next, __ATOMIC_RELEASE);
        b->engine_flush_tlb(0, g_as, G_DATA, 4096);
        *(volatile uint64_t*)old = 0xdead;
        const uint64_t c0 = guest_count();
        shot = wait_count(b, c0) && *(volatile uint64_t*)gpages[3] == k;
        if (probes && ask_probe(b) != k) kept = 0;
    }
    if (shot) result |= SMP_SHOOTDOWN;
    if (!probes || (kept && !probe_bad)) result |= SMP_KEPT;
    if (run_stops && !run_bad) result |= SMP_STOPPED;

    quit = 1;
    for (uint64_t i = 1; i < b->ncpus; i++) b->vcpu_kick(i);
    if (all_set(b, returned)) result |= SMP_RETURNED;
    return (int64_t)result;
}

static int64_t fill(const struct van_bridge* b)
{
    const uint64_t page = b->host_page_size;
    const uint64_t lo = b->window_base + ((b->ram_end / 2) & ~(page - 1)), hi = b->window_base + b->ram_end;
    for (uint64_t p = lo; p < hi; p += 4096) *(volatile uint64_t*)p = p | 1;
    return (int64_t)(FILL_DONE | ((hi - lo) >> 20));
}

// ---- the stop mode ----

static volatile uint64_t lock_word, ack_asked, ack_given;
static volatile uint64_t stop_loops[VAN_BRIDGE_MAX_CPUS];

static void take_lock(void)
{
    while (__atomic_exchange_n(&lock_word, 1, __ATOMIC_ACQUIRE))
        ;
}

static void drop_lock(void) { __atomic_store_n(&lock_word, 0, __ATOMIC_RELEASE); }

static void stop_secondary(uint64_t cpu)
{
    const struct van_bridge* b = g_b;
    for (;;) {
        stop_loops[cpu] = stop_loops[cpu] + 1;
        take(b, cpu);
        if (cpu == 1) {
            // a stop point reached with the lock held
            take_lock();
            b->timer_set(cpu, b->time_monotonic() + 1000000, 0);
            b->idle_wait(cpu, b->time_monotonic() + 500000);
            drop_lock();
            for (volatile int i = 0; i < 2000; i = i + 1)
                ;
        } else if (cpu == 2) {
            // no bridge call while it waits: for the lock, then for vCPU 3
            take_lock();
            drop_lock();
            if (b->ncpus > 3) {
                const uint64_t ask = ack_asked + 1;
                ack_asked = ask;
                while (__atomic_load_n(&ack_given, __ATOMIC_ACQUIRE) < ask)
                    ;
            }
            b->idle_wait(cpu, b->time_monotonic() + 200000);
        } else {
            if (cpu == 3) __atomic_store_n(&ack_given, ack_asked, __ATOMIC_RELEASE);
            b->idle_wait(cpu, b->time_monotonic() + 1000000);
        }
    }
}

static int64_t stop(const struct van_bridge* b)
{
    static const uint32_t code[] = {0xf9400001u, 0xf9000041u, 0x91000463u, 0xc89ffc83u, 0x17fffffcu};
    static uint64_t regs[VAN_BRIDGE_CPU_SIZE / 8] __attribute__((aligned(16)));
    struct van_bridge_exit ex;

    g_b = b;
    if (b->ncpus < 2) return -1;
    fill(b);
    for (unsigned i = 0; i < sizeof(code) / sizeof(code[0]); i++) ((volatile uint32_t*)gpages[0])[i] = code[i];
    *(volatile uint64_t*)gpages[1] = 1;
    data_page = gpages[1];
    if (b->engine_init(translate) != 0) return -2;
    g_as = b->engine_aspace_create(gpages);
    if (!g_as) return -3;
    for (uint64_t i = 1; i < b->ncpus && i < 4; i++)
        if (b->vcpu_start(i, stop_secondary) != 0) return -4;
    regs[0] = G_DATA;
    regs[2] = G_OUT;
    regs[4] = G_OUT + 8;
    regs[VAN_BRIDGE_CPU_PC / 8] = G_CODE;
    for (;;) {
        take(b, 0);
        const uint64_t kind = b->engine_run(0, g_as, regs, 1u << 16, 0, &ex);
        if (kind != VAN_BRIDGE_EXIT_IRQ && kind != VAN_BRIDGE_EXIT_BUDGET && kind != VAN_BRIDGE_EXIT_STOP) return -5;
    }
}

// ---- the stuck mode ----

static volatile uint64_t stuck_running;
static const char stuck_line[] = "van-kernel-test: vCPU 1 still spins\n";

static void stuck_secondary(uint64_t cpu)
{
    (void)cpu;
    stuck_running = 1;
    uint64_t next = g_b->time_monotonic() + 5000000000ull;
    for (;;) {
        if (g_b->time_monotonic() < next) continue;
        g_b->log(stuck_line, sizeof(stuck_line) - 1);
        next += 5000000000ull;
    }
}

static int64_t stuck(const struct van_bridge* b)
{
    g_b = b;
    if (b->ncpus < 2) return -1;
    if (b->vcpu_start(1, stuck_secondary) != 0) return -4;
    while (!stuck_running)
        ;
    for (;;)
        __asm__ volatile("" ::: "memory");
}

// ---- the end mode ----

static volatile uint64_t end_secondary_done;

static void spin_for(const struct van_bridge* b, uint64_t ns)
{
    const uint64_t t0 = b->time_monotonic();
    while (b->time_monotonic() - t0 < ns)
        ;
}

static void end_secondary(uint64_t cpu)
{
    (void)cpu;
    spin_for(g_b, 1000000000ull);
    __atomic_store_n(&end_secondary_done, 1, __ATOMIC_RELEASE);
}

static int64_t end_mode(const struct van_bridge* b)
{
    g_b = b;
    if (b->ncpus < 2) return -1;
    __atomic_store_n(&end_secondary_done, 0, __ATOMIC_RELEASE);
    if (b->vcpu_start(1, end_secondary) != 0) return -4;
    spin_for(b, 1000000000ull);
    while (!__atomic_load_n(&end_secondary_done, __ATOMIC_ACQUIRE))
        ;
    return has_word(b->cmdline, "reboot") ? VAN_BRIDGE_REBOOT : 0;
}

// ---- the fatal mode ----

static const char fatal_reason[] = "the kernel stopped (panic or fatal error)\n";

__attribute__((noreturn)) static void panic_now(const struct van_bridge* b, uint64_t cpu)
{
    char line[] = "Kernel panic - not syncing: van-kernel-test: the stand-in panics on vCPU 0\n";
    line[sizeof(line) - 3] = (char)('0' + cpu);
    b->log(line, sizeof(line) - 1);
    b->fatal(fatal_reason, sizeof(fatal_reason) - 1);
    for (;;)
        __asm__ volatile("" ::: "memory");
}

static void fatal_secondary(uint64_t cpu) { panic_now(g_b, cpu); }

static int64_t fatal_mode(const struct van_bridge* b)
{
    g_b = b;
    if (b->ncpus < 2) panic_now(b, 0);
    if (b->vcpu_start(1, fatal_secondary) != 0) return -4;
    for (;;) b->idle_wait(0, b->time_monotonic() + 1000000);
}

int64_t van_kernel_entry(const struct van_bridge* b);

int64_t van_kernel_entry(const struct van_bridge* b)
{
    if (b->magic != VAN_BRIDGE_MAGIC || b->abi_version != VAN_BRIDGE_ABI_VERSION || b->size < sizeof(*b))
        return -1;
    if (has_word(b->cmdline, "stall")) return stall(b);
    if (has_word(b->cmdline, "smp")) return smp(b);
    if (has_word(b->cmdline, "fill")) return fill(b);
    if (has_word(b->cmdline, "stop")) return stop(b);
    if (has_word(b->cmdline, "stuck")) return stuck(b);
    if (has_word(b->cmdline, "fatal")) return fatal_mode(b);
    if (has_word(b->cmdline, "end")) return end_mode(b);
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
    b->timer_set(0, t0 + 2000000, 0);
    uint64_t pending = 0;
    while (!pending && b->time_monotonic() - t0 < 1000000000ull) {
        b->idle_wait(0, t0 + 1000000000ull);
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
