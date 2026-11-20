// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ashmem checks: the misc device, the ioctl ABI of the Android common
 * kernel (SET/GET_NAME, SET/GET_SIZE, SET/GET_PROT_MASK, PIN, UNPIN,
 * GET_PIN_STATUS, PURGE_ALL_CACHES, GET_FILE_ID), a shared mapping passed
 * to another process with SCM_RIGHTS, read() through the region fd, and
 * the protection mask on later mappings.
 */
#include "k3common.h"

#include <linux/ioctl.h>
#include <linux/types.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>

/* The ABI of drivers/staging/android/uapi/ashmem.h */
#define ASHMEM_NAME_LEN		256
#define ASHMEM_NOT_PURGED	0
#define ASHMEM_WAS_PURGED	1
#define ASHMEM_IS_UNPINNED	0
#define ASHMEM_IS_PINNED	1
struct ashmem_pin {
	__u32 offset;
	__u32 len;
};
#define __ASHMEMIOC		0x77
#define ASHMEM_SET_NAME		_IOW(__ASHMEMIOC, 1, char[ASHMEM_NAME_LEN])
#define ASHMEM_GET_NAME		_IOR(__ASHMEMIOC, 2, char[ASHMEM_NAME_LEN])
#define ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, size_t)
#define ASHMEM_GET_SIZE		_IO(__ASHMEMIOC, 4)
#define ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, unsigned long)
#define ASHMEM_GET_PROT_MASK	_IO(__ASHMEMIOC, 6)
#define ASHMEM_PIN		_IOW(__ASHMEMIOC, 7, struct ashmem_pin)
#define ASHMEM_UNPIN		_IOW(__ASHMEMIOC, 8, struct ashmem_pin)
#define ASHMEM_GET_PIN_STATUS	_IO(__ASHMEMIOC, 9)
#define ASHMEM_PURGE_ALL_CACHES	_IO(__ASHMEMIOC, 10)
#define ASHMEM_GET_FILE_ID	_IOR(__ASHMEMIOC, 11, unsigned long)

#define PG 4096
#define NPAGES 4
#define SIZE (NPAGES * PG)

static int send_fd(int sock, int fd)
{
	char c = 'f';
	struct iovec iov = { &c, 1 };
	union {
		struct cmsghdr h;
		char buf[CMSG_SPACE(sizeof(int))];
	} u;
	struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1,
			    .msg_control = u.buf, .msg_controllen = sizeof(u.buf) };
	struct cmsghdr *h = CMSG_FIRSTHDR(&m);

	h->cmsg_level = SOL_SOCKET;
	h->cmsg_type = SCM_RIGHTS;
	h->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(h), &fd, sizeof(int));
	return sendmsg(sock, &m, 0) == 1 ? 0 : -1;
}

static int recv_fd(int sock)
{
	char c;
	struct iovec iov = { &c, 1 };
	union {
		struct cmsghdr h;
		char buf[CMSG_SPACE(sizeof(int))];
	} u;
	struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1,
			    .msg_control = u.buf, .msg_controllen = sizeof(u.buf) };
	struct cmsghdr *h;
	int fd;

	if (recvmsg(sock, &m, 0) != 1)
		return -1;
	h = CMSG_FIRSTHDR(&m);
	if (!h || h->cmsg_type != SCM_RIGHTS)
		return -1;
	memcpy(&fd, CMSG_DATA(h), sizeof(int));
	return fd;
}

/* The child: map the received region, check page 0, write page 1. */
static int child(int sock)
{
	char name[ASHMEM_NAME_LEN] = "";
	int fd;
	unsigned char *p;

	alarm(20);
	fd = recv_fd(sock);
	if (fd < 0)
		return 2;
	if (ioctl(fd, ASHMEM_GET_SIZE) != SIZE)
		return 3;
	if (ioctl(fd, ASHMEM_GET_NAME, name) < 0 || strcmp(name, "k3-region"))
		return 4;
	p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED)
		return 5;
	for (int i = 0; i < PG; i++)
		if (p[i] != (unsigned char)(i * 7))
			return 6;
	memset(p + PG, 0xc3, PG);
	munmap(p, SIZE);
	return write(sock, "d", 1) == 1 ? 0 : 7;
}

static int pin(int fd, unsigned long cmd, __u32 off, __u32 len)
{
	struct ashmem_pin p = { off, len };

	return ioctl(fd, cmd, &p);
}

