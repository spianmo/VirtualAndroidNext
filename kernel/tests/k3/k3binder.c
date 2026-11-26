// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Binder checks: binderfs (mount, binder-control, BINDER_CTL_ADD, the
 * default devices, binder_logs), the misc devices of binder.misc_devices,
 * and on each device a context manager and a client doing one transaction
 * with a reply through the binder protocol (BINDER_VERSION,
 * BINDER_SET_MAX_THREADS, mmap, BC_ENTER_LOOPER, BC_TRANSACTION, BR_REPLY,
 * BC_FREE_BUFFER), and a oneway transaction to a context manager frozen
 * with BINDER_FREEZE: its sender reads BR_TRANSACTION_PENDING_FROZEN, or
 * with --no-pending-frozen (binder.pending_frozen=0) BR_TRANSACTION_COMPLETE.
 *
 *   k3binder --binderfs <mountpoint> [--misc | --no-misc]
 *            [--pending-frozen | --no-pending-frozen]
 *
 * --misc: /dev/binder, /dev/hwbinder, /dev/vndbinder must be misc devices
 * that are binder contexts separate from the binderfs ones; --no-misc:
 * they must not exist.
 */
#include "k3common.h"

#include <linux/android/binder.h>
#include <linux/android/binderfs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>

#define MAP_SIZE (128 * 1024)
#define TX_CODE 0x4b33
#define TIMEOUT_S 20

struct conn {
	int fd;
	void *map;
};

static int binder_open(const char *path, struct conn *c, char *why, size_t len)
{
	struct binder_version v = { 0 };
	__u32 max_threads = 0;

	c->fd = open(path, O_RDWR | O_CLOEXEC);
	if (c->fd < 0)
		return snprintf(why, len, "open %s: %s", path, strerror(errno)), -1;
	if (ioctl(c->fd, BINDER_VERSION, &v) < 0)
		return snprintf(why, len, "BINDER_VERSION: %s", strerror(errno)), -1;
	if (v.protocol_version != BINDER_CURRENT_PROTOCOL_VERSION)
		return snprintf(why, len, "protocol %d, want %d", v.protocol_version,
				BINDER_CURRENT_PROTOCOL_VERSION), -1;
	if (ioctl(c->fd, BINDER_SET_MAX_THREADS, &max_threads) < 0)
		return snprintf(why, len, "BINDER_SET_MAX_THREADS: %s", strerror(errno)), -1;
	c->map = mmap(NULL, MAP_SIZE, PROT_READ, MAP_PRIVATE, c->fd, 0);
	if (c->map == MAP_FAILED)
		return snprintf(why, len, "mmap: %s", strerror(errno)), -1;
	return 0;
}

static int write_read(int fd, const void *wbuf, size_t wlen, void *rbuf, size_t rlen,
		      size_t *got)
{
	struct binder_write_read bwr = {
		.write_size = wlen, .write_buffer = (binder_uintptr_t)(uintptr_t)wbuf,
		.read_size = rlen, .read_buffer = (binder_uintptr_t)(uintptr_t)rbuf,
	};
	int r;

	do
		r = ioctl(fd, BINDER_WRITE_READ, &bwr);
	while (r < 0 && errno == EINTR);
	if (got)
		*got = bwr.read_consumed;
	return r;
}

/*
 * Walk the returned commands. Returns the first BR_TRANSACTION/BR_REPLY
 * (copied to *tr) or a failure code; BR_NOOP, BR_TRANSACTION_COMPLETE,
 * BR_SPAWN_LOOPER are skipped (*complete counts the completions).
 */
static __u32 parse(const uint8_t *buf, size_t len, struct binder_transaction_data *tr,
		   int *complete)
{
	size_t off = 0;

	while (off + 4 <= len) {
		__u32 cmd;

		memcpy(&cmd, buf + off, 4);
		off += 4;
		switch (cmd) {
		case BR_NOOP:
		case BR_SPAWN_LOOPER:
			break;
		case BR_TRANSACTION_COMPLETE:
			(*complete)++;
			break;
		case BR_TRANSACTION:
		case BR_REPLY:
			if (off + sizeof(*tr) > len)
				return 0xffffffff;
			memcpy(tr, buf + off, sizeof(*tr));
			return cmd;
		default:
			return cmd;
		}
	}
	return 0;
}

