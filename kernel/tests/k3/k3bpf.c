// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * BPF checks of the JIT facade: the JIT sysctls take 1, programs load and
 * run on the interpreter, BPF_OBJ_GET_INFO_BY_FD reports a non-zero
 * jited_prog_len and copies no image, socket filters (SO_ATTACH_BPF on a
 * datagram socketpair, BPF_PROG_TEST_RUN), callbacks (bpf_loop and
 * bpf_for_each_map_elem, with BTF func_info), more programs with callbacks
 * loaded one after another than the facade has trampolines, cgroup_skb
 * egress programs on a cgroup v2 directory, array and hash maps from
 * userspace.
 *
 *   k3bpf [--cgroup2 <mounted cgroup2 root>]
 *   k3bpf --android <object.o>... (see k3bpf_android.c)
 */
#include "k3common.h"

#include <linux/bpf.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>

int k3bpf_android(int argc, char **argv);

static long bpf(int cmd, union bpf_attr *attr)
{
	return syscall(SYS_bpf, cmd, attr, sizeof(*attr));
}

#define INSN(c, d, s, o, i) \
	((struct bpf_insn){ .code = (c), .dst_reg = (d), .src_reg = (s), .off = (o), .imm = (i) })
#define MOV64_REG(d, s)		INSN(BPF_ALU64 | BPF_MOV | BPF_X, d, s, 0, 0)
#define MOV64_IMM(d, i)		INSN(BPF_ALU64 | BPF_MOV | BPF_K, d, 0, 0, i)
#define ADD64_IMM(d, i)		INSN(BPF_ALU64 | BPF_ADD | BPF_K, d, 0, 0, i)
#define LD_ABS_B(k)		INSN(BPF_LD | BPF_ABS | BPF_B, 0, 0, 0, k)
#define JEQ_IMM(d, i, o)	INSN(BPF_JMP | BPF_JEQ | BPF_K, d, 0, o, i)
#define ST_W(d, o, i)		INSN(BPF_ST | BPF_MEM | BPF_W, d, 0, o, i)
#define LD_MAP_FD(d, fd)	INSN(BPF_LD | BPF_DW | BPF_IMM, d, BPF_PSEUDO_MAP_FD, 0, fd), \
				INSN(0, 0, 0, 0, 0)
#define CALL(f)			INSN(BPF_JMP | BPF_CALL, 0, 0, 0, f)
#define XADD_DW(d, s, o)	INSN(BPF_STX | BPF_ATOMIC | BPF_DW, d, s, o, BPF_ADD)
#define EXIT()			INSN(BPF_JMP | BPF_EXIT, 0, 0, 0, 0)
/* the address of the subprogram that starts o instructions after the next */
#define LD_FUNC(d, o)		INSN(BPF_LD | BPF_DW | BPF_IMM, d, BPF_PSEUDO_FUNC, 0, o), \
				INSN(0, 0, 0, 0, 0)
#define ST_DW(d, o, i)		INSN(BPF_ST | BPF_MEM | BPF_DW, d, 0, o, i)
#define LDX_DW(d, s, o)		INSN(BPF_LDX | BPF_MEM | BPF_DW, d, s, o, 0)
#define STX_DW(d, s, o)		INSN(BPF_STX | BPF_MEM | BPF_DW, d, s, o, 0)
#define ADD64_REG(d, s)		INSN(BPF_ALU64 | BPF_ADD | BPF_X, d, s, 0, 0)
#define LSH64_IMM(d, i)		INSN(BPF_ALU64 | BPF_LSH | BPF_K, d, 0, 0, i)

static char log_buf[65536];

static int map_create(int type, int key, int value, int entries)
{
	union bpf_attr a = { 0 };

	a.map_type = type;
	a.key_size = key;
	a.value_size = value;
	a.max_entries = entries;
	return bpf(BPF_MAP_CREATE, &a);
}

static int map_update(int fd, const void *key, const void *value, __u64 flags)
{
	union bpf_attr a = { 0 };

	a.map_fd = fd;
	a.key = (__u64)(uintptr_t)key;
	a.value = (__u64)(uintptr_t)value;
	a.flags = flags;
	return bpf(BPF_MAP_UPDATE_ELEM, &a);
}

