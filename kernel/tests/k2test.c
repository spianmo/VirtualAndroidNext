// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Checks of the UML/arm64 kernel that the userspace engine makes
 * interesting: execute permission, code invalidation (self-modifying code,
 * code mapped twice, munmap and remap, mprotect toggles, files rewritten
 * under a mapping or zeroed by truncation and hole punching, fork and
 * exec), preemption of code that makes no system call, with registers, TLS
 * and FP control kept across it, and its CPU time counted as user time.
 * Run as a
 * static aarch64 program inside the guest; like k1test every check has a
 * native oracle and passes unchanged on a native arm64 Linux host. Prints
 * "K2TEST <name> ok" or "K2TEST <name> FAIL ...", and "K2TEST all ok" when
 * every check passed; the exit status is the number of failures.
 *
 *   k2test [--no-singlestep] [--no-user-time]
 *          [--expect-midr V --expect-isar0 V --expect-pfr0 V]
 *   k2test --busyloop            spin without system calls until killed
 *   k2test --code-value N        run generated code returning N; exit N & 0xff
 *
 * --no-singlestep skips the PTRACE_SINGLESTEP checks (the seccomp mode of
 * the K1 kernel does not support single-stepping). --no-user-time skips
 * the user-time check (the ptrace and seccomp modes count every timer
 * tick as system time). The --expect-* values
 * are what MRS of MIDR_EL1, ID_AA64ISAR0_EL1 and ID_AA64PFR0_EL1 must read
 * (the guest CPU profile, which only the userspace engine enforces); without
 * them the values are printed. x18 is never named.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <asm/sigcontext.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <linux/falloc.h>
#include <pthread.h>

static int failures;

#define CHECK(name, cond, ...)						\
	do {								\
		if (cond) {						\
			printf("K2TEST %s ok\n", name);			\
		} else {						\
			printf("K2TEST %s FAIL: ", name);		\
			printf(__VA_ARGS__);				\
			printf("\n");					\
			failures++;					\
		}							\
		fflush(stdout);						\
	} while (0)

#define PAGE 4096UL

static long elapsed_ms(const struct timespec *t0)
{
	struct timespec t1;

	clock_gettime(CLOCK_MONOTONIC, &t1);
	return (t1.tv_sec - t0->tv_sec) * 1000 +
	       (t1.tv_nsec - t0->tv_nsec) / 1000000;
}

/* --- generated code: "movz w0, #value; ret", padded with BRKs */

#define A64_RET		0xd65f03c0u
#define A64_BRK(imm)	(0xd4200000u | ((uint32_t)(imm) << 5))

static uint32_t movz_w0(uint32_t value)
{
	return 0x52800000u | ((value & 0xffff) << 5);
}

typedef long (*code_fn)(void);

/* Writes the function at p (through w) and makes it visible to execution
   at p (cleaning and invalidating at p, the executable alias). */
static void emit_value(uint32_t *w, uint32_t *p, uint32_t value)
{
	w[0] = movz_w0(value);
	w[1] = A64_RET;
	w[2] = A64_BRK(0x7f);
	__builtin___clear_cache((char *)p, (char *)(p + 3));
	if (w != p)
		__builtin___clear_cache((char *)w, (char *)(w + 3));
}

/* --- faults on calls that must not execute */

static volatile int fsig, fcode;
static volatile uintptr_t faddr, fpc, fsc_addr;
static volatile uint64_t fesr;

#define ESR_MAGIC_VALUE 0x45535201

static void fault_handler(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;
	struct _aarch64_ctx *ctx = (void *)uc->uc_mcontext.__reserved;

	fsig = sig;
	fcode = si->si_code;
	faddr = (uintptr_t)si->si_addr;
	fpc = uc->uc_mcontext.pc;
	fsc_addr = uc->uc_mcontext.fault_address;
	fesr = 0;
	while (ctx->magic) {
		if (ctx->magic == ESR_MAGIC_VALUE)
			fesr = ((struct esr_context *)ctx)->esr;
		ctx = (void *)((char *)ctx + ctx->size);
	}
	/* return to the caller of the function that faulted */
	uc->uc_mcontext.pc = uc->uc_mcontext.regs[30];
	uc->uc_mcontext.regs[0] = 0xdead;
}

static void install_fault_handler(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = fault_handler;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);
}

/* Calls fn; returns its result, or 0xdead after a fault (fsig set). */
static long call(void *fn)
{
	fsig = 0;
	return ((code_fn)fn)();
}

#define ESR_EC(esr)	(((esr) >> 26) & 0x3f)

/* An instruction fetch from p raised SIGSEGV/SEGV_ACCERR at p */
static int exec_refused(uintptr_t p, char *why, size_t len)
{
	if (fsig == SIGSEGV && fcode == SEGV_ACCERR && faddr == p &&
	    fpc == p && fsc_addr == p && ESR_EC(fesr) == 0x20)
		return 1;
	snprintf(why, len, "sig %d code %d addr %#lx pc %#lx sc %#lx esr %#llx (want %#lx)",
		 fsig, fcode, (long)faddr, (long)fpc, (long)fsc_addr,
		 (unsigned long long)fesr, (long)p);
	return 0;
}

