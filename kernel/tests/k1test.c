// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * User-ABI checks for the UML/arm64 kernel, run as a static aarch64 program
 * inside the guest. Every check has a native oracle: the program passes
 * unchanged on a native arm64 Linux host (only --expect-hwcap is
 * guest-specific). Prints "K1TEST <name> ok" or "K1TEST <name> FAIL ...",
 * and "K1TEST all ok" when every check passed; the exit status is the
 * number of failures.
 *
 * x18 is never named in code here (the project rule for host code and
 * assembly); its preservation is checked through ptrace.
 */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <asm/sigcontext.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>

static int failures;

#define CHECK(name, cond, ...)						\
	do {								\
		if (cond) {						\
			printf("K1TEST %s ok\n", name);			\
		} else {						\
			printf("K1TEST %s FAIL: ", name);		\
			printf(__VA_ARGS__);				\
			printf("\n");					\
			failures++;					\
		}							\
		fflush(stdout);						\
	} while (0)

static long elapsed_ms(const struct timespec *t0)
{
	struct timespec t1;

	clock_gettime(CLOCK_MONOTONIC, &t1);
	return (t1.tv_sec - t0->tv_sec) * 1000 +
	       (t1.tv_nsec - t0->tv_nsec) / 1000000;
}

/* --- registers across a syscall, and across a signal delivered on its return */

static volatile sig_atomic_t usr1_count;

static void usr1_handler(int sig)
{
	/* Clobber FP/SIMD and integer temporaries. */
	volatile double d = 3.25;

	for (int i = 0; i < 8; i++)
		d = d * 1.75 + sig;
	asm volatile("movi v0.16b, #0x5a\n\tmovi v7.16b, #0xa5\n\t"
		     "movi v16.16b, #0x33\n\tmovi v31.16b, #0xcc\n\t"
		     "mov x7, #0\n\tmov x9, #0\n\tmov x17, #0"
		     ::: "v0", "v7", "v16", "v31", "x7", "x9", "x17");
	usr1_count++;
}

/*
 * x0-x30 (x18 excluded) and d0-d31 after "svc #0" with x8 = nr. x19 holds
 * the dump pointer; the caller's x29 and x30 are saved in the dump and
 * restored at the end.
 */
struct regdump {
	uint64_t x[32];		/* x0-x30; x[18] and x[31] unused */
	uint64_t saved[2];	/* caller's x29, x30 */
	uint64_t d[32];
};

#define PATTERN_HI(n)	((uint64_t)(0x##n##n) << 48 | (uint64_t)(0x##n##n))

static long svc_with_patterns(long nr, long a0, long a1, struct regdump *out)
{
	register long x0 asm("x0") = a0;
	register long x1 asm("x1") = a1;
	register long x8 asm("x8") = nr;
	register struct regdump *p asm("x19") = out;

	asm volatile(
		"stp	x29, x30, [x19, #256]\n\t"
		"mov	x2, #0x2222\n\t"
		"mov	x3, #0x3333\n\t"
		"mov	x4, #0x4444\n\t"
		"mov	x5, #0x5555\n\t"
		"mov	x6, #0x6666\n\t"
		"movz	x7, #0x7777, lsl #48\n\t"
		"movk	x7, #0x7777\n\t"
		"mov	x9, #0x9999\n\t"
		"mov	x10, #0x1010\n\t"
		"mov	x11, #0x1111\n\t"
		"mov	x12, #0x1212\n\t"
		"mov	x13, #0x1313\n\t"
		"mov	x14, #0x1414\n\t"
		"mov	x15, #0x1515\n\t"
		"mov	x16, #0x1616\n\t"
		"mov	x17, #0x1717\n\t"
		"movz	x20, #0x2020, lsl #48\n\t" "movk x20, #0x2020\n\t"
		"movz	x21, #0x2121, lsl #48\n\t" "movk x21, #0x2121\n\t"
		"movz	x22, #0x2222, lsl #48\n\t" "movk x22, #0x2222\n\t"
		"movz	x23, #0x2323, lsl #48\n\t" "movk x23, #0x2323\n\t"
		"movz	x24, #0x2424, lsl #48\n\t" "movk x24, #0x2424\n\t"
		"movz	x25, #0x2525, lsl #48\n\t" "movk x25, #0x2525\n\t"
		"movz	x26, #0x2626, lsl #48\n\t" "movk x26, #0x2626\n\t"
		"movz	x27, #0x2727, lsl #48\n\t" "movk x27, #0x2727\n\t"
		"movz	x28, #0x2828, lsl #48\n\t" "movk x28, #0x2828\n\t"
		"movz	x29, #0x2929, lsl #48\n\t" "movk x29, #0x2929\n\t"
		"movz	x30, #0x3030, lsl #48\n\t" "movk x30, #0x3030\n\t"
		"fmov	d0, x2\n\t"   "fmov d1, x3\n\t"   "fmov d2, x4\n\t"
		"fmov	d3, x5\n\t"   "fmov d4, x6\n\t"   "fmov d5, x7\n\t"
		"fmov	d6, x9\n\t"   "fmov d7, x10\n\t"  "fmov d8, x11\n\t"
		"fmov	d9, x12\n\t"  "fmov d10, x13\n\t" "fmov d11, x14\n\t"
		"fmov	d12, x15\n\t" "fmov d13, x16\n\t" "fmov d14, x17\n\t"
		"fmov	d15, x7\n\t"  "fmov d16, x2\n\t"  "fmov d17, x3\n\t"
		"fmov	d18, x4\n\t"  "fmov d19, x5\n\t"  "fmov d20, x6\n\t"
		"fmov	d21, x9\n\t"  "fmov d22, x10\n\t" "fmov d23, x11\n\t"
		"fmov	d24, x12\n\t" "fmov d25, x13\n\t" "fmov d26, x14\n\t"
		"fmov	d27, x15\n\t" "fmov d28, x16\n\t" "fmov d29, x17\n\t"
		"fmov	d30, x7\n\t"  "fmov d31, x2\n\t"
		"svc	#0\n\t"
		"stp	x0, x1, [x19, #0]\n\t"
		"stp	x2, x3, [x19, #16]\n\t"
		"stp	x4, x5, [x19, #32]\n\t"
		"stp	x6, x7, [x19, #48]\n\t"
		"stp	x8, x9, [x19, #64]\n\t"
		"stp	x10, x11, [x19, #80]\n\t"
		"stp	x12, x13, [x19, #96]\n\t"
		"stp	x14, x15, [x19, #112]\n\t"
		"stp	x16, x17, [x19, #128]\n\t"
		"str	x19, [x19, #152]\n\t"
		"stp	x20, x21, [x19, #160]\n\t"
		"stp	x22, x23, [x19, #176]\n\t"
		"stp	x24, x25, [x19, #192]\n\t"
		"stp	x26, x27, [x19, #208]\n\t"
		"stp	x28, x29, [x19, #224]\n\t"
		"str	x30, [x19, #240]\n\t"
		"add	x0, x19, #272\n\t"
		"stp	d0, d1, [x0, #0]\n\t"
		"stp	d2, d3, [x0, #16]\n\t"
		"stp	d4, d5, [x0, #32]\n\t"
		"stp	d6, d7, [x0, #48]\n\t"
		"stp	d8, d9, [x0, #64]\n\t"
		"stp	d10, d11, [x0, #80]\n\t"
		"stp	d12, d13, [x0, #96]\n\t"
		"stp	d14, d15, [x0, #112]\n\t"
		"stp	d16, d17, [x0, #128]\n\t"
		"stp	d18, d19, [x0, #144]\n\t"
		"stp	d20, d21, [x0, #160]\n\t"
		"stp	d22, d23, [x0, #176]\n\t"
		"stp	d24, d25, [x0, #192]\n\t"
		"stp	d26, d27, [x0, #208]\n\t"
		"stp	d28, d29, [x0, #224]\n\t"
		"stp	d30, d31, [x0, #240]\n\t"
		"ldr	x0, [x19, #0]\n\t"
		"ldp	x29, x30, [x19, #256]\n\t"
		: "+r" (x0), "+r" (x1), "+r" (x8), "+r" (p)
		:
		: "x2", "x3", "x4", "x5", "x6", "x7", "x9", "x10", "x11",
		  "x12", "x13", "x14", "x15", "x16", "x17", "x20", "x21",
		  "x22", "x23", "x24", "x25", "x26", "x27", "x28", "x30",
		  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9",
		  "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17",
		  "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
		  "v26", "v27", "v28", "v29", "v30", "v31", "memory", "cc");
	return x0;
}

