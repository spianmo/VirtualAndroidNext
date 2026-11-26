// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The board suite's device checks (kernel/tests/k4/k4.sh): the guest's
 * stock drivers against the host runtime's device models, driven by the
 * runtime's test extension (runtime/tests/extension/), which serves the
 * pipe services "echo" (returns what it gets) and "k4ctl" (one command
 * line in, one reply line out: host-side actions and observations), and
 * echo endpoints on the console ports "bluetooth" and "modem".
 *
 *   k4test pipe | sync | aspace [--unbacked sigbus] | aspace-shared |
 *          aspace-renderer engine|ptrace|seccomp | vsock | input |
 *          battery <capacity> | rtc | ports | adb-listen <port> <seconds>
 *
 * Each check prints "K4TEST <check> ok" or "K4TEST <check> FAIL: <why>"
 * and exits 0 or 1. Every wait is bounded.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/rtc.h>
#include <linux/vm_sockets.h>
#include <poll.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *check_name = "?";

static void fail(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void fail(const char *fmt, ...)
{
	va_list ap;

	printf("K4TEST %s FAIL: ", check_name);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf(" (errno %d %s)\n", errno, strerror(errno));
	fflush(stdout);
	exit(1);
}

static int ok(void)
{
	printf("K4TEST %s ok\n", check_name);
	fflush(stdout);
	return 0;
}

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void write_all(int fd, const void *buf, size_t len, const char *what)
{
	const char *p = buf;

	while (len) {
		ssize_t n = write(fd, p, len);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			fail("write %s", what);
		p += n;
		len -= (size_t)n;
	}
}

/* Reads exactly len bytes within timeout_ms */
static void read_all(int fd, void *buf, size_t len, int timeout_ms, const char *what)
{
	uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
	char *p = buf;

	while (len) {
		struct pollfd pfd = { fd, POLLIN, 0 };
		int64_t left = (int64_t)(deadline - now_ms());
		ssize_t n;

		if (left <= 0)
			fail("timeout reading %s (%zu bytes missing)", what, len);
		if (poll(&pfd, 1, (int)left) < 0 && errno != EINTR)
			fail("poll %s", what);
		if (!(pfd.revents & (POLLIN | POLLHUP | POLLERR)))
			continue;
		n = read(fd, p, len);
		if (n < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (n <= 0)
			fail("read %s (%zd)", what, n);
		p += n;
		len -= (size_t)n;
	}
}

/* ---- the goldfish pipe and its services ---- */

/* The pipe's misc device: the node its driver's device_name parameter names */
static char pipe_device[80] = "/dev/goldfish_pipe_dprctd";

static void pipe_device_from_param(void)
{
	char name[64];
	FILE *f = fopen("/sys/module/goldfish_pipe_dprctd/parameters/device_name", "r");

	if (!f)
		return;
	if (fgets(name, sizeof(name), f)) {
		name[strcspn(name, "\n")] = 0;
		if (name[0])
			snprintf(pipe_device, sizeof(pipe_device), "/dev/%s", name);
	}
	fclose(f);
}

static int pipe_open(const char *service)
{
	char name[64];
	int fd = open(pipe_device, O_RDWR);

	if (fd < 0)
		return -1;
	snprintf(name, sizeof(name), "pipe:%s", service);
	if (write(fd, name, strlen(name) + 1) != (ssize_t)strlen(name) + 1) {
		int e = errno;

		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

/* One k4ctl command on an open service connection; the reply line */
static void ctl_on(int fd, const char *cmd, char *reply, size_t size)
{
	size_t n = 0;

	write_all(fd, cmd, strlen(cmd), "k4ctl command");
	write_all(fd, "\n", 1, "k4ctl newline");
	while (n + 1 < size) {
		read_all(fd, reply + n, 1, 10000, "k4ctl reply");
		if (reply[n] == '\n')
			break;
		n++;
	}
	reply[n] = 0;
}

static void ctl(const char *cmd, char *reply, size_t size)
{
	int fd = pipe_open("k4ctl");

	if (fd < 0)
		fail("open pipe:k4ctl");
	ctl_on(fd, cmd, reply, size);
	close(fd);
}

static void ctl_expect(const char *cmd, const char *want)
{
	char reply[128];

	ctl(cmd, reply, sizeof(reply));
	if (strcmp(reply, want))
		fail("k4ctl '%s': '%s', not '%s'", cmd, reply, want);
}

static void echo_check(int fd, size_t total, const char *what)
{
	static unsigned char out[65536], in[65536];
	size_t done = 0;

	for (size_t i = 0; i < sizeof(out); i++)
		out[i] = (unsigned char)(i * 7 + 3);
	while (done < total) {
		size_t chunk = total - done < 4096 ? total - done : 4096;

		write_all(fd, out + done % 61440, chunk, what);
		read_all(fd, in, chunk, 10000, what);
		if (memcmp(in, out + done % 61440, chunk))
			fail("%s: echo differs after %zu bytes", what, done);
		done += chunk;
	}
}

static int check_pipe(void)
{
	char reply[64];
	int fd;

	fd = pipe_open("echo");
	if (fd < 0)
		fail("open pipe:echo on %s", pipe_device);
	echo_check(fd, 256 * 1024, "goldfish pipe echo");
	close(fd);
	/* a service the host does not have */
	fd = pipe_open("no-such-service");
	if (fd >= 0)
		fail("pipe:no-such-service connected");
	/* two connections at once, one of them a command connection */
	fd = pipe_open("echo");
	if (fd < 0)
		fail("reopen pipe:echo");
	ctl("sync stats", reply, sizeof(reply));
	if (strncmp(reply, "trigger ", 8))
		fail("k4ctl: '%s'", reply);
	echo_check(fd, 4096, "second goldfish pipe echo");
	close(fd);
	return ok();
}

/* ---- goldfish_sync ---- */

struct goldfish_sync_ioctl_info {
	uint64_t host_glsync_handle_in;
	uint64_t host_syncthread_handle_in;
	int32_t fence_fd_out;
};
#define GOLDFISH_SYNC_IOC_QUEUE_WORK _IOWR('@', 0, struct goldfish_sync_ioctl_info)

#define SYNC_FENCES 64

static int check_sync(void)
{
	int tls[SYNC_FENCES], fences[SYNC_FENCES];
	uint64_t deadline;
	char reply[128];
	unsigned long long triggers = 0, glsync = 0, thread = 0;

	/*
	 * A burst of host waits, one per timeline (an open of the device is a
	 * timeline, and its fences wait for the point after the timeline's
	 * value): each fence needs a timeline increment of its own, which the
	 * host sends 20 ms after the wait, so all 64 arrive at once, more
	 * than the driver's 32-entry to_do[] holds. Every fence signalled
	 * means every increment reached the guest.
	 */
	for (int i = 0; i < SYNC_FENCES; i++) {
		struct goldfish_sync_ioctl_info info = {
			.host_glsync_handle_in = 0x1000 + (uint64_t)i,
			.host_syncthread_handle_in = 0x77,
			.fence_fd_out = -1,
		};

		tls[i] = open("/dev/goldfish_sync", O_RDWR);
		if (tls[i] < 0)
			fail("open /dev/goldfish_sync (timeline %d)", i);
		if (ioctl(tls[i], GOLDFISH_SYNC_IOC_QUEUE_WORK, &info) || info.fence_fd_out < 0)
			fail("GOLDFISH_SYNC_IOC_QUEUE_WORK %d", i);
		fences[i] = info.fence_fd_out;
	}
	deadline = now_ms() + 10000;
	for (int i = 0; i < SYNC_FENCES; i++) {
		struct pollfd pfd = { fences[i], POLLIN, 0 };
		int64_t left = (int64_t)(deadline - now_ms());

		if (left <= 0 || poll(&pfd, 1, (int)left) != 1 || !(pfd.revents & POLLIN))
			fail("fence %d not signalled within 10 s", i);
		close(fences[i]);
	}
	ctl("sync stats", reply, sizeof(reply));
	if (sscanf(reply, "trigger %llu %llx %llx", &triggers, &glsync, &thread) != 3 ||
	    triggers != SYNC_FENCES || glsync != 0x1000 + SYNC_FENCES - 1 || thread != 0x77)
		fail("host saw '%s'", reply);
	for (int i = 0; i < SYNC_FENCES; i++)
		close(tls[i]);

	/* A timeline the host creates (the guest's work item replies) */
	ctl_expect("sync timeline", "ok");
	deadline = now_ms() + 10000;
	for (;;) {
		ctl("sync result", reply, sizeof(reply));
		if (!strcmp(reply, "ok"))
			break;
		if (strcmp(reply, "pending") || now_ms() > deadline)
			fail("host timeline: '%s'", reply);
		usleep(10000);
	}
	return ok();
}

/* ---- goldfish_address_space ---- */

struct as_allocate_block {
	uint64_t size;
	uint64_t offset;
	uint64_t phys_addr;
};
struct as_ping {
	uint64_t offset;
	uint64_t size;
	uint64_t metadata;
	uint32_t version;
	uint32_t wait_fd;
	uint32_t wait_flags;
	uint32_t direction;
};
struct as_claim_shared {
	uint64_t offset;
	uint64_t size;
};
#define AS_IOCTL_ALLOCATE_BLOCK _IOWR('G', 10, struct as_allocate_block)
#define AS_IOCTL_DEALLOCATE_BLOCK _IOWR('G', 11, uint64_t)
#define AS_IOCTL_PING _IOWR('G', 12, struct as_ping)
#define AS_IOCTL_CLAIM_SHARED _IOWR('G', 13, struct as_claim_shared)
#define AS_IOCTL_UNCLAIM_SHARED _IOWR('G', 14, uint64_t)
#define AS_HOST_MEMORY_ALLOCATOR 5
#define AS_SHARED_SLOTS 6
#define AS_HMA_ALLOCATE 1
#define AS_HMA_UNALLOCATE 2
#define AS_SHARED_SLOTS_SUPPORTED 3
#define AS_AREA 0x800000000ull

static sigjmp_buf bus_jmp;

static void on_sigbus(int sig)
{
	(void)sig;
	siglongjmp(bus_jmp, 1);
}

/* 1 if the access faults with SIGBUS (the handler is on_sigbus) */
static int bus_faults(volatile unsigned char *p, int write)
{
	if (sigsetjmp(bus_jmp, 1))
		return 1;
	if (write)
		*p = 0xee;
	else
		(void)*p;
	return 0;
}

static void as_ping(int fd, uint64_t offset, uint64_t size, uint64_t metadata, const char *what)
{
	struct as_ping p = { .offset = offset, .size = size, .metadata = metadata };

	if (ioctl(fd, AS_IOCTL_PING, &p))
		fail("ping %s", what);
	if (p.metadata != 0)
		fail("ping %s: host answered %llu", what, (unsigned long long)p.metadata);
}

static int check_aspace(const char *unbacked)
{
	const size_t size = 64 * 1024;
	const unsigned seed = 0x3c;
	struct as_allocate_block block = { .size = size };
	char cmd[96];
	volatile unsigned char *m;
	int fd = open("/dev/goldfish_address_space", O_RDWR);

	if (fd < 0)
		fail("open /dev/goldfish_address_space");
	/* gralloc's order: the sub-device, a block, its mapping, the host memory */
	as_ping(fd, 0, 0, AS_HOST_MEMORY_ALLOCATOR, "host memory allocator");
	if (ioctl(fd, AS_IOCTL_ALLOCATE_BLOCK, &block) || block.size < size)
		fail("ALLOCATE_BLOCK");
	if (block.phys_addr < 0x800000000ull || block.phys_addr >= 0xa00000000ull)
		fail("block at 0x%llx, outside the area", (unsigned long long)block.phys_addr);
	m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)block.offset);
	if (m == MAP_FAILED)
		fail("mmap of the block");
	as_ping(fd, block.offset, size, AS_HMA_ALLOCATE, "allocate");

	/* guest -> host */
	for (size_t i = 0; i < size; i++)
		m[i] = (unsigned char)(seed + i);
	snprintf(cmd, sizeof(cmd), "aspace %llx %zu %u", (unsigned long long)block.phys_addr, size, seed);
	ctl_expect(cmd, "ok");
	/* host -> guest */
	for (size_t i = 0; i < size; i++) {
		if (m[i] != (unsigned char)((seed ^ 0x5a) + i * 3))
			fail("host data differs at %zu: 0x%02x", i, m[i]);
	}

	/*
	 * The host takes the memory back while the mapping still exists:
	 * reads and writes of it fault, and nothing written there reaches the
	 * next block.
	 */
	as_ping(fd, block.offset, size, AS_HMA_UNALLOCATE, "unallocate");
	if (!strcmp(unbacked, "sigbus")) {
		struct sigaction sa = { .sa_handler = on_sigbus };

		sigemptyset(&sa.sa_mask);
		sigaction(SIGBUS, &sa, NULL);
		for (size_t at = 0; at < size; at += size - 1) {
			if (!bus_faults(m + at, 0))
				fail("a read of unbacked device memory at %zu did not fault", at);
			if (!bus_faults(m + at, 1))
				fail("a write of unbacked device memory at %zu did not fault", at);
		}
		signal(SIGBUS, SIG_DFL);
	}
	if (munmap((void *)m, size))
		fail("munmap");
	if (ioctl(fd, AS_IOCTL_DEALLOCATE_BLOCK, &block.offset))
		fail("DEALLOCATE_BLOCK");

	/* The next block reads as zero */
	block.size = size;
	if (ioctl(fd, AS_IOCTL_ALLOCATE_BLOCK, &block) || block.size < size)
		fail("second ALLOCATE_BLOCK");
	m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)block.offset);
	if (m == MAP_FAILED)
		fail("mmap of the second block");
	as_ping(fd, block.offset, size, AS_HMA_ALLOCATE, "allocate the second block");
	for (size_t i = 0; i < size; i++) {
		if (m[i])
			fail("a new block reads 0x%02x at %zu", m[i], i);
	}
	as_ping(fd, block.offset, size, AS_HMA_UNALLOCATE, "unallocate the second block");
	if (munmap((void *)m, size))
		fail("munmap of the second block");
	if (ioctl(fd, AS_IOCTL_DEALLOCATE_BLOCK, &block.offset))
		fail("second DEALLOCATE_BLOCK");
	close(fd);
	return ok();
}

