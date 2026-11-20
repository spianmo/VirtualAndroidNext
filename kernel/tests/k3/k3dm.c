// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Device-mapper checks of the Android targets, with a small client of the
 * dm ioctls (DM_DEV_CREATE, DM_TABLE_LOAD, DM_DEV_SUSPEND, DM_TABLE_STATUS,
 * DM_DEV_REMOVE) over loop devices on tmpfs files:
 *
 * - default-key: data written through the mapping reads back, the backing
 *   file holds no plaintext, and a dm-crypt mapping with the same key and
 *   cipher (the independent oracle) reads the plaintext, for 512-byte and
 *   4096-byte crypto sectors (iv_large_sectors), and an Adiantum key round
 *   trips; the table status omits the key;
 * - bow: constructor errors (no such device, bad options) fail the table
 *   load cleanly, the state file vold uses (0 trim, 1 checkpoint, 2
 *   committed), invalid transitions, the backup log in sector 0 after a
 *   write in the checkpoint state;
 * - user: /dev/dm-user/<name> appears and a reader in this program serves
 *   the reads of the mapping.
 */
#include "k3common.h"

#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <pthread.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>

#define BACKING_MB 8
#define SECTORS (BACKING_MB * 1024 * 1024 / 512)

static int ctl = -1;

static void *xalloc(size_t len)
{
	void *p = NULL;

	if (posix_memalign(&p, 4096, len))
		abort();
	return p;
}

/* dm_ioctl.dev is the kernel's huge_encode_dev() */
static dev_t decode_dev(__u64 d)
{
	return makedev((d & 0xfff00) >> 8, (d & 0xff) | ((d >> 12) & 0xfff00));
}
static char iobuf[16384] __attribute__((aligned(8)));

static struct dm_ioctl *dm_init(const char *name)
{
	struct dm_ioctl *io = (struct dm_ioctl *)iobuf;

	memset(iobuf, 0, sizeof(iobuf));
	io->version[0] = DM_VERSION_MAJOR;
	io->version[1] = 0;
	io->version[2] = 0;
	io->data_size = sizeof(iobuf);
	io->data_start = sizeof(struct dm_ioctl);
	snprintf(io->name, sizeof(io->name), "%s", name);
	return io;
}

static int dm_create(const char *name)
{
	return ioctl(ctl, DM_DEV_CREATE, dm_init(name));
}

static int dm_load(const char *name, const char *type, unsigned long long len,
		   const char *params)
{
	struct dm_ioctl *io = dm_init(name);
	struct dm_target_spec *t = (struct dm_target_spec *)(iobuf + sizeof(*io));

	io->target_count = 1;
	t->sector_start = 0;
	t->length = len;
	snprintf(t->target_type, sizeof(t->target_type), "%s", type);
	strcpy((char *)(t + 1), params);
	t->next = 0;
	return ioctl(ctl, DM_TABLE_LOAD, io);
}

static int dm_resume(const char *name, dev_t *dev)
{
	struct dm_ioctl *io = dm_init(name);
	int r = ioctl(ctl, DM_DEV_SUSPEND, io);

	if (r == 0 && dev)
		*dev = decode_dev(io->dev);
	return r;
}

static int dm_remove(const char *name)
{
	int r = -1;

	for (int i = 0; i < 50 && r < 0; i++) {
		r = ioctl(ctl, DM_DEV_REMOVE, dm_init(name));
		if (r < 0 && errno == EBUSY)
			usleep(100000);
		else
			break;
	}
	return r;
}

static int dm_table(const char *name, char *out, size_t len)
{
	struct dm_ioctl *io = dm_init(name);
	int r;

	io->flags = DM_STATUS_TABLE_FLAG;
	r = ioctl(ctl, DM_TABLE_STATUS, io);
	if (r == 0 && io->target_count == 1) {
		struct dm_target_spec *t = (struct dm_target_spec *)(iobuf + io->data_start);

		snprintf(out, len, "%s %s", t->target_type, (char *)(t + 1));
	}
	return r;
}

/* A dm or loop node of our own, from its device number */
static int open_dev(dev_t dev, const char *path, int flags)
{
	unlink(path);
	if (mknod(path, S_IFBLK | 0600, dev) < 0)
		return -1;
	return open(path, flags | O_CLOEXEC);
}

