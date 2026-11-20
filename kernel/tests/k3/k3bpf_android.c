// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * A test loader for the BPF objects of the Android 17 (API 37) tethering
 * APEX (/apex/com.android.tethering/etc/bpf/mainline/<obj>.o): it does
 * what netbpfload needs from the kernel for each object, without pinning,
 * BTF or SELinux, and reports per program whether it loads on this kernel
 * and its jited_prog_len.
 *
 * Object format (read from the API 37 objects; netbpfload's source for it
 * is not public): ".android_maps" holds one 192-byte record per map, at the
 * symbol "<map>_def":
 *   u32 type, key_size, value_size, max_entries, map_flags, zero, gid, mode,
 *       bpfloader_min_ver, bpfloader_max_ver, min_kver, max_kver;
 *   char create_path[70], pin_path[70]; u32 flags;
 * ".android_progs" one 180-byte record per program, at "<prog>_def":
 *   u32 prog_type, expected_attach_type, uid, gid, min_kver, max_kver,
 *       optional, bpfloader_min_ver, bpfloader_max_ver;
 *   char create_path[70], pin_path[70]; u32 flags;
 * Kernel versions are (major << 24) | (minor << 16) | sublevel. A program
 * is chosen when min_kver <= running < max_kver and min_ver <= loader
 * version < max_ver. Map references are R_BPF_64_64 relocations against
 * the map's symbol in ".maps"; calls into ".text" (the "@funcs" objects)
 * are R_BPF_64_32 relocations, linked by appending ".text". The object's
 * ".BTF" is loaded (after the DATASEC sizes and variable offsets are
 * filled in from the ELF file, as libbpf does) and a map whose BTF has the
 * struct "____btf_map_<map>" gets its key and value types from it (maps
 * like sk_storage need them).
 *
 *   k3bpf --android [--loader-version N] [--netbpfload <dir>] [<object.o>...]
 * --netbpfload <dir> loads the objects of <dir> that the API 37
 * netbpfload loads on this kernel, in its order (read from its code):
 * offload.o, test.o, clatd.o, then dscpPolicy@funcs.o and netd@funcs.o
 * when the kernel is newer than 6.6.117 and the loader version is at least
 * 3700, otherwise dscpPolicy.o and netd.o. netbpfload stops at the first
 * object with a failed non-optional program and the boot fails; this
 * loader reports where it would stop and goes on. The objects named
 * after the options are loaded next.
 * Exit status: the number of chosen non-optional programs that failed.
 */
#include "k3common.h"

#include <elf.h>
#include <linux/bpf.h>
#include <sys/syscall.h>
#include <sys/utsname.h>

#ifndef EM_BPF
#define EM_BPF 247
#endif
#define R_BPF_64_64 1
#define R_BPF_64_32 10

struct amap {
	__u32 type, key_size, value_size, max_entries, map_flags, zero, gid, mode;
	__u32 min_ver, max_ver, min_kver, max_kver;
	char create_path[70], pin_path[70];
	__u32 flags;
};
_Static_assert(sizeof(struct amap) == 192, "map record");

struct aprog {
	__u32 prog_type, attach_type, uid, gid, min_kver, max_kver, optional;
	__u32 min_ver, max_ver;
	char create_path[70], pin_path[70];
	__u32 flags;
};
_Static_assert(sizeof(struct aprog) == 180, "prog record");

struct obj {
	const char *path;
	unsigned char *data;
	size_t size;
	Elf64_Ehdr *eh;
	Elf64_Shdr *sh;
	const char *shstr;
	Elf64_Sym *syms;
	size_t nsyms;
	const char *str;
	int s_maps, s_amaps, s_aprogs, s_text, s_license;
	int btf_fd;
	unsigned char *btf;	/* fixed-up copy of .BTF */
	size_t btf_len;
};

/* --- BTF */
struct btf_hdr {
	__u16 magic;
	__u8 version, flags;
	__u32 hdr_len, type_off, type_len, str_off, str_len;
};
struct btf_t {
	__u32 name_off, info, size_type;
};
#define BTF_KIND(info) (((info) >> 24) & 0x1f)
#define BTF_VLEN(info) ((info) & 0xffff)