static int map_lookup(int fd, const void *key, void *value)
{
	union bpf_attr a = { 0 };

	a.map_fd = fd;
	a.key = (__u64)(uintptr_t)key;
	a.value = (__u64)(uintptr_t)value;
	return bpf(BPF_MAP_LOOKUP_ELEM, &a);
}

static int map_delete(int fd, const void *key)
{
	union bpf_attr a = { 0 };

	a.map_fd = fd;
	a.key = (__u64)(uintptr_t)key;
	return bpf(BPF_MAP_DELETE_ELEM, &a);
}

/* func_info: the BTF and its {first instruction, FUNC type} records */
struct func_info {
	int btf_fd;
	const __u32 *recs;
	int n;
};

static int prog_load_fi(int type, int attach, const struct bpf_insn *insns, int n,
			const struct func_info *fi, int quiet)
{
	union bpf_attr a = { 0 };
	int fd;

	a.prog_type = type;
	a.expected_attach_type = attach;
	a.insns = (__u64)(uintptr_t)insns;
	a.insn_cnt = n;
	a.license = (__u64)(uintptr_t)"GPL";
	a.log_buf = (__u64)(uintptr_t)log_buf;
	a.log_size = sizeof(log_buf);
	a.log_level = 1;
	if (fi) {
		a.prog_btf_fd = fi->btf_fd;
		a.func_info_rec_size = 8;
		a.func_info = (__u64)(uintptr_t)fi->recs;
		a.func_info_cnt = fi->n;
	}
	log_buf[0] = 0;
	fd = bpf(BPF_PROG_LOAD, &a);
	if (fd < 0 && !quiet) {
		int e = errno;

		fprintf(stderr, "BPF_PROG_LOAD: %s\n%s\n", strerror(e), log_buf);
		errno = e;
	}
	return fd;
}

static int prog_load(int type, int attach, const struct bpf_insn *insns, int n)
{
	return prog_load_fi(type, attach, insns, n, NULL, 0);
}

/*
 * jited_prog_len must be non-zero (Android's loader); with the facade it is
 * the size of the instructions and nothing is copied (jited_prog_insns is
 * cleared), natively the JITed image is copied.
 */
/* The facade reports the size of the verified (xlated) instructions. */
static void check_info(const char *name, int fd)
{
	struct bpf_prog_info info;
	union bpf_attr a = { 0 };
	static unsigned char image[4096];
	__u32 func_len = 0;
	int r;

	memset(&info, 0, sizeof(info));
	memset(image, 0xa5, sizeof(image));
	info.jited_prog_len = sizeof(image);
	info.jited_prog_insns = (__u64)(uintptr_t)image;
	info.nr_jited_func_lens = 1;
	info.jited_func_lens = (__u64)(uintptr_t)&func_len;
	a.info.bpf_fd = fd;
	a.info.info_len = sizeof(info);
	a.info.info = (__u64)(uintptr_t)&info;
	r = bpf(BPF_OBJ_GET_INFO_BY_FD, &a);

	int untouched = 1;
	for (size_t i = 0; i < sizeof(image); i++)
		untouched &= image[i] == 0xa5;
	int facade = info.jited_prog_insns == 0;
	char n[96];

	snprintf(n, sizeof(n), "%s-info", name);
	CHECK(n, r == 0 && info.jited_prog_len > 0 && info.xlated_prog_len > 0 &&
	      func_len == info.jited_prog_len &&
	      (facade ? untouched && info.jited_prog_len == info.xlated_prog_len : !untouched),
	      "get_info %d, jited_prog_len %u, func_len %u, xlated %u, insns ptr %llx, image %s",
	      r, info.jited_prog_len, func_len, info.xlated_prog_len,
	      (unsigned long long)info.jited_prog_insns, untouched ? "untouched" : "written");
	printf("K3TEST bpf %s jited_prog_len %u xlated_prog_len %u (%s)\n", name,
	       info.jited_prog_len, info.xlated_prog_len, facade ? "facade" : "jit");
}

