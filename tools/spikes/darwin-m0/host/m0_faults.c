// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `faults`: in-process handlers for faults of kernel code
// (a load from an unmapped vmalloc page) on Darwin arm64.
//
//   m0 faults [--iters N]
//
// Signal path: sigaction(SIGSEGV/SIGBUS, SA_SIGINFO | SA_ONSTACK) reads the
// fault address and ESR from the signal frame and resumes at a fixup label
// (exception-table style), emulates the load and skips it, or maps the page
// and retries. Mach path: a handler thread receives EXC_BAD_ACCESS for the
// faulting thread (EXCEPTION_STATE | MACH_EXCEPTION_CODES) and replies with
// a new register state. Each is timed per fault.
#include "m0.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <mach/thread_status.h>
#include <mach/vm_map.h>
#if TARGET_OS_OSX
#include <sys/wait.h>
#endif

uint64_t m0_fault_load(uint64_t addr);
extern char m0_fault_load_insn[];
extern char m0_fault_fixup[];

enum { MODE_FIXUP, MODE_EMULATE, MODE_MAP };

static volatile int handler_mode;
static volatile uint64_t shadow_value;
static uint64_t map_page_addr;
static mach_port_t map_entry;
static volatile int last_sig, last_code;
static volatile uint64_t last_addr, last_far, last_esr, handled;

static void sig_handler(int sig, siginfo_t* si, void* ucv)
{
    ucontext_t* uc = (ucontext_t*)ucv;
    mcontext_t mc = uc->uc_mcontext;
    uint64_t pc = (uint64_t)arm_thread_state64_get_pc(mc->__ss);
    last_sig = sig;
    last_code = si->si_code;
    last_addr = (uint64_t)(uintptr_t)si->si_addr;
    last_far = mc->__es.__far;
    last_esr = mc->__es.__esr;
    if (pc != (uint64_t)(uintptr_t)m0_fault_load_insn) {
        /* Not ours: the default action on return. */
        signal(sig, SIG_DFL);
        return;
    }
    handled++;
    switch (handler_mode) {
    case MODE_FIXUP:
        arm_thread_state64_set_pc_fptr(mc->__ss, (void*)m0_fault_fixup);
        break;
    case MODE_EMULATE:
        mc->__ss.__x[0] = shadow_value;
        arm_thread_state64_set_pc_fptr(mc->__ss, (void*)(uintptr_t)(pc + 4));
        break;
    case MODE_MAP: {
        vm_address_t a = (vm_address_t)map_page_addr;
        vm_map(mach_task_self(), &a, M0_HOST_PAGE, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, map_entry, 0,
                  FALSE, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
        break; /* retry the load */
    }
    }
}

static void install_signals(struct sigaction* old_segv, struct sigaction* old_bus)
{
    static uint8_t altstack[64 * 1024];
    stack_t ss = {.ss_sp = altstack, .ss_size = sizeof(altstack), .ss_flags = 0};
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sig_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, old_segv);
    sigaction(SIGBUS, &sa, old_bus);
}

/* ---- Mach exception handler (EXCEPTION_STATE | MACH_EXCEPTION_CODES) ---- */

#pragma pack(push, 4)
typedef struct {
    mach_msg_header_t Head;
    NDR_record_t NDR;
    exception_type_t exception;
    mach_msg_type_number_t codeCnt;
    int64_t code[2];
    int flavor;
    mach_msg_type_number_t old_stateCnt;
    natural_t old_state[THREAD_STATE_MAX];
} exc_request;
typedef struct {
    mach_msg_header_t Head;
    NDR_record_t NDR;
    kern_return_t RetCode;
    int flavor;
    mach_msg_type_number_t new_stateCnt;
    natural_t new_state[THREAD_STATE_MAX];
} exc_reply;
#pragma pack(pop)

static mach_port_t exc_port;
static atomic_int exc_stop;
static atomic_ulong exc_handled;
static volatile uint64_t exc_last_code0, exc_last_code1;