/* Size of a type record and its trailing data */
static size_t btf_rec_size(const struct btf_t *t)
{
	size_t v = BTF_VLEN(t->info);

	switch (BTF_KIND(t->info)) {
	case 1: case 14: case 17: return 12 + 4;	/* INT, VAR, DECL_TAG */
	case 3: return 12 + 12;			/* ARRAY */
	case 4: case 5: case 15: case 19: return 12 + 12 * v; /* STRUCT, UNION, DATASEC, ENUM64 */
	case 6: case 13: return 12 + 8 * v;	/* ENUM, FUNC_PROTO */
	default: return 12;
	}
}

static __u32 kver, loader_ver = 3700;
static char vlog[1 << 20];

static long bpf(int cmd, union bpf_attr *attr)
{
	return syscall(SYS_bpf, cmd, attr, sizeof(*attr));
}

static const char *secname(struct obj *o, int i)
{
	return o->shstr + o->sh[i].sh_name;
}

static int find_sec(struct obj *o, const char *name)
{
	for (int i = 0; i < o->eh->e_shnum; i++)
		if (!strcmp(secname(o, i), name))
			return i;
	return -1;
}

static const Elf64_Sym *find_sym(struct obj *o, int shndx, const char *name)
{
	for (size_t i = 0; i < o->nsyms; i++)
		if (o->syms[i].st_shndx == shndx && !strcmp(o->str + o->syms[i].st_name, name))
			return &o->syms[i];
	return NULL;
}

static int open_obj(struct obj *o, const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat st;

	memset(o, 0, sizeof(*o));
	o->path = path;
	if (fd < 0 || fstat(fd, &st) < 0)
		return -1;
	o->size = st.st_size;
	o->data = malloc(o->size);
	if (!o->data || read(fd, o->data, o->size) != (ssize_t)o->size)
		return -1;
	close(fd);
	o->eh = (Elf64_Ehdr *)o->data;
	if (memcmp(o->eh->e_ident, ELFMAG, SELFMAG) || o->eh->e_machine != EM_BPF)
		return -1;
	o->sh = (Elf64_Shdr *)(o->data + o->eh->e_shoff);
	o->shstr = (const char *)o->data + o->sh[o->eh->e_shstrndx].sh_offset;
	for (int i = 0; i < o->eh->e_shnum; i++) {
		if (o->sh[i].sh_type == SHT_SYMTAB) {
			o->syms = (Elf64_Sym *)(o->data + o->sh[i].sh_offset);
			o->nsyms = o->sh[i].sh_size / sizeof(Elf64_Sym);
			o->str = (const char *)o->data + o->sh[o->sh[i].sh_link].sh_offset;
		}
	}
	o->s_maps = find_sec(o, ".maps");
	o->s_amaps = find_sec(o, ".android_maps");
	o->s_aprogs = find_sec(o, ".android_progs");
	o->s_text = find_sec(o, ".text");
	o->s_license = find_sec(o, "license");
	o->btf_fd = -1;
	return o->syms ? 0 : -1;
}

static struct btf_t *btf_type(struct obj *o, __u32 id, __u32 *count)
{
	struct btf_hdr *h = (struct btf_hdr *)o->btf;
	unsigned char *p = o->btf + h->hdr_len + h->type_off, *end = p + h->type_len;
	__u32 i = 1;

	while (p < end) {
		struct btf_t *t = (struct btf_t *)p;

		if (i == id)
			return t;
		p += btf_rec_size(t);
		i++;
	}
	if (count)
		*count = i - 1;
	return NULL;
}

static const char *btf_str(struct obj *o, __u32 off)
{
	struct btf_hdr *h = (struct btf_hdr *)o->btf;

	return (const char *)o->btf + h->hdr_len + h->str_off + off;
}

