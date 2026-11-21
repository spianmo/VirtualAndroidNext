#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Spike M0: the Linux half of the x18 question, on the aarch64 build server.
#
#   tools/spikes/darwin-m0/linux-checks.sh --out <dir> [--iters N]
#
# Builds the x18 probe with gcc and with clang (both -ffixed-x18, so that no
# compiled code of the probe uses the register) and runs it: Linux preserves
# the register, Darwin does not (`m0 x18`). Then checks which compiler
# configurations allocate it (check_x18_codegen.py).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
out=
iters=1000000000
while [ $# -gt 0 ]; do
	case "$1" in
	--out) out=$2; shift 2 ;;
	--iters) iters=$2; shift 2 ;;
	*) echo "linux-checks.sh: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$out" ] || { echo "linux-checks.sh: --out is required" >&2; exit 2; }
mkdir -p "$out"
for cc in gcc clang-18; do
	command -v "$cc" >/dev/null 2>&1 || continue
	"$cc" -O2 -ffixed-x18 -Wall -Wextra -Werror -DM0_X18_MAIN \
		"$here/host/m0_x18.c" "$here/host/m0_x18.S" -lpthread -o "$out/x18probe-$cc"
	echo "== $cc: $("$cc" --version | head -1)"
	timeout 300 "$out/x18probe-$cc" --iters "$iters" </dev/null
done
timeout 300 python3 -I -B "$here/check_x18_codegen.py" --source "$here/kimage/work.c" </dev/null