/* The context manager: answer one transaction with "<tag>:<request>". */
static int serve(const char *path, const char *tag, int ready_fd)
{
	struct conn c;
	char why[200];
	__s32 zero = 0;
	uint8_t rbuf[512];
	struct {
		__u32 cmd;
	} __attribute__((packed)) enter = { BC_ENTER_LOOPER };
	struct binder_transaction_data tr;
	int complete = 0;

	alarm(TIMEOUT_S);
	if (binder_open(path, &c, why, sizeof(why)) < 0) {
		fprintf(stderr, "serve %s: %s\n", path, why);
		return 2;
	}
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, &zero) < 0) {
		fprintf(stderr, "serve %s: BINDER_SET_CONTEXT_MGR: %s\n", path, strerror(errno));
		return 3;
	}
	if (write_read(c.fd, &enter, sizeof(enter), NULL, 0, NULL) < 0)
		return 4;
	if (write(ready_fd, "r", 1) != 1)
		return 5;

	for (;;) {
		size_t got;
		__u32 r;

		if (write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), &got) < 0) {
			fprintf(stderr, "serve: read: %s\n", strerror(errno));
			return 6;
		}
		r = parse(rbuf, got, &tr, &complete);
		if (r == BR_TRANSACTION)
			break;
		if (r) {
			fprintf(stderr, "serve: unexpected return 0x%x\n", r);
			return 7;
		}
	}

	char reply[128];
	int n = snprintf(reply, sizeof(reply), "%s:%.*s:%d:%u", tag,
			 (int)tr.data_size, (const char *)(uintptr_t)tr.data.ptr.buffer,
			 tr.sender_pid, tr.code);
	struct {
		__u32 free_cmd;
		binder_uintptr_t buffer;
		__u32 reply_cmd;
		struct binder_transaction_data tr;
	} __attribute__((packed)) out = {
		.free_cmd = BC_FREE_BUFFER,
		.buffer = tr.data.ptr.buffer,
		.reply_cmd = BC_REPLY,
	};
	out.tr.code = 0;
	out.tr.data_size = n + 1;
	out.tr.offsets_size = 0;
	out.tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)reply;
	out.tr.data.ptr.offsets = 0;
	if (write_read(c.fd, &out, sizeof(out), NULL, 0, NULL) < 0) {
		fprintf(stderr, "serve: reply: %s\n", strerror(errno));
		return 8;
	}
	/* Wait for BR_TRANSACTION_COMPLETE of the reply. */
	while (!complete) {
		size_t got;

		if (write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), &got) < 0)
			return 9;
		if (parse(rbuf, got, &tr, &complete))
			return 10;
	}
	return 0;
}

/* One transaction to handle 0; *reply_out gets the reply's data. */
static int transact(const char *path, const char *msg, char *reply_out, size_t len,
		    char *why, size_t wlen)
{
	struct conn c;
	uint8_t rbuf[512];
	struct binder_transaction_data tr;
	int complete = 0;
	struct {
		__u32 cmd;
		struct binder_transaction_data tr;
	} __attribute__((packed)) out = { .cmd = BC_TRANSACTION };

	if (binder_open(path, &c, why, wlen) < 0)
		return -1;
	out.tr.target.handle = 0;
	out.tr.code = TX_CODE;
	out.tr.flags = 0;
	out.tr.data_size = strlen(msg);
	out.tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)msg;
	if (write_read(c.fd, &out, sizeof(out), NULL, 0, NULL) < 0)
		return snprintf(why, wlen, "BC_TRANSACTION: %s", strerror(errno)), -1;
	for (;;) {
		size_t got;
		__u32 r;

		if (write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), &got) < 0)
			return snprintf(why, wlen, "read: %s", strerror(errno)), -1;
		r = parse(rbuf, got, &tr, &complete);
		if (r == BR_REPLY)
			break;
		if (r)
			return snprintf(why, wlen, "return 0x%x", r), -1;
	}
	if (!complete)
		return snprintf(why, wlen, "no BR_TRANSACTION_COMPLETE before BR_REPLY"), -1;
	snprintf(reply_out, len, "%.*s", (int)tr.data_size,
		 (const char *)(uintptr_t)tr.data.ptr.buffer);
	/* The reply buffer lies in our mapping of the device. */
	if (tr.data.ptr.buffer < (uintptr_t)c.map ||
	    tr.data.ptr.buffer >= (uintptr_t)c.map + MAP_SIZE)
		return snprintf(why, wlen, "reply buffer outside the mapping"), -1;
	struct {
		__u32 cmd;
		binder_uintptr_t buffer;
	} __attribute__((packed)) fr = { BC_FREE_BUFFER, tr.data.ptr.buffer };
	if (write_read(c.fd, &fr, sizeof(fr), NULL, 0, NULL) < 0)
		return snprintf(why, wlen, "BC_FREE_BUFFER: %s", strerror(errno)), -1;
	munmap(c.map, MAP_SIZE);
	close(c.fd);
	return 0;
}