/* Load .BTF with DATASEC sizes and variable offsets filled in. */
static void load_btf(struct obj *o)
{
	static char log[65536];
	int s = find_sec(o, ".BTF");
	__u32 n = 0;

	if (s < 0)
		return;
	o->btf_len = o->sh[s].sh_size;
	o->btf = malloc(o->btf_len);
	memcpy(o->btf, o->data + o->sh[s].sh_offset, o->btf_len);
	btf_type(o, 0xffffffff, &n);
	for (__u32 id = 1; id <= n; id++) {
		struct btf_t *t = btf_type(o, id, NULL);

		if (BTF_KIND(t->info) != 15)
			continue;
		int sec = find_sec(o, btf_str(o, t->name_off));
		if (sec < 0)
			continue;
		t->size_type = o->sh[sec].sh_size;
		__u32 *vs = (__u32 *)(t + 1);	/* {type, offset, size} */
		for (__u32 k = 0; k < BTF_VLEN(t->info); k++) {
			struct btf_t *var = btf_type(o, vs[3 * k], NULL);
			const Elf64_Sym *sym = var ? find_sym(o, sec, btf_str(o, var->name_off)) : NULL;

			if (sym)
				vs[3 * k + 1] = sym->st_value;
		}
	}
	union bpf_attr a = { 0 };
	a.btf = (__u64)(uintptr_t)o->btf;
	a.btf_size = o->btf_len;
	a.btf_log_buf = (__u64)(uintptr_t)log;
	a.btf_log_size = sizeof(log);
	a.btf_log_level = 1;
	log[0] = 0;
	o->btf_fd = bpf(BPF_BTF_LOAD, &a);
	if (o->btf_fd < 0) {
		char *nl = strrchr(log, '\n');

		if (nl && nl > log)
			*nl = 0;
		printf("K3BPF %s BTF_LOAD failed: %s; log: %.200s\n", o->path, strerror(errno),
		       strrchr(log, '\n') ? strrchr(log, '\n') + 1 : log);
	}
}

/* The key and value types of a map: struct ____btf_map_<name> { key; value; } */
static int btf_map_kv(struct obj *o, const char *name, __u32 *key, __u32 *value)
{
	char want[96];
	__u32 n = 0;

	if (o->btf_fd < 0)
		return -1;
	snprintf(want, sizeof(want), "____btf_map_%s", name);
	btf_type(o, 0xffffffff, &n);
	for (__u32 id = 1; id <= n; id++) {
		struct btf_t *t = btf_type(o, id, NULL);

		if (BTF_KIND(t->info) != 4 || strcmp(btf_str(o, t->name_off), want))
			continue;
		__u32 *m = (__u32 *)(t + 1);	/* {name_off, type, offset} */
		*key = *value = 0;
		for (__u32 k = 0; k < BTF_VLEN(t->info); k++) {
			if (!strcmp(btf_str(o, m[3 * k]), "key"))
				*key = m[3 * k + 1];
			else if (!strcmp(btf_str(o, m[3 * k]), "value"))
				*value = m[3 * k + 1];
		}
		return *key && *value ? 0 : -1;
	}
	return -1;
}

static int chosen(__u32 min_kver, __u32 max_kver, __u32 min_ver, __u32 max_ver)
{
	return min_kver <= kver && kver < max_kver && min_ver <= loader_ver && loader_ver < max_ver;
}

/* The map behind a symbol of ".maps": its record "<name>_def" in ".android_maps" */
struct mapent {
	char name[64];
	int fd, err;
	int chosen;
};

static struct mapent *map_for(struct obj *o, struct mapent *maps, int *nmaps, const char *name)
{
	char def[80];
	const Elf64_Sym *s;
	struct amap m;

