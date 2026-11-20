/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Shared helpers of the K3 guest tests (static aarch64 programs run by
 * k3init.sh). Each program prints "K3TEST <prog> <check> ok" or
 * "K3TEST <prog> <check> FAIL: ...", then "K3TEST <prog> all ok" when every
 * check passed; its exit status is the number of failed checks.
 */
#ifndef K3COMMON_H
#define K3COMMON_H

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *k3_prog = "k3";
static int k3_failures;

#define CHECK(name, cond, ...)						\
	do {								\
		if (cond) {						\
			printf("K3TEST %s %s ok\n", k3_prog, name);	\
		} else {						\
			printf("K3TEST %s %s FAIL: ", k3_prog, name);	\
			printf(__VA_ARGS__);				\
			printf(" (errno %d %s)\n", errno, strerror(errno)); \
			k3_failures++;					\
		}							\
		fflush(stdout);						\
	} while (0)

static inline int k3_done(void)
{
	if (!k3_failures)
		printf("K3TEST %s all ok\n", k3_prog);
	else
		printf("K3TEST %s %d FAILED\n", k3_prog, k3_failures);
	fflush(stdout);
	return k3_failures > 125 ? 125 : k3_failures;
}

/* Every wait is bounded: a child that hangs is killed by its alarm. */
static inline int k3_wait(pid_t pid, int seconds)
{
	int status = -1;
	for (int i = 0; i < seconds * 100; i++) {
		pid_t r = waitpid(pid, &status, WNOHANG);
		if (r == pid)
			return status;
		if (r < 0)
			return -1;
		usleep(10000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return -2;
}

static inline int k3_exited_ok(int status)
{
	return status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static inline ssize_t k3_read_file(const char *path, char *buf, size_t len)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n >= 0)
		buf[n] = 0;
	return n;
}

static inline int k3_write_file(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = write(fd, s, strlen(s));
	close(fd);
	return n == (ssize_t)strlen(s) ? 0 : -1;
}

#endif