/* A loop device over a zero-filled tmpfs file; returns its number. */
static int loop_setup(const char *file, char *dev, size_t len)
{
	int fd, lc, n, lfd;
	struct loop_config cfg = { 0 };

	fd = open(file, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0 || ftruncate(fd, BACKING_MB << 20) < 0)
		return -1;
	lc = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
	n = lc >= 0 ? ioctl(lc, LOOP_CTL_GET_FREE) : -1;
	if (lc >= 0)
		close(lc);
	if (n < 0)
		return -1;
	snprintf(dev, len, "/dev/loop%d", n);
	lfd = open(dev, O_RDWR | O_CLOEXEC);
	if (lfd < 0)
		return -1;
	cfg.fd = fd;
	cfg.info.lo_flags = LO_FLAGS_AUTOCLEAR;
	if (ioctl(lfd, LOOP_CONFIGURE, &cfg) < 0)
		return -1;
	close(fd);
	return lfd;
}

static void fill(unsigned char *buf, size_t len, unsigned seed)
{
	static const char marker[] = "K3DM-PLAINTEXT-MARKER";

	for (size_t i = 0; i < len; i++)
		buf[i] = (unsigned char)(i * 31 + seed);
	for (size_t i = 0; i + sizeof(marker) <= len; i += 512)
		memcpy(buf + i, marker, sizeof(marker) - 1);
}

static int contains(const unsigned char *hay, size_t n, const char *needle)
{
	size_t l = strlen(needle);

	for (size_t i = 0; i + l <= n; i++)
		if (!memcmp(hay + i, needle, l))
			return 1;
	return 0;
}

static ssize_t dio(int fd, void *buf, size_t len, off_t off, int write_)
{
	return write_ ? pwrite(fd, buf, len, off) : pread(fd, buf, len, off);
}

static const char key64[] =
	"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
	"f0e0d0c0b0a090807060504030201000f1e1d1c1b1a191817161514131211101";

/* default-key over a loop device, checked against dm-crypt */
static void check_default_key(const char *label, const char *opts, unsigned seed)
{
	char loopdev[32], params[512], name[64], cname[64], status[512] = "", n[96];
	unsigned char *buf, *back, *plain;
	const size_t len = 64 * 1024;
	const off_t off = 1024 * 1024;
	int lfd = loop_setup("/tmp/k3dm-dk", loopdev, sizeof(loopdev));
	dev_t dev = 0, cdev = 0;
	int ok;

	buf = xalloc(len);
	back = xalloc(len);
	plain = xalloc(len);
	snprintf(name, sizeof(name), "k3dk-%s", label);
	snprintf(cname, sizeof(cname), "k3crypt-%s", label);
	snprintf(params, sizeof(params), "aes-xts-plain64 %s 0 %s 0%s", key64, loopdev, opts);
	ok = lfd >= 0 && dm_create(name) == 0 && dm_load(name, "default-key", SECTORS, params) == 0 &&
	     dm_resume(name, &dev) == 0;
	snprintf(n, sizeof(n), "default-key-%s-create", label);
	CHECK(n, ok, "%s: table '%s'", name, params);
	if (!ok)
		return;

	int fd = open_dev(dev, "/tmp/k3dm-dk-node", O_RDWR | O_DIRECT);
	fill(plain, len, seed);
	ssize_t w = fd >= 0 ? dio(fd, plain, len, off, 1) : -1;
	ssize_t r = fd >= 0 ? (fsync(fd), dio(fd, buf, len, off, 0)) : -1;
	snprintf(n, sizeof(n), "default-key-%s-roundtrip", label);
	CHECK(n, w == (ssize_t)len && r == (ssize_t)len && !memcmp(buf, plain, len),
	      "write %zd read %zd", w, r);

	int bfd = open("/tmp/k3dm-dk", O_RDONLY | O_CLOEXEC);
	ssize_t b = bfd >= 0 ? pread(bfd, back, len, off) : -1;
	int zeros = 1;
	for (size_t i = 0; i < len; i++)
		zeros &= back[i] == 0;
	snprintf(n, sizeof(n), "default-key-%s-no-plaintext", label);
	CHECK(n, b == (ssize_t)len && !zeros && !contains(back, len, "K3DM-PLAINTEXT") &&
	      memcmp(back, plain, len), "backing file holds %s",
	      zeros ? "zeros" : "the plaintext");
	if (bfd >= 0)
		close(bfd);

	ok = dm_table(name, status, sizeof(status)) == 0;
	snprintf(n, sizeof(n), "default-key-%s-status-hides-key", label);
	CHECK(n, ok && strstr(status, "default-key aes-xts-plain64 - 0 ") && !strstr(status, "000102"),
	      "status '%s'", status);

	/* the oracle: dm-crypt with the same cipher and key decrypts it */
	snprintf(params, sizeof(params), "aes-xts-plain64 %s 0 %s 0%s", key64, loopdev, opts);
	ok = dm_create(cname) == 0 && dm_load(cname, "crypt", SECTORS, params) == 0 &&
	     dm_resume(cname, &cdev) == 0;
	int cfd = ok ? open_dev(cdev, "/tmp/k3dm-crypt-node", O_RDONLY | O_DIRECT) : -1;
	memset(buf, 0, len);
	r = cfd >= 0 ? dio(cfd, buf, len, off, 0) : -1;
	snprintf(n, sizeof(n), "default-key-%s-matches-dm-crypt", label);
	CHECK(n, r == (ssize_t)len && !memcmp(buf, plain, len), "dm-crypt read %zd, %s", r,
	      r == (ssize_t)len ? "different data" : "no data");
	if (cfd >= 0)
		close(cfd);
	if (fd >= 0)
		close(fd);
	dm_remove(cname);
	dm_remove(name);
	close(lfd);
	unlink("/tmp/k3dm-dk");
	unlink("/tmp/k3dm-dk-node");
	unlink("/tmp/k3dm-crypt-node");
	free(buf);
	free(back);
	free(plain);
}