	for (int i = 0; i < *nmaps; i++)
		if (!strcmp(maps[i].name, name))
			return &maps[i];
	struct mapent *e = &maps[(*nmaps)++];
	snprintf(e->name, sizeof(e->name), "%s", name);
	e->fd = -1;
	e->err = ENOENT;
	snprintf(def, sizeof(def), "%s_def", name);
	s = o->s_amaps >= 0 ? find_sym(o, o->s_amaps, def) : NULL;
	if (!s)
		return e;
	memcpy(&m, o->data + o->sh[o->s_amaps].sh_offset + s->st_value, sizeof(m));
	e->chosen = chosen(m.min_kver, m.max_kver, m.min_ver, m.max_ver);
	if (!e->chosen) {
		e->err = EOPNOTSUPP;
		return e;
	}
	union bpf_attr a = { 0 };
	a.map_type = m.type;
	a.key_size = m.key_size;
	a.value_size = m.value_size;
	a.max_entries = m.max_entries;
	a.map_flags = m.map_flags;
	snprintf(a.map_name, sizeof(a.map_name), "%s", name);
	__u32 kt, vt;
	if (btf_map_kv(o, name, &kt, &vt) == 0) {
		a.btf_fd = o->btf_fd;
		a.btf_key_type_id = kt;
		a.btf_value_type_id = vt;
		e->fd = bpf(BPF_MAP_CREATE, &a);
		if (e->fd < 0) {
			/* as without BTF */
			a.btf_fd = a.btf_key_type_id = a.btf_value_type_id = 0;
			e->fd = bpf(BPF_MAP_CREATE, &a);
		}
	} else {
		e->fd = bpf(BPF_MAP_CREATE, &a);
	}
	e->err = e->fd < 0 ? errno : 0;
	if (e->fd < 0)
		printf("K3BPF %s map %s type %u key %u value %u entries %u flags %#x: create failed: %s\n",
		       o->path, name, m.type, m.key_size, m.value_size, m.max_entries, m.map_flags,
		       strerror(e->err));
	return e;
}

/*
 * A program being linked: its section's instructions, then every ".text"
 * function it reaches (calls, callbacks), each appended once, as libbpf
 * does; func_info follows the same layout.
 */
struct textfn {
	Elf64_Addr off, size;
	int new_at;
	__u32 type_id;
};

struct link {
	struct obj *o;
	struct bpf_insn *insns;
	int total, cap;
	struct textfn fns[64];
	int nfns;
	struct mapent *maps;
	int *nmaps;
	char *why;
	size_t wlen;
};

static int link_fn(struct link *l, Elf64_Addr text_off);

/* The relocation of the instruction at r_offset of section sec, if any */
static const Elf64_Rel *find_rel(struct obj *o, int sec, Elf64_Addr r_offset)
{
	for (int r = 0; r < o->eh->e_shnum; r++) {
		if (o->sh[r].sh_type != SHT_REL || (int)o->sh[r].sh_info != sec)
			continue;
		const Elf64_Rel *rel = (const Elf64_Rel *)(o->data + o->sh[r].sh_offset);
		for (size_t i = 0; i < o->sh[r].sh_size / sizeof(*rel); i++)
			if (rel[i].r_offset == r_offset)
				return &rel[i];
	}
	return NULL;
}

/*
 * Fix the instructions [first, first + n) of the linked program, which are
 * the bytes [sec_off, sec_off + 8n) of section sec.
 */
static int fix_range(struct link *l, int sec, Elf64_Addr sec_off, int first, int n)
{
	struct obj *o = l->o;

	for (int k = 0; k < n; k++) {
		int idx = first + k;
		struct bpf_insn *in = &l->insns[idx];
		const Elf64_Rel *rel = find_rel(o, sec, sec_off + 8 * k);
		int is_call = in->code == (BPF_JMP | BPF_CALL) && in->src_reg == BPF_PSEUDO_CALL;

		if (!rel) {
			/* a call to a static function of the same .text: pc-relative */
			if (is_call && sec == o->s_text) {
				int to = link_fn(l, sec_off + 8 * (k + in->imm + 1));

				if (to < 0)
					return -1;
				l->insns[idx].imm = to - (idx + 1);
			}
			continue;
		}
		const Elf64_Sym *sy = &o->syms[ELF64_R_SYM(rel->r_info)];
		unsigned type = ELF64_R_TYPE(rel->r_info);

		if (type == R_BPF_64_64 && sy->st_shndx == o->s_maps) {
			struct mapent *m = map_for(o, l->maps, l->nmaps, o->str + sy->st_name);

			if (m->fd < 0)
				return snprintf(l->why, l->wlen, "map %s: %s", m->name,
						strerror(m->err)), -1;
			l->insns[idx].src_reg = BPF_PSEUDO_MAP_FD;
			l->insns[idx].imm = m->fd;
		} else if (type == R_BPF_64_64 && sy->st_shndx == o->s_text) {
			/* the address of a .text function: a callback */
			int to = link_fn(l, sy->st_value + in->imm);

			if (to < 0)
				return -1;
			l->insns[idx].src_reg = BPF_PSEUDO_FUNC;
			l->insns[idx].imm = to - (idx + 1);
		} else if (type == R_BPF_64_32 && sy->st_shndx == o->s_text && is_call) {
			int to = link_fn(l, sy->st_value + 8 * (in->imm + 1));

			if (to < 0)
				return -1;
			l->insns[idx].imm = to - (idx + 1);
		} else {
			return snprintf(l->why, l->wlen, "relocation type %u against '%s'", type,
					o->str + sy->st_name), -1;
		}
	}
	return 0;
}