static int check_patterns(const struct regdump *r, long nr, long a1,
			  char *why, size_t len)
{
	static const uint64_t want_x[31] = {
		[2] = 0x2222, [3] = 0x3333, [4] = 0x4444, [5] = 0x5555,
		[6] = 0x6666, [7] = 0x7777000000007777ull, [9] = 0x9999,
		[10] = 0x1010, [11] = 0x1111, [12] = 0x1212, [13] = 0x1313,
		[14] = 0x1414, [15] = 0x1515, [16] = 0x1616, [17] = 0x1717,
		[20] = PATTERN_HI(20), [21] = PATTERN_HI(21),
		[22] = PATTERN_HI(22), [23] = PATTERN_HI(23),
		[24] = PATTERN_HI(24), [25] = PATTERN_HI(25),
		[26] = PATTERN_HI(26), [27] = PATTERN_HI(27),
		[28] = PATTERN_HI(28), [29] = PATTERN_HI(29),
		[30] = PATTERN_HI(30),
	};
	static const int dsrc[32] = {
		2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 16, 17, 7,
		2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 14, 15, 16, 17, 7, 2,
	};

	if (r->x[1] != (uint64_t)a1) {
		snprintf(why, len, "x1 %#llx", (unsigned long long)r->x[1]);
		return 0;
	}
	if (r->x[8] != (uint64_t)nr) {
		snprintf(why, len, "x8 %#llx", (unsigned long long)r->x[8]);
		return 0;
	}
	if (r->x[19] != (uint64_t)(uintptr_t)r) {
		snprintf(why, len, "x19 %#llx", (unsigned long long)r->x[19]);
		return 0;
	}
	for (int i = 2; i < 31; i++) {
		if (i == 8 || i == 18 || i == 19)
			continue;
		if (r->x[i] != want_x[i]) {
			snprintf(why, len, "x%d %#llx want %#llx", i,
				 (unsigned long long)r->x[i],
				 (unsigned long long)want_x[i]);
			return 0;
		}
	}
	for (int i = 0; i < 32; i++) {
		if (r->d[i] != want_x[dsrc[i]]) {
			snprintf(why, len, "d%d %#llx want %#llx", i,
				 (unsigned long long)r->d[i],
				 (unsigned long long)want_x[dsrc[i]]);
			return 0;
		}
	}
	return 1;
}

static void test_syscall_regs(void)
{
	struct regdump r;
	char why[128] = "";
	long ret;

	ret = svc_with_patterns(SYS_getppid, 0, 0x1234, &r);
	CHECK("syscall-preserves-registers",
	      ret == getppid() && check_patterns(&r, SYS_getppid, 0x1234,
						 why, sizeof(why)),
	      "ret %ld %s", ret, why);

	signal(SIGUSR1, usr1_handler);
	usr1_count = 0;
	ret = svc_with_patterns(SYS_kill, getpid(), SIGUSR1, &r);
	CHECK("signal-return-restores-registers",
	      ret == 0 && usr1_count == 1 &&
	      check_patterns(&r, SYS_kill, SIGUSR1, why, sizeof(why)),
	      "ret %ld count %d %s", ret, (int)usr1_count, why);
	signal(SIGUSR1, SIG_DFL);
}

/*
 * --- synchronous faults: siginfo, sigcontext, ESR record, resumption
 *
 * As on native arm64, a thread keeps the fault address and ESR of its last
 * fault that raised a signal (a SIGILL from an undefined instruction sets
 * them to 0); every signal frame carries them, and an ESR record only when
 * the ESR is not 0. Breakpoints and page faults the kernel resolves do not
 * change them.
 */

static volatile int fault_sig, fault_code;
static volatile uintptr_t fault_addr, fault_sc_addr, fault_pc;
static volatile uint64_t fault_esr;
static volatile int fault_has_esr, fault_has_fpsimd;