static void check_sysctls(void)
{
	static const char *const names[] = {
		"/proc/sys/net/core/bpf_jit_enable", "/proc/sys/net/core/bpf_jit_kallsyms",
	};
	char buf[32];

	for (int i = 0; i < 2; i++) {
		char n[64];

		snprintf(n, sizeof(n), "sysctl-%s", strrchr(names[i], '/') + 1);
		int w = k3_write_file(names[i], "1\n");
		CHECK(n, w == 0 && k3_read_file(names[i], buf, sizeof(buf)) > 0 && atoi(buf) == 1,
		      "write 1 to %s: %d, read '%s'", names[i], w, buf);
	}
	CHECK("sysctl-bpf_jit_harden", access("/proc/sys/net/core/bpf_jit_harden", R_OK) == 0,
	      "no bpf_jit_harden");
}

static void check_maps(void)
{
	int fd = map_create(BPF_MAP_TYPE_HASH, 4, 8, 16);
	__u32 k = 7, next = 0;
	__u64 v = 42, got = 0;

	CHECK("hash-create", fd >= 0, "BPF_MAP_CREATE hash");
	CHECK("hash-update-lookup", map_update(fd, &k, &v, BPF_ANY) == 0 &&
	      map_lookup(fd, &k, &got) == 0 && got == 42, "got %llu", (unsigned long long)got);
	errno = 0;
	CHECK("hash-noexist", map_update(fd, &k, &v, BPF_NOEXIST) < 0 && errno == EEXIST,
	      "BPF_NOEXIST on an existing key");
	{
		union bpf_attr a = { 0 };

		a.map_fd = fd;
		a.key = 0;
		a.next_key = (__u64)(uintptr_t)&next;
		CHECK("hash-next-key", bpf(BPF_MAP_GET_NEXT_KEY, &a) == 0 && next == 7, "next %u", next);
	}
	errno = 0;
	CHECK("hash-delete", map_delete(fd, &k) == 0 && map_lookup(fd, &k, &got) < 0 &&
	      errno == ENOENT, "lookup after delete");
	close(fd);

	fd = map_create(BPF_MAP_TYPE_ARRAY, 4, 8, 4);
	k = 3;
	v = 0x1122334455667788ull;
	CHECK("array-update-lookup", fd >= 0 && map_update(fd, &k, &v, BPF_ANY) == 0 &&
	      map_lookup(fd, &k, &got) == 0 && got == v, "array");
	k = 4;
	errno = 0;
	CHECK("array-out-of-range", map_update(fd, &k, &v, BPF_ANY) < 0 && errno == E2BIG,
	      "index 4 of 4");
	close(fd);

	/*
	 * A hash map without preallocation takes its elements from the BPF
	 * memory allocator, whose per-CPU caches irq_work refills: a burst of
	 * updates, one system call each, must not run them dry (ENOMEM), as
	 * system_server's fill of netd's uid permission map does.
	 */
	{
		union bpf_attr a = { 0 };
		static char value[256];
		int failed = -1, err = 0;
		__u32 i;

		a.map_type = BPF_MAP_TYPE_HASH;
		a.key_size = 4;
		a.value_size = sizeof(value);
		a.max_entries = 8192;
		a.map_flags = BPF_F_NO_PREALLOC;
		fd = bpf(BPF_MAP_CREATE, &a);
		for (i = 0; fd >= 0 && i < 8192 && failed < 0; i++) {
			value[0] = (char)i;
			if (map_update(fd, &i, value, BPF_NOEXIST)) {
				failed = (int)i;
				err = errno;
			}
		}
		CHECK("hash-no-prealloc-burst", fd >= 0 && failed < 0,
		      "map %d: update %d of 8192 failed: %s", fd, failed, strerror(err));
		if (fd >= 0)
			close(fd);
	}
}

static __u64 counter(int map)
{
	__u32 k = 0;
	__u64 v = ~0ull;

	map_lookup(map, &k, &v);
	return v;
}