/* The linked index of text offset text_off, appending its function once. */
static int link_fn(struct link *l, Elf64_Addr text_off)
{
	struct obj *o = l->o;
	struct textfn *f = NULL;

	for (int i = 0; i < l->nfns; i++)
		if (l->fns[i].off <= text_off && text_off < l->fns[i].off + l->fns[i].size)
			f = &l->fns[i];
	if (!f)
		return snprintf(l->why, l->wlen, "no .text function at %#lx",
				(unsigned long)text_off), -1;
	if (f->new_at < 0) {
		int n = f->size / 8;

		if (l->total + n > l->cap)
			return snprintf(l->why, l->wlen, "program too large"), -1;
		f->new_at = l->total;
		memcpy(l->insns + l->total, o->data + o->sh[o->s_text].sh_offset + f->off, f->size);
		l->total += n;
		if (fix_range(l, o->s_text, f->off, f->new_at, n) < 0)
			return -1;
	}
	return f->new_at + (text_off - f->off) / 8;
}

/* --- .BTF.ext func_info */
struct btf_ext_hdr {
	__u16 magic;
	__u8 version, flags;
	__u32 hdr_len, func_info_off, func_info_len, line_info_off, line_info_len;
};

/* func_info records of section name: {insn_off (bytes), type_id} */
static const __u32 *func_infos(struct obj *o, const char *name, __u32 *count)
{
	int s = find_sec(o, ".BTF.ext");

	*count = 0;
	if (s < 0 || !o->btf)
		return NULL;
	const unsigned char *e = o->data + o->sh[s].sh_offset;
	const struct btf_ext_hdr *h = (const struct btf_ext_hdr *)e;
	const unsigned char *p = e + h->hdr_len + h->func_info_off, *end = p + h->func_info_len;
	__u32 rec = *(const __u32 *)p;

	for (p += 4; p + 8 <= end;) {
		__u32 sec_name = ((const __u32 *)p)[0], n = ((const __u32 *)p)[1];

		if (rec == 8 && !strcmp(btf_str(o, sec_name), name)) {
			*count = n;
			return (const __u32 *)(p + 8);
		}
		p += 8 + n * rec;
	}
	return NULL;
}