static void fault_handler(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;
	struct _aarch64_ctx *ctx = (void *)uc->uc_mcontext.__reserved;

	fault_sig = sig;
	fault_code = si->si_code;
	fault_addr = (uintptr_t)si->si_addr;
	fault_sc_addr = uc->uc_mcontext.fault_address;
	fault_pc = uc->uc_mcontext.pc;
	fault_esr = 0;
	fault_has_esr = 0;
	fault_has_fpsimd = 0;
	while (ctx->magic) {
		if (ctx->magic == ESR_MAGIC) {
			fault_esr = ((struct esr_context *)ctx)->esr;
			fault_has_esr = 1;
		}
		if (ctx->magic == FPSIMD_MAGIC)
			fault_has_fpsimd = 1;
		ctx = (void *)((char *)ctx + ctx->size);
	}
	if (si->si_code > 0)		/* a fault: skip the instruction */
		uc->uc_mcontext.pc += 4;
}

static void install(int sig, void (*fn)(int, siginfo_t *, void *), int flags)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = fn;
	sa.sa_flags = SA_SIGINFO | flags;
	sigemptyset(&sa.sa_mask);
	sigaction(sig, &sa, NULL);
}

#define ESR_EC(esr) (((esr) >> 26) & 0x3f)
#define ESR_WNR (1ull << 6)

/* The last fault as a SIGUSR1 frame shows it equals addr/esr */
static int frame_fault_state_is(uintptr_t addr, uint64_t esr)
{
	install(SIGUSR1, fault_handler, 0);
	fault_sig = 0;
	raise(SIGUSR1);
	return fault_sig == SIGUSR1 && fault_sc_addr == addr &&
	       fault_has_esr == (esr != 0) && fault_esr == esr;
}

/* Exit status 0 when a forked child, and then the program it executes,
   see the last fault addr/esr */
static int fork_exec_fault_state(uintptr_t addr, uint64_t esr)
{
	char a[32], e[32];
	pid_t pid;
	int st;

	snprintf(a, sizeof(a), "%#lx", (unsigned long)addr);
	snprintf(e, sizeof(e), "%#llx", (unsigned long long)esr);
	pid = fork();
	if (pid == 0) {
		if (!frame_fault_state_is(addr, esr))
			_exit(2);
		execl("/proc/self/exe", "k1test", "--check-fault-state", a, e,
		      (char *)NULL);
		_exit(3);
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid)
		return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
}

static void test_faults(void)
{
	uintptr_t insn, bad_sp;
	uint64_t segv_esr;
	volatile char *fresh;
	char *ro;
	int kept_usr1, kept_brk, kept_fork;

	install(SIGSEGV, fault_handler, 0);
	install(SIGILL, fault_handler, 0);
	install(SIGTRAP, fault_handler, 0);
	install(SIGBUS, fault_handler, 0);
	install(SIGUSR1, fault_handler, 0);

	fault_sig = 0;
	asm volatile("adr %0, 1f\n1:\tldr wzr, [%1]" : "=&r" (insn)
		     : "r" (0x1000UL) : "memory");
	segv_esr = fault_esr;
	CHECK("segv-read-unmapped",
	      fault_sig == SIGSEGV && fault_code == SEGV_MAPERR &&
	      fault_addr == 0x1000 && fault_sc_addr == 0x1000 &&
	      fault_pc == insn && fault_has_fpsimd && fault_has_esr &&
	      ESR_EC(fault_esr) == 0x24 && !(fault_esr & ESR_WNR),
	      "sig %d code %d addr %#lx sc %#lx pc %#lx/%#lx esr %#llx fp %d",
	      fault_sig, fault_code, (long)fault_addr, (long)fault_sc_addr,
	      (long)fault_pc, (long)insn, (unsigned long long)fault_esr,
	      fault_has_fpsimd);

	/* A resolved page fault, then a signal and a breakpoint. */
	fresh = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
		     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	fresh[0] = 1;
	fault_sig = 0;
	raise(SIGUSR1);
	kept_usr1 = fault_sig == SIGUSR1 && fault_sc_addr == 0x1000 &&
		    fault_has_esr && fault_esr == segv_esr;
	fault_sig = 0;
	asm volatile("adr %0, 1f\n1:\tbrk #0x123" : "=&r" (insn) :: "memory");
	kept_brk = fault_sig == SIGTRAP && fault_sc_addr == 0x1000 &&
		   fault_has_esr && fault_esr == segv_esr;
	/* ... and is inherited by fork and kept by exec */
	kept_fork = fork_exec_fault_state(0x1000, segv_esr);
	CHECK("fault-state-kept", kept_usr1 && kept_brk && kept_fork == 0,
	      "usr1 %d brk %d fork/exec %d (last: sig %d sc %#lx esr %d/%#llx, want %#llx)",
	      kept_usr1, kept_brk, kept_fork, fault_sig, (long)fault_sc_addr,
	      fault_has_esr, (unsigned long long)fault_esr,
	      (unsigned long long)segv_esr);
	munmap((void *)fresh, 4096);

	ro = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	fault_sig = 0;
	asm volatile("adr %0, 1f\n1:\tstr wzr, [%1]" : "=&r" (insn)
		     : "r" (ro) : "memory");
	CHECK("segv-write-readonly",
	      fault_sig == SIGSEGV && fault_code == SEGV_ACCERR &&
	      fault_addr == (uintptr_t)ro && fault_sc_addr == (uintptr_t)ro &&
	      fault_pc == insn && fault_has_esr &&
	      ESR_EC(fault_esr) == 0x24 && (fault_esr & ESR_WNR),
	      "sig %d code %d addr %#lx sc %#lx pc %#lx/%#lx esr %#llx",
	      fault_sig, fault_code, (long)fault_addr, (long)fault_sc_addr,
	      (long)fault_pc, (long)insn, (unsigned long long)fault_esr);
	munmap(ro, 4096);

	/* An undefined instruction resets the fault state. */
	fault_sig = 0;
	asm volatile("adr %0, 1f\n1:\tudf #0x77" : "=&r" (insn) :: "memory");
	CHECK("sigill-udf",
	      fault_sig == SIGILL && fault_code == ILL_ILLOPC &&
	      fault_addr == insn && fault_pc == insn &&
	      fault_sc_addr == 0 && !fault_has_esr,
	      "sig %d code %d addr %#lx pc %#lx/%#lx sc %#lx esr %d/%#llx",
	      fault_sig, fault_code, (long)fault_addr, (long)fault_pc,
	      (long)insn, (long)fault_sc_addr, fault_has_esr,
	      (unsigned long long)fault_esr);

	fault_sig = 0;
	asm volatile("adr %0, 1f\n1:\tbrk #0x123" : "=&r" (insn) :: "memory");
	CHECK("sigtrap-brk",
	      fault_sig == SIGTRAP && fault_code == TRAP_BRKPT &&
	      fault_addr == insn && fault_pc == insn &&
	      fault_sc_addr == 0 && !fault_has_esr,
	      "sig %d code %d addr %#lx pc %#lx/%#lx sc %#lx esr %d/%#llx",
	      fault_sig, fault_code, (long)fault_addr, (long)fault_pc,
	      (long)insn, (long)fault_sc_addr, fault_has_esr,
	      (unsigned long long)fault_esr);

	/* A load through a misaligned sp: SP alignment fault, EC 0x26. */
	fault_sig = 0;
	asm volatile("mov	x9, sp\n\t"
		     "sub	x10, x9, #8\n\t"
		     "mov	%1, x10\n\t"
		     "adr	%0, 1f\n\t"
		     "mov	sp, x10\n"
		     "1:\tldr	x11, [sp]\n\t"
		     "mov	sp, x9"
		     : "=&r" (insn), "=&r" (bad_sp)
		     :: "x9", "x10", "x11", "memory");
	CHECK("sigbus-sp-alignment",
	      fault_sig == SIGBUS && fault_code == BUS_ADRALN &&
	      fault_addr == bad_sp && fault_pc == insn &&
	      fault_sc_addr == 0 && fault_has_esr &&
	      ESR_EC(fault_esr) == 0x26,
	      "sig %d code %d addr %#lx/%#lx pc %#lx/%#lx sc %#lx esr %d/%#llx",
	      fault_sig, fault_code, (long)fault_addr, (long)bad_sp,
	      (long)fault_pc, (long)insn, (long)fault_sc_addr, fault_has_esr,
	      (unsigned long long)fault_esr);

	/*
	 * A misaligned exclusive load outside the user address space (a
	 * TTBR1 address): a CPU that checks the alignment first raises
	 * SIGBUS BUS_ADRALN, one that may complete a misaligned exclusive
	 * within 16 bytes (FEAT_LSE2 hosts) a translation fault, SIGSEGV
	 * SEGV_MAPERR. Either way the thread's last fault is the address
	 * and a level 0 translation fault with nothing more of the syndrome
	 * than EC, IL, CM and WnR (arm64's set_thread_esr()).
	 */
	{
		const uintptr_t kern = 0xffff000000001001ul;

		fault_sig = 0;
		asm volatile("adr	%0, 1f\n"
			     "1:\tldxr	x11, [%1]\n\t"
			     "clrex" : "=&r" (insn) : "r" (kern) : "x11", "memory");
		CHECK("misaligned-exclusive-outside-user",
		      ((fault_sig == SIGBUS && fault_code == BUS_ADRALN) ||
		       (fault_sig == SIGSEGV && fault_code == SEGV_MAPERR)) &&
		      fault_addr == kern && fault_sc_addr == kern && fault_pc == insn &&
		      fault_has_esr && fault_esr == 0x92000004,
		      "sig %d code %d addr %#lx sc %#lx pc %#lx/%#lx esr %d/%#llx",
		      fault_sig, fault_code, (long)fault_addr, (long)fault_sc_addr,
		      (long)fault_pc, (long)insn, fault_has_esr,
		      (unsigned long long)fault_esr);
	}

	signal(SIGSEGV, SIG_DFL);
	signal(SIGILL, SIG_DFL);
	signal(SIGTRAP, SIG_DFL);
	signal(SIGBUS, SIG_DFL);
	signal(SIGUSR1, SIG_DFL);
}