static void check_socket_filter(void)
{
	int map = map_create(BPF_MAP_TYPE_ARRAY, 4, 8, 1);
	struct bpf_insn prog[] = {
		MOV64_REG(BPF_REG_6, BPF_REG_1),
		LD_ABS_B(0),
		JEQ_IMM(BPF_REG_0, 'X', 11),
		ST_W(BPF_REG_10, -4, 0),
		MOV64_REG(BPF_REG_2, BPF_REG_10),
		ADD64_IMM(BPF_REG_2, -4),
		LD_MAP_FD(BPF_REG_1, map),
		CALL(BPF_FUNC_map_lookup_elem),
		JEQ_IMM(BPF_REG_0, 0, 2),
		MOV64_IMM(BPF_REG_1, 1),
		XADD_DW(BPF_REG_0, BPF_REG_1, 0),
		MOV64_IMM(BPF_REG_0, 0xffff),
		EXIT(),
		MOV64_IMM(BPF_REG_0, 0),
		EXIT(),
	};
	int n = sizeof(prog) / sizeof(prog[0]);
	int fd = prog_load(BPF_PROG_TYPE_SOCKET_FILTER, 0, prog, n);
	int sv[2];
	char buf[64];

	CHECK("socket-filter-load", map >= 0 && fd >= 0, "map %d prog %d", map, fd);
	if (fd < 0)
		return;
	check_info("socket-filter", fd);

	/* BPF_PROG_TEST_RUN on the interpreter */
	{
		union bpf_attr a = { 0 };
		/* test runs see an Ethernet frame: LD_ABS 0 is the byte after it */
		unsigned char pkt[64] = { [14] = 'k', 'e', 'e', 'p' };

		a.test.prog_fd = fd;
		a.test.data_in = (__u64)(uintptr_t)pkt;
		a.test.data_size_in = sizeof(pkt);
		a.test.repeat = 1;
		int r1 = bpf(BPF_PROG_TEST_RUN, &a);
		__u32 keep = a.test.retval;
		pkt[14] = 'X';
		a.test.retval = 1234;
		int r2 = bpf(BPF_PROG_TEST_RUN, &a);
		CHECK("socket-filter-test-run", r1 == 0 && r2 == 0 && keep == 0xffff &&
		      a.test.retval == 0 && counter(map) == 1, "retvals %u %u, counter %llu", keep,
		      a.test.retval, (unsigned long long)counter(map));
	}

	/* SO_ATTACH_BPF on the receiving end of a datagram socketpair */
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) < 0) {
		CHECK("socket-filter-attach", 0, "socketpair");
		return;
	}
	int at = setsockopt(sv[1], SOL_SOCKET, SO_ATTACH_BPF, &fd, sizeof(fd));
	CHECK("socket-filter-attach", at == 0, "SO_ATTACH_BPF");
	send(sv[0], "keep-1", 6, 0);
	send(sv[0], "Xdrop", 5, 0);
	send(sv[0], "keep-2", 6, 0);
	ssize_t a1 = recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
	int ok1 = a1 == 6 && !memcmp(buf, "keep-1", 6);
	ssize_t a2 = recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
	int ok2 = a2 == 6 && !memcmp(buf, "keep-2", 6);
	errno = 0;
	ssize_t a3 = recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
	CHECK("socket-filter-filters", ok1 && ok2 && a3 < 0 && errno == EAGAIN &&
	      counter(map) == 3, "recv %zd %zd %zd, counter %llu", a1, a2, a3,
	      (unsigned long long)counter(map));
	close(sv[0]);
	close(sv[1]);
	close(fd);
	close(map);
}

/*
 * BTF for programs with one callback: "int", a FUNC_PROTO without
 * arguments that returns int, the global FUNC k3main (type 3) and the
 * static FUNC k3cb (type 4; a callback must be static).
 */
static int callback_btf(void)
{
	static const char strs[] = "\0int\0k3main\0k3cb";
	static struct {
		__u16 magic;
		__u8 version, flags;
		__u32 hdr_len, type_off, type_len, str_off, str_len;
		__u32 types[13];
		char strs[sizeof(strs)];
	} __attribute__((packed)) b = {
		.magic = 0xeb9f, .version = 1, .hdr_len = 24,
		.type_off = 0, .type_len = 13 * 4, .str_off = 13 * 4, .str_len = sizeof(strs),
		.types = {
			1, 1u << 24, 4, (1u << 24) | 32,	/* [1] INT int, signed, 32 bits */
			0, 13u << 24, 1,			/* [2] FUNC_PROTO int (void) */
			5, (12u << 24) | 1, 2,			/* [3] FUNC k3main, global */
			12, 12u << 24, 2,			/* [4] FUNC k3cb, static */
		},
	};
	static char blog[4096];
	union bpf_attr a = { 0 };
	int fd;

	memcpy(b.strs, strs, sizeof(strs));
	a.btf = (__u64)(uintptr_t)&b;
	a.btf_size = sizeof(b);
	a.btf_log_buf = (__u64)(uintptr_t)blog;
	a.btf_log_size = sizeof(blog);
	a.btf_log_level = 1;
	fd = bpf(BPF_BTF_LOAD, &a);
	if (fd < 0)
		fprintf(stderr, "BPF_BTF_LOAD: %s\n%s\n", strerror(errno), blog);
	return fd;
}