static int load_obj(const char *path, int *loaded, int *chosen_n)
{
	struct obj o;
	struct mapent maps[128];
	int nmaps = 0, failed = 0;
	const char *license = "GPL";

	if (open_obj(&o, path) < 0) {
		printf("K3BPF %s FAIL cannot read the ELF object\n", path);
		return 1;
	}
	if (o.s_license >= 0)
		license = (const char *)o.data + o.sh[o.s_license].sh_offset;
	load_btf(&o);
	for (int sec = 0; sec < o.eh->e_shnum; sec++) {
		const Elf64_Shdr *sh = &o.sh[sec];
		const Elf64_Sym *fn = NULL;
		char def[160], why[1024] = "";
		struct aprog p;

		if (sh->sh_type != SHT_PROGBITS || !(sh->sh_flags & SHF_EXECINSTR) ||
		    sec == o.s_text || !sh->sh_size)
			continue;
		for (size_t i = 0; i < o.nsyms; i++)
			if (o.syms[i].st_shndx == sec && ELF64_ST_TYPE(o.syms[i].st_info) == STT_FUNC)
				fn = &o.syms[i];
		if (!fn)
			continue;
		snprintf(def, sizeof(def), "%s_def", o.str + fn->st_name);
		const Elf64_Sym *d = o.s_aprogs >= 0 ? find_sym(&o, o.s_aprogs, def) : NULL;
		if (!d) {
			printf("K3BPF %s %s: no program record %s\n", path, secname(&o, sec), def);
			continue;
		}
		memcpy(&p, o.data + o.sh[o.s_aprogs].sh_offset + d->st_value, sizeof(p));
		if (!chosen(p.min_kver, p.max_kver, p.min_ver, p.max_ver))
			continue;
		(*chosen_n)++;

		size_t n = sh->sh_size / 8;
		size_t ntext = o.s_text >= 0 ? o.sh[o.s_text].sh_size / 8 : 0;
		struct link l = { .o = &o, .maps = maps, .nmaps = &nmaps, .why = why,
				  .wlen = sizeof(why) };
		int ok = 1;

		l.cap = n + ntext;
		l.insns = calloc(l.cap, sizeof(*l.insns));
		memcpy(l.insns, o.data + sh->sh_offset, sh->sh_size);
		l.total = n;
		for (size_t i = 0; i < o.nsyms && o.s_text >= 0; i++) {
			const Elf64_Sym *y = &o.syms[i];

			if (y->st_shndx == o.s_text && ELF64_ST_TYPE(y->st_info) == STT_FUNC &&
			    l.nfns < 64)
				l.fns[l.nfns++] = (struct textfn){ y->st_value, y->st_size, -1, 0 };
		}
		if (fix_range(&l, sec, 0, 0, n) < 0)
			ok = 0;

		/* func_info: the section's records, then each appended function's */
		__u32 fi[2 * 65], nfi = 0, cnt;
		const __u32 *rec = func_infos(&o, secname(&o, sec), &cnt);
		for (__u32 k = 0; k < cnt && nfi < 65; k++, nfi++) {
			fi[2 * nfi] = rec[2 * k] / 8;
			fi[2 * nfi + 1] = rec[2 * k + 1];
		}
		const __u32 *trec = func_infos(&o, ".text", &cnt);
		int linked = 0;
		for (int pos = n; pos < l.total;) {	/* in the order they were appended */
			struct textfn *f = NULL;

			for (int i = 0; i < l.nfns; i++)
				if (l.fns[i].new_at == pos)
					f = &l.fns[i];
			if (!f)
				break;
			for (__u32 k = 0; k < cnt; k++)
				if (trec[2 * k] == f->off && nfi < 65) {
					fi[2 * nfi] = f->new_at;
					fi[2 * nfi + 1] = trec[2 * k + 1];
					nfi++;
				}
			linked++;
			pos += f->size / 8;
		}

		int fd = -1, with_fi = 0;
		__u32 jit = 0, xlat = 0;
		for (int attempt = 0; ok && fd < 0 && attempt < 2; attempt++) {
			union bpf_attr a = { 0 };

			a.prog_type = p.prog_type;
			a.expected_attach_type = p.attach_type;
			a.insns = (__u64)(uintptr_t)l.insns;
			a.insn_cnt = l.total;
			a.license = (__u64)(uintptr_t)license;
			a.log_buf = (__u64)(uintptr_t)vlog;
			a.log_size = sizeof(vlog);
			a.log_level = 1;
			a.kern_version = kver;
			snprintf(a.prog_name, sizeof(a.prog_name), "%s", o.str + fn->st_name);
			with_fi = attempt == 0 && nfi && o.btf_fd >= 0;
			if (with_fi) {
				a.prog_btf_fd = o.btf_fd;
				a.func_info_rec_size = 8;
				a.func_info = (__u64)(uintptr_t)fi;
				a.func_info_cnt = nfi;
			} else if (attempt == 0) {
				attempt = 1;	/* nothing to retry without */
			}
			vlog[0] = 0;
			fd = bpf(BPF_PROG_LOAD, &a);
			if (fd < 0) {
				int e = errno;
				char *t = vlog + strlen(vlog);
				/* the verifier's last lines say why */
				while (t > vlog && t[-1] == '\n')
					*--t = 0;
				for (int k = 0; k < 3 && t > vlog; k++)
					for (t--; t > vlog && t[-1] != '\n'; t--)
						;
				for (char *c = t; *c; c++)
					if (*c == '\n')
						*c = '|';
				size_t used = strlen(why);

				snprintf(why + used, sizeof(why) - used, "%sBPF_PROG_LOAD%s: %s; log: %.200s",
					 used ? " / " : "", with_fi ? " with func_info" : "",
					 strerror(e), t);
			}
		}
		if (ok && fd < 0)
			ok = 0;
		if (ok) {
			struct bpf_prog_info info;
			union bpf_attr a = { 0 };

			memset(&info, 0, sizeof(info));
			a.info.bpf_fd = fd;
			a.info.info_len = sizeof(info);
			a.info.info = (__u64)(uintptr_t)&info;
			if (bpf(BPF_OBJ_GET_INFO_BY_FD, &a) == 0) {
				jit = info.jited_prog_len;
				xlat = info.xlated_prog_len;
			}
			ok = jit != 0;
			if (!ok)
				snprintf(why, sizeof(why), "jited_prog_len 0");
		}
		printf("K3BPF %s %s type %u attach %u insns %d", path, secname(&o, sec),
		       p.prog_type, p.attach_type, l.total);
		if (linked)
			printf(" (%d .text functions)", linked);
		printf("%s: %s", with_fi ? " func_info" : "",
		       ok ? "ok" : p.optional ? "failed (optional)" : "FAIL");
		if (ok)
			printf(" jit %u xlat %u\n", jit, xlat);
		else
			printf(" %s\n", why);
		if (ok)
			(*loaded)++;
		else if (!p.optional)
			failed++;
		if (fd >= 0)
			close(fd);
		free(l.insns);
	}
	for (int i = 0; i < nmaps; i++)
		if (maps[i].fd >= 0)
			close(maps[i].fd);
	if (o.btf_fd >= 0)
		close(o.btf_fd);
	free(o.btf);
	free(o.data);
	return failed;
}