static void check_adiantum(void)
{
	char loopdev[32], params[512];
	unsigned char *buf, *plain;
	const size_t len = 16384;
	int lfd = loop_setup("/tmp/k3dm-ad", loopdev, sizeof(loopdev));
	dev_t dev = 0;

	buf = xalloc(len);
	plain = xalloc(len);
	snprintf(params, sizeof(params), "xchacha12,aes-adiantum-plain64 %.64s 0 %s 0", key64,
		 loopdev);
	int ok = lfd >= 0 && dm_create("k3dk-adiantum") == 0 &&
		 dm_load("k3dk-adiantum", "default-key", SECTORS, params) == 0 &&
		 dm_resume("k3dk-adiantum", &dev) == 0;
	int fd = ok ? open_dev(dev, "/tmp/k3dm-ad-node", O_RDWR | O_DIRECT) : -1;
	fill(plain, len, 9);
	ssize_t w = fd >= 0 ? dio(fd, plain, len, 0, 1) : -1;
	ssize_t r = fd >= 0 ? dio(fd, buf, len, 0, 0) : -1;
	int bfd = open("/tmp/k3dm-ad", O_RDONLY | O_CLOEXEC);
	unsigned char back[16384];
	ssize_t b = bfd >= 0 ? pread(bfd, back, len, 0) : -1;
	CHECK("default-key-adiantum", ok && w == (ssize_t)len && r == (ssize_t)len &&
	      !memcmp(buf, plain, len) && b == (ssize_t)len && !contains(back, len, "K3DM-PLAINTEXT"),
	      "create %d write %zd read %zd backing %zd", ok, w, r, b);
	if (bfd >= 0)
		close(bfd);
	if (fd >= 0)
		close(fd);
	dm_remove("k3dk-adiantum");
	if (lfd >= 0)
		close(lfd);
	unlink("/tmp/k3dm-ad");
	unlink("/tmp/k3dm-ad-node");
	free(buf);
	free(plain);
}

/*
 * dm-bow constructor errors: the table load fails with the constructor's
 * error, and the device can be removed and made again with a good table
 */
static void check_bow_errors(const char *loopdev)
{
	static const struct { const char *fmt; int err; } bad[] = {
		{ "/dev/k3dm-no-such-device", ENOENT },
		{ "%s 1 block_size:3000", EINVAL },
		{ "%s 1 bogus", EINVAL },
		{ "%s 2 block_size:4096 block_size:4096", EINVAL },
	};
	char params[128], why[200] = "";
	int ok = 1;

	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]) && ok; i++) {
		int r, e;

		snprintf(params, sizeof(params), bad[i].fmt, loopdev);
		ok = dm_create("k3bowbad") == 0;
		errno = 0;
		r = dm_load("k3bowbad", "bow", SECTORS, params);
		e = errno;
		ok = ok && r < 0 && e == bad[i].err && dm_remove("k3bowbad") == 0;
		if (!ok)
			snprintf(why, sizeof(why), "table '%s': load %d (%s), want %s", params, r,
				 strerror(e), strerror(bad[i].err));
	}
	snprintf(params, sizeof(params), "%s 1 block_size:4096", loopdev);
	if (ok) {
		ok = dm_create("k3bowbad") == 0 && dm_load("k3bowbad", "bow", SECTORS, params) == 0 &&
		     dm_remove("k3bowbad") == 0;
		if (!ok)
			snprintf(why, sizeof(why), "good table '%s' after the errors: %s", params,
				 strerror(errno));
	}
	CHECK("bow-constructor-errors", ok, "%s", why);
}

