// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Module sink checks (CONFIG_VAN_MODULE_SINK): finit_module() and
 * init_module() of an ELF file return EEXIST and load nothing,
 * delete_module() returns EBUSY, the argument and permission errors of a
 * real load stay (flags, file descriptors, a file that is not a regular
 * file or is empty, an image shorter than an ELF header or unreadable),
 * /proc/modules stays empty, and the kernel log names the file.
 */
#include "k3common.h"

#include <elf.h>
#include <sys/klog.h>
#include <sys/syscall.h>

#define DUMMY "/tmp/k3dummy.ko"

/* A small relocatable AArch64 ELF file: what a .ko looks like on the outside. */
static int make_dummy(void)
{
	Elf64_Ehdr eh = {
		.e_ident = { ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB,
			     EV_CURRENT },
		.e_type = ET_REL,
		.e_machine = EM_AARCH64,
		.e_version = EV_CURRENT,
		.e_ehsize = sizeof(Elf64_Ehdr),
		.e_shentsize = sizeof(Elf64_Shdr),
	};
	char pad[4096 - sizeof(eh)];
	int fd = open(DUMMY, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

	memset(pad, 0, sizeof(pad));
	if (fd < 0)
		return -1;
	if (write(fd, &eh, sizeof(eh)) != sizeof(eh) || write(fd, pad, sizeof(pad)) != sizeof(pad)) {
		close(fd);
		return -1;
	}
	return close(fd);
}

static long finit(int fd, const char *args, int flags)
{
	return syscall(SYS_finit_module, fd, args, flags);
}

int main(void)
{
	char buf[65536];
	ssize_t n;
	int fd;
	long r;

	k3_prog = "module";
	setvbuf(stdout, NULL, _IOLBF, 0);

	n = k3_read_file("/proc/modules", buf, sizeof(buf));
	CHECK("proc-modules-empty-before", n == 0, "read %zd bytes: '%.80s'", n, n > 0 ? buf : "");
	CHECK("dummy-ko", make_dummy() == 0, "create " DUMMY);

	fd = open(DUMMY, O_RDONLY | O_CLOEXEC);
	errno = 0;
	r = finit(fd, "", 0);
	CHECK("finit-module-eexist", r < 0 && errno == EEXIST, "finit_module returned %ld", r);
	errno = 0;
	r = finit(fd, "param=1", 0);
	CHECK("finit-module-again-eexist", r < 0 && errno == EEXIST, "finit_module returned %ld", r);

	{
		int rfd = open(DUMMY, O_RDONLY | O_CLOEXEC);
		ssize_t len = rfd >= 0 ? read(rfd, buf, sizeof(buf)) : -1;

		if (rfd >= 0)
			close(rfd);
		errno = 0;
		r = syscall(SYS_init_module, buf, (unsigned long)len, "");
		CHECK("init-module-eexist", len > 0 && r < 0 && errno == EEXIST,
		      "init_module returned %ld", r);
	}
	errno = 0;
	r = syscall(SYS_delete_module, "k3dummy", O_NONBLOCK);
	CHECK("delete-module-ebusy", r < 0 && errno == EBUSY, "delete_module returned %ld", r);
	errno = 0;
	r = syscall(SYS_delete_module, "k3dummy", 0);
	CHECK("delete-module-blocking-ebusy", r < 0 && errno == EBUSY, "delete_module returned %ld", r);

	/* Argument checks are kept */
	errno = 0;
	r = finit(fd, "", 0x80);
	CHECK("finit-module-bad-flags", r < 0 && errno == EINVAL, "returned %ld", r);
	errno = 0;
	r = finit(-1, "", 0);
	CHECK("finit-module-bad-fd", r < 0 && errno == EBADF, "returned %ld", r);
	{
		int wfd = open(DUMMY, O_WRONLY | O_CLOEXEC);

		errno = 0;
		r = finit(wfd, "", 0);
		CHECK("finit-module-write-only-fd", wfd >= 0 && r < 0 && errno == EBADF,
		      "returned %ld", r);
		if (wfd >= 0)
			close(wfd);
	}
	{
		int dfd = open("/tmp", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		int cfd = open("/tmp/k3empty.ko", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		int efd, e1, e2;

		/* read-only: a file open for writing would give ETXTBSY first */
		if (cfd >= 0)
			close(cfd);
		efd = open("/tmp/k3empty.ko", O_RDONLY | O_CLOEXEC);

		errno = 0;
		r = finit(dfd, "", 0);
		e1 = errno;
		CHECK("finit-module-directory", dfd >= 0 && r < 0 && e1 == EINVAL,
		      "returned %ld (%s)", r, strerror(e1));
		errno = 0;
		r = efd >= 0 ? finit(efd, "", 0) : 0;
		e2 = errno;
		CHECK("finit-module-empty-file", efd >= 0 && r < 0 && e2 == EINVAL,
		      "returned %ld (%s)", r, strerror(e2));
		if (dfd >= 0)
			close(dfd);
		if (efd >= 0)
			close(efd);
		unlink("/tmp/k3empty.ko");
	}
	errno = 0;
	r = syscall(SYS_init_module, NULL, 0UL, "");
	CHECK("init-module-empty", r < 0 && errno == ENOEXEC, "returned %ld (%s)", r,
	      strerror(errno));
	errno = 0;
	r = syscall(SYS_init_module, buf, (unsigned long)sizeof(Elf64_Ehdr) - 1, "");
	CHECK("init-module-short", r < 0 && errno == ENOEXEC, "returned %ld (%s)", r,
	      strerror(errno));
	errno = 0;
	r = syscall(SYS_init_module, (void *)8, 4096UL, "");
	CHECK("init-module-efault", r < 0 && errno == EFAULT, "returned %ld (%s)", r,
	      strerror(errno));

	/* Without CAP_SYS_MODULE: EPERM, as without the sink */
	pid_t pid = fork();
	if (pid == 0) {
		if (setgid(1000) || setuid(1000))
			_exit(3);
		errno = 0;
		if (!(finit(fd, "", 0) < 0 && errno == EPERM))
			_exit(4);
		errno = 0;
		if (!(syscall(SYS_delete_module, "k3dummy", O_NONBLOCK) < 0 && errno == EPERM))
			_exit(5);
		_exit(0);
	}
	int st = k3_wait(pid, 20);
	CHECK("unprivileged-eperm", k3_exited_ok(st), "child status %d", st);
	close(fd);

	n = k3_read_file("/proc/modules", buf, sizeof(buf));
	CHECK("proc-modules-empty-after", n == 0, "read %zd bytes", n);

	n = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, buf, sizeof(buf) - 1);
	if (n >= 0)
		buf[n] = 0;
	CHECK("kernel-log", n > 0 && strstr(buf, "module sink: finit_module of k3dummy.ko by k3module[") &&
	      strstr(buf, "module sink: init_module of 4096 bytes by k3module"),
	      "no module sink lines in the kernel log");
	unlink(DUMMY);
	return k3_done();
}