/*
 * Shared memory without a copy: the host watches the first word of the
 * page at gpa on a thread of its own and answers its complement in the
 * second, while the guest only stores and loads (no system call, no device
 * access in between). Only a mapping of the very host memory the host
 * watches lets the guest see the answer.
 */
static void watch_word(volatile uint64_t *m, uint64_t gpa, uint64_t token)
{
	char cmd[96], reply[128];
	uint64_t deadline;
	unsigned long spins = 0;

	__atomic_store_n(&m[1], 0, __ATOMIC_RELAXED);
	snprintf(cmd, sizeof(cmd), "aspace-watch %llx %llx", (unsigned long long)gpa,
		 (unsigned long long)token);
	ctl_expect(cmd, "ok");
	__atomic_store_n(&m[0], token, __ATOMIC_RELEASE);
	deadline = now_ms() + 10000;
	while (__atomic_load_n(&m[1], __ATOMIC_ACQUIRE) != ~token) {
		if (++spins % 4096 == 0 && now_ms() > deadline)
			fail("the host's answer never appeared (word 0x%llx)",
			     (unsigned long long)m[1]);
	}
	ctl("aspace-watch result", reply, sizeof(reply));
	if (strcmp(reply, "ok"))
		fail("host watch: '%s'", reply);
}