/* dm-bow: the state machine vold drives through sysfs */
static void check_bow(void)
{
	char loopdev[32], params[128], state[256], st[16] = "";
	int lfd = loop_setup("/tmp/k3dm-bow", loopdev, sizeof(loopdev));
	dev_t dev = 0;
	unsigned char *buf;
	const size_t len = 16384;

	buf = xalloc(len);
	if (lfd >= 0)
		check_bow_errors(loopdev);
	snprintf(params, sizeof(params), "%s", loopdev);
	int ok = lfd >= 0 && dm_create("k3bow") == 0 && dm_load("k3bow", "bow", SECTORS, params) == 0 &&
		 dm_resume("k3bow", &dev) == 0;
	CHECK("bow-create", ok, "table '%s'", params);
	if (!ok)
		return;
	snprintf(state, sizeof(state), "/sys/dev/block/%u:%u/bow/state", major(dev), minor(dev));
	CHECK("bow-state-trim", k3_read_file(state, st, sizeof(st)) > 0 && atoi(st) == 0, "%s '%s'",
	      state, st);

	int fd = open_dev(dev, "/tmp/k3dm-bow-node", O_RDWR | O_DIRECT);
	/* free space for the backups: discard the second half */
	unsigned long long range[2] = { 4ull << 20, 4ull << 20 };
	CHECK("bow-discard", fd >= 0 && ioctl(fd, BLKDISCARD, range) == 0, "BLKDISCARD");
	char fr[64] = "";
	char freep[256];
	snprintf(freep, sizeof(freep), "/sys/dev/block/%u:%u/bow/free", major(dev), minor(dev));
	CHECK("bow-free", k3_read_file(freep, fr, sizeof(fr)) > 0 && strtoull(fr, NULL, 10) >= (4ull << 20),
	      "free '%s'", fr);

	CHECK("bow-state-checkpoint", k3_write_file(state, "1") == 0 &&
	      k3_read_file(state, st, sizeof(st)) > 0 && atoi(st) == 1, "state '%s'", st);
	fill(buf, len, 3);
	ssize_t w = dio(fd, buf, len, 64 * 1024, 1);
	fsync(fd);
	memset(buf, 0, len);
	ssize_t r = dio(fd, buf, len, 64 * 1024, 0);
	unsigned char *chk;
	chk = xalloc(len);
	fill(chk, len, 3);
	CHECK("bow-write-in-checkpoint", w == (ssize_t)len && r == (ssize_t)len && !memcmp(buf, chk, len),
	      "write %zd read %zd", w, r);
	/* the log sector: magic "BOW\0" at sector 0 of the backing device */
	int bfd = open("/tmp/k3dm-bow", O_RDONLY | O_CLOEXEC);
	unsigned char s0[16] = { 0 };
	ssize_t b = bfd >= 0 ? pread(bfd, s0, sizeof(s0), 0) : -1;
	CHECK("bow-log-sector", b == sizeof(s0) && !memcmp(s0, "BOW\0", 4),
	      "sector 0 starts %02x %02x %02x %02x", s0[0], s0[1], s0[2], s0[3]);
	if (bfd >= 0)
		close(bfd);
	errno = 0;
	CHECK("bow-state-skip-refused", k3_write_file(state, "3") < 0, "state 3 accepted");
	CHECK("bow-state-committed", k3_write_file(state, "2") == 0 &&
	      k3_read_file(state, st, sizeof(st)) > 0 && atoi(st) == 2, "state '%s'", st);
	CHECK("bow-state-back-refused", k3_write_file(state, "1") < 0 &&
	      k3_read_file(state, st, sizeof(st)) > 0 && atoi(st) == 2, "state '%s'", st);
	if (fd >= 0)
		close(fd);
	dm_remove("k3bow");
	close(lfd);
	unlink("/tmp/k3dm-bow");
	unlink("/tmp/k3dm-bow-node");
	free(buf);
	free(chk);
}