/* --- SA_ONSTACK: the handler runs on the alternate signal stack */

static volatile uintptr_t alt_local, alt_uc, alt_uc_sp;
static volatile size_t alt_uc_size;
static volatile int alt_flags, alt_uc_flags;

static void altstack_handler(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;
	volatile char local = 0;
	stack_t cur;

	(void)sig;
	(void)si;
	alt_local = (uintptr_t)&local;
	alt_uc = (uintptr_t)uc;
	alt_flags = sigaltstack(NULL, &cur) == 0 ? cur.ss_flags : -1;
	alt_uc_flags = uc->uc_stack.ss_flags;
	alt_uc_sp = (uintptr_t)uc->uc_stack.ss_sp;
	alt_uc_size = uc->uc_stack.ss_size;
}

static void test_altstack(void)
{
	static char altstack[65536] __attribute__((aligned(16)));
	uintptr_t lo = (uintptr_t)altstack, hi = lo + sizeof(altstack);
	stack_t ss, after;
	int ok;

	memset(&ss, 0, sizeof(ss));
	ss.ss_sp = altstack;
	ss.ss_size = sizeof(altstack);
	ok = sigaltstack(&ss, NULL) == 0;
	install(SIGUSR2, altstack_handler, SA_ONSTACK);
	alt_local = 0;
	raise(SIGUSR2);
	ok = ok && sigaltstack(NULL, &after) == 0 && after.ss_flags == 0;
	CHECK("sigaltstack",
	      ok && alt_local >= lo && alt_local < hi && alt_uc >= lo &&
	      alt_uc < hi && (alt_flags & SS_ONSTACK) && alt_uc_flags == 0 &&
	      alt_uc_sp == lo && alt_uc_size == sizeof(altstack),
	      "ok %d local %#lx uc %#lx stack %#lx-%#lx flags %#x/%#x uc_stack %#lx+%zu",
	      ok, (long)alt_local, (long)alt_uc, (long)lo, (long)hi, alt_flags,
	      alt_uc_flags, (long)alt_uc_sp, (size_t)alt_uc_size);
	signal(SIGUSR2, SIG_DFL);
	ss.ss_flags = SS_DISABLE;
	sigaltstack(&ss, NULL);
}

/* --- syscall restart: SA_RESTART, EINTR, and restart_syscall after a stop */

static void noop_handler(int sig) { (void)sig; }