static int test_run(int fd, __u32 *retval)
{
	union bpf_attr a = { 0 };
	unsigned char pkt[64] = { 0 };
	int r;

	a.test.prog_fd = fd;
	a.test.data_in = (__u64)(uintptr_t)pkt;
	a.test.data_size_in = sizeof(pkt);
	a.test.repeat = 1;
	r = bpf(BPF_PROG_TEST_RUN, &a);
	*retval = a.test.retval;
	return r;
}

/*
 * Callbacks: helpers call them as functions; with the facade they run on
 * the interpreter through a trampoline (bpf_loop may also be inlined by
 * the verifier, bpf_for_each_map_elem is not).
 */
static void check_callbacks(void)
{
	int btf = callback_btf();
	struct bpf_insn loop[] = {
		ST_DW(BPF_REG_10, -8, 0),
		MOV64_IMM(BPF_REG_1, 10),
		LD_FUNC(BPF_REG_2, 7),			/* k3cb at 10 */
		MOV64_REG(BPF_REG_3, BPF_REG_10),
		ADD64_IMM(BPF_REG_3, -8),
		MOV64_IMM(BPF_REG_4, 0),
		CALL(BPF_FUNC_loop),
		LDX_DW(BPF_REG_0, BPF_REG_10, -8),
		EXIT(),
		/* k3cb(index, ctx): *ctx += index + 1 */
		LDX_DW(BPF_REG_3, BPF_REG_2, 0),
		ADD64_REG(BPF_REG_3, BPF_REG_1),
		ADD64_IMM(BPF_REG_3, 1),
		STX_DW(BPF_REG_2, BPF_REG_3, 0),
		MOV64_IMM(BPF_REG_0, 0),
		EXIT(),
	};
	const __u32 loop_fi[] = { 0, 3, 10, 4 };
	int map = map_create(BPF_MAP_TYPE_ARRAY, 4, 8, 4);
	struct bpf_insn each[] = {
		ST_DW(BPF_REG_10, -8, 0),
		LD_MAP_FD(BPF_REG_1, map),
		LD_FUNC(BPF_REG_2, 9),			/* k3cb at 13 */
		MOV64_REG(BPF_REG_3, BPF_REG_10),
		ADD64_IMM(BPF_REG_3, -8),
		MOV64_IMM(BPF_REG_4, 0),
		CALL(BPF_FUNC_for_each_map_elem),
		LDX_DW(BPF_REG_1, BPF_REG_10, -8),
		LSH64_IMM(BPF_REG_1, 4),
		ADD64_REG(BPF_REG_0, BPF_REG_1),	/* elements + 16 * sum */
		EXIT(),
		/* k3cb(map, key, value, ctx): *ctx += *value */
		LDX_DW(BPF_REG_5, BPF_REG_3, 0),
		LDX_DW(BPF_REG_0, BPF_REG_4, 0),
		ADD64_REG(BPF_REG_0, BPF_REG_5),
		STX_DW(BPF_REG_4, BPF_REG_0, 0),
		MOV64_IMM(BPF_REG_0, 0),
		EXIT(),
	};
	const __u32 each_fi[] = { 0, 3, 13, 4 };
	struct func_info lfi = { btf, loop_fi, 2 }, efi = { btf, each_fi, 2 };
	int nl = sizeof(loop) / sizeof(loop[0]), ne = sizeof(each) / sizeof(each[0]);
	__u32 ret = 0;
	int fd, r, bad = -1, err = 0;

	CHECK("callback-btf", btf >= 0 && map >= 0, "btf %d map %d", btf, map);
	if (btf < 0 || map < 0)
		return;
	/* with bpf_jit_enable 0 the verifier does not try the JIT first */
	for (int jit = 1; jit >= 0; jit--) {
		char n[64];

		k3_write_file("/proc/sys/net/core/bpf_jit_enable", jit ? "1\n" : "0\n");
		fd = prog_load_fi(BPF_PROG_TYPE_SOCKET_FILTER, 0, loop, nl, &lfi, 0);
		r = fd >= 0 ? test_run(fd, &ret) : -1;
		snprintf(n, sizeof(n), "callback-bpf-loop-jit-enable-%d", jit);
		CHECK(n, fd >= 0 && r == 0 && ret == 55, "load %d run %d retval %u", fd, r, ret);
		if (fd >= 0) {
			check_info(n, fd);
			close(fd);
		}
	}
	k3_write_file("/proc/sys/net/core/bpf_jit_enable", "1\n");

	for (__u32 k = 0; k < 4; k++) {
		__u64 v = k + 1;

		map_update(map, &k, &v, BPF_ANY);
	}
	fd = prog_load_fi(BPF_PROG_TYPE_SOCKET_FILTER, 0, each, ne, &efi, 0);
	r = fd >= 0 ? test_run(fd, &ret) : -1;
	CHECK("callback-for-each-map-elem", fd >= 0 && r == 0 && ret == 4 + 16 * 10,
	      "load %d run %d retval %u", fd, r, ret);
	if (fd >= 0)
		close(fd);

	/*
	 * The trampolines of freed programs are reused: more programs with a
	 * callback than there are trampolines, each closed before the next
	 * (a closed program is freed after an RCU grace period, so a load
	 * may have to wait for one).
	 */
	for (int i = 0; i < 600 && bad < 0; i++) {
		fd = -1;
		for (int t = 0; t < 250 && fd < 0; t++) {
			fd = prog_load_fi(BPF_PROG_TYPE_SOCKET_FILTER, 0, each, ne, &efi, 1);
			err = fd < 0 ? errno : 0;
			if (fd < 0 && err != ENOSPC)
				break;
			if (fd < 0)
				usleep(20000);
		}
		if (fd < 0 || test_run(fd, &ret) != 0 || ret != 4 + 16 * 10)
			bad = i;
		if (fd >= 0)
			close(fd);
	}
	CHECK("callback-trampolines-reused", bad < 0, "program %d: %s, retval %u", bad,
	      strerror(err), ret);
	close(map);
	close(btf);
}