/*
 * The shared-slots host-memory allocator (sub-device 6), as gralloc uses it
 * when the renderer offers it: a slot of a host-owned shared block,
 * claimed and mapped by its area offset. Every mode.
 */
static int check_aspace_shared(void)
{
	const unsigned seed = 0x47;
	struct as_ping p = { 0 };
	struct as_claim_shared claim;
	volatile unsigned char *m, *m2, *m3;
	uint64_t off, size, off2, size2;
	char cmd[96], reply[128];
	int fd = open("/dev/goldfish_address_space", O_RDWR);

	if (fd < 0)
		fail("open /dev/goldfish_address_space");
	as_ping(fd, 0, 0, AS_SHARED_SLOTS, "shared slots");
	as_ping(fd, 0, 0, AS_SHARED_SLOTS_SUPPORTED, "shared slots supported");
	/* hostMalloc(): the host answers the offset to claim and its size */
	p.size = 3 * 4096 + 100;
	p.metadata = AS_HMA_ALLOCATE;
	if (ioctl(fd, AS_IOCTL_PING, &p) || p.metadata)
		fail("allocate a slot (%llu)", (unsigned long long)p.metadata);
	off = p.offset;
	size = p.size;
	if (size != 4 * 4096 || off % 4096 || off >= 0x200000000ull)
		fail("slot 0x%llx+0x%llx", (unsigned long long)off, (unsigned long long)size);
	claim.offset = off;
	claim.size = size;
	if (ioctl(fd, AS_IOCTL_CLAIM_SHARED, &claim))
		fail("CLAIM_SHARED");
	m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
	if (m == MAP_FAILED)
		fail("mmap of the slot");
	for (size_t i = 0; i < size; i++) {
		if (m[i])
			fail("a new slot reads 0x%02x at %zu", m[i], i);
	}

	/* guest -> host -> guest, the host checking its model's view as well */
	for (size_t i = 0; i < size; i++)
		m[i] = (unsigned char)(seed + i);
	snprintf(cmd, sizeof(cmd), "aspace %llx %llu %u", (unsigned long long)(AS_AREA + off),
		 (unsigned long long)size, seed);
	ctl_expect(cmd, "ok");
	for (size_t i = 0; i < size; i++) {
		if (m[i] != (unsigned char)((seed ^ 0x5a) + i * 3))
			fail("host data differs at %zu: 0x%02x", i, m[i]);
	}
	/* no copy: the host's answer appears while the guest only loads */
	watch_word((volatile uint64_t *)(m + 4096), AS_AREA + off + 4096, 0x5157a7ed00d3ull);

	/* a second mapping of the slot is the same memory */
	m2 = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
	if (m2 == MAP_FAILED)
		fail("second mmap of the slot");
	m[100] = 0x99;
	m2[101] = 0x66;
	if (m2[100] != 0x99 || m[101] != 0x66)
		fail("two mappings of a slot differ");

	/* another slot of the same shared block, zero, apart from the first */
	memset(&p, 0, sizeof(p));
	p.size = 4096;
	p.metadata = AS_HMA_ALLOCATE;
	if (ioctl(fd, AS_IOCTL_PING, &p) || p.metadata)
		fail("allocate a second slot");
	off2 = p.offset;
	size2 = p.size;
	if (size2 != 4096 || (off2 < off + size && off < off2 + size2))
		fail("second slot 0x%llx+0x%llx overlaps", (unsigned long long)off2, (unsigned long long)size2);
	claim.offset = off2;
	claim.size = size2;
	if (ioctl(fd, AS_IOCTL_CLAIM_SHARED, &claim))
		fail("CLAIM_SHARED of the second slot");
	m3 = mmap(NULL, size2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off2);
	if (m3 == MAP_FAILED)
		fail("mmap of the second slot");
	for (size_t i = 0; i < size2; i++) {
		if (m3[i])
			fail("the second slot reads 0x%02x at %zu", m3[i], i);
	}
	m3[0] = 1;

	/* hostFree(): the slot goes back; freeing it again fails */
	as_ping(fd, off, 0, AS_HMA_UNALLOCATE, "free the slot");
	memset(&p, 0, sizeof(p));
	p.offset = off;
	p.metadata = AS_HMA_UNALLOCATE;
	if (ioctl(fd, AS_IOCTL_PING, &p) || !p.metadata)
		fail("a freed slot was freed again");
	if (ioctl(fd, AS_IOCTL_UNCLAIM_SHARED, &off))
		fail("UNCLAIM_SHARED");
	if (munmap((void *)m, size) || munmap((void *)m2, size) || munmap((void *)m3, size2))
		fail("munmap");
	/* the handle's last slot goes with the file */
	close(fd);
	ctl("aspace-stats", reply, sizeof(reply));
	if (strncmp(reply, "slots 0 ", 8))
		fail("after close: '%s'", reply);
	return ok();
}