/* Wait until pid sleeps (state S in /proc/<pid>/stat), at most 5 s. */
static int wait_sleeping(pid_t pid)
{
	char path[64], buf[512];
	struct timespec t0;

	snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (elapsed_ms(&t0) < 5000) {
		FILE *f = fopen(path, "r");

		if (f) {
			size_t n = fread(buf, 1, sizeof(buf) - 1, f);
			char *p;

			fclose(f);
			buf[n] = 0;
			p = strrchr(buf, ')');
			if (p && p[1] == ' ' && p[2] == 'S')
				return 1;
		}
		usleep(1000);
	}
	return 0;
}

static int read_with_signal(int restart)
{
	int fds[2], ready[2], r;
	pid_t pid;
	char c = 0;
	struct sigaction sa;

	if (pipe(fds) || pipe(ready))
		return -100;
	pid = fork();
	if (pid == 0) {
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = noop_handler;
		sa.sa_flags = restart ? SA_RESTART : 0;
		sigaction(SIGUSR2, &sa, NULL);
		close(fds[1]);
		close(ready[0]);
		if (write(ready[1], "r", 1) != 1)
			_exit(4);
		r = read(fds[0], &c, 1);
		_exit(r == 1 && c == 'x' ? 1 : (r < 0 && errno == EINTR ? 2 : 3));
	}
	close(fds[0]);
	close(ready[1]);
	if (read(ready[0], &c, 1) != 1)
		return -101;
	close(ready[0]);
	/* The child's next step after "ready" is the read() */
	if (!wait_sleeping(pid)) {
		kill(pid, SIGKILL);
		waitpid(pid, &r, 0);
		return -103;
	}
	kill(pid, SIGUSR2);
	usleep(100000);
	/* Fails with EPIPE when the child has left already (EINTR case). */
	(void)!write(fds[1], "x", 1);
	close(fds[1]);
	waitpid(pid, &r, 0);
	return WIFEXITED(r) ? WEXITSTATUS(r) : -102;
}

static void test_restart(void)
{
	int r;
	pid_t pid;
	struct timespec t0;
	long ms;

	r = read_with_signal(1);
	CHECK("restart-sa-restart", r == 1, "child status %d", r);
	r = read_with_signal(0);
	CHECK("restart-eintr", r == 2, "child status %d", r);

	/* nanosleep across SIGSTOP/SIGCONT continues via restart_syscall */
	clock_gettime(CLOCK_MONOTONIC, &t0);
	pid = fork();
	if (pid == 0) {
		struct timespec ts = { 0, 400 * 1000 * 1000 };

		_exit(nanosleep(&ts, NULL) == 0 ? 0 : 1);
	}
	usleep(100000);
	kill(pid, SIGSTOP);
	usleep(100000);
	kill(pid, SIGCONT);
	waitpid(pid, &r, 0);
	ms = elapsed_ms(&t0);
	CHECK("restart-nanosleep", WIFEXITED(r) && WEXITSTATUS(r) == 0 &&
	      ms >= 390 && ms < 5000, "status %#x after %ld ms", r, ms);
}

/*
 * --- a first argument equal to an -ERESTART* code (-512 ERESTARTSYS, -513
 * ERESTARTNOINTR, -514 ERESTARTNOHAND, -516 ERESTART_RESTARTBLOCK) is an
 * ordinary value: x0 is both the first argument and the result.
 */

static const long restart_codes[] = { -512, -513, -514, -516 };

/* Exit status of a child that calls exit_group(code) */
static int exit_group_status(long code)
{
	pid_t pid = fork();
	int st;

	if (pid == 0) {
		syscall(SYS_exit_group, code);
		_exit(99);
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid)
		return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
}

/* eventfd2(code, 0): one new descriptor, counter (u32)code */
static int eventfd_ok(long code, char *why, size_t len)
{
	int expect = dup(1);
	uint64_t v = 0;
	long fd;
	int ok;

	close(expect);
	fd = syscall(SYS_eventfd2, code, 0);
	ok = fd == expect && read(fd, &v, sizeof(v)) == sizeof(v) &&
	     v == (uint32_t)code;
	if (!ok && why)
		snprintf(why, len, "eventfd2(%ld): fd %ld want %d, counter %#llx",
			 code, fd, expect, (unsigned long long)v);
	if (fd >= 0)
		close(fd);
	if (fd != expect)
		close(expect);
	return ok;
}

/* getpgid(code) for 200 ms in a child: every call fails with ESRCH */
static int getpgid_loop_status(long code)
{
	pid_t pid = fork();
	int st;

	if (pid == 0) {
		struct timespec t0;
		long n = 0;

		clock_gettime(CLOCK_MONOTONIC, &t0);
		do {
			for (int i = 0; i < 64; i++, n++)
				if (syscall(SYS_getpgid, code) != -1 ||
				    errno != ESRCH)
					_exit(1);
		} while (elapsed_ms(&t0) < 200);
		_exit(n >= 64 ? 0 : 2);
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid)
		return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
}

static void test_restart_codes_as_arguments(void)
{
	char why[160] = "";
	int ok_exit = 1, ok_eventfd = 1, ok_loop = 1;
	int st;

	for (size_t i = 0; i < sizeof(restart_codes) / sizeof(restart_codes[0]); i++) {
		long code = restart_codes[i];

		st = exit_group_status(code);
		if (st != (int)(code & 0xff)) {
			ok_exit = 0;
			if (!why[0])
				snprintf(why, sizeof(why),
					 "exit_group(%ld): status %d", code, st);
		}
		if (!eventfd_ok(code, why[0] ? NULL : why, sizeof(why)))
			ok_eventfd = 0;
		st = getpgid_loop_status(code);
		if (st != 0) {
			ok_loop = 0;
			if (!why[0])
				snprintf(why, sizeof(why),
					 "getpgid(%ld) loop: status %d", code, st);
		}
	}
	CHECK("restart-code-arguments", ok_exit && ok_eventfd && ok_loop,
	      "exit_group %d eventfd2 %d getpgid %d; first: %s", ok_exit,
	      ok_eventfd, ok_loop, why);
}

/* --- threads and TLS */

static __thread long tls_value;

static void *thread_fn(void *arg)
{
	long id = (long)arg;
	uint64_t tp;
	double acc = 0;

	tls_value = id * 1000;
	for (int i = 0; i < 200000; i++) {
		acc += (double)i * 0.5;
		if ((i & 0xffff) == 0)
			sched_yield();
	}
	asm volatile("mrs %0, tpidr_el0" : "=r" (tp));
	if (tls_value != id * 1000 || acc != 0.5 * 199999.0 * 200000.0 / 2)
		return (void *)-1L;
	return (void *)tp;
}