static int lo_up(void)
{
	struct ifreq ifr = { 0 };
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	int r = -1;

	strcpy(ifr.ifr_name, "lo");
	if (s >= 0 && ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags |= IFF_UP;
		r = ioctl(s, SIOCSIFFLAGS, &ifr);
	}
	if (s >= 0)
		close(s);
	return r;
}

/* In a child moved into the cgroup: send one UDP datagram over loopback. */
static int send_from_cgroup(const char *cg, int port, int *err)
{
	int p[2];
	pid_t pid;
	char pidbuf[32];

	if (pipe(p) < 0)
		return -1;
	pid = fork();
	if (pid == 0) {
		char path[256];
		struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(port),
					  .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
		int s, e = 0;

		snprintf(path, sizeof(path), "%s/cgroup.procs", cg);
		snprintf(pidbuf, sizeof(pidbuf), "%d\n", getpid());
		if (k3_write_file(path, pidbuf) < 0)
			_exit(3);
		s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		if (sendto(s, "cg", 2, 0, (struct sockaddr *)&to, sizeof(to)) != 2)
			e = errno;
		if (write(p[1], &e, sizeof(e)) != sizeof(e))
			_exit(4);
		_exit(0);
	}
	close(p[1]);
	alarm(20);
	int got = read(p[0], err, sizeof(*err));
	alarm(0);
	close(p[0]);
	int st = k3_wait(pid, 20);
	return got == sizeof(*err) && k3_exited_ok(st) ? 0 : -1;
}