/*
 * The renderer's own memory (gfxstream's map_user_memory) in a range the
 * guest reserved: the host shows it, the guest maps it. In engine mode the
 * guest reads and writes it in place; the ptrace and seccomp modes cannot
 * map host memory without a file, so there every access is SIGBUS. Once
 * the host takes it back, every access is SIGBUS in every mode.
 */
static int check_aspace_renderer(const char *mode)
{
	const size_t size = 64 * 1024;
	const unsigned seed = 0x21, seed2 = 0x83;
	const int engine = !strcmp(mode, "engine");
	struct as_allocate_block block = { .size = size };
	struct sigaction sa = { .sa_handler = on_sigbus };
	volatile unsigned char *m;
	char cmd[128];
	int fd = open("/dev/goldfish_address_space", O_RDWR);

	if (fd < 0)
		fail("open /dev/goldfish_address_space");
	if (ioctl(fd, AS_IOCTL_ALLOCATE_BLOCK, &block) || block.size < size)
		fail("ALLOCATE_BLOCK");
	m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)block.offset);
	if (m == MAP_FAILED)
		fail("mmap of the block");
	sigemptyset(&sa.sa_mask);
	sigaction(SIGBUS, &sa, NULL);
	snprintf(cmd, sizeof(cmd), "aspace-renderer map %llx %zu %u",
		 (unsigned long long)block.phys_addr, size, seed);
	ctl_expect(cmd, "ok");
	if (engine) {
		for (size_t i = 0; i < size; i++) {
			if (m[i] != (unsigned char)(seed + i))
				fail("renderer data differs at %zu: 0x%02x", i, m[i]);
		}
		for (size_t i = 0; i < size; i++)
			m[i] = (unsigned char)(seed2 + i * 5);
		/* the host checks its own buffer, not a copy of it */
		snprintf(cmd, sizeof(cmd), "aspace-renderer check %llx %zu %u",
			 (unsigned long long)block.phys_addr, size, seed2);
		ctl_expect(cmd, "ok");
		watch_word((volatile uint64_t *)(m + 8192), block.phys_addr + 8192, 0x7e7de7e7ull);
	} else if (!bus_faults(m, 0) || !bus_faults(m + size - 1, 1)) {
		fail("renderer memory without a file did not fault in %s mode", mode);
	}
	snprintf(cmd, sizeof(cmd), "aspace-renderer unmap %llx", (unsigned long long)block.phys_addr);
	ctl_expect(cmd, "ok");
	for (size_t at = 0; at < size; at += size - 1) {
		if (!bus_faults(m + at, 0) || !bus_faults(m + at, 1))
			fail("renderer memory the host took back did not fault at %zu", at);
	}
	signal(SIGBUS, SIG_DFL);
	if (munmap((void *)m, size))
		fail("munmap");
	if (ioctl(fd, AS_IOCTL_DEALLOCATE_BLOCK, &block.offset))
		fail("DEALLOCATE_BLOCK");
	close(fd);
	return ok();
}