static void test_threads(void)
{
	pthread_t t[4];
	void *res[4];
	int ok = 1;

	tls_value = -1;
	for (long i = 0; i < 4; i++)
		if (pthread_create(&t[i], NULL, thread_fn, (void *)(i + 1)))
			ok = 0;
	for (int i = 0; i < 4; i++)
		if (pthread_join(t[i], &res[i]) || res[i] == (void *)-1L ||
		    res[i] == NULL)
			ok = 0;
	for (int i = 0; i < 4 && ok; i++)
		for (int j = i + 1; j < 4; j++)
			if (res[i] == res[j])
				ok = 0;
	CHECK("threads-tls", ok && tls_value == -1, "tls %ld", tls_value);
}

/* --- fork copy-on-write, mmap/mprotect, exec through system() */

static void test_memory(void)
{
	static volatile int shared_value = 1;
	int st;
	pid_t pid;
	char *p;

	pid = fork();
	if (pid == 0) {
		usleep(50000);
		_exit(shared_value == 1 ? 0 : 1);
	}
	shared_value = 2;
	waitpid(pid, &st, 0);
	CHECK("fork-cow", WIFEXITED(st) && WEXITSTATUS(st) == 0, "status %#x", st);

	p = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	for (int i = 0; i < (1 << 20); i += 4096)
		p[i] = (char)i;
	st = mprotect(p, 1 << 20, PROT_READ);
	for (int i = 0; i < (1 << 20) && !st; i += 4096)
		if (p[i] != (char)i)
			st = -1;
	CHECK("mmap-mprotect", p != MAP_FAILED && st == 0, "st %d", st);
	munmap(p, 1 << 20);

	st = system("exit 7");
	CHECK("vfork-exec", WIFEXITED(st) && WEXITSTATUS(st) == 7, "status %#x", st);
}

/*
 * --- ptrace from a guest debugger: regsets at a signal stop, then every
 * general register (x18 included) written at a breakpoint, carried through
 * a traced syscall and read back, with the native syscall-stop view: x7 is
 * 0 at entry and 1 at exit, and a tracer's write to it there is discarded.
 */

struct gpr {
	uint64_t regs[31], sp, pc, pstate;
};

#define A64_BRK(imm)	(0xd4200000u | ((uint32_t)(imm) << 5))

static int getregset(pid_t pid, int type, void *buf, size_t len)
{
	struct iovec iov = { .iov_base = buf, .iov_len = len };

	return ptrace(PTRACE_GETREGSET, pid, type, &iov) == 0 &&
	       iov.iov_len == len;
}

static int setregset(pid_t pid, int type, void *buf, size_t len)
{
	struct iovec iov = { .iov_base = buf, .iov_len = len };

	return ptrace(PTRACE_SETREGSET, pid, type, &iov) == 0;
}

static long get_syscall_nr(pid_t pid)
{
	int nr = -1000;

	return getregset(pid, NT_ARM_SYSTEM_CALL, &nr, sizeof(nr)) ? nr : -1000;
}

static int wait_stop(pid_t pid, int sig)
{
	int st;

	return waitpid(pid, &st, __WALL) == pid && WIFSTOPPED(st) &&
	       WSTOPSIG(st) == sig;
}

static uint32_t peek_insn(pid_t pid, uint64_t pc)
{
	long w;

	errno = 0;
	w = ptrace(PTRACE_PEEKTEXT, pid, (void *)(uintptr_t)pc, 0);
	return errno ? 0 : (uint32_t)w;
}

static uint64_t gpr_pattern(int i)
{
	return 0xc0de000000000000ull | ((uint64_t)i << 32) |
	       (0x01010101u * (uint32_t)(i + 1));
}

/* x0-x30 of got equal want, except x0 and the registers in skip_mask */
static int regs_match(const struct gpr *got, const struct gpr *want,
		      uint32_t skip_mask, char *why, size_t len)
{
	for (int i = 1; i < 31; i++) {
		if (skip_mask & (1u << i))
			continue;
		if (got->regs[i] != want->regs[i]) {
			snprintf(why, len, "x%d %#llx want %#llx", i,
				 (unsigned long long)got->regs[i],
				 (unsigned long long)want->regs[i]);
			return 0;
		}
	}
	return 1;
}

static void __attribute__((noreturn)) ptrace_child(void)
{
	ptrace(PTRACE_TRACEME, 0, 0, 0);
	raise(SIGSTOP);
	/* The tracer sets every register at the first BRK, restores them at
	   the second and resumes after it. */
	asm volatile("brk	#0x10\n\t"
		     "svc	#0\n\t"
		     "brk	#0x11" ::: "memory");
	_exit(0);
}