static void test_exec_permission(void)
{
	char why[200] = "";
	uint32_t *p, stackcode[8];
	long r;
	int ok;

	/* A writable mapping without PROT_EXEC */
	p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	emit_value(p, p, 1);
	r = call(p);
	CHECK("nx-anon-rw", r == 0xdead && exec_refused((uintptr_t)p, why, sizeof(why)),
	      "r %ld %s", r, why);

	/* Read-only: readable is not executable */
	mprotect(p, PAGE, PROT_READ);
	r = call(p);
	CHECK("nx-anon-ro", r == 0xdead && exec_refused((uintptr_t)p, why, sizeof(why)),
	      "r %ld %s", r, why);

	/* Executable: runs; and refused again after mprotect */
	mprotect(p, PAGE, PROT_READ | PROT_EXEC);
	r = call(p);
	ok = r == 1 && fsig == 0;
	mprotect(p, PAGE, PROT_READ);
	r = call(p);
	CHECK("nx-mprotect-exec-off", ok && r == 0xdead &&
	      exec_refused((uintptr_t)p, why, sizeof(why)), "ok %d r %ld %s", ok, r, why);
	munmap(p, PAGE);

	/* The stack is not executable (PT_GNU_STACK without X) */
	emit_value(stackcode, stackcode, 2);
	r = call(stackcode);
	CHECK("nx-stack", r == 0xdead &&
	      exec_refused((uintptr_t)stackcode, why, sizeof(why)), "r %ld %s", r, why);

	/* An unmapped address: SEGV_MAPERR */
	p = mmap(NULL, PAGE, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	munmap(p, PAGE);
	r = call(p);
	CHECK("exec-unmapped", r == 0xdead && fsig == SIGSEGV && fcode == SEGV_MAPERR &&
	      faddr == (uintptr_t)p && fpc == (uintptr_t)p && ESR_EC(fesr) == 0x20,
	      "r %ld sig %d code %d addr %#lx pc %#lx esr %#llx", r, fsig, fcode,
	      (long)faddr, (long)fpc, (unsigned long long)fesr);
}

/* --- code that changes under the same address */

static void test_self_modifying(void)
{
	uint32_t *p = mmap(NULL, 4 * PAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
			   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	long bad = -1, r = 0;
	int i;

	for (i = 0; i < 4000 && bad < 0; i++) {
		/* the same slot most of the time, sometimes another page */
		uint32_t *f = p + ((i % 7 == 0) ? (i % 4) * (PAGE / 4) + (i % 64) * 4 : 0);

		emit_value(f, f, (uint32_t)i);
		r = call(f);
		if (r != i)
			bad = i;
	}
	CHECK("smc-rewrite", bad < 0, "iteration %ld returned %ld", bad, r);
	munmap(p, 4 * PAGE);
}

/* The same frame mapped writable at one address and executable at another */
static void test_dual_mapping(void)
{
	int fd = memfd_create("k2test-code", 0);
	uint32_t *w, *x;
	long bad = -1, r = 0;

	if (fd < 0 || ftruncate(fd, PAGE)) {
		CHECK("smc-dual-map", 0, "memfd: %s", strerror(errno));
		return;
	}
	w = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	x = mmap(NULL, PAGE, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
	for (int i = 0; i < 2000 && bad < 0; i++) {
		emit_value(w, x, (uint32_t)(i * 3));
		r = call(x);
		if (r != i * 3)
			bad = i;
	}
	CHECK("smc-dual-map", w != MAP_FAILED && x != MAP_FAILED && bad < 0,
	      "iteration %ld returned %ld", bad, r);
	munmap(w, PAGE);
	munmap(x, PAGE);
	close(fd);
}

/* munmap and a new anonymous mapping at the same address, repeatedly */
static void test_munmap_remap(void)
{
	void *hint = mmap(NULL, PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	long bad = -1, r = 0;
	int i;

	munmap(hint, PAGE);
	for (i = 0; i < 300 && bad < 0; i++) {
		uint32_t *p = mmap(hint, PAGE, PROT_READ | PROT_WRITE,
				   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);

		if (p != hint) {
			bad = i;
			break;
		}
		emit_value(p, p, (uint32_t)(i + 100));
		mprotect(p, PAGE, PROT_READ | PROT_EXEC);
		r = call(p);
		if (r != i + 100)
			bad = i;
		munmap(p, PAGE);
		/* nothing is mapped there now */
		if (bad < 0 && (call(p) != 0xdead || fsig != SIGSEGV || fcode != SEGV_MAPERR))
			bad = 10000 + i;
	}
	CHECK("munmap-remap-code", bad < 0, "iteration %ld returned %ld (sig %d code %d)",
	      bad, r, fsig, fcode);
}

/* W^X toggling: write, make executable, run, make writable (not executable) */
static void test_mprotect_toggle(void)
{
	uint32_t *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	long bad = -1, r = 0;

	for (int i = 0; i < 300 && bad < 0; i++) {
		emit_value(p, p, (uint32_t)(i * 7));
		mprotect(p, PAGE, PROT_READ | PROT_EXEC);
		r = call(p);
		if (r != i * 7)
			bad = i;
		mprotect(p, PAGE, PROT_READ | PROT_WRITE);
		if (bad < 0 && (call(p) != 0xdead || fsig != SIGSEGV || fcode != SEGV_ACCERR))
			bad = 10000 + i;
	}
	CHECK("mprotect-exec-toggle", bad < 0, "iteration %ld returned %ld (sig %d code %d)",
	      bad, r, fsig, fcode);
	munmap(p, PAGE);
}

/* A file rewritten with write(2) and mapped executable again, populated
   before the call (the same page cache page: the kernel's write must drop
   code translated from it); every tenth round a new file. The kernel keeps
   page cache pages coherent for execution, so no cache maintenance is
   needed. */
static int write_code_file(const char *path, uint32_t value)
{
	uint32_t code[3] = { movz_w0(value), A64_RET, A64_BRK(0x7f) };
	int fd = open(path, O_RDWR | O_CREAT, 0700);
	int ok;

	if (fd < 0)
		return -1;
	ok = pwrite(fd, code, sizeof(code), 0) == sizeof(code) && ftruncate(fd, PAGE) == 0;
	return ok ? fd : (close(fd), -1);
}

static void test_file_code(const char *dir)
{
	char path[256];
	void *hint = NULL;
	long bad = -1, r = 0;
	int i;

	snprintf(path, sizeof(path), "%s/k2test-code.bin", dir);
	for (i = 0; i < 100 && bad < 0; i++) {
		int fd = write_code_file(path, (uint32_t)(i + 500));
		void *p;

		if (fd < 0) {
			bad = 20000 + i;
			break;
		}
		p = mmap(hint, PAGE, PROT_READ | PROT_EXEC,
			 MAP_PRIVATE | MAP_POPULATE | (hint ? MAP_FIXED : 0), fd, 0);
		if (p == MAP_FAILED) {
			bad = 30000 + i;
			close(fd);
			break;
		}
		hint = p;
		r = call(p);
		if (r != i + 500)
			bad = i;
		munmap(p, PAGE);
		close(fd);
		/* the same page cache page is rewritten in place; every tenth
		   round a new file, after the old one's frames were freed */
		if (i % 10 == 9)
			unlink(path);
	}
	unlink(path);
	CHECK("file-code-rewrite", bad < 0, "iteration %ld returned %ld", bad, r);
}

/*
 * Code in a shared file mapping that the kernel zeroes in place: a partial
 * truncation or a punched hole over a page zeroes the rest of the page in
 * the page cache (the same frame stays mapped). After the mapping is made
 * again (munmap and mmap at the same address, or an mprotect round trip)
 * the call runs the zeroed word, UDF #0: SIGILL ILL_ILLOPC at its address.
 * The kernel keeps page cache pages coherent for execution, so no cache
 * maintenance is needed.
 */
static int zeroed_code_case(int kind, const char *dir, char *why, size_t len)
{
	static const char *const names[] = { "memfd-trunc-munmap", "memfd-trunc-mprotect",
					      "memfd-punch-munmap", "disk-trunc-munmap" };
	uint32_t code[2] = { movz_w0(42), A64_RET };
	char path[256];
	int fd;
	uint32_t *p, *q, word = ~0u;
	long r1, r2;
	int ok;

	if (kind == 3) {
		snprintf(path, sizeof(path), "%s/k2test-trunc.bin", dir);
		fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0700);
		unlink(path);
	} else {
		fd = memfd_create("k2test-trunc", 0);
	}
	if (fd < 0 || ftruncate(fd, PAGE) ||
	    pwrite(fd, code, sizeof(code), 2048) != (ssize_t)sizeof(code)) {
		snprintf(why, len, "%s: setup: %s", names[kind], strerror(errno));
		return 0;
	}
	p = mmap(NULL, PAGE, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
	r1 = p == MAP_FAILED ? -1 : call((char *)p + 2048);
	if (kind == 2)
		ok = fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 1024, 2048) == 0;
	else
		ok = ftruncate(fd, 1024) == 0;
	if (kind == 1) {
		q = p;
		ok = ok && mprotect(p, PAGE, PROT_READ) == 0 &&
		     mprotect(p, PAGE, PROT_READ | PROT_EXEC) == 0;
	} else {
		munmap(p, PAGE);
		q = mmap(p, PAGE, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd, 0);
	}
	if (q != MAP_FAILED)
		word = q[2048 / 4];
	r2 = q == MAP_FAILED ? -1 : call((char *)q + 2048);
	ok = ok && r1 == 42 && q == p && word == 0 && r2 == 0xdead && fsig == SIGILL &&
	     fcode == ILL_ILLOPC && faddr == (uintptr_t)q + 2048 && fpc == (uintptr_t)q + 2048;
	if (!ok)
		snprintf(why, len, "%s: first call %ld, word %#x, second call %ld sig %d code %d "
			 "addr %#lx pc %#lx", names[kind], r1, word, r2, fsig, fcode, (long)faddr,
			 (long)fpc);
	if (q != MAP_FAILED)
		munmap(q, PAGE);
	close(fd);
	return ok;
}

static void test_zeroed_code(const char *dir)
{
	char why[300] = "";
	int ok = 1;

	for (int kind = 0; kind < 4 && ok; kind++)
		ok = zeroed_code_case(kind, dir, why, sizeof(why));
	CHECK("code-zeroed-in-page-cache", ok, "%s", why);
}

/*
 * Frames that held code at some addresses, freed, and reused for file
 * pages read from disk and mapped at the same addresses: code translated
 * from the freed frames must not run. (Page cache pages read from disk are
 * coherent for execution without cache maintenance.) The file is in the
 * working directory, on a disk file system; POSIX_FADV_DONTNEED drops its
 * pages, so the mapping reads them from disk into newly allocated frames.
 * With MADV_RANDOM each fault reads one page into a single-page folio;
 * faulting the pages in reverse order tends to give each address the frame
 * it had before (the page allocator reuses the last freed page first).
 */
#define REUSE_PAGES 64

static int write_code_pages(const char *path, uint32_t base)
{
	static uint32_t buf[REUSE_PAGES * PAGE / 4];
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0700);

	if (fd < 0)
		return -1;
	for (int i = 0; i < REUSE_PAGES; i++) {
		buf[i * PAGE / 4] = movz_w0(base + i);
		buf[i * PAGE / 4 + 1] = A64_RET;
	}
	if (pwrite(fd, buf, sizeof(buf), 0) != (ssize_t)sizeof(buf) || fsync(fd) ||
	    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED)) {
		close(fd);
		return -1;
	}
	return fd;
}

static void test_frame_reuse(void)
{
	const char *path = "k2test-reuse.bin";
	const size_t len = REUSE_PAGES * PAGE;
	char *hint = mmap(NULL, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	long bad = -1, r = 0;
	int round;

	munmap(hint, len);
	for (round = 0; round < 20 && bad < 0; round++) {
		uint32_t file_base = 4000 + round * 100, anon_base = 10000 + round * 100;
		int fd = write_code_pages(path, file_base);
		char *a, *f;

		if (fd < 0) {
			bad = 90000 + round;
			break;
		}
		a = mmap(hint, len, PROT_READ | PROT_WRITE | PROT_EXEC,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		for (int i = 0; i < REUSE_PAGES; i++) {
			uint32_t *p = (uint32_t *)(a + i * PAGE);

			emit_value(p, p, anon_base + i);
			if (call(p) != anon_base + i)
				bad = 50000 + round;
		}
		munmap(a, len);
		f = mmap(hint, len, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, fd, 0);
		madvise(f, len, MADV_RANDOM);
		for (int i = REUSE_PAGES - 1; i >= 0; i--)
			(void)*(volatile uint32_t *)(f + i * PAGE);
		for (int i = 0; i < REUSE_PAGES && bad < 0; i++) {
			r = call(f + i * PAGE);
			if (r != file_base + i)
				bad = round * 1000 + i;
		}
		munmap(f, len);
		close(fd);
	}
	unlink(path);
	CHECK("frame-reuse-code", bad < 0, "round/page %ld returned %ld", bad, r);
}

/* Code copied on write by fork, and processes that exec repeatedly */
static void test_fork_exec(const char *self)
{
	uint32_t *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
			   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	long r1, r2, r3;
	int st = -1, bad = -1, i;
	pid_t pid;

	emit_value(p, p, 11);
	r1 = call(p);
	pid = fork();
	if (pid == 0) {
		if (call(p) != 11)
			_exit(1);
		emit_value(p, p, 22);
		_exit(call(p) == 22 ? 0 : 2);
	}
	waitpid(pid, &st, 0);
	r2 = call(p);
	emit_value(p, p, 33);
	r3 = call(p);
	CHECK("fork-cow-code", r1 == 11 && r2 == 11 && r3 == 33 && WIFEXITED(st) &&
	      WEXITSTATUS(st) == 0, "r %ld %ld %ld child status %#x", r1, r2, r3, st);
	munmap(p, PAGE);

	for (i = 0; i < 40 && bad < 0; i++) {
		char arg[16];

		snprintf(arg, sizeof(arg), "%d", 1000 + i);
		pid = fork();
		if (pid == 0) {
			execl(self, "k2test", "--code-value", arg, (char *)NULL);
			_exit(255);
		}
		if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) ||
		    WEXITSTATUS(st) != ((1000 + i) & 0xff))
			bad = i;
	}
	CHECK("exec-code-reuse", bad < 0, "round %d: status %#x", bad, st);
}

/* mremap moves code to a new address; the old address must fault */
static void test_mremap_code(void)
{
	uint32_t *p = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
			   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	uint32_t *q;
	void *hole;
	long r1, r2, r3;

	hole = mmap(NULL, 2 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	emit_value(p, p, 77);
	r1 = call(p);
	q = mremap(p, 2 * PAGE, 2 * PAGE, MREMAP_MAYMOVE | MREMAP_FIXED, hole);
	r2 = call(q);
	r3 = call(p);
	CHECK("mremap-code", q == hole && r1 == 77 && r2 == 77 && r3 == 0xdead &&
	      fsig == SIGSEGV && fcode == SEGV_MAPERR,
	      "q %p hole %p r %ld %ld %ld sig %d code %d", (void *)q, hole, r1, r2, r3,
	      fsig, fcode);
	munmap(q, 2 * PAGE);
}

/* Data: an unmapped page faults, a new one reads zero (no stale TLB) */
static jmp_buf data_jb;
static volatile int data_sig, data_code;

static void data_handler(int sig, siginfo_t *si, void *ucv)
{
	(void)ucv;
	data_sig = sig;
	data_code = si->si_code;
	siglongjmp(data_jb, 1);
}

static void test_data_unmap(void)
{
	struct sigaction sa, old;
	volatile long bad = -1, i;
	volatile char *p = NULL;
	void *hint;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = data_handler;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGSEGV, &sa, &old);
	hint = mmap(NULL, PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	for (i = 0; i < 200 && bad < 0; i++) {
		p = mmap(hint, PAGE, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		if (p[100] != 0)
			bad = i;
		p[100] = (char)(i | 1);
		munmap((void *)p, PAGE);
		data_sig = 0;
		if (sigsetjmp(data_jb, 1) == 0) {
			(void)p[100];
			bad = 10000 + i;
		} else if (data_sig != SIGSEGV || data_code != SEGV_MAPERR) {
			bad = 20000 + i;
		}
	}
	sigaction(SIGSEGV, &old, NULL);
	install_fault_handler();
	CHECK("munmap-data", bad < 0, "iteration %ld (sig %d code %d)", (long)bad,
	      data_sig, data_code);
}

/* --- preemption of code without system calls */

static void __attribute__((noreturn)) busyloop(volatile unsigned long *counter)
{
	for (;;)
		(*counter)++;
}

/* Two spinning children both make progress; the parent wakes up on time. */
static void test_preempt_busy(void)
{
	volatile unsigned long *c = mmap(NULL, PAGE, PROT_READ | PROT_WRITE,
					 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	unsigned long a0, b0, a1, b1;
	struct timespec t0, ts = { 0, 300 * 1000 * 1000 };
	long ms1, ms2;
	pid_t pa, pb;
	int st;

	c[0] = c[1] = 0;
	pa = fork();
	if (pa == 0)
		busyloop(&c[0]);
	pb = fork();
	if (pb == 0)
		busyloop(&c[1]);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	nanosleep(&ts, NULL);
	ms1 = elapsed_ms(&t0);
	a0 = c[0];
	b0 = c[1];
	nanosleep(&ts, NULL);
	ms2 = elapsed_ms(&t0);
	a1 = c[0];
	b1 = c[1];
	kill(pa, SIGKILL);
	kill(pb, SIGKILL);
	waitpid(pa, &st, 0);
	waitpid(pb, &st, 0);
	CHECK("preempt-two-busy", a0 > 0 && b0 > 0 && a1 > a0 && b1 > b0 &&
	      ms1 < 2000 && ms2 < 4000,
	      "counters %lu %lu then %lu %lu; woke after %ld and %ld ms", a0, b0, a1, b1,
	      ms1, ms2);
	munmap((void *)c, PAGE);
}

/*
 * CPU time of a loop without system calls is user time: ITIMER_VIRTUAL
 * (which counts user time only) expires during it, and getrusage() reports
 * it as user time.
 */
static volatile sig_atomic_t vtalrm_fired;

static void vtalrm_handler(int sig)
{
	(void)sig;
	vtalrm_fired = 1;
}

static void test_user_time(void)
{
	struct itimerval it = { { 0, 0 }, { 0, 100 * 1000 } };
	struct sigaction sa;
	struct rusage ru;
	struct timespec t0;
	volatile unsigned long spins = 0;
	long ms, utime_ms;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = vtalrm_handler;
	sigaction(SIGVTALRM, &sa, NULL);
	vtalrm_fired = 0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	setitimer(ITIMER_VIRTUAL, &it, NULL);
	/* 100 ms of user time; give up after 5 s */
	while (!vtalrm_fired && ((++spins & 0xfffff) || elapsed_ms(&t0) < 5000))
		;
	ms = elapsed_ms(&t0);
	memset(&it, 0, sizeof(it));
	setitimer(ITIMER_VIRTUAL, &it, NULL);
	signal(SIGVTALRM, SIG_DFL);
	getrusage(RUSAGE_SELF, &ru);
	utime_ms = ru.ru_utime.tv_sec * 1000 + ru.ru_utime.tv_usec / 1000;
	CHECK("user-time", vtalrm_fired && utime_ms >= 50,
	      "ITIMER_VIRTUAL of 100 ms %s after %ld ms of spinning; utime %ld ms, stime %ld ms",
	      vtalrm_fired ? "fired" : "did not fire", ms, utime_ms,
	      (long)(ru.ru_stime.tv_sec * 1000 + ru.ru_stime.tv_usec / 1000));
}

/*
 * A long register-only loop: x0-x17, x19-x28 and d0-d31 hold patterns that
 * must survive every preemption. Returns 0 when they did.
 */
static long register_loop(unsigned long iters)
{
	register unsigned long n asm("x9") = iters;
	register long bad asm("x10") = 0;

	asm volatile(
		"mov	x0, #0x1000\n\t"	"mov	x1, #0x1001\n\t"
		"mov	x2, #0x1002\n\t"	"mov	x3, #0x1003\n\t"
		"mov	x4, #0x1004\n\t"	"mov	x5, #0x1005\n\t"
		"mov	x6, #0x1006\n\t"	"mov	x7, #0x1007\n\t"
		"mov	x8, #0x1008\n\t"	"mov	x11, #0x1011\n\t"
		"mov	x12, #0x1012\n\t"	"mov	x13, #0x1013\n\t"
		"mov	x14, #0x1014\n\t"	"mov	x15, #0x1015\n\t"
		"mov	x16, #0x1016\n\t"	"mov	x17, #0x1017\n\t"
		"mov	x19, #0x1019\n\t"	"mov	x20, #0x1020\n\t"
		"mov	x21, #0x1021\n\t"	"mov	x22, #0x1022\n\t"
		"mov	x23, #0x1023\n\t"	"mov	x24, #0x1024\n\t"
		"mov	x25, #0x1025\n\t"	"mov	x26, #0x1026\n\t"
		"mov	x27, #0x1027\n\t"	"mov	x28, #0x1028\n\t"
		"fmov	d0, x0\n\t"	"fmov	d1, x1\n\t"	"fmov	d2, x2\n\t"
		"fmov	d3, x3\n\t"	"fmov	d4, x4\n\t"	"fmov	d5, x5\n\t"
		"fmov	d6, x6\n\t"	"fmov	d7, x7\n\t"	"fmov	d8, x8\n\t"
		"fmov	d9, x11\n\t"	"fmov	d10, x12\n\t"	"fmov	d11, x13\n\t"
		"fmov	d12, x14\n\t"	"fmov	d13, x15\n\t"	"fmov	d14, x16\n\t"
		"fmov	d15, x17\n\t"	"fmov	d16, x19\n\t"	"fmov	d17, x20\n\t"
		"fmov	d18, x21\n\t"	"fmov	d19, x22\n\t"	"fmov	d20, x23\n\t"
		"fmov	d21, x24\n\t"	"fmov	d22, x25\n\t"	"fmov	d23, x26\n\t"
		"fmov	d24, x27\n\t"	"fmov	d25, x28\n\t"	"fmov	d26, x0\n\t"
		"fmov	d27, x1\n\t"	"fmov	d28, x2\n\t"	"fmov	d29, x3\n\t"
		"fmov	d30, x4\n\t"	"fmov	d31, x5\n\t"
		/* the loop: rotate x0..x3 and d0, d1 through additions that cancel */
		"1:\n\t"
		"add	x0, x0, x1\n\t"	"sub	x0, x0, x1\n\t"
		"eor	x2, x2, x3\n\t"	"eor	x2, x2, x3\n\t"
		"fadd	d0, d0, d1\n\t"	"fsub	d0, d0, d1\n\t"
		"subs	x9, x9, #1\n\t"
		"b.ne	1b\n\t"
		/* check every register */
		"mov	x10, #0\n\t"
		".macro	chkx r, v\n\t"
		"mov	x9, #\\v\n\t" "cmp	\\r, x9\n\t" "cinc	x10, x10, ne\n\t"
		".endm\n\t"
		".macro	chkd d, v\n\t"
		"fmov	x11, \\d\n\t" "mov	x9, #\\v\n\t" "cmp	x11, x9\n\t"
		"cinc	x10, x10, ne\n\t"
		".endm\n\t"
		"chkx x0, 0x1000\n\t" "chkx x1, 0x1001\n\t" "chkx x2, 0x1002\n\t"
		"chkx x3, 0x1003\n\t" "chkx x4, 0x1004\n\t" "chkx x5, 0x1005\n\t"
		"chkx x6, 0x1006\n\t" "chkx x7, 0x1007\n\t" "chkx x8, 0x1008\n\t"
		"chkx x11, 0x1011\n\t" "chkx x12, 0x1012\n\t" "chkx x13, 0x1013\n\t"
		"chkx x14, 0x1014\n\t" "chkx x15, 0x1015\n\t" "chkx x16, 0x1016\n\t"
		"chkx x17, 0x1017\n\t" "chkx x19, 0x1019\n\t" "chkx x20, 0x1020\n\t"
		"chkx x21, 0x1021\n\t" "chkx x22, 0x1022\n\t" "chkx x23, 0x1023\n\t"
		"chkx x24, 0x1024\n\t" "chkx x25, 0x1025\n\t" "chkx x26, 0x1026\n\t"
		"chkx x27, 0x1027\n\t" "chkx x28, 0x1028\n\t"
		"chkd d1, 0x1001\n\t" "chkd d2, 0x1002\n\t" "chkd d3, 0x1003\n\t"
		"chkd d4, 0x1004\n\t" "chkd d5, 0x1005\n\t" "chkd d6, 0x1006\n\t"
		"chkd d7, 0x1007\n\t" "chkd d8, 0x1008\n\t" "chkd d9, 0x1011\n\t"
		"chkd d10, 0x1012\n\t" "chkd d11, 0x1013\n\t" "chkd d12, 0x1014\n\t"
		"chkd d13, 0x1015\n\t" "chkd d14, 0x1016\n\t" "chkd d15, 0x1017\n\t"
		"chkd d16, 0x1019\n\t" "chkd d17, 0x1020\n\t" "chkd d18, 0x1021\n\t"
		"chkd d19, 0x1022\n\t" "chkd d20, 0x1023\n\t" "chkd d21, 0x1024\n\t"
		"chkd d22, 0x1025\n\t" "chkd d23, 0x1026\n\t" "chkd d24, 0x1027\n\t"
		"chkd d25, 0x1028\n\t" "chkd d26, 0x1000\n\t" "chkd d27, 0x1001\n\t"
		"chkd d28, 0x1002\n\t" "chkd d29, 0x1003\n\t" "chkd d30, 0x1004\n\t"
		"chkd d31, 0x1005\n\t"
		".purgem chkx\n\t"
		".purgem chkd\n\t"
		: "+r" (n), "+r" (bad)
		:
		: "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x11",
		  "x12", "x13", "x14", "x15", "x16", "x17", "x19", "x20", "x21",
		  "x22", "x23", "x24", "x25", "x26", "x27", "x28",
		  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9",
		  "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18",
		  "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27",
		  "v28", "v29", "v30", "v31", "cc", "memory");
	return bad;
}

/* Iterations of register_loop that take at least ms milliseconds */
static unsigned long calibrate(long ms)
{
	unsigned long n = 1 << 16;
	struct timespec t0;

	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &t0);
		register_loop(n);
		if (elapsed_ms(&t0) * 4 >= ms || n >= (1ul << 40))
			return n * 4;
		n *= 4;
	}
}

static void test_preempt_registers(void)
{
	unsigned long n = calibrate(400);
	pid_t pid[2];
	int st[2] = { -1, -1 };
	long parent;

	for (int i = 0; i < 2; i++) {
		pid[i] = fork();
		if (pid[i] == 0)
			_exit(register_loop(n) == 0 ? 0 : 1);
	}
	parent = register_loop(n / 4);
	for (int i = 0; i < 2; i++)
		waitpid(pid[i], &st[i], 0);
	CHECK("preempt-registers", parent == 0 && WIFEXITED(st[0]) && WEXITSTATUS(st[0]) == 0 &&
	      WIFEXITED(st[1]) && WEXITSTATUS(st[1]) == 0,
	      "parent %ld children %#x %#x (%lu iterations)", parent, st[0], st[1], n);
}

/* Threads with their own TLS and FP rounding mode, spinning together */
static volatile int tls_stop;

static void *tls_spinner(void *arg)
{
	uint64_t want = 0x7e57000000000000ull | (uintptr_t)arg, tp, fpcr, want_fpcr;
	uint64_t libc_tp, libc_fpcr;
	long spins = 0, bad = 0;

	asm volatile("mrs %0, tpidr_el0\n\tmrs %1, fpcr" : "=r" (libc_tp), "=r" (libc_fpcr));
	/* RMode: 1 (+inf) or 2 (-inf), by thread */
	want_fpcr = ((uintptr_t)arg & 1) ? (1u << 22) : (2u << 22);
	asm volatile("msr tpidr_el0, %0\n\tmsr fpcr, %1" :: "r" (want), "r" (want_fpcr));
	while (!tls_stop) {
		volatile double third = 1.0 / 3.0;

		(void)third;
		asm volatile("mrs %0, tpidr_el0\n\tmrs %1, fpcr" : "=r" (tp), "=r" (fpcr));
		if (tp != want || (fpcr & (3u << 22)) != want_fpcr)
			bad++;
		spins++;
	}
	/* libc's TLS and FP control again before returning through pthread */
	asm volatile("msr tpidr_el0, %0\n\tmsr fpcr, %1" :: "r" (libc_tp), "r" (libc_fpcr));
	return (void *)(bad ? -1L : spins);
}

static void test_tls_fp_preempt(void)
{
	pthread_t t[3];
	void *res[3];
	struct timespec ts = { 0, 400 * 1000 * 1000 };
	int ok = 1;

	/* The spinners run in a child process: a lost TLS cannot hurt us */
	pid_t pid = fork();
	int st = -1;

	if (pid == 0) {
		for (long i = 0; i < 3; i++)
			if (pthread_create(&t[i], NULL, tls_spinner, (void *)(i + 1)))
				_exit(10);
		nanosleep(&ts, NULL);
		tls_stop = 1;
		for (int i = 0; i < 3; i++) {
			pthread_join(t[i], &res[i]);
			if ((long)res[i] <= 0)
				ok = 0;
		}
		_exit(ok ? 0 : 1);
	}
	waitpid(pid, &st, 0);
	CHECK("preempt-tls-fpcr", WIFEXITED(st) && WEXITSTATUS(st) == 0, "child status %#x", st);
}

/*
 * --- a debugger's PTRACE_POKETEXT into code the tracee already ran: the
 * tracee runs the new instruction (the kernel makes the write visible to
 * execution, as natively). The first write copies the page; the second
 * writes the tracee's own copy in place.
 */
static void test_poketext(void)
{
	uint32_t *p = mmap(NULL, PAGE, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int st = -1, ok;
	long word;
	pid_t pid;

	mprotect(p, PAGE, PROT_READ | PROT_WRITE);
	emit_value(p, p, 5);
	mprotect(p, PAGE, PROT_READ | PROT_EXEC);
	pid = fork();
	if (pid == 0) {
		long a, b, c;

		ptrace(PTRACE_TRACEME, 0, 0, 0);
		a = call(p);
		raise(SIGSTOP);
		b = call(p);
		raise(SIGSTOP);
		c = call(p);
		_exit(a == 5 && b == 6 && c == 7 ? 0 : 1);
	}
	ok = 1;
	for (uint32_t v = 6; v <= 7 && ok; v++) {
		ok = waitpid(pid, &st, 0) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP;
		errno = 0;
		word = ptrace(PTRACE_PEEKTEXT, pid, p, 0);
		ok = ok && errno == 0;
		word = (word & ~0xffffffffL) | movz_w0(v);
		ok = ok && ptrace(PTRACE_POKETEXT, pid, p, (void *)word) == 0 &&
		     ptrace(PTRACE_CONT, pid, 0, 0) == 0;
	}
	ok = ok && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
	if (!ok) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
	CHECK("ptrace-poketext-code", ok, "status %#x", st);
	munmap(p, PAGE);
}

/* --- PTRACE_SINGLESTEP over three instructions */

static void test_singlestep(void)
{
	struct { uint64_t regs[31], sp, pc, pstate; } r;
	struct iovec iov = { &r, sizeof(r) };
	uint64_t pcs[4] = { 0 }, x0s[4] = { 0 };
	int st = 0, ok = 1;
	pid_t pid = fork();

	if (pid == 0) {
		ptrace(PTRACE_TRACEME, 0, 0, 0);
		raise(SIGSTOP);
		asm volatile("brk	#0x20\n\t"
			     "mov	x0, #1\n\t"
			     "add	x0, x0, #2\n\t"
			     "add	x0, x0, #3\n\t"
			     "brk	#0x21" ::: "x0", "memory");
		_exit(0);
	}
	ok = waitpid(pid, &st, 0) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP;
	ok = ok && ptrace(PTRACE_CONT, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
	     WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP;
	ok = ok && ptrace(PTRACE_GETREGSET, pid, 1, &iov) == 0;
	/* past the first BRK */
	r.pc += 4;
	ok = ok && ptrace(PTRACE_SETREGSET, pid, 1, &iov) == 0;
	pcs[0] = r.pc;
	for (int i = 1; i <= 3 && ok; i++) {
		ok = ptrace(PTRACE_SINGLESTEP, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
		     WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP &&
		     ptrace(PTRACE_GETREGSET, pid, 1, &iov) == 0;
		pcs[i] = r.pc;
		x0s[i] = r.regs[0];
	}
	ok = ok && pcs[1] == pcs[0] + 4 && pcs[2] == pcs[0] + 8 && pcs[3] == pcs[0] + 12 &&
	     x0s[1] == 1 && x0s[2] == 3 && x0s[3] == 6;
	r.pc += 4;	/* past the second BRK */
	ok = ok && ptrace(PTRACE_SETREGSET, pid, 1, &iov) == 0 &&
	     ptrace(PTRACE_CONT, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
	     WIFEXITED(st) && WEXITSTATUS(st) == 0;
	if (!ok) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
	CHECK("ptrace-singlestep", ok,
	      "pc %#llx +%lld +%lld +%lld x0 %llu %llu %llu status %#x",
	      (unsigned long long)pcs[0], (long long)(pcs[1] - pcs[0]),
	      (long long)(pcs[2] - pcs[0]), (long long)(pcs[3] - pcs[0]),
	      (unsigned long long)x0s[1], (unsigned long long)x0s[2],
	      (unsigned long long)x0s[3], st);
}

/*
 * --- PTRACE_SINGLESTEP over a system call: the stop after the SVC is
 * the pseudo-step of syscall exit (SIGTRAP, SI_USER) at the next pc, the
 * stop after another instruction a hardware step (TRAP_TRACE, si_addr the
 * next pc), as natively. (Stepping on from the pseudo-step, native arm64
 * stops once more at the same pc; the tracee is continued instead.)
 */
static void test_singlestep_svc(void)
{
	struct { uint64_t regs[31], sp, pc, pstate; } r;
	struct iovec iov = { &r, sizeof(r) };
	uint64_t pcs[3] = { 0 }, x0 = 0, brk_pc = 0;
	int codes[3] = { -1, -1, -1 }, brk_code = -1;
	uintptr_t addrs[3] = { 0 };
	int st = 0, ok = 1;
	pid_t pid = fork();

	if (pid == 0) {
		ptrace(PTRACE_TRACEME, 0, 0, 0);
		raise(SIGSTOP);
		asm volatile("brk	#0x22\n\t"
			     "mov	x8, #172\n\t"	/* getpid */
			     "svc	#0\n\t"
			     "brk	#0x23" ::: "x0", "x8", "memory");
		_exit(0);
	}
	ok = waitpid(pid, &st, 0) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP;
	ok = ok && ptrace(PTRACE_CONT, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
	     WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP;
	ok = ok && ptrace(PTRACE_GETREGSET, pid, 1, &iov) == 0;
	r.pc += 4;	/* past the first BRK */
	ok = ok && ptrace(PTRACE_SETREGSET, pid, 1, &iov) == 0;
	pcs[0] = r.pc;
	for (int i = 1; i <= 2 && ok; i++) {
		siginfo_t si;

		memset(&si, 0, sizeof(si));
		ok = ptrace(PTRACE_SINGLESTEP, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
		     WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP &&
		     ptrace(PTRACE_GETSIGINFO, pid, 0, &si) == 0 &&
		     ptrace(PTRACE_GETREGSET, pid, 1, &iov) == 0;
		pcs[i] = r.pc;
		codes[i] = si.si_code;
		addrs[i] = (uintptr_t)si.si_addr;
		x0 = r.regs[0];
	}
	ok = ok && pcs[1] == pcs[0] + 4 && codes[1] == TRAP_TRACE && addrs[1] == pcs[1] &&
	     pcs[2] == pcs[0] + 8 && codes[2] == SI_USER && x0 == (uint64_t)pid;
	/* continued: the second BRK stops it */
	if (ok) {
		siginfo_t si;

		memset(&si, 0, sizeof(si));
		ok = ptrace(PTRACE_CONT, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
		     WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP &&
		     ptrace(PTRACE_GETSIGINFO, pid, 0, &si) == 0 &&
		     ptrace(PTRACE_GETREGSET, pid, 1, &iov) == 0;
		brk_pc = r.pc;
		brk_code = si.si_code;
		ok = ok && brk_pc == pcs[0] + 8 && brk_code == TRAP_BRKPT;
	}
	r.pc += 4;	/* past the second BRK */
	ok = ok && ptrace(PTRACE_SETREGSET, pid, 1, &iov) == 0 &&
	     ptrace(PTRACE_CONT, pid, 0, 0) == 0 && waitpid(pid, &st, 0) == pid &&
	     WIFEXITED(st) && WEXITSTATUS(st) == 0;
	if (!ok) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
	CHECK("ptrace-singlestep-svc", ok,
	      "pc +%lld +%lld, si_code %d %d, si_addr +%lld, x0 %llu (pid %d), brk at +%lld "
	      "code %d, status %#x",
	      (long long)(pcs[1] - pcs[0]), (long long)(pcs[2] - pcs[0]), codes[1], codes[2],
	      (long long)(addrs[1] - pcs[0]), (unsigned long long)x0, (int)pid,
	      (long long)(brk_pc - pcs[0]), brk_code, st);
}

/* --- ID registers as EL0 reads them (Linux emulates MRS of the ID space) */

static void test_cpu_id(int check, uint64_t midr, uint64_t isar0, uint64_t pfr0)
{
	uint64_t m, i0, p0;

	asm volatile("mrs %0, midr_el1" : "=r" (m));
	asm volatile("mrs %0, id_aa64isar0_el1" : "=r" (i0));
	asm volatile("mrs %0, id_aa64pfr0_el1" : "=r" (p0));
	if (check)
		CHECK("cpu-id-registers", m == midr && i0 == isar0 && p0 == pfr0,
		      "midr %#llx isar0 %#llx pfr0 %#llx, want %#llx %#llx %#llx",
		      (unsigned long long)m, (unsigned long long)i0, (unsigned long long)p0,
		      (unsigned long long)midr, (unsigned long long)isar0,
		      (unsigned long long)pfr0);
	else
		printf("K2TEST cpu-id-registers midr %#llx isar0 %#llx pfr0 %#llx (not checked)\n",
		       (unsigned long long)m, (unsigned long long)i0, (unsigned long long)p0);
}

int main(int argc, char **argv)
{
	const char *tmp = getenv("TMPDIR");
	uint64_t midr = 0, isar0 = 0, pfr0 = 0;
	int singlestep = 1, user_time = 1, ids = 0;

	if (argc == 2 && !strcmp(argv[1], "--busyloop")) {
		static volatile unsigned long counter;

		busyloop(&counter);
	}
	if (argc == 3 && !strcmp(argv[1], "--code-value")) {
		uint32_t *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
				   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		long v = strtol(argv[2], NULL, 0);

		emit_value(p, p, (uint32_t)v);
		return (int)(((code_fn)p)() & 0xff);
	}
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--no-singlestep")) {
			singlestep = 0;
		} else if (!strcmp(argv[i], "--no-user-time")) {
			user_time = 0;
		} else if (i + 1 < argc && !strcmp(argv[i], "--expect-midr")) {
			midr = strtoull(argv[++i], NULL, 0);
			ids |= 1;
		} else if (i + 1 < argc && !strcmp(argv[i], "--expect-isar0")) {
			isar0 = strtoull(argv[++i], NULL, 0);
			ids |= 2;
		} else if (i + 1 < argc && !strcmp(argv[i], "--expect-pfr0")) {
			pfr0 = strtoull(argv[++i], NULL, 0);
			ids |= 4;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	install_fault_handler();

	test_cpu_id(ids == 7, midr, isar0, pfr0);
	test_exec_permission();
	test_self_modifying();
	test_dual_mapping();
	test_munmap_remap();
	test_mprotect_toggle();
	test_file_code(tmp && *tmp ? tmp : "/tmp");
	test_zeroed_code(".");
	test_frame_reuse();
	test_fork_exec("/proc/self/exe");
	test_mremap_code();
	test_data_unmap();
	test_preempt_busy();
	if (user_time)
		test_user_time();
	else
		printf("K2TEST user-time skipped\n");
	test_preempt_registers();
	test_tls_fp_preempt();
	test_poketext();
	if (singlestep) {
		test_singlestep();
		test_singlestep_svc();
	} else {
		printf("K2TEST ptrace-singlestep skipped\n");
	}

	if (!failures)
		printf("K2TEST all ok\n");
	else
		printf("K2TEST %d failures\n", failures);
	return failures;
}