/* ---- vsock to the host ---- */

static int vsock_connect(unsigned port)
{
	struct sockaddr_vm sa = {
		.svm_family = AF_VSOCK,
		.svm_cid = VMADDR_CID_HOST,
		.svm_port = port,
	};
	struct timeval tv = { 10, 0 };
	int fd = socket(AF_VSOCK, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa))) {
		int e = errno;

		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

static int check_vsock(void)
{
	static const char connector[] = "pipe:echo";
	char reply[64];
	int fd;

	fd = vsock_connect(5000);
	if (fd < 0)
		fail("connect to CID 2 port 5000");
	write_all(fd, connector, sizeof(connector), "connector");
	echo_check(fd, 256 * 1024, "vsock pipe echo");
	close(fd);

	/* the command service over vsock as well */
	fd = vsock_connect(5000);
	if (fd < 0)
		fail("connect to CID 2 port 5000 again");
	write_all(fd, "pipe:k4ctl", sizeof("pipe:k4ctl"), "connector");
	ctl_on(fd, "sync stats", reply, sizeof(reply));
	if (strncmp(reply, "trigger ", 8))
		fail("k4ctl over vsock: '%s'", reply);
	close(fd);

	/* every other port is refused: the image's 5001 probe must fail */
	fd = vsock_connect(5001);
	if (fd >= 0)
		fail("CID 2 port 5001 accepted a connection");
	if (errno != ECONNRESET && errno != ECONNREFUSED)
		fail("CID 2 port 5001: unexpected error");
	return ok();
}

/* ---- virtio-input ---- */

static int open_input(const char *name, char *path, size_t size)
{
	for (int i = 0; i < 32; i++) {
		char p[96], got[96] = "";
		FILE *f;

		snprintf(p, sizeof(p), "/sys/class/input/event%d/device/name", i);
		f = fopen(p, "r");
		if (!f)
			continue;
		if (fgets(got, sizeof(got), f))
			got[strcspn(got, "\n")] = 0;
		fclose(f);
		if (!strcmp(got, name)) {
			snprintf(path, size, "/dev/input/event%d", i);
			return open(path, O_RDONLY | O_NONBLOCK);
		}
	}
	errno = ENOENT;
	return -1;
}

/* Reads events until each expected one has come, in order */
struct want_event {
	unsigned short type, code;
	int value;
};

static void expect_events(int fd, const struct want_event *want, int n, const char *what)
{
	uint64_t deadline = now_ms() + 10000;
	int next = 0;

	while (next < n) {
		struct input_event ev;
		struct pollfd pfd = { fd, POLLIN, 0 };
		int64_t left = (int64_t)(deadline - now_ms());
		ssize_t r;

		if (left <= 0)
			fail("%s: event %d (type %u code %u value %d) did not come", what, next,
			     want[next].type, want[next].code, want[next].value);
		poll(&pfd, 1, (int)left);
		r = read(fd, &ev, sizeof(ev));
		if (r < 0 && errno == EAGAIN)
			continue;
		if (r != sizeof(ev))
			fail("%s: read", what);
		if (ev.type == want[next].type && ev.code == want[next].code &&
		    ev.value == want[next].value)
			next++;
	}
}

/* An input event the guest writes to a device */
static void write_event(int fd, unsigned short type, unsigned short code, int value)
{
	struct input_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.type = type;
	ev.code = code;
	ev.value = value;
	if (write(fd, &ev, sizeof(ev)) != (ssize_t)sizeof(ev))
		fail("write of event %u/%u/%d: errno %d", type, code, value, errno);
}

/*
 * The rumbles the host's model reported since the last call are want
 * ("none" for none): the status queue's notifications may reach the
 * model after the write returned (the freestanding kernel's host runs
 * them on a thread of its own), so they are gathered for up to 5 s, and
 * 200 ms more for any that should not be there
 */
static void expect_rumbles(const char *want)
{
	char reply[256], got[512] = "";
	uint64_t deadline = now_ms() + 5000, settle = 0;

	for (;;) {
		ctl("input rumbles", reply, sizeof(reply));
		if (strcmp(reply, "none")) {
			if (got[0] && strlen(got) + 1 < sizeof(got))
				strcat(got, ";");
			strncat(got, reply, sizeof(got) - strlen(got) - 1);
		}
		if (!strcmp(got[0] ? got : "none", want)) {
			if (!settle)
				settle = now_ms() + 200;
			if (now_ms() >= settle)
				return;
		} else if (settle || now_ms() >= deadline) {
			fail("the keyboard's rumbles at the host: '%s', not '%s'", got[0] ? got : "none", want);
		}
		usleep(10000);
	}
}

/*
 * The keyboard's force feedback (our kernel's virtio_input, as Android's
 * EventHub drives an input-device vibrator): FF_RUMBLE and 16 effects; a
 * rumble effect uploaded and played reaches the host's model with its
 * magnitudes and its length times the play's count, a stop as a stop, an
 * erase of a playing effect stops it, the file's close stops what it
 * played, and an effect other than rumble is refused
 */
static void check_rumble(const char *kbd_path)
{
	unsigned long ff[(FF_CNT + 8 * sizeof(long) - 1) / (8 * sizeof(long))];
	struct ff_effect e, periodic;
	char want[160];
	int fd, n = 0;

	fd = open(kbd_path, O_RDWR);
	if (fd < 0)
		fail("open %s read-write: errno %d", kbd_path, errno);
	memset(ff, 0, sizeof(ff));
	if (ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ff)), ff) < 0 ||
	    !(ff[FF_RUMBLE / (8 * sizeof(long))] & (1ul << (FF_RUMBLE % (8 * sizeof(long))))))
		fail("qwerty2 has no FF_RUMBLE");
	if (ioctl(fd, EVIOCGEFFECTS, &n) < 0 || n != 16)
		fail("qwerty2 plays %d effects, not 16", n);
	expect_rumbles("none");
	memset(&e, 0, sizeof(e));
	e.type = FF_RUMBLE;
	e.id = -1;
	e.u.rumble.strong_magnitude = 0x8000;
	e.u.rumble.weak_magnitude = 0x4000;
	e.replay.length = 250;
	if (ioctl(fd, EVIOCSFF, &e) < 0 || e.id < 0)
		fail("EVIOCSFF of a rumble: errno %d", errno);
	write_event(fd, EV_FF, e.id, 1);
	write_event(fd, EV_FF, e.id, 0);
	write_event(fd, EV_FF, e.id, 2);
	snprintf(want, sizeof(want), "play %d 250 32768 16384;stop %d;play %d 500 32768 16384", e.id, e.id, e.id);
	expect_rumbles(want);
	/* the effect updated in place (EventHub's next element), then erased while it plays */
	e.u.rumble.strong_magnitude = 0;
	e.u.rumble.weak_magnitude = 0xffff;
	e.replay.length = 0;
	if (ioctl(fd, EVIOCSFF, &e) < 0)
		fail("EVIOCSFF of the effect again: errno %d", errno);
	write_event(fd, EV_FF, e.id, 1);
	if (ioctl(fd, EVIOCRMFF, e.id) < 0)
		fail("EVIOCRMFF: errno %d", errno);
	snprintf(want, sizeof(want), "play %d -1 0 65535;stop %d", e.id, e.id);
	expect_rumbles(want);
	/* only rumble effects */
	memset(&periodic, 0, sizeof(periodic));
	periodic.type = FF_PERIODIC;
	periodic.id = -1;
	periodic.u.periodic.waveform = FF_SINE;
	periodic.replay.length = 100;
	if (ioctl(fd, EVIOCSFF, &periodic) == 0 || errno != EINVAL)
		fail("EVIOCSFF of a periodic effect: not refused with EINVAL (errno %d)", errno);
	/* the file's close stops what it plays */
	e.id = -1;
	e.replay.length = 1000;
	if (ioctl(fd, EVIOCSFF, &e) < 0 || e.id < 0)
		fail("EVIOCSFF of a second rumble: errno %d", errno);
	write_event(fd, EV_FF, e.id, 1);
	close(fd);
	snprintf(want, sizeof(want), "play %d 1000 0 65535;stop %d", e.id, e.id);
	expect_rumbles(want);
}