/* In test_ptrace: the first condition that fails ends the sequence. */
#define REQ(cond)							\
	do {								\
		if (ok && !(cond)) {					\
			ok = 0;						\
			if (!why[0])					\
				snprintf(why, sizeof(why), "%s", #cond);	\
		}							\
	} while (0)

static void test_ptrace(void)
{
	struct gpr gpr, a, w, r, e, x, c;
	uint64_t e7 = ~0ull;
	uint8_t fpr[528];
	uint64_t tls = 0, tls_a = 0, tls_w = 0x7e57000012345678ull;
	int nr = -2, st, ok = 1;
	const char *step = "signal-stop";
	char why[160] = "";
	pid_t pid, self = getpid();

	memset(&gpr, 0, sizeof(gpr));
	memset(&a, 0, sizeof(a));
	memset(&w, 0, sizeof(w));
	memset(&r, 0, sizeof(r));
	memset(&e, 0, sizeof(e));
	memset(&x, 0, sizeof(x));
	memset(&c, 0, sizeof(c));
	pid = fork();
	if (pid == 0)
		ptrace_child();

	/* Regsets at the SIGSTOP signal stop */
	REQ(wait_stop(pid, SIGSTOP));
	REQ(ptrace(PTRACE_SETOPTIONS, pid, 0, PTRACE_O_TRACESYSGOOD) == 0);
	REQ(getregset(pid, NT_PRSTATUS, &gpr, sizeof(gpr)));
	REQ(gpr.pc && gpr.sp);
	REQ(getregset(pid, NT_PRFPREG, fpr, sizeof(fpr)));
	REQ(getregset(pid, NT_ARM_TLS, &tls, sizeof(tls)) && tls);
	REQ(getregset(pid, NT_ARM_SYSTEM_CALL, &nr, sizeof(nr)));
	CHECK("ptrace-regsets", ok, "%s: pc %#llx tls %#llx nr %d", why,
	      (unsigned long long)gpr.pc, (unsigned long long)tls, nr);

	/* First BRK: write every register, read it back */
	step = "brk1";
	REQ(ptrace(PTRACE_CONT, pid, 0, 0) == 0);
	REQ(wait_stop(pid, SIGTRAP));
	REQ(getregset(pid, NT_PRSTATUS, &a, sizeof(a)));
	REQ(peek_insn(pid, a.pc) == A64_BRK(0x10));
	REQ(get_syscall_nr(pid) == -1);
	REQ(getregset(pid, NT_ARM_TLS, &tls_a, sizeof(tls_a)));
	if (ok)
		step = "setregset";
	w = a;
	for (int i = 0; i < 31; i++)
		w.regs[i] = gpr_pattern(i);
	/* -ERESTARTNOHAND in the low half, an address-like upper half */
	w.regs[0] = 0x0000007ffffffdfeull;
	w.regs[8] = SYS_getppid;
	w.pc = a.pc + 4;
	REQ(setregset(pid, NT_PRSTATUS, &w, sizeof(w)));
	REQ(getregset(pid, NT_PRSTATUS, &r, sizeof(r)));
	REQ(r.regs[0] == w.regs[0] && r.sp == w.sp && r.pc == w.pc);
	REQ(regs_match(&r, &w, 0, why, sizeof(why)));
	REQ(setregset(pid, NT_ARM_TLS, &tls_w, sizeof(tls_w)));
	REQ(getregset(pid, NT_ARM_TLS, &tls, sizeof(tls)) && tls == tls_w);

	/* Syscall-entry stop: arguments as written, x7 = 0 */
	if (ok)
		step = "syscall-entry";
	REQ(ptrace(PTRACE_SYSCALL, pid, 0, 0) == 0);
	REQ(wait_stop(pid, SIGTRAP | 0x80));
	REQ(getregset(pid, NT_PRSTATUS, &e, sizeof(e)));
	e7 = e.regs[7];
	REQ(e.regs[0] == w.regs[0]);
	REQ(e.regs[7] == 0);
	REQ(e.pc == w.pc + 4 && e.sp == w.sp);
	REQ(regs_match(&e, &w, 1u << 7, why, sizeof(why)));
	REQ(get_syscall_nr(pid) == SYS_getppid);
	/* Discarded, as natively */
	e.regs[7] = 0xdeadull;
	REQ(setregset(pid, NT_PRSTATUS, &e, sizeof(e)));

	/* Syscall-exit stop: the result, x7 = 1 */
	if (ok)
		step = "syscall-exit";
	REQ(ptrace(PTRACE_SYSCALL, pid, 0, 0) == 0);
	REQ(wait_stop(pid, SIGTRAP | 0x80));
	REQ(getregset(pid, NT_PRSTATUS, &x, sizeof(x)));
	REQ(x.regs[0] == (uint64_t)self);
	REQ(x.regs[7] == 1);
	REQ(regs_match(&x, &w, 1u << 7, why, sizeof(why)));
	REQ(get_syscall_nr(pid) == SYS_getppid);

	/* Second BRK: every register as written, x7 included */
	if (ok)
		step = "brk2";
	REQ(ptrace(PTRACE_CONT, pid, 0, 0) == 0);
	REQ(wait_stop(pid, SIGTRAP));
	REQ(getregset(pid, NT_PRSTATUS, &c, sizeof(c)));
	REQ(peek_insn(pid, c.pc) == A64_BRK(0x11));
	REQ(c.pc == w.pc + 4 && c.sp == w.sp);
	REQ(c.regs[0] == (uint64_t)self);
	REQ(regs_match(&c, &w, 0, why, sizeof(why)));
	REQ(getregset(pid, NT_ARM_TLS, &tls, sizeof(tls)) && tls == tls_w);

	/* Resume after the second BRK with the child's own registers */
	if (ok)
		step = "resume";
	a.pc = c.pc + 4;
	REQ(setregset(pid, NT_PRSTATUS, &a, sizeof(a)));
	REQ(setregset(pid, NT_ARM_TLS, &tls_a, sizeof(tls_a)));
	REQ(ptrace(PTRACE_CONT, pid, 0, 0) == 0);
	REQ(waitpid(pid, &st, __WALL) == pid && WIFEXITED(st) &&
	    WEXITSTATUS(st) == 0);
	if (!ok) {
		kill(pid, SIGKILL);
		waitpid(pid, &st, __WALL);
	}
	CHECK("ptrace-syscall-stops", ok,
	      "step %s: %s (entry x0 %#llx x7 %#llx pc %#llx; exit x0 %#llx x7 %#llx)",
	      step, why, (unsigned long long)e.regs[0],
	      (unsigned long long)e7, (unsigned long long)e.pc,
	      (unsigned long long)x.regs[0], (unsigned long long)x.regs[7]);
}

/* --- seccomp: the SIGSYS of SECCOMP_RET_TRAP, as a sandbox's handler checks it */

/*
 * k1_svc(nr, arg): the syscall nr with x0 = arg from a known address;
 * k1_svc_after is the instruction after its SVC, the pc a native arm64
 * kernel reports for it (seccomp_data.instruction_pointer, si_call_addr).
 */
long k1_svc(long nr, long arg);
extern const char k1_svc_after[];
asm(".text\n"
    ".p2align 2\n"
    ".globl k1_svc\n"
    ".type k1_svc, %function\n"
    "k1_svc:\n"
    "	mov x8, x0\n"
    "	mov x0, x1\n"
    "	svc #0\n"
    ".globl k1_svc_after\n"
    "k1_svc_after:\n"
    "	ret\n"
    ".size k1_svc, . - k1_svc\n");

#define K1_SYS_SECCOMP 1		/* si_code of a seccomp SIGSYS */
#define K1_TRAP_DATA 0x42		/* SECCOMP_RET_DATA of the trap: si_errno */
#define K1_TRAP_ARG 0x1b9L		/* x0 of the trapped syscall */
#define K1_TRAP_RESULT 0x5eccL		/* the handler's result (x0) */

static volatile int sigsys_count, sigsys_code, sigsys_errno, sigsys_nr;
static volatile unsigned int sigsys_arch;
static volatile uintptr_t sigsys_call_addr, sigsys_pc;
static volatile uint64_t sigsys_x0, sigsys_x8;

static void sigsys_handler(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;

	(void)sig;
	sigsys_count++;
	sigsys_code = si->si_code;
	sigsys_errno = si->si_errno;
	sigsys_nr = si->si_syscall;
	sigsys_arch = si->si_arch;
	sigsys_call_addr = (uintptr_t)si->si_call_addr;
	sigsys_pc = uc->uc_mcontext.pc;
	sigsys_x0 = uc->uc_mcontext.regs[0];
	sigsys_x8 = uc->uc_mcontext.regs[8];
	/* the emulated syscall's result, as a sandbox's handler sets it */
	uc->uc_mcontext.regs[0] = K1_TRAP_RESULT;
}

/*
 * In a child of its own (the filter stays with it): getppid traps, and
 * getpgid fails with errno 1 when the filter's instruction_pointer is
 * k1_svc_after, 2 otherwise. 0 when every value is what a native arm64
 * kernel gives (Chromium's Trap::SigSys checks si_code, si_call_addr
 * against the frame's pc, si_syscall against its x8 and si_arch); else 1
 * with the reason written to fd.
 */
static int seccomp_trap_child(int fd)
{
	const uintptr_t ip = (uintptr_t)k1_svc_after;
	struct sock_filter f[] = {
		/* 0 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		/* 1 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getppid, 0, 1),
		/* 2 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | K1_TRAP_DATA),
		/* 3 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getpgid, 0, 6),
		/* 4 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
				 offsetof(struct seccomp_data, instruction_pointer)),
		/* 5 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)ip, 0, 3),
		/* 6 */ BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
				 offsetof(struct seccomp_data, instruction_pointer) + 4),
		/* 7 */ BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(ip >> 32), 0, 1),
		/* 8 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | 1),
		/* 9 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | 2),
		/* 10 */ BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog = { .len = sizeof(f) / sizeof(f[0]), .filter = f };
	char why[256];
	long r, r_ip;
	int n;

	install(SIGSYS, sigsys_handler, 0);
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
	    prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) {
		n = snprintf(why, sizeof(why), "installing the filter: errno %d", errno);
		if (write(fd, why, (size_t)n) < 0)
			return 2;
		return 1;
	}
	r = k1_svc(SYS_getppid, K1_TRAP_ARG);
	r_ip = k1_svc(SYS_getpgid, 0);
	if (sigsys_count == 1 && sigsys_code == K1_SYS_SECCOMP &&
	    sigsys_errno == K1_TRAP_DATA && sigsys_nr == SYS_getppid &&
	    sigsys_arch == AUDIT_ARCH_AARCH64 && sigsys_call_addr == ip &&
	    sigsys_pc == ip && sigsys_x8 == SYS_getppid &&
	    sigsys_x0 == (uint64_t)K1_TRAP_ARG && r == K1_TRAP_RESULT && r_ip == -1)
		return 0;
	n = snprintf(why, sizeof(why),
		     "SIGSYS x%d code %d errno %#x nr %d arch %#x si_call_addr %#lx "
		     "pc %#lx (want %#lx) x8 %llu x0 %#llx; result %#lx; "
		     "instruction_pointer %s",
		     sigsys_count, sigsys_code, sigsys_errno, sigsys_nr, sigsys_arch,
		     (unsigned long)sigsys_call_addr, (unsigned long)sigsys_pc,
		     (unsigned long)ip, (unsigned long long)sigsys_x8,
		     (unsigned long long)sigsys_x0, (unsigned long)r,
		     r_ip == -1 ? "right" : r_ip == -2 ? "WRONG" : "not checked");
	if (write(fd, why, (size_t)n) < 0)
		return 2;
	return 1;
}

