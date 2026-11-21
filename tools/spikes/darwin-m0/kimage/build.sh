#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Spike M0: build the stand-in kernel images with the kernel's toolchain
# (gcc and GNU ld on the aarch64 Linux build server).
#
#   kimage/build.sh --out <dir> [--fill-mib N] [--link-base 0x...] [--cc gcc]
#
# Writes <dir>/kimage-fixed.elf (ET_EXEC at --link-base) and
# <dir>/kimage-pie.elf (ET_DYN, base 0), and checks what the Darwin loader
# requires: no segment both writable and executable, the executable segment
# 16 KiB aligned in the file and in memory, only R_AARCH64_RELATIVE dynamic
# relocations and none in a read-only segment, and no object except the
# deliberate work_x18.o allocating the platform register.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
out=
fill_mib=16
link_base=0x1000000000
cc=gcc
while [ $# -gt 0 ]; do
	case "$1" in
	--out) out=$2; shift 2 ;;
	--fill-mib) fill_mib=$2; shift 2 ;;
	--link-base) link_base=$2; shift 2 ;;
	--cc) cc=$2; shift 2 ;;
	*) echo "build.sh: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$out" ] || { echo "build.sh: --out is required" >&2; exit 2; }
mkdir -p "$out"
case "$(uname -s)/$(uname -m)" in
Linux/aarch64) ;;
*) echo "build.sh: needs an aarch64 Linux host (gcc and GNU ld)" >&2; exit 2 ;;
esac

fill_words=$((fill_mib * 1024 * 1024 / 4))
base_flags="-O2 -std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector \
 -fno-asynchronous-unwind-tables -fno-unwind-tables -mgeneral-regs-only \
 -mbranch-protection=none -mno-outline-atomics -fno-omit-frame-pointer \
 -fno-common -fvisibility=hidden -Wall -Wextra -Werror -I$here"
link_flags="-nostdlib -nostartfiles -Wl,--build-id=none -Wl,-z,max-page-size=0x4000 \
 -Wl,-z,common-page-size=0x4000 -Wl,-z,separate-code -Wl,-z,noexecstack \
 -Wl,-e,m0_kimage_entry -Wl,--no-undefined"

build_variant() {
	name=$1 pic=$2 link=$3
	obj="$out/obj-$name"
	mkdir -p "$obj"
	# shellcheck disable=SC2086
	{
		$cc $base_flags $pic -ffixed-x18 -c "$here/kimage.c" -o "$obj/kimage.o"
		$cc $base_flags $pic -ffixed-x18 -DM0_WORK_NAME=m0_work_fixed -c "$here/work.c" -o "$obj/work_fixed.o"
		$cc $base_flags $pic -DM0_WORK_NAME=m0_work_x18 -c "$here/work.c" -o "$obj/work_x18.o"
		$cc $pic -c "$here/abi.S" -o "$obj/abi.o"
		$cc $pic -DM0_FILL_WORDS=$fill_words -c "$here/fill.S" -o "$obj/fill.o"
		$cc $link_flags $link -o "$out/kimage-$name.elf" \
			"$obj/kimage.o" "$obj/work_fixed.o" "$obj/work_x18.o" "$obj/abi.o" "$obj/fill.o"
	}
	for o in kimage work_fixed abi; do
		if objdump -d "$obj/$o.o" | grep -Eq '[^a-z0-9_][xw]18([^0-9]|$)'; then
			echo "build.sh: $o.o ($name) allocates the platform register" >&2
			exit 1
		fi
	done
	if ! objdump -d "$obj/work_x18.o" | grep -Eq '[^a-z0-9_][xw]18([^0-9]|$)'; then
		echo "build.sh: work_x18.o ($name) does not use the platform register; the negative control is void" >&2
		exit 1
	fi
	python3 -I -B - "$out/kimage-$name.elf" <<'EOF'
import struct, sys
path = sys.argv[1]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "not ELF64 LE"
e_type, e_machine = struct.unpack_from("<HH", d, 16)
e_entry, e_phoff, e_shoff = struct.unpack_from("<QQQ", d, 24)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
assert e_machine == 183, "not aarch64"
PAGE = 0x4000
dyn = None
loads = []
for i in range(e_phnum):
    p_type, p_flags, p_offset, p_vaddr, _, p_filesz, p_memsz, p_align = \
        struct.unpack_from("<IIQQQQQQ", d, e_phoff + i * e_phentsize)
    if p_type == 1:
        loads.append((p_flags, p_offset, p_vaddr, p_filesz, p_memsz))
        if p_flags & 1:
            assert not p_flags & 2, "writable and executable segment"
            assert p_offset % PAGE == 0 and p_vaddr % PAGE == 0, "executable segment not 16 KiB aligned"
    elif p_type == 2:
        dyn = (p_offset, p_filesz)
rel_types = {}
textrel = 0
if dyn:
    tags = {}
    for off in range(dyn[0], dyn[0] + dyn[1], 16):
        tag, val = struct.unpack_from("<qQ", d, off)
        if tag == 0:
            break
        tags[tag] = val
    assert 22 not in tags and not (tags.get(30, 0) & 4), "DT_TEXTREL"
    rela, relasz = tags.get(7), tags.get(8, 0)
    if rela is not None:
        def v2o(v):
            for fl, off, va, fs, ms in loads:
                if va <= v < va + fs:
                    return off + v - va
            raise SystemExit("rela outside the file")
        ro = v2o(rela)
        for off in range(ro, ro + relasz, 24):
            r_offset, r_info, _ = struct.unpack_from("<QQq", d, off)
            t = r_info & 0xffffffff
            rel_types[t] = rel_types.get(t, 0) + 1
            seg = [l for l in loads if l[2] <= r_offset < l[2] + l[4]]
            if not seg or not seg[0][0] & 2:
                textrel += 1
    assert 35 not in tags, "DT_RELR is not handled by the spike loader"
assert set(rel_types) <= {1027}, f"dynamic relocations other than RELATIVE: {rel_types}"
assert textrel == 0, f"{textrel} relocations in read-only segments"
print(f"{path}: type={e_type} entry={e_entry:#x} relative={rel_types.get(1027, 0)}")
for fl, off, va, fs, ms in loads:
    f = ("R" if fl & 4 else "-") + ("W" if fl & 2 else "-") + ("X" if fl & 1 else "-")
    print(f"  LOAD {f} off={off:#x} vaddr={va:#x} filesz={fs:#x} memsz={ms:#x}")
EOF
}

build_variant fixed "-fno-pie -mcmodel=small" "-no-pie -static -Wl,-Ttext-segment=$link_base"
build_variant pie "-fPIE" "-static-pie -Wl,-z,text"
echo "build.sh: $(${cc} --version | head -1), $(ld --version | head -1)"