static pid_t start_server(const char *path, const char *tag)
{
	int p[2];
	char c;
	pid_t pid;

	if (pipe(p) < 0)
		return -1;
	pid = fork();
	if (pid == 0) {
		close(p[0]);
		_exit(serve(path, tag, p[1]));
	}
	close(p[1]);
	alarm(TIMEOUT_S);
	if (read(p[0], &c, 1) != 1) {
		close(p[0]);
		k3_wait(pid, 5);
		return -1;
	}
	alarm(0);
	close(p[0]);
	return pid;
}

/* Server and client on one device: the reply names the server. */
static void check_roundtrip(const char *name, const char *path, const char *tag)
{
	char reply[256] = "", why[256] = "", want[256];
	pid_t srv = start_server(path, tag);
	int r = -1, st;

	if (srv > 0) {
		alarm(TIMEOUT_S);
		r = transact(path, "ping", reply, sizeof(reply), why, sizeof(why));
		alarm(0);
	} else {
		snprintf(why, sizeof(why), "context manager did not start");
	}
	st = srv > 0 ? k3_wait(srv, TIMEOUT_S) : -1;
	snprintf(want, sizeof(want), "%s:ping:%d:%u", tag, getpid(), TX_CODE);
	CHECK(name, r == 0 && k3_exited_ok(st) && !strcmp(reply, want),
	      "%s: reply '%s' want '%s', %s, server status %d", path, reply, want, why, st);
}

/* A context manager that never reads: it holds what reaches it. */
static pid_t start_holder(const char *path)
{
	int p[2];
	char ch;
	pid_t pid;

	if (pipe(p) < 0)
		return -1;
	pid = fork();
	if (pid == 0) {
		struct conn c;
		char why[200];
		__s32 zero = 0;

		close(p[0]);
		alarm(TIMEOUT_S);
		if (binder_open(path, &c, why, sizeof(why)) < 0 ||
		    ioctl(c.fd, BINDER_SET_CONTEXT_MGR, &zero) < 0)
			_exit(2);
		if (write(p[1], "r", 1) != 1)
			_exit(3);
		for (;;)
			pause();
	}
	close(p[1]);
	alarm(TIMEOUT_S);
	if (read(p[0], &ch, 1) != 1) {
		close(p[0]);
		k3_wait(pid, 5);
		return -1;
	}
	alarm(0);
	close(p[0]);
	return pid;
}

/*
 * A oneway transaction to a context manager after BINDER_FREEZE froze it:
 * the first return the sender reads but BR_NOOP (0 on a failure, with
 * why); the manager unfrozen and ended after.
 */
