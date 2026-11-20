// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * arm64 tagged-address ABI checks. Native oracle: the program passes
 * unchanged on a native arm64 Linux host (CONFIG_ARM64_TAGGED_ADDR_ABI),
 * where the sysctl check needs root and the MTE check is skipped on CPUs
 * with MTE.
 *
 *   k3tagged             all checks
 *   k3tagged --exec-child   (internal) print the state after exec
 */
#include "k3common.h"

#include <linux/futex.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdint.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>

#ifndef PR_SET_TAGGED_ADDR_CTRL
#define PR_SET_TAGGED_ADDR_CTRL 55
#define PR_GET_TAGGED_ADDR_CTRL 56
#define PR_TAGGED_ADDR_ENABLE (1UL << 0)
#endif
#ifndef PR_MTE_TCF_SYNC
#define PR_MTE_TCF_SYNC (1UL << 1)
#endif
#ifndef HWCAP2_MTE
#define HWCAP2_MTE (1 << 18)
#endif

#define PG 4096
#define TAG 0x5aUL

static void *tag(const void *p)
{
	return (void *)((uintptr_t)p | (TAG << 56));
}

static long get_ctrl(void)
{
	return prctl(PR_GET_TAGGED_ADDR_CTRL, 0, 0, 0, 0);
}

static long futex(void *uaddr, int op, int val, const struct timespec *ts)
{
	return syscall(SYS_futex, uaddr, op, val, ts, NULL, 0);
}

/* --- faults on tagged pointers */

static sigjmp_buf fault_jmp;
static volatile int fault_sig, fault_code;
static volatile uintptr_t fault_addr, frame_fault_addr;

static void fault_handler(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;

	fault_sig = sig;
	fault_code = si->si_code;
	fault_addr = (uintptr_t)si->si_addr;
	frame_fault_addr = uc->uc_mcontext.fault_address;
	siglongjmp(fault_jmp, 1);
}

static int touch(volatile char *p)
{
	fault_sig = 0;
	if (sigsetjmp(fault_jmp, 1) == 0) {
		(void)*p;
		return 0;
	}
	return fault_sig;
}

/* --- futex wait/wake through the same tagged address from two threads */

static int fut;
static volatile long waiter_result = -100;

static void *waiter(void *arg)
{
	struct timespec ts = { 10, 0 };

	(void)arg;
	waiter_result = futex(tag(&fut), FUTEX_WAIT_PRIVATE, 0, &ts);
	if (waiter_result < 0)
		waiter_result = -errno;
	return NULL;
}

static void *thread_ctrl(void *arg)
{
	*(long *)arg = get_ctrl();
	return NULL;
}