static void check_cgroup_skb(const char *root)
{
	char cg[256];
	int map = map_create(BPF_MAP_TYPE_ARRAY, 4, 8, 1);
	struct bpf_insn count[] = {
		ST_W(BPF_REG_10, -4, 0),
		MOV64_REG(BPF_REG_2, BPF_REG_10),
		ADD64_IMM(BPF_REG_2, -4),
		LD_MAP_FD(BPF_REG_1, map),
		CALL(BPF_FUNC_map_lookup_elem),
		JEQ_IMM(BPF_REG_0, 0, 2),
		MOV64_IMM(BPF_REG_1, 1),
		XADD_DW(BPF_REG_0, BPF_REG_1, 0),
		MOV64_IMM(BPF_REG_0, 1),
		EXIT(),
	};
	struct bpf_insn drop[] = { MOV64_IMM(BPF_REG_0, 0), EXIT() };
	int n = sizeof(count) / sizeof(count[0]);
	int cfd = prog_load(BPF_PROG_TYPE_CGROUP_SKB, BPF_CGROUP_INET_EGRESS, count, n);
	int dfd = prog_load(BPF_PROG_TYPE_CGROUP_SKB, BPF_CGROUP_INET_EGRESS, drop, 2);
	int rx, port, err = -1, cgfd;
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t al = sizeof(a);

	CHECK("cgroup-skb-load", map >= 0 && cfd >= 0 && dfd >= 0, "map %d progs %d %d", map, cfd, dfd);
	if (cfd < 0 || dfd < 0)
		return;
	check_info("cgroup-skb", cfd);
	CHECK("loopback-up", lo_up() == 0, "lo up");
	rx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	bind(rx, (struct sockaddr *)&a, sizeof(a));
	getsockname(rx, (struct sockaddr *)&a, &al);
	port = ntohs(a.sin_port);

	snprintf(cg, sizeof(cg), "%s/k3bpf", root);
	mkdir(cg, 0755);
	cgfd = open(cg, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	union bpf_attr at = { 0 };
	at.target_fd = cgfd;
	at.attach_bpf_fd = cfd;
	at.attach_type = BPF_CGROUP_INET_EGRESS;
	int r = bpf(BPF_PROG_ATTACH, &at);
	CHECK("cgroup-skb-attach", cgfd >= 0 && r == 0, "BPF_PROG_ATTACH to %s", cg);

	{
		union bpf_attr q = { 0 };
		__u32 ids[4] = { 0 };

		q.query.target_fd = cgfd;
		q.query.attach_type = BPF_CGROUP_INET_EGRESS;
		q.query.prog_ids = (__u64)(uintptr_t)ids;
		q.query.prog_cnt = 4;
		CHECK("cgroup-skb-query", bpf(BPF_PROG_QUERY, &q) == 0 && q.query.prog_cnt == 1 &&
		      ids[0] != 0, "prog_cnt %u", q.query.prog_cnt);
	}
	int s1 = send_from_cgroup(cg, port, &err);
	char buf[8];
	ssize_t got = recv(rx, buf, sizeof(buf), MSG_DONTWAIT);
	CHECK("cgroup-skb-counts", s1 == 0 && err == 0 && got == 2 && counter(map) >= 1,
	      "send %d err %d, recv %zd, counter %llu", s1, err, got,
	      (unsigned long long)counter(map));

	union bpf_attr dt = { 0 };
	dt.target_fd = cgfd;
	dt.attach_bpf_fd = cfd;
	dt.attach_type = BPF_CGROUP_INET_EGRESS;
	r = bpf(BPF_PROG_DETACH, &dt);
	at.attach_bpf_fd = dfd;
	int r2 = bpf(BPF_PROG_ATTACH, &at);
	err = 0;
	int s2 = send_from_cgroup(cg, port, &err);
	errno = 0;
	got = recv(rx, buf, sizeof(buf), MSG_DONTWAIT);
	CHECK("cgroup-skb-drops", r == 0 && r2 == 0 && s2 == 0 && err == EPERM && got < 0,
	      "detach %d attach %d, send %d err %d, recv %zd", r, r2, s2, err, got);
	dt.attach_bpf_fd = dfd;
	bpf(BPF_PROG_DETACH, &dt);
	close(cgfd);
	rmdir(cg);
	close(rx);
	close(cfd);
	close(dfd);
	close(map);
}

int main(int argc, char **argv)
{
	const char *cg = NULL;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc > 1 && !strcmp(argv[1], "--android"))
		return k3bpf_android(argc - 2, argv + 2);
	k3_prog = "bpf";
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--cgroup2") && i + 1 < argc)
			cg = argv[++i];
	alarm(120);
	check_sysctls();
	check_maps();
	check_socket_filter();
	check_callbacks();
	if (cg)
		check_cgroup_skb(cg);
	return k3_done();
}