static int all(const unsigned char *p, size_t n, unsigned char v)
{
	for (size_t i = 0; i < n; i++)
		if (p[i] != v)
			return 0;
	return 1;
}

int main(void)
{
	struct stat st;
	char buf[ASHMEM_NAME_LEN], sys[64] = "";
	unsigned ma = 0, mi = 0;
	int fd, r, sv[2];
	unsigned char *p;
	pid_t pid;

	k3_prog = "ashmem";
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* the misc node ueventd copies to /dev/ashmem<boot_id> */
	r = k3_read_file("/sys/class/misc/ashmem/dev", sys, sizeof(sys));
	CHECK("misc-device", r > 0 && sscanf(sys, "%u:%u", &ma, &mi) == 2 &&
	      stat("/dev/ashmem", &st) == 0 && S_ISCHR(st.st_mode) && ma == 10 &&
	      major(st.st_rdev) == ma && minor(st.st_rdev) == mi,
	      "/dev/ashmem vs /sys/class/misc/ashmem/dev '%s'", sys);

	fd = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
	CHECK("open", fd >= 0, "open /dev/ashmem");
	if (fd < 0)
		return k3_done();

	r = ioctl(fd, ASHMEM_GET_NAME, buf);
	CHECK("get-name-default", r == 0 && !strcmp(buf, "dev/ashmem"), "'%s'", buf);
	memset(buf, 0, sizeof(buf));
	strcpy(buf, "k3-region");
	CHECK("set-name", ioctl(fd, ASHMEM_SET_NAME, buf) == 0, "SET_NAME");
	memset(buf, 0, sizeof(buf));
	r = ioctl(fd, ASHMEM_GET_NAME, buf);
	CHECK("get-name", r == 0 && !strcmp(buf, "k3-region"), "'%s'", buf);
	CHECK("get-size-unset", ioctl(fd, ASHMEM_GET_SIZE) == 0, "GET_SIZE");
	errno = 0;
	p = mmap(NULL, SIZE, PROT_READ, MAP_SHARED, fd, 0);
	CHECK("mmap-without-size", p == MAP_FAILED && errno == EINVAL, "mmap %p", p);
	CHECK("set-size", ioctl(fd, ASHMEM_SET_SIZE, (size_t)SIZE) == 0, "SET_SIZE");
	CHECK("get-size", ioctl(fd, ASHMEM_GET_SIZE) == SIZE, "GET_SIZE");
	CHECK("get-prot-mask", ioctl(fd, ASHMEM_GET_PROT_MASK) == (PROT_READ | PROT_WRITE | PROT_EXEC),
	      "GET_PROT_MASK %d", ioctl(fd, ASHMEM_GET_PROT_MASK));
	errno = 0;
	p = mmap(NULL, SIZE + PG, PROT_READ, MAP_SHARED, fd, 0);
	CHECK("mmap-too-large", p == MAP_FAILED && errno == EINVAL, "mmap %p", p);

	p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK("mmap-shared", p != MAP_FAILED, "mmap");
	if (p == MAP_FAILED)
		return k3_done();
	for (int i = 0; i < SIZE; i++)
		p[i] = (unsigned char)(i * 7);
	{
		char maps[16384];

		k3_read_file("/proc/self/maps", maps, sizeof(maps));
		CHECK("maps-name", strstr(maps, "/dev/ashmem/k3-region") != NULL,
		      "no /dev/ashmem/k3-region in /proc/self/maps");
	}
	errno = 0;
	CHECK("set-name-after-mmap", ioctl(fd, ASHMEM_SET_NAME, buf) < 0 && errno == EINVAL,
	      "SET_NAME after mmap");
	errno = 0;
	CHECK("set-size-after-mmap", ioctl(fd, ASHMEM_SET_SIZE, (size_t)PG) < 0 && errno == EINVAL,
	      "SET_SIZE after mmap");
	{
		unsigned long ino = 0;

		CHECK("get-file-id", ioctl(fd, ASHMEM_GET_FILE_ID, &ino) == 0 && ino != 0,
		      "GET_FILE_ID %lu", ino);
	}

	/* read() and lseek() through the region fd */
	{
		unsigned char rd[64];

		CHECK("lseek-read", lseek(fd, 0, SEEK_SET) == 0 && read(fd, rd, sizeof(rd)) == sizeof(rd) &&
		      !memcmp(rd, p, sizeof(rd)), "read through the fd");
	}

	/* SCM_RIGHTS to a process forked before the region existed is not
	 * possible (it was created above), so fork now and pass the fd anyway:
	 * the child closes its inherited copy first. */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
		pid = fork();
		if (pid == 0) {
			close(fd);
			close(sv[0]);
			_exit(child(sv[1]));
		}
		close(sv[1]);
		char c = 0;
		r = send_fd(sv[0], fd);
		alarm(20);
		int got = read(sv[0], &c, 1);
		alarm(0);
		int status = k3_wait(pid, 20);
		CHECK("scm-rights-shared-mapping", r == 0 && got == 1 && c == 'd' &&
		      k3_exited_ok(status) && all(p + PG, PG, 0xc3),
		      "child status %d (%d)", status,
		      status >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		close(sv[0]);
	} else {
		CHECK("scm-rights-shared-mapping", 0, "socketpair");
	}

	/* Pinning: pages 1-2 unpinned, purged, then pinned again */
	for (int i = 0; i < SIZE; i++)
		p[i] = 0x5a;
	CHECK("unpin", pin(fd, ASHMEM_UNPIN, PG, 2 * PG) == 0, "UNPIN");
	CHECK("pin-status-unpinned", pin(fd, ASHMEM_GET_PIN_STATUS, PG, PG) == ASHMEM_IS_UNPINNED,
	      "GET_PIN_STATUS of page 1");
	CHECK("pin-status-pinned", pin(fd, ASHMEM_GET_PIN_STATUS, 0, PG) == ASHMEM_IS_PINNED,
	      "GET_PIN_STATUS of page 0");
	errno = 0;
	CHECK("pin-unaligned", pin(fd, ASHMEM_PIN, 1, PG) < 0 && errno == EINVAL, "PIN offset 1");
	r = ioctl(fd, ASHMEM_PURGE_ALL_CACHES);
	CHECK("purge-all-caches", r >= 2, "PURGE_ALL_CACHES returned %d", r);
	CHECK("pin-was-purged", pin(fd, ASHMEM_PIN, PG, 2 * PG) == ASHMEM_WAS_PURGED, "PIN");
	CHECK("purged-pages-zero", all(p + PG, 2 * PG, 0) && all(p, PG, 0x5a) &&
	      all(p + 3 * PG, PG, 0x5a), "contents after purge");
	CHECK("pin-not-purged", pin(fd, ASHMEM_UNPIN, 0, 0) == 0 &&
	      pin(fd, ASHMEM_PIN, 0, 0) == ASHMEM_NOT_PURGED, "UNPIN/PIN without purge");

	/* PURGE_ALL_CACHES needs CAP_SYS_ADMIN */
	pid = fork();
	if (pid == 0) {
		if (setgid(1000) || setuid(1000))
			_exit(3);
		errno = 0;
		_exit(ioctl(fd, ASHMEM_PURGE_ALL_CACHES) < 0 && errno == EPERM ? 0 : 4);
	}
	CHECK("purge-needs-cap", k3_exited_ok(k3_wait(pid, 20)), "unprivileged PURGE_ALL_CACHES");

	/* The protection mask applies to later mappings, and can only shrink */
	CHECK("set-prot-mask", ioctl(fd, ASHMEM_SET_PROT_MASK, (unsigned long)PROT_READ) == 0,
	      "SET_PROT_MASK");
	CHECK("get-prot-mask-read", ioctl(fd, ASHMEM_GET_PROT_MASK) == PROT_READ, "GET_PROT_MASK");
	errno = 0;
	void *q = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK("prot-mask-denies-write", q == MAP_FAILED && errno == EPERM, "mmap RW %p", q);
	q = mmap(NULL, SIZE, PROT_READ, MAP_SHARED, fd, 0);
	CHECK("prot-mask-allows-read", q != MAP_FAILED && ((unsigned char *)q)[0] == 0x5a,
	      "mmap RO");
	if (q != MAP_FAILED) {
		errno = 0;
		CHECK("prot-mask-mprotect", mprotect(q, SIZE, PROT_READ | PROT_WRITE) < 0 &&
		      errno == EACCES, "mprotect RW");
		munmap(q, SIZE);
	}
	errno = 0;
	CHECK("prot-mask-cannot-grow",
	      ioctl(fd, ASHMEM_SET_PROT_MASK, (unsigned long)(PROT_READ | PROT_WRITE)) < 0 &&
	      errno == EINVAL, "SET_PROT_MASK RW");
	CHECK("old-mapping-still-writable", (p[0] = 1, p[0] == 1), "write");

	munmap(p, SIZE);
	close(fd);
	return k3_done();
}