static void* exc_server(void* arg)
{
    (void)arg;
    union {
        exc_request req;
        uint8_t raw[sizeof(exc_request) + 512];
    } in;
    exc_reply out;
    while (!atomic_load(&exc_stop)) {
        memset(&in.req.Head, 0, sizeof(in.req.Head));
        kern_return_t kr = mach_msg(&in.req.Head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(in), exc_port,
                                    50, MACH_PORT_NULL);
        if (kr == MACH_RCV_TIMED_OUT)
            continue;
        if (kr != KERN_SUCCESS)
            break;
        memset(&out, 0, sizeof(out));
        out.Head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(in.req.Head.msgh_bits), 0);
        out.Head.msgh_remote_port = in.req.Head.msgh_remote_port;
        out.Head.msgh_local_port = MACH_PORT_NULL;
        out.Head.msgh_id = in.req.Head.msgh_id + 100;
        out.NDR = NDR_record;
        out.RetCode = KERN_FAILURE;
        out.flavor = in.req.flavor;
        out.new_stateCnt = 0;
        if (in.req.Head.msgh_id == 2406 && in.req.flavor == ARM_THREAD_STATE64 &&
            in.req.old_stateCnt == ARM_THREAD_STATE64_COUNT) {
            arm_thread_state64_t st;
            memcpy(&st, in.req.old_state, sizeof(st));
            exc_last_code0 = (uint64_t)in.req.code[0];
            exc_last_code1 = (uint64_t)in.req.code[1];
            uint64_t pc = (uint64_t)arm_thread_state64_get_pc(st);
            if (pc == (uint64_t)(uintptr_t)m0_fault_load_insn) {
                if (handler_mode == MODE_EMULATE) {
                    st.__x[0] = shadow_value;
                    arm_thread_state64_set_pc_fptr(st, (void*)(uintptr_t)(pc + 4));
                } else {
                    arm_thread_state64_set_pc_fptr(st, (void*)m0_fault_fixup);
                }
                memcpy(out.new_state, &st, sizeof(st));
                out.new_stateCnt = ARM_THREAD_STATE64_COUNT;
                out.RetCode = KERN_SUCCESS;
                atomic_fetch_add(&exc_handled, 1);
            }
        }
        out.Head.msgh_size = (mach_msg_size_t)(offsetof(exc_reply, new_state) + out.new_stateCnt * sizeof(natural_t));
        mach_msg(&out.Head, MACH_SEND_MSG, out.Head.msgh_size, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE,
                 MACH_PORT_NULL);
    }
    return NULL;
}

/* ---- blocked SIGSEGV (macOS: in a child) ---- */

#if TARGET_OS_OSX
static void blocked_child(uint64_t addr)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t s;
        sigemptyset(&s);
        sigaddset(&s, SIGSEGV);
        sigaddset(&s, SIGBUS);
        pthread_sigmask(SIG_BLOCK, &s, NULL);
        handler_mode = MODE_FIXUP;
        volatile uint64_t v = m0_fault_load(addr);
        (void)v;
        _exit(handled ? 3 : 4);
    }
    int status = 0;
    uint64_t deadline = m0_now_ns() + 3000000000ull;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (m0_now_ns() > deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            m0_kv("blocked_sigsegv", "the faulting thread hangs (killed after 3 s)");
            return;
        }
        usleep(1000);
    }
    if (WIFSIGNALED(status))
        m0_kv("blocked_sigsegv", "process killed by signal %d", WTERMSIG(status));
    else
        m0_kv("blocked_sigsegv", "exit %d (3: the handler ran anyway, 4: the load returned)",
              WEXITSTATUS(status));
}
#else
/* No fork: a thread of this process faults with the two signals blocked;
   the process is not usable afterwards when the thread hangs (the app runs
   this as the last step of a launch of its own). */
static atomic_int blocked_done;
static void* blocked_thread(void* arg)
{
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGSEGV);
    sigaddset(&s, SIGBUS);
    pthread_sigmask(SIG_BLOCK, &s, NULL);
    handler_mode = MODE_FIXUP;
    volatile uint64_t v = m0_fault_load((uint64_t)(uintptr_t)arg);
    (void)v;
    atomic_store(&blocked_done, handled ? 3 : 4);
    return NULL;
}