int main(int argc, char **argv)
{
	char *buf, *buf2, cwd[256];
	int pipefd[2];
	long r;

	if (argc > 1 && !strcmp(argv[1], "--exec-child")) {
		printf("%ld\n", get_ctrl());
		return 0;
	}
	k3_prog = "tagged";
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(60);

	buf = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	buf2 = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (buf == MAP_FAILED || buf2 == MAP_FAILED || pipe(pipefd) < 0)
		return 99;

	CHECK("get-initially-disabled", get_ctrl() == 0, "PR_GET_TAGGED_ADDR_CTRL %ld", get_ctrl());
	errno = 0;
	r = write(pipefd[1], tag(buf), 16);
	CHECK("write-tagged-before-enable-efault", r < 0 && errno == EFAULT, "write returned %ld", r);

	if (!(getauxval(AT_HWCAP2) & HWCAP2_MTE)) {
		errno = 0;
		r = prctl(PR_SET_TAGGED_ADDR_CTRL, PR_TAGGED_ADDR_ENABLE | PR_MTE_TCF_SYNC, 0, 0, 0);
		CHECK("set-mte-bits-einval", r < 0 && errno == EINVAL, "returned %ld", r);
	}
	errno = 0;
	r = prctl(PR_SET_TAGGED_ADDR_CTRL, PR_TAGGED_ADDR_ENABLE, 1, 0, 0);
	CHECK("set-arg3-einval", r < 0 && errno == EINVAL, "returned %ld", r);
	errno = 0;
	r = prctl(PR_GET_TAGGED_ADDR_CTRL, 1, 0, 0, 0);
	CHECK("get-arg2-einval", r < 0 && errno == EINVAL, "returned %ld", r);

	r = prctl(PR_SET_TAGGED_ADDR_CTRL, PR_TAGGED_ADDR_ENABLE, 0, 0, 0);
	CHECK("set-enable", r == 0, "PR_SET_TAGGED_ADDR_CTRL returned %ld", r);
	CHECK("get-enabled", get_ctrl() == (long)PR_TAGGED_ADDR_ENABLE, "PR_GET %ld", get_ctrl());

	/* copy_from_user / copy_to_user, across a page boundary */
	for (int i = 0; i < 2 * PG; i++)
		buf[i] = (char)(i * 13 + 1);
	{
		char *src = buf + PG - 100, *dst = buf2 + PG - 50;
		ssize_t w = write(pipefd[1], tag(src), 300);
		ssize_t rd = read(pipefd[0], tag(dst), 300);

		CHECK("write-read-tagged", w == 300 && rd == 300 && !memcmp(src, dst, 300),
		      "write %zd read %zd", w, rd);
	}
	r = syscall(SYS_getcwd, tag(cwd), sizeof(cwd));
	CHECK("getcwd-tagged", r > 0 && cwd[0] == '/', "getcwd returned %ld", r);
	{
		char *path = buf + 10;
		int fd;

		strcpy(path, "/proc/self/status");
		fd = open(tag(path), O_RDONLY | O_CLOEXEC);
		CHECK("open-tagged-path", fd >= 0, "open");
		if (fd >= 0)
			close(fd);
	}

	/* futex: value read through the tagged address, wait/wake on it */
	fut = 0;
	errno = 0;
	r = futex(tag(&fut), FUTEX_WAIT_PRIVATE, 1, NULL);
	CHECK("futex-wait-tagged-eagain", r < 0 && errno == EAGAIN, "returned %ld", r);
	r = futex(tag(&fut), FUTEX_WAKE_PRIVATE, 1, NULL);
	CHECK("futex-wake-tagged-none", r == 0, "returned %ld", r);
	{
		pthread_t t;
		long woken = 0;

		fut = 0;
		pthread_create(&t, NULL, waiter, NULL);
		for (int i = 0; i < 500 && woken == 0; i++) {
			usleep(10000);
			woken = futex(tag(&fut), FUTEX_WAKE_PRIVATE, 1, NULL);
		}
		pthread_join(t, NULL);
		CHECK("futex-wait-wake-tagged", woken == 1 && waiter_result == 0,
		      "woken %ld, waiter %ld", woken, waiter_result);
	}

	/* the mm system calls untag (as arm64): mprotect, madvise, munmap */
	{
		char *p = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		unsigned char vec[2];
		struct sigaction sa = { .sa_sigaction = fault_handler, .sa_flags = SA_SIGINFO };

		sigaction(SIGSEGV, &sa, NULL);
		memset(p, 7, 2 * PG);
		CHECK("deref-tagged", *(volatile char *)tag(p) == 7, "load through a tagged pointer");
		r = mprotect(tag(p), PG, PROT_NONE);
		int sig = touch(tag(p + 5));
		CHECK("mprotect-tagged", r == 0 && sig == SIGSEGV && fault_code == SEGV_ACCERR,
		      "mprotect %ld, signal %d code %d", r, sig, fault_code);
		CHECK("si-addr-untagged-accerr", fault_addr == (uintptr_t)(p + 5) &&
		      frame_fault_addr == (uintptr_t)(p + 5), "si_addr %#lx fault_address %#lx, want %p",
		      (unsigned long)fault_addr, (unsigned long)frame_fault_addr, p + 5);
		r = madvise(tag(p + PG), PG, MADV_DONTNEED);
		CHECK("madvise-tagged", r == 0 && p[PG] == 0, "madvise %ld, byte %d", r, p[PG]);
		r = munmap(tag(p), 2 * PG);
		errno = 0;
		int mc = mincore(p, PG, vec);
		CHECK("munmap-tagged", r == 0 && mc < 0 && errno == ENOMEM, "munmap %ld, mincore %d",
		      r, mc);
		sig = touch(tag(p + 2 * PG - 8));
		CHECK("si-addr-untagged-maperr", sig == SIGSEGV && fault_code == SEGV_MAPERR &&
		      fault_addr == (uintptr_t)(p + 2 * PG - 8) &&
		      frame_fault_addr == (uintptr_t)(p + 2 * PG - 8),
		      "signal %d code %d si_addr %#lx fault_address %#lx", sig, fault_code,
		      (unsigned long)fault_addr, (unsigned long)frame_fault_addr);
		/*
		 * Bit 55 set: no tag to remove (arm64's untagged_addr()), so
		 * si_addr and fault_address are the whole address, a level 0
		 * translation fault outside the user address space.
		 */
		const uintptr_t hi = (TAG << 56) | (1UL << 55) | 0x1000;
		sig = touch((volatile char *)hi);
		CHECK("si-addr-bit55-kept", sig == SIGSEGV && fault_code == SEGV_MAPERR &&
		      fault_addr == hi && frame_fault_addr == hi,
		      "signal %d code %d si_addr %#lx fault_address %#lx, want %#lx", sig, fault_code,
		      (unsigned long)fault_addr, (unsigned long)frame_fault_addr, (unsigned long)hi);
		signal(SIGSEGV, SIG_DFL);
	}
	{
		/* mmap and brk take untagged addresses only (as arm64) */
		void *q;

		errno = 0;
		q = mmap(tag(buf2 + 64 * PG), PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
			 -1, 0);
		CHECK("mmap-fixed-tagged-enomem", q == MAP_FAILED && errno == ENOMEM, "mmap %p", q);
		q = mmap(tag(buf2 + 64 * PG), PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		CHECK("mmap-hint-tagged-ignored", q != MAP_FAILED && ((uintptr_t)q >> 56) == 0,
		      "mmap %p", q);
		if (q != MAP_FAILED)
			munmap(q, PG);
		long cur = syscall(SYS_brk, 0);
		long got = syscall(SYS_brk, (uintptr_t)tag((void *)(cur + PG)));
		CHECK("brk-tagged-refused", got == cur, "brk %#lx -> %#lx", cur, got);
	}

	/* inherited by threads and fork, cleared by exec */
	{
		pthread_t t;
		long in_thread = -1;

		pthread_create(&t, NULL, thread_ctrl, &in_thread);
		pthread_join(t, NULL);
		CHECK("thread-inherits", in_thread == (long)PR_TAGGED_ADDR_ENABLE, "thread %ld", in_thread);
	}
	{
		int out[2];
		pid_t pid = -1;
		char line[32] = "";

		if (pipe(out) == 0 && (pid = fork()) == 0) {
			dup2(out[1], 1);
			if (get_ctrl() != (long)PR_TAGGED_ADDR_ENABLE)
				_exit(3);
			if (write(pipefd[1], tag(buf), 8) != 8)
				_exit(4);
			execl("/proc/self/exe", "k3tagged", "--exec-child", (char *)NULL);
			_exit(5);
		}
		close(out[1]);
		ssize_t n = read(out[0], line, sizeof(line) - 1);
		int st = k3_wait(pid, 20);
		char drain[8];

		if (read(pipefd[0], drain, 8) != 8)
			n = -1;
		CHECK("fork-inherits-exec-clears", n > 0 && k3_exited_ok(st) && atoi(line) == 0,
		      "child status %d, after exec '%s'", st, line);
		close(out[0]);
	}

	/* abi.tagged_addr_disabled (root only) */
	if (access("/proc/sys/abi/tagged_addr_disabled", W_OK) == 0) {
		int w = k3_write_file("/proc/sys/abi/tagged_addr_disabled", "1\n");

		errno = 0;
		r = prctl(PR_SET_TAGGED_ADDR_CTRL, PR_TAGGED_ADDR_ENABLE, 0, 0, 0);
		CHECK("sysctl-disabled-einval", w == 0 && r < 0 && errno == EINVAL, "returned %ld", r);
		/* tasks that already opted in keep the ABI */
		CHECK("sysctl-keeps-enabled", get_ctrl() == (long)PR_TAGGED_ADDR_ENABLE, "PR_GET %ld",
		      get_ctrl());
		k3_write_file("/proc/sys/abi/tagged_addr_disabled", "0\n");
	} else {
		CHECK("sysctl-exists", access("/proc/sys/abi/tagged_addr_disabled", R_OK) == 0,
		      "no /proc/sys/abi/tagged_addr_disabled");
	}

	/* disabled again: EFAULT */
	r = prctl(PR_SET_TAGGED_ADDR_CTRL, 0, 0, 0, 0);
	errno = 0;
	long w = write(pipefd[1], tag(buf), 16);
	CHECK("disable-efault", r == 0 && get_ctrl() == 0 && w < 0 && errno == EFAULT,
	      "prctl %ld, write %ld", r, w);
	return k3_done();
}