static __u32 oneway_to_frozen(const char *path, char *why, size_t wlen)
{
	struct conn c = { .fd = -1 };
	uint8_t rbuf[512]; /* binder reads no work into less than a transaction's room */
	size_t got = 0;
	__u32 first = 0;
	pid_t srv = start_holder(path);
	struct {
		__u32 cmd;
		struct binder_transaction_data tr;
	} __attribute__((packed)) out = { .cmd = BC_TRANSACTION };
	static const char msg[] = "oneway";

	if (srv <= 0)
		return snprintf(why, wlen, "context manager did not start"), 0;
	if (binder_open(path, &c, why, wlen) < 0)
		goto end;
	struct binder_freeze_info freeze = { .pid = (__u32)srv, .enable = 1, .timeout_ms = 1000 };
	if (ioctl(c.fd, BINDER_FREEZE, &freeze) < 0) {
		snprintf(why, wlen, "BINDER_FREEZE: %s", strerror(errno));
		goto end;
	}
	out.tr.target.handle = 0;
	out.tr.code = TX_CODE;
	out.tr.flags = TF_ONE_WAY;
	out.tr.data_size = sizeof(msg);
	out.tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)msg;
	alarm(TIMEOUT_S);
	if (write_read(c.fd, &out, sizeof(out), rbuf, sizeof(rbuf), &got) < 0) {
		snprintf(why, wlen, "BC_TRANSACTION: %s", strerror(errno));
		goto end;
	}
	for (int tries = 0; !first && tries < 40; tries++) {
		for (size_t off = 0; off + 4 <= got && !first; off += 4) {
			__u32 cmd;

			memcpy(&cmd, rbuf + off, 4);
			if (cmd != BR_NOOP)
				first = cmd;
		}
		if (!first) {
			usleep(50000);
			if (write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), &got) < 0) {
				snprintf(why, wlen, "read: %s", strerror(errno));
				break;
			}
		}
	}
	if (!first && !*why)
		snprintf(why, wlen, "no return within 2 s");
	alarm(0);
	freeze.enable = 0;
	ioctl(c.fd, BINDER_FREEZE, &freeze);
end:
	kill(srv, SIGKILL);
	k3_wait(srv, 5);
	if (c.fd >= 0)
		close(c.fd);
	return first;
}

static int is_chr(const char *path, struct stat *st)
{
	return stat(path, st) == 0 && S_ISCHR(st->st_mode);
}