static int check_input(void)
{
	char path[64], kpath[64], reply[64];
	int kbd, ts;
	static const struct want_event key[] = {
		{ EV_KEY, KEY_A, 1 }, { EV_SYN, SYN_REPORT, 0 },
		{ EV_KEY, KEY_A, 0 }, { EV_SYN, SYN_REPORT, 0 },
	};
	static const struct want_event touch[] = {
		{ EV_ABS, ABS_MT_POSITION_X, 1234 }, { EV_ABS, ABS_MT_POSITION_Y, 2345 },
		{ EV_KEY, BTN_TOUCH, 1 }, { EV_SYN, SYN_REPORT, 0 },
		{ EV_KEY, BTN_TOUCH, 0 }, { EV_SYN, SYN_REPORT, 0 },
	};

	kbd = open_input("qwerty2", kpath, sizeof(kpath));
	if (kbd < 0)
		fail("no input device qwerty2");
	ts = open_input("virtio_input_multi_touch_1", path, sizeof(path));
	if (ts < 0)
		fail("no input device virtio_input_multi_touch_1");
	ctl("input key 30", reply, sizeof(reply));
	if (strcmp(reply, "ok"))
		fail("k4ctl input key: '%s'", reply);
	expect_events(kbd, key, 4, "qwerty2");
	ctl("input touch 1234 2345", reply, sizeof(reply));
	if (strcmp(reply, "ok"))
		fail("k4ctl input touch: '%s'", reply);
	expect_events(ts, touch, 6, "virtio_input_multi_touch_1");
	close(kbd);
	close(ts);
	check_rumble(kpath);
	return ok();
}