/* dm-user: a daemon thread answers the reads with a pattern of the sector */
#include <linux/types.h>
struct dmu_msg {
	__u64 seq, type, flags, sector, len;
};

static volatile int served, daemon_err, daemon_stop;

static void *user_daemon(void *arg)
{
	int fd = (int)(intptr_t)arg;
	static unsigned char buf[sizeof(struct dmu_msg) + 1024 * 1024];

	/* dm-user has no poll: a request after daemon_stop ends the loop */
	while (!daemon_stop) {
		ssize_t n = read(fd, buf, sizeof(buf));

		if (n < (ssize_t)sizeof(struct dmu_msg)) {
			if (n < 0 && errno == EINTR)
				continue;
			if (n != 0)
				daemon_err = n < 0 ? errno : -1;
			break;
		}
		struct dmu_msg *m = (struct dmu_msg *)buf;
		__u64 type = m->type, len = m->len, sector = m->sector;

		m->type = 0; /* DM_USER_RESP_SUCCESS */
		if (type == 0) { /* DM_USER_REQ_MAP_READ: reply data */
			for (__u64 i = 0; i < len; i++)
				buf[sizeof(*m) + i] = (unsigned char)((sector * 512 + i) * 7 + 1);
			if (write(fd, buf, sizeof(*m) + len) != (ssize_t)(sizeof(*m) + len)) {
				daemon_err = errno;
				break;
			}
		} else if (write(fd, buf, sizeof(*m)) != sizeof(*m)) {
			daemon_err = errno;
			break;
		}
		served++;
		if (served >= 1000)
			break;
	}
	return NULL;
}

static void check_user(void)
{
	dev_t dev = 0;
	char params[64];
	unsigned char *buf;
	const size_t len = 8192;
	const off_t off = 64 * 512;

	buf = xalloc(len);
	snprintf(params, sizeof(params), "0 %d k3user", SECTORS);
	int ok = dm_create("k3user") == 0 && dm_load("k3user", "user", SECTORS, params) == 0;
	struct stat st;
	int miscnode = stat("/dev/dm-user/k3user", &st) == 0 && S_ISCHR(st.st_mode);
	CHECK("user-misc-device", ok && miscnode, "table '%s', /dev/dm-user/k3user %s", params,
	      miscnode ? "exists" : "missing");
	if (!ok || !miscnode)
		return;
	int ufd = open("/dev/dm-user/k3user", O_RDWR | O_CLOEXEC);
	pthread_t t;
	pthread_create(&t, NULL, user_daemon, (void *)(intptr_t)ufd);
	ok = dm_resume("k3user", &dev) == 0;
	int fd = ok ? open_dev(dev, "/tmp/k3dm-user-node", O_RDONLY | O_DIRECT) : -1;
	ssize_t r = fd >= 0 ? pread(fd, buf, len, off) : -1;
	int same = r == (ssize_t)len;
	for (size_t i = 0; same && i < len; i++)
		same = buf[i] == (unsigned char)((off + i) * 7 + 1);
	CHECK("user-read-served", same && served > 0 && !daemon_err, "read %zd, served %d, daemon %d",
	      r, served, daemon_err);
	/* stop the daemon: one more request wakes it up */
	daemon_stop = 1;
	if (fd >= 0 && pread(fd, buf, 4096, 0) != 4096)
		daemon_err = -2;
	if (fd >= 0)
		close(fd);
	struct timespec until;
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 10;
	int joined = pthread_timedjoin_np(t, NULL, &until) == 0;
	CHECK("user-daemon-stops", joined && !daemon_err, "daemon %d", daemon_err);
	if (!joined)
		return;
	close(ufd);
	CHECK("user-remove", dm_remove("k3user") == 0, "DM_DEV_REMOVE");
	unlink("/tmp/k3dm-user-node");
	free(buf);
}

int main(void)
{
	k3_prog = "dm";
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(240);
	ctl = open("/dev/mapper/control", O_RDWR | O_CLOEXEC);
	CHECK("control", ctl >= 0, "/dev/mapper/control");
	if (ctl < 0)
		return k3_done();
	{
		struct dm_ioctl *io = dm_init("");

		CHECK("version", ioctl(ctl, DM_VERSION, io) == 0 && io->version[0] == DM_VERSION_MAJOR,
		      "DM_VERSION");
	}
	check_default_key("512", "", 1);
	check_default_key("4096", " 2 sector_size:4096 iv_large_sectors", 2);
	check_adiantum();
	check_bow();
	check_user();
	return k3_done();
}