int main(int argc, char **argv)
{
	const char *fs = NULL;
	int misc = -1, pending_frozen = 1;
	char path[256], buf[4096];
	struct stat st;

	k3_prog = "binder";
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--binderfs") && i + 1 < argc)
			fs = argv[++i];
		else if (!strcmp(argv[i], "--misc"))
			misc = 1;
		else if (!strcmp(argv[i], "--no-misc"))
			misc = 0;
		else if (!strcmp(argv[i], "--pending-frozen"))
			pending_frozen = 1;
		else if (!strcmp(argv[i], "--no-pending-frozen"))
			pending_frozen = 0;
	}
	if (!fs || misc < 0) {
		fprintf(stderr, "usage: k3binder --binderfs <dir> --misc|--no-misc "
			"[--pending-frozen|--no-pending-frozen]\n");
		return 2;
	}

	/* binderfs: control device, default devices, binder_logs (stats=global) */
	snprintf(path, sizeof(path), "%s/binder-control", fs);
	CHECK("binderfs-control", is_chr(path, &st), "%s", path);
	static const char *const defaults[] = { "binder", "hwbinder", "vndbinder" };
	for (int i = 0; i < 3; i++) {
		char n[64];

		snprintf(path, sizeof(path), "%s/%s", fs, defaults[i]);
		snprintf(n, sizeof(n), "binderfs-default-%s", defaults[i]);
		CHECK(n, is_chr(path, &st), "%s", path);
	}
	snprintf(path, sizeof(path), "%s/binder_logs/state", fs);
	CHECK("binderfs-stats-global", k3_read_file(path, buf, sizeof(buf)) > 0 &&
	      strstr(buf, "binder state:"), "%s", path);
	snprintf(path, sizeof(path), "%s/features/oneway_spam_detection", fs);
	CHECK("binderfs-features", access(path, R_OK) == 0, "%s", path);

	/* BINDER_CTL_ADD */
	struct binderfs_device dev = { .name = "k3binder" };
	int ctl;

	snprintf(path, sizeof(path), "%s/binder-control", fs);
	ctl = open(path, O_RDWR | O_CLOEXEC);
	int add = ctl >= 0 ? ioctl(ctl, BINDER_CTL_ADD, &dev) : -1;
	snprintf(path, sizeof(path), "%s/k3binder", fs);
	CHECK("binderfs-ctl-add", add == 0 && is_chr(path, &st) &&
	      major(st.st_rdev) == dev.major && minor(st.st_rdev) == dev.minor,
	      "ioctl %d, node %u:%u, reply %u:%u", add, major(st.st_rdev),
	      minor(st.st_rdev), dev.major, dev.minor);
	struct binderfs_device again = { .name = "k3binder" };
	errno = 0;
	CHECK("binderfs-ctl-add-exists", ctl >= 0 && ioctl(ctl, BINDER_CTL_ADD, &again) < 0 &&
	      errno == EEXIST, "second BINDER_CTL_ADD");
	if (ctl >= 0)
		close(ctl);

	/* Transactions on the new and on the default binderfs device */
	snprintf(path, sizeof(path), "%s/k3binder", fs);
	check_roundtrip("transaction-binderfs-new", path, "k3new");
	snprintf(path, sizeof(path), "%s/binder", fs);
	check_roundtrip("transaction-binderfs-binder", path, "fsbinder");
	snprintf(path, sizeof(path), "%s/hwbinder", fs);
	check_roundtrip("transaction-binderfs-hwbinder", path, "fshw");

	/* A oneway transaction to a frozen process (binder.pending_frozen) */
	{
		char why[200] = "";
		__u32 want = pending_frozen ? BR_TRANSACTION_PENDING_FROZEN : BR_TRANSACTION_COMPLETE;
		__u32 got;

		snprintf(path, sizeof(path), "%s/k3binder", fs);
		got = oneway_to_frozen(path, why, sizeof(why));
		CHECK(pending_frozen ? "oneway-frozen-pending" : "oneway-frozen-complete", got == want,
		      "%s: return 0x%x, want 0x%x %s", path, got, want, why);
	}

	/* A second context manager on the same device is refused. */
	{
		char fsbinder[256];
		struct conn c;
		char why[200];
		__s32 zero = 0;
		pid_t srv;

		snprintf(fsbinder, sizeof(fsbinder), "%s/vndbinder", fs);
		srv = start_server(fsbinder, "holder");
		int ok = srv > 0 && binder_open(fsbinder, &c, why, sizeof(why)) == 0;
		errno = 0;
		int r = ok ? ioctl(c.fd, BINDER_SET_CONTEXT_MGR, &zero) : 0;
		CHECK("context-manager-busy", ok && r < 0 && errno == EBUSY,
		      "second BINDER_SET_CONTEXT_MGR returned %d", r);
		if (ok)
			close(c.fd);
		if (srv > 0) {
			kill(srv, SIGKILL);
			k3_wait(srv, 5);
		}
	}

	/* Misc devices (binder.misc_devices) */
	for (int i = 0; i < 3; i++) {
		char n[64], sys[128];

		snprintf(path, sizeof(path), "/dev/%s", defaults[i]);
		snprintf(sys, sizeof(sys), "/sys/class/misc/%s/dev", defaults[i]);
		snprintf(n, sizeof(n), misc ? "misc-%s" : "no-misc-%s", defaults[i]);
		if (misc) {
			unsigned ma = 0, mi = 0;
			int have = k3_read_file(sys, buf, sizeof(buf)) > 0 &&
				   sscanf(buf, "%u:%u", &ma, &mi) == 2;

			CHECK(n, is_chr(path, &st) && have && major(st.st_rdev) == ma &&
			      minor(st.st_rdev) == mi && ma == 10,
			      "%s %u:%u, %s %u:%u", path, major(st.st_rdev),
			      minor(st.st_rdev), sys, ma, mi);
		} else {
			errno = 0;
			CHECK(n, access(path, F_OK) < 0 && errno == ENOENT &&
			      access(sys, F_OK) < 0, "%s exists", path);
		}
	}
	if (misc) {
		/*
		 * The misc /dev/binder is a context of its own: its context
		 * manager runs while the binderfs binder has another one.
		 */
		char fsbinder[256];
		pid_t holder;

		snprintf(fsbinder, sizeof(fsbinder), "%s/binder", fs);
		holder = start_server(fsbinder, "fsholder");
		CHECK("misc-separate-context-holder", holder > 0, "binderfs context manager");
		check_roundtrip("transaction-misc-binder", "/dev/binder", "miscbinder");
		check_roundtrip("transaction-misc-vndbinder", "/dev/vndbinder", "miscvnd");
		if (holder > 0) {
			kill(holder, SIGKILL);
			k3_wait(holder, 5);
		}
	}
	return k3_done();
}