/* ---- goldfish_battery ---- */

static int read_int_file(const char *path)
{
	char buf[32] = "";
	FILE *f = fopen(path, "r");

	if (!f)
		return -1;
	if (!fgets(buf, sizeof(buf), f))
		buf[0] = 0;
	fclose(f);
	return atoi(buf);
}

static int check_battery(int capacity)
{
	uint64_t deadline;
	char cmd[32];

	if (read_int_file("/sys/class/power_supply/battery/capacity") != capacity)
		fail("battery capacity %d, not %d",
		     read_int_file("/sys/class/power_supply/battery/capacity"), capacity);
	if (read_int_file("/sys/class/power_supply/battery/present") != 1)
		fail("battery not present");
	if (read_int_file("/sys/class/power_supply/ac/online") != 1)
		fail("ac not online");
	snprintf(cmd, sizeof(cmd), "battery %d", capacity / 2);
	ctl_expect(cmd, "ok");
	deadline = now_ms() + 5000;
	while (read_int_file("/sys/class/power_supply/battery/capacity") != capacity / 2) {
		if (now_ms() > deadline)
			fail("battery capacity did not follow the host");
		usleep(10000);
	}
	return ok();
}

/* ---- PL031 ---- */

static int check_rtc(void)
{
	struct rtc_time rt;
	struct tm tm = { 0 };
	char name[64] = "";
	time_t rtc, sys;
	FILE *f;
	int fd = open("/dev/rtc0", O_RDONLY);

	if (fd < 0)
		fail("open /dev/rtc0");
	if (ioctl(fd, RTC_RD_TIME, &rt))
		fail("RTC_RD_TIME");
	close(fd);
	tm.tm_sec = rt.tm_sec;
	tm.tm_min = rt.tm_min;
	tm.tm_hour = rt.tm_hour;
	tm.tm_mday = rt.tm_mday;
	tm.tm_mon = rt.tm_mon;
	tm.tm_year = rt.tm_year;
	rtc = timegm(&tm);
	sys = time(NULL);
	if (rtc < sys - 5 || rtc > sys + 5)
		fail("rtc0 reads %lld, the system clock %lld", (long long)rtc, (long long)sys);
	f = fopen("/sys/class/rtc/rtc0/name", "r");
	if (!f || !fgets(name, sizeof(name), f) || !strstr(name, "pl031"))
		fail("rtc0 is '%s', not the PL031", name);
	fclose(f);
	return ok();
}

/* ---- the virtio-serial ports' host ends ---- */