static int load_report(const char *path)
{
	int loaded = 0, chosen_n = 0;
	int f = load_obj(path, &loaded, &chosen_n);

	printf("K3BPF %s: %d of %d chosen programs loaded, %d mandatory failed "
	       "(kernel %#x, loader version %u)\n", path, loaded, chosen_n, f, kver, loader_ver);
	return f;
}

/* The API 37 netbpfload's object list for this kernel (see the top) */
static int load_netbpfload(const char *dir)
{
	static const char *const funcs[] = { "dscpPolicy@funcs.o", "netd@funcs.o" };
	static const char *const plain[] = { "dscpPolicy.o", "netd.o" };
	const int at_funcs = kver > 0x06060075 && loader_ver >= 3700;
	const char *list[] = { "offload.o", "test.o", "clatd.o",
			       (at_funcs ? funcs : plain)[0], (at_funcs ? funcs : plain)[1] };
	const char *stop = NULL;
	int failed = 0;

	for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++) {
		char path[512];
		int f;

		snprintf(path, sizeof(path), "%s/%s", dir, list[i]);
		f = load_report(path);
		if (f && !stop)
			stop = list[i];
		failed += f;
	}
	printf("K3BPF netbpfload (kernel %#x, loader version %u, %s objects): %s%s\n", kver,
	       loader_ver, at_funcs ? "@funcs" : "plain", stop ? "would fail at " : "all loaded",
	       stop ? stop : "");
	return failed;
}

int k3bpf_android(int argc, char **argv)
{
	struct utsname u;
	unsigned a = 0, b = 0, c = 0;
	const char *netbpfload = NULL;
	int failed = 0;

	uname(&u);
	sscanf(u.release, "%u.%u.%u", &a, &b, &c);
	kver = a << 24 | b << 16 | c;
	alarm(600);
	for (int i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--loader-version") && i + 1 < argc)
			loader_ver = strtoul(argv[++i], NULL, 0);
		else if (!strcmp(argv[i], "--netbpfload") && i + 1 < argc)
			netbpfload = argv[++i];
	}
	if (netbpfload)
		failed += load_netbpfload(netbpfload);
	for (int i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--loader-version") || !strcmp(argv[i], "--netbpfload")) {
			i++;
			continue;
		}
		failed += load_report(argv[i]);
	}
	printf("K3BPF android objects: %s\n", failed ? "FAILED" : "all ok");
	return failed > 125 ? 125 : failed;
}