static void blocked_in_thread(uint64_t addr)
{
    m0_kv("next", "fault with SIGSEGV and SIGBUS blocked");
    m0_flush();
    handled = 0;
    pthread_t t;
    pthread_create(&t, NULL, blocked_thread, (void*)(uintptr_t)addr);
    pthread_detach(t);
    uint64_t deadline = m0_now_ns() + 3000000000ull;
    while (!atomic_load(&blocked_done) && m0_now_ns() < deadline)
        usleep(1000);
    int r = atomic_load(&blocked_done);
    if (!r)
        m0_kv("blocked_sigsegv", "the faulting thread hangs (still in the fault after 3 s)");
    else
        m0_kv("blocked_sigsegv", "the thread went on (%s)", r == 3 ? "the handler ran anyway" : "the load returned");
}
#endif

int m0_probe_faults(int argc, char** argv)
{
    uint64_t iters = 100000;
    int blocked = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--iters") && i + 1 < argc)
            iters = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--blocked"))
            blocked = 1;
        else {
            fprintf(stderr, "faults: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    m0_probe = "faults";
    /* debugged 1: a debugger is attached, which takes the faults first */
    m0_csflags("csflags");

    /* A window: page 0 reserved (PROT_NONE), page 1 a hole after deallocate. */
    uint64_t win = 0;
    if (!m0_check("reserve", m0_reserve(&win, 4 * M0_HOST_PAGE, 0, 0) == KERN_SUCCESS))
        return 1;
    uint64_t hole = win + 3 * M0_HOST_PAGE;
    vm_deallocate(mach_task_self(), (vm_address_t)hole, M0_HOST_PAGE);

    struct sigaction old_segv, old_bus;
    install_signals(&old_segv, &old_bus);

    /* 1. Which signal, and what the frame says. */
    handler_mode = MODE_FIXUP;
    uint64_t v = m0_fault_load(win);
    m0_check("fixup_resumes_at_modified_pc", v == (uint64_t)-14);
    m0_kv("reserved_page.signal", "%d (%s) si_code=%d", last_sig, last_sig == SIGBUS ? "SIGBUS" : "SIGSEGV",
          last_code);
    m0_check("si_addr_is_fault_address", last_addr == win);
    m0_check("far_is_fault_address", last_far == win);
    m0_kv("reserved_page.esr", "%#llx (EC %#llx, DFSC %#llx)", (unsigned long long)last_esr,
          (unsigned long long)(last_esr >> 26), (unsigned long long)(last_esr & 0x3f));
    v = m0_fault_load(hole);
    m0_check("hole_fixup", v == (uint64_t)-14);
    m0_kv("hole.signal", "%d (%s) si_code=%d", last_sig, last_sig == SIGBUS ? "SIGBUS" : "SIGSEGV", last_code);
    m0_kv("hole.esr", "%#llx", (unsigned long long)last_esr);

    /* 2. Cost: fixup, emulate, map-and-retry. */
    handled = 0;
    uint64_t t0 = m0_now_ns();
    for (uint64_t i = 0; i < iters; i++)
        (void)m0_fault_load(win);
    uint64_t dt = m0_now_ns() - t0;
    m0_check("all_faults_handled", handled == iters);
    m0_kv("signal_fixup_ns_per_fault", "%llu", (unsigned long long)(dt / iters));

    handler_mode = MODE_EMULATE;
    shadow_value = 0x5a5a5a5a12345678ull;
    v = m0_fault_load(win);
    m0_check("emulated_load_value", v == shadow_value);
    t0 = m0_now_ns();
    for (uint64_t i = 0; i < iters; i++)
        (void)m0_fault_load(win);
    dt = m0_now_ns() - t0;
    m0_kv("signal_emulate_ns_per_fault", "%llu", (unsigned long long)(dt / iters));

    handler_mode = MODE_MAP;
    if (m0_make_entry(M0_HOST_PAGE, &map_entry) == KERN_SUCCESS) {
        uint64_t page = win + M0_HOST_PAGE;
        map_page_addr = page;
        uint64_t view = 0;
        m0_map_entry(&view, M0_HOST_PAGE, map_entry, 0, 0, VM_PROT_READ | VM_PROT_WRITE);
        *(volatile uint64_t*)(uintptr_t)view = 0x600dull;
        uint64_t n = iters / 10 ? iters / 10 : 1, ok = 0;
        t0 = m0_now_ns();
        for (uint64_t i = 0; i < n; i++) {
            ok += m0_fault_load(page) == 0x600dull;
            m0_unreserve_range(page, M0_HOST_PAGE);
        }
        dt = m0_now_ns() - t0;
        m0_check("map_and_retry", ok == n);
        m0_kv("signal_map_retry_unmap_ns_per_fault", "%llu", (unsigned long long)(dt / n));
    }

    /* 3. Mach exception port of this thread: the handler thread replies with a new state. */
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &exc_port);
    mach_port_insert_right(mach_task_self(), exc_port, exc_port, MACH_MSG_TYPE_MAKE_SEND);
    exception_mask_t masks[EXC_TYPES_COUNT];
    mach_msg_type_number_t nmasks = EXC_TYPES_COUNT;
    exception_handler_t ports[EXC_TYPES_COUNT];
    exception_behavior_t behaviors[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    kern_return_t kr = thread_swap_exception_ports(mach_thread_self(), EXC_MASK_BAD_ACCESS, exc_port,
                                                   (exception_behavior_t)(EXCEPTION_STATE | MACH_EXCEPTION_CODES),
                                                   ARM_THREAD_STATE64, masks, &nmasks, ports, behaviors, flavors);
    m0_kv("thread_set_exception_ports", "%s", m0_kr(kr));
    if (m0_check("mach_port_installed", kr == KERN_SUCCESS)) {
        pthread_t server;
        atomic_store(&exc_stop, 0);
        pthread_create(&server, NULL, exc_server, NULL);
        handler_mode = MODE_FIXUP;
        handled = 0;
        v = m0_fault_load(win);
        m0_check("mach_fixup_resumes_at_modified_pc", v == (uint64_t)-14);
        m0_check("mach_handler_ran_not_signal", atomic_load(&exc_handled) == 1 && handled == 0);
        m0_kv("mach.codes", "%#llx %#llx (KERN_PROTECTION_FAILURE=2, KERN_INVALID_ADDRESS=1; address)",
              (unsigned long long)exc_last_code0, (unsigned long long)exc_last_code1);
        uint64_t n = iters / 2 ? iters / 2 : 1;
        t0 = m0_now_ns();
        for (uint64_t i = 0; i < n; i++)
            (void)m0_fault_load(win);
        dt = m0_now_ns() - t0;
        m0_kv("mach_fixup_ns_per_fault", "%llu", (unsigned long long)(dt / n));
        handler_mode = MODE_EMULATE;
        v = m0_fault_load(win);
        m0_check("mach_emulated_load_value", v == shadow_value);
        for (mach_msg_type_number_t i = 0; i < nmasks; i++)
            thread_set_exception_ports(mach_thread_self(), masks[i], ports[i], behaviors[i], flavors[i]);
        atomic_store(&exc_stop, 1);
        pthread_join(server, NULL);
    }
    mach_port_mod_refs(mach_task_self(), exc_port, MACH_PORT_RIGHT_RECEIVE, -1);
    mach_port_deallocate(mach_task_self(), exc_port);

#if TARGET_OS_OSX
    (void)blocked; /* a child process always runs it */
    blocked_child(win);
#else
    if (blocked)
        blocked_in_thread(win);
#endif
    sigaction(SIGSEGV, &old_segv, NULL);
    sigaction(SIGBUS, &old_bus, NULL);
    m0_unreserve_range(win, 3 * M0_HOST_PAGE);
    vm_deallocate(mach_task_self(), (vm_address_t)win, 3 * M0_HOST_PAGE);
    m0_kv("failures", "%d", m0_failures);
    return m0_failures ? 1 : 0;
}