/* The device node of the named port (/sys/class/virtio-ports/<dev>/name) */
static void find_port(const char *name, char *dev, size_t size)
{
	char path[128], got[64];
	int vdev, id;

	for (vdev = 0; vdev < 32; vdev++) {
		for (id = 0; id < 32; id++) {
			FILE *f;

			snprintf(path, sizeof(path), "/sys/class/virtio-ports/vport%dp%d/name", vdev, id);
			f = fopen(path, "r");
			if (!f)
				continue;
			got[0] = 0;
			if (!fgets(got, sizeof(got), f))
				got[0] = 0;
			fclose(f);
			got[strcspn(got, "\n")] = 0;
			if (!strcmp(got, name)) {
				snprintf(dev, size, "vport%dp%d", vdev, id);
				return;
			}
		}
	}
	fail("no virtio-serial port is named %s", name);
}

/*
 * The test extension's echo endpoints on "bluetooth" (the first console,
 * virtio8, port 3) and "modem" (the second console, virtio9, port 1, as
 * the stock board's vport9p1) return what the guest writes; hvc2 ("uwb",
 * no endpoint) takes every byte, which the host reads and discards.
 */
static int check_ports(void)
{
	static const char *const names[] = { "bluetooth", "modem" };
	static const char *const want[] = { "vport8p3", "vport9p1" };
	static char big[64 * 1024];
	char dev[32], path[48], msg[32], back[32];
	size_t i, left;
	uint64_t deadline;
	int fd;

	for (i = 0; i < 2; i++) {
		find_port(names[i], dev, sizeof(dev));
		if (strcmp(dev, want[i]))
			fail("port %s is %s, not %s", names[i], dev, want[i]);
		snprintf(path, sizeof(path), "/dev/%s", dev);
		fd = open(path, O_RDWR);
		if (fd < 0)
			fail("open %s", path);
		snprintf(msg, sizeof(msg), "k4 %s\n", names[i]);
		write_all(fd, msg, strlen(msg), names[i]);
		read_all(fd, back, strlen(msg), 5000, names[i]);
		if (memcmp(back, msg, strlen(msg)))
			fail("port %s echoed '%.*s'", names[i], (int)strlen(msg), back);
		close(fd);
	}
	fd = open("/dev/hvc2", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (fd < 0)
		fail("open /dev/hvc2");
	memset(big, 'u', sizeof(big));
	deadline = now_ms() + 10000;
	for (left = 4 * sizeof(big); left;) {
		struct pollfd pfd = { fd, POLLOUT, 0 };
		ssize_t n;

		if (now_ms() > deadline)
			fail("hvc2 took %zu of %zu bytes in 10 s", 4 * sizeof(big) - left, 4 * sizeof(big));
		poll(&pfd, 1, 100);
		n = write(fd, big, left < sizeof(big) ? left : sizeof(big));
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		if (n <= 0)
			fail("write /dev/hvc2");
		left -= (size_t)n;
	}
	close(fd);
	return ok();
}

/* ---- the adb forward: a guest listener on a vsock port ---- */

static int check_adb_listen(unsigned port, int seconds)
{
	struct sockaddr_vm sa = {
		.svm_family = AF_VSOCK,
		.svm_cid = VMADDR_CID_ANY,
		.svm_port = port,
	};
	struct pollfd pfd;
	char line[16];
	int fd = socket(AF_VSOCK, SOCK_STREAM, 0), c;

	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) || listen(fd, 1))
		fail("listen on vsock port %u", port);
	printf("K4TEST adb-listening %u\n", port);
	fflush(stdout);
	pfd.fd = fd;
	pfd.events = POLLIN;
	if (poll(&pfd, 1, seconds * 1000) != 1)
		fail("no connection from the host within %d s", seconds);
	c = accept(fd, NULL, NULL);
	if (c < 0)
		fail("accept");
	read_all(c, line, 5, 10000, "ping");
	if (memcmp(line, "ping\n", 5))
		fail("host sent '%.5s'", line);
	write_all(c, "pong\n", 5, "pong");
	/* the host closes first */
	pfd.fd = c;
	poll(&pfd, 1, 10000);
	close(c);
	close(fd);
	return ok();
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2) {
		fprintf(stderr, "usage: k4test <check> [args]\n");
		return 2;
	}
	check_name = argv[1];
	pipe_device_from_param();
	if (!strcmp(argv[1], "pipe"))
		return check_pipe();
	if (!strcmp(argv[1], "sync"))
		return check_sync();
	if (!strcmp(argv[1], "aspace"))
		return check_aspace(argc > 3 && !strcmp(argv[2], "--unbacked") ? argv[3] : "any");
	if (!strcmp(argv[1], "aspace-shared"))
		return check_aspace_shared();
	if (!strcmp(argv[1], "aspace-renderer") && argc > 2)
		return check_aspace_renderer(argv[2]);
	if (!strcmp(argv[1], "vsock"))
		return check_vsock();
	if (!strcmp(argv[1], "input"))
		return check_input();
	if (!strcmp(argv[1], "battery") && argc > 2)
		return check_battery(atoi(argv[2]));
	if (!strcmp(argv[1], "rtc"))
		return check_rtc();
	if (!strcmp(argv[1], "ports"))
		return check_ports();
	if (!strcmp(argv[1], "adb-listen") && argc > 3)
		return check_adb_listen((unsigned)atoi(argv[2]), atoi(argv[3]));
	fprintf(stderr, "k4test: unknown check %s\n", argv[1]);
	return 2;
}