static void test_seccomp_trap(void)
{
	char why[256] = "";
	size_t got = 0;
	ssize_t n;
	int fds[2], st = -1;
	pid_t pid;

	if (pipe(fds)) {
		CHECK("seccomp-trap", 0, "pipe: errno %d", errno);
		return;
	}
	pid = fork();
	if (pid == 0) {
		close(fds[0]);
		_exit(seccomp_trap_child(fds[1]));
	}
	close(fds[1]);
	while (got < sizeof(why) - 1 &&
	       (n = read(fds[0], why + got, sizeof(why) - 1 - got)) > 0)
		got += (size_t)n;
	close(fds[0]);
	if (pid < 0 || waitpid(pid, &st, 0) != pid)
		st = -1;
	CHECK("seccomp-trap", st == 0, "child status %#x: %s", st, why);
}

static void test_auxv(unsigned long want_hwcap, int have_want)
{
	unsigned long hwcap = getauxval(AT_HWCAP);
	unsigned long minsig = getauxval(AT_MINSIGSTKSZ);

	CHECK("auxv-minsigstksz", minsig >= 4096 && minsig <= 65536,
	      "AT_MINSIGSTKSZ %lu", minsig);
	if (have_want)
		CHECK("auxv-hwcap", hwcap == want_hwcap,
		      "AT_HWCAP %#lx want %#lx", hwcap, want_hwcap);
	else
		printf("K1TEST auxv-hwcap %#lx (not checked)\n", hwcap);
}

int main(int argc, char **argv)
{
	unsigned long want_hwcap = 0;
	int have_want = 0;

	if (argc == 4 && !strcmp(argv[1], "--check-fault-state"))
		return !frame_fault_state_is(strtoull(argv[2], NULL, 0),
					     strtoull(argv[3], NULL, 0));
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--expect-hwcap") && i + 1 < argc) {
			want_hwcap = strtoul(argv[++i], NULL, 0);
			have_want = 1;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);

	test_auxv(want_hwcap, have_want);
	test_syscall_regs();
	test_faults();
	test_altstack();
	test_restart();
	test_restart_codes_as_arguments();
	test_threads();
	test_memory();
	test_ptrace();
	test_seccomp_trap();

	if (!failures)
		printf("K1TEST all ok\n");
	else
		printf("K1TEST %d failures\n", failures);
	return failures;
}
