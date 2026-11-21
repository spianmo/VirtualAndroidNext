// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Checks of Android-configuration features the runtime relies on, each
 * with a native oracle (the program passes on a native arm64 Linux host
 * as root):
 * - ART's userfaultfd GC: userfaultfd(UFFD_USER_MODE_ONLY) with
 *   UFFD_FEATURE_SIGBUS (a fault in a registered range raises SIGBUS with
 *   BUS_ADRERR at the address, as ART expects), UFFDIO_COPY resolving a
 *   missing page from a handler thread, and mremap(MREMAP_DONTUNMAP);
 * - memfd_create with sealing (libcutils' ashmem replacement);
 * - PSI (/proc/pressure/{cpu,memory,io}, lmkd);
 * - cgroup v2 controllers Android uses and cgroup.freeze;
 * - io_uring_setup.
 *
 *   k3misc [--cgroup2 <mounted cgroup2 root>]
 */
#include "k3common.h"

#include <linux/io_uring.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#ifndef UFFD_USER_MODE_ONLY
#define UFFD_USER_MODE_ONLY 1
#endif
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 2U
#endif

#define PG 4096

static int uffd_open(__u64 features, __u64 *got)
{
	int fd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
	struct uffdio_api api = { .api = UFFD_API, .features = features };

	if (fd < 0)
		return -1;
	if (ioctl(fd, UFFDIO_API, &api) < 0) {
		close(fd);
		return -1;
	}
	if (got)
		*got = api.features;
	return fd;
}

static int uffd_register(int fd, void *addr, size_t len)
{
	struct uffdio_register r = {
		.range = { .start = (uintptr_t)addr, .len = len },
		.mode = UFFDIO_REGISTER_MODE_MISSING,
	};

	return ioctl(fd, UFFDIO_REGISTER, &r);
}

static sigjmp_buf bus_jmp;
static volatile int bus_code;
static volatile uintptr_t bus_addr;

static void bus_handler(int sig, siginfo_t *si, void *uc)
{
	(void)sig;
	(void)uc;
	bus_code = si->si_code;
	bus_addr = (uintptr_t)si->si_addr;
	siglongjmp(bus_jmp, 1);
}

static void check_uffd_sigbus(void)
{
	__u64 feat = 0;
	int fd = uffd_open(UFFD_FEATURE_SIGBUS, &feat);
	char *p = mmap(NULL, 4 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	struct sigaction sa = { .sa_sigaction = bus_handler, .sa_flags = SA_SIGINFO }, old;
	int got = 0;

	CHECK("uffd-open-sigbus", fd >= 0 && (feat & UFFD_FEATURE_SIGBUS),
	      "userfaultfd(UFFD_USER_MODE_ONLY) with UFFD_FEATURE_SIGBUS, features %#llx",
	      (unsigned long long)feat);
	if (fd < 0)
		return;
	CHECK("uffd-register", uffd_register(fd, p, 4 * PG) == 0, "UFFDIO_REGISTER");
	sigaction(SIGBUS, &sa, &old);
	bus_code = 0;
	if (sigsetjmp(bus_jmp, 1) == 0)
		got = *(volatile char *)(p + 2 * PG + 17);
	else
		got = -1;
	sigaction(SIGBUS, &old, NULL);
	CHECK("uffd-sigbus", got == -1 && bus_code == BUS_ADRERR && bus_addr == (uintptr_t)(p + 2 * PG + 17),
	      "load %d, si_code %d, si_addr %#lx want %p", got, bus_code,
	      (unsigned long)bus_addr, p + 2 * PG + 17);

	/* UFFDIO_COPY places a page; the access then succeeds */
	static char src[PG];
	memset(src, 0x6b, sizeof(src));
	struct uffdio_copy cp = { .dst = (uintptr_t)(p + 2 * PG), .src = (uintptr_t)src, .len = PG };
	int r = ioctl(fd, UFFDIO_COPY, &cp);
	CHECK("uffd-copy", r == 0 && cp.copy == PG && p[2 * PG + 17] == 0x6b, "UFFDIO_COPY %d copy %lld",
	      r, (long long)cp.copy);
	close(fd);
	munmap(p, 4 * PG);
}

/* A missing fault resolved by a handler thread (no SIGBUS feature) */
struct handler_arg {
	int fd;
	int handled;
};

static void *uffd_handler(void *argp)
{
	struct handler_arg *a = argp;
	static char page[PG];

	for (int i = 0; i < 500; i++) {
		struct pollfd pfd = { .fd = a->fd, .events = POLLIN };
		struct uffd_msg msg;

		if (poll(&pfd, 1, 20) <= 0)
			continue;
		if (read(a->fd, &msg, sizeof(msg)) != sizeof(msg) || msg.event != UFFD_EVENT_PAGEFAULT)
			continue;
		memset(page, 0x3c, sizeof(page));
		struct uffdio_copy cp = { .dst = msg.arg.pagefault.address & ~(__u64)(PG - 1),
					  .src = (uintptr_t)page, .len = PG };
		if (ioctl(a->fd, UFFDIO_COPY, &cp) == 0)
			a->handled++;
		return NULL;
	}
	return NULL;
}

static void check_uffd_thread(void)
{
	struct handler_arg a = { .fd = uffd_open(0, NULL) };
	char *p = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	pthread_t t;

	if (a.fd < 0 || uffd_register(a.fd, p, 2 * PG) < 0) {
		CHECK("uffd-missing-thread", 0, "userfaultfd setup");
		return;
	}
	pthread_create(&t, NULL, uffd_handler, &a);
	int v = *(volatile char *)(p + PG + 5);
	pthread_join(t, NULL);
	CHECK("uffd-missing-thread", v == 0x3c && a.handled == 1, "value %#x, handled %d", v, a.handled);
	close(a.fd);
	munmap(p, 2 * PG);
}

static void check_mremap_dontunmap(void)
{
	char *p = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	memset(p, 0x42, 2 * PG);
	char *q = mremap(p, 2 * PG, 2 * PG, MREMAP_MAYMOVE | MREMAP_DONTUNMAP);
	int ok = q != MAP_FAILED && q != p && q[0] == 0x42 && q[2 * PG - 1] == 0x42;
	/* the old range stays mapped and is empty (zero-filled on access) */
	int old_zero = ok && p[0] == 0 && p[PG] == 0;
	CHECK("mremap-dontunmap", ok && old_zero, "mremap %p -> %p", p, q);
	if (q != MAP_FAILED)
		munmap(q, 2 * PG);
	munmap(p, 2 * PG);
}

static void check_memfd(void)
{
	int fd = syscall(SYS_memfd_create, "k3memfd", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	int ok = fd >= 0 && ftruncate(fd, 3 * PG) == 0;
	char *p = ok ? mmap(NULL, 3 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;

	if (p != MAP_FAILED) {
		p[PG] = 9;
		munmap(p, 3 * PG);
	}
	ok = ok && p != MAP_FAILED && fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) == 0;
	errno = 0;
	int shrink = ftruncate(fd, PG);
	int seals = fcntl(fd, F_GET_SEALS);
	char b = 0;
	CHECK("memfd-seals", ok && shrink < 0 && errno == EPERM &&
	      seals == (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) && pread(fd, &b, 1, PG) == 1 && b == 9,
	      "seals %#x shrink %d", seals, shrink);
	if (fd >= 0)
		close(fd);
}

static void check_psi(void)
{
	static const char *const files[] = { "/proc/pressure/cpu", "/proc/pressure/memory",
					     "/proc/pressure/io" };
	char buf[512];

	for (int i = 0; i < 3; i++) {
		char n[48];

		snprintf(n, sizeof(n), "psi-%s", strrchr(files[i], '/') + 1);
		CHECK(n, k3_read_file(files[i], buf, sizeof(buf)) > 0 && strstr(buf, "some avg10="),
		      "%s", files[i]);
	}
	/* lmkd's trigger: a PSI monitor written to the memory file and polled */
	int fd = open("/proc/pressure/memory", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	static const char trig[] = "some 150000 2000000";	/* 150 ms in a 2 s window */
	int w = fd >= 0 ? (int)write(fd, trig, sizeof(trig)) : -1;
	struct pollfd pfd = { .fd = fd, .events = POLLPRI };
	int pr = fd >= 0 ? poll(&pfd, 1, 0) : -1;
	CHECK("psi-trigger", w == (int)sizeof(trig) && pr >= 0, "trigger write %d, poll %d", w, pr);
	if (fd >= 0)
		close(fd);
}

static void check_cgroup2(const char *root)
{
	char path[256], buf[512], ctl[512] = "";

	snprintf(path, sizeof(path), "%s/cgroup.controllers", root);
	k3_read_file(path, ctl, sizeof(ctl));
	static const char *const want[] = { "cpuset", "cpu", "io", "memory", "pids" };
	char words[520];

	/* whole words: " cpu " is not found in " cpuset " */
	snprintf(words, sizeof(words), " %s ", ctl);
	for (char *c = words; *c; c++) {
		if (*c == '\n')
			*c = ' ';
	}
	for (int i = 0; i < 5; i++) {
		char n[48], w[24];

		snprintf(n, sizeof(n), "cgroup2-controller-%s", want[i]);
		snprintf(w, sizeof(w), " %s ", want[i]);
		CHECK(n, strstr(words, w), "controllers '%s'", ctl);
	}
	/* freeze a child through cgroup.freeze */
	snprintf(path, sizeof(path), "%s/k3freeze", root);
	mkdir(path, 0755);
	pid_t pid = fork();
	if (pid == 0) {
		for (;;)
			pause();
	}
	char procs[300], freeze[300], events[300], pidbuf[32];
	snprintf(procs, sizeof(procs), "%s/cgroup.procs", path);
	snprintf(freeze, sizeof(freeze), "%s/cgroup.freeze", path);
	snprintf(events, sizeof(events), "%s/cgroup.events", path);
	snprintf(pidbuf, sizeof(pidbuf), "%d\n", pid);
	int ok = k3_write_file(procs, pidbuf) == 0 && k3_write_file(freeze, "1\n") == 0;
	int frozen = 0;
	for (int i = 0; ok && i < 200 && !frozen; i++) {
		k3_read_file(events, buf, sizeof(buf));
		frozen = strstr(buf, "frozen 1") != NULL;
		if (!frozen)
			usleep(10000);
	}
	CHECK("cgroup2-freeze", ok && frozen, "cgroup.events '%s'", buf);
	k3_write_file(freeze, "0\n");
	kill(pid, SIGKILL);
	k3_wait(pid, 10);
	rmdir(path);
}

static void check_io_uring(void)
{
	struct io_uring_params pr;

	memset(&pr, 0, sizeof(pr));
	int fd = syscall(SYS_io_uring_setup, 4, &pr);
	CHECK("io-uring-setup", fd >= 0 && pr.sq_entries == 4, "io_uring_setup %d", fd);
	if (fd >= 0)
		close(fd);
}

int main(int argc, char **argv)
{
	const char *cg = NULL;

	k3_prog = "misc";
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(60);
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--cgroup2") && i + 1 < argc)
			cg = argv[++i];
	check_uffd_sigbus();
	check_uffd_thread();
	check_mremap_dontunmap();
	check_memfd();
	check_psi();
	check_io_uring();
	if (cg)
		check_cgroup2(cg);
	return k3_done();
}
