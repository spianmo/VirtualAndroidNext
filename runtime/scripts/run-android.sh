#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Boot a prepared Android instance (vanimg prepare) with the board kernel on
# an aarch64 Linux host (runtime/README.md, "Running Android").
#
#   run-android.sh --kernel <linux> --vm <instance dir> --logs <dir>
#                  [--mode engine|ptrace|seccomp] [--mem MiB] [--timeout S]
#                  [--adb-port N] [--extensions "<names>"] [--ext <name>.<key>=<value>]...
#                  [--append "<kernel arguments>"] [--max-reboots N] [--stdin]
#                  [--launcher <van-kernel> [--host-page N] [--vcpus N]]
#
# --launcher runs a freestanding kernel image (kernel/config/
# freestanding.fragment) with the runtime's launcher, which has the device
# runtime and its Android extension linked in (engine mode only; the
# kernel's log goes to its standard error, kernel.log); --host-page
# (default 16384) is the launcher's host page size, --vcpus (default 1)
# the vCPUs it offers the kernel.
#
# The instance's boot.json gives the board, the command line and the
# initrd; this script writes the runtime's option file (<logs>/vanrt.conf):
# hvc0 (the kernel and init console) to <logs>/console.log, hvc1 (the
# stock emulator's logcat port) to <logs>/logcat.log, the other ports
# dropped, the runtime's log to <logs>/runtime.log, and the adb forward
# 127.0.0.1:<port> -> guest vsock 5555 (port 0, the default, picks a free
# one; runtime.log names it). The logs are emptied first and then appended
# to, so a guest reboot (UML re-executes itself) keeps the earlier boots;
# after --max-reboots reboots (default 0) the script stops the kernel and
# exits 3. The kernel runs under timeout (default 3600 s)
# with its scratch files (physical memory, umid directory) in
# <logs>/scratch, which the script removes afterwards. --stdin copies this
# script's stdin, a pipe or a file, to hvc0 (the console shell of a
# debuggable image); otherwise the kernel reads nothing. SIGTERM, SIGINT or
# SIGHUP to the script stop the kernel (SIGTERM; timeout sends SIGKILL 30 s
# later), wait for it, remove the scratch files and exit 128 + the signal.
# The exit status is otherwise the kernel's (124 when the timeout stopped
# it, 3 after too many reboots).
set -euo pipefail
export LC_ALL=C
usage="usage: run-android.sh --kernel <linux> --vm <dir> --logs <dir> [--mode engine|ptrace|seccomp]
       [--mem MiB] [--timeout S] [--adb-port N] [--extensions \"<names>\"] [--ext <name>.<key>=<value>]...
       [--append \"<kernel arguments>\"] [--max-reboots N] [--stdin]
       [--launcher <van-kernel> [--host-page N] [--vcpus N]]"
kernel= vm= logs= mode=engine mem= timeout_s=3600 adb_port=0 extensions= append= stdin=0 max_reboots=0
launcher= host_page=16384 vcpus=1
ext_opts=()
while [ $# -gt 0 ]; do
	case $1 in
	--kernel) kernel=$2; shift 2 ;;
	--vm) vm=$2; shift 2 ;;
	--logs) logs=$2; shift 2 ;;
	--mode) mode=$2; shift 2 ;;
	--mem) mem=$2; shift 2 ;;
	--timeout) timeout_s=$2; shift 2 ;;
	--adb-port) adb_port=$2; shift 2 ;;
	--extensions) extensions=$2; shift 2 ;;
	--ext) ext_opts+=("$2"); shift 2 ;;
	--append) append=$2; shift 2 ;;
	--max-reboots) max_reboots=$2; shift 2 ;;
	--stdin) stdin=1; shift ;;
	--launcher) launcher=$2; shift 2 ;;
	--host-page) host_page=$2; shift 2 ;;
	--vcpus) vcpus=$2; shift 2 ;;
	*) echo "run-android: unknown argument $1" >&2; echo "$usage" >&2; exit 2 ;;
	esac
done
[ -n "$kernel" ] && [ -n "$vm" ] && [ -n "$logs" ] || { echo "$usage" >&2; exit 2; }
case $mode in engine|ptrace|seccomp) ;; *) echo "run-android: --mode is engine, ptrace or seccomp" >&2; exit 2 ;; esac
case $timeout_s in ''|*[!0-9]*) echo "run-android: --timeout takes seconds" >&2; exit 2 ;; esac
case $adb_port in ''|*[!0-9]*) echo "run-android: --adb-port takes a number" >&2; exit 2 ;; esac
case $max_reboots in ''|*[!0-9]*) echo "run-android: --max-reboots takes a number" >&2; exit 2 ;; esac
case $host_page in ''|*[!0-9]*) echo "run-android: --host-page takes a number" >&2; exit 2 ;; esac
case $vcpus in ''|*[!0-9]*|0) echo "run-android: --vcpus takes a number of at least 1" >&2; exit 2 ;; esac
if [ -n "$launcher" ]; then
	[ "$mode" = engine ] || { echo "run-android: the freestanding kernel runs userspace on the engine only" >&2; exit 2; }
	[ -x "$launcher" ] || { echo "run-android: no launcher at $launcher" >&2; exit 2; }
	[ -f "$kernel" ] || { echo "run-android: no kernel at $kernel" >&2; exit 2; }
	launcher=$(cd "$(dirname "$launcher")" && pwd)/$(basename "$launcher")
else
	[ -x "$kernel" ] || { echo "run-android: no kernel at $kernel" >&2; exit 2; }
fi
[ -f "$vm/boot.json" ] || { echo "run-android: no boot.json in $vm (run vanimg prepare)" >&2; exit 2; }
kernel=$(cd "$(dirname "$kernel")" && pwd)/$(basename "$kernel")
vm=$(cd "$vm" && pwd)
mkdir -p "$logs"
logs=$(cd "$logs" && pwd)

# boot.json: guest RAM, the command line and the initrd
read_boot() {
	timeout 60 python3 -I -B -c '
import json, sys
d = json.load(open(sys.argv[1]))
if d.get("format") != 2:
    sys.exit("run-android: boot.json format %r, expected 2" % d.get("format"))
initrd = d.get("initrd") or {}
print(d["ram_mib"])
print(d["kernel_cmdline"])
print(initrd.get("path", ""))
' "$vm/boot.json" </dev/null
}
boot=$(read_boot)
ram_mib=$(sed -n 1p <<<"$boot")
cmdline=$(sed -n 2p <<<"$boot")
initrd=$(sed -n 3p <<<"$boot")
[ -n "$mem" ] || mem=$ram_mib
case $mem in ''|*[!0-9]*) echo "run-android: --mem takes MiB" >&2; exit 2 ;; esac

scratch=$logs/scratch
rm -rf "$scratch"
mkdir -p "$scratch/tmp" "$scratch/uml"
{
	echo "format = 1"
	echo "boot_json = $vm/boot.json"
	echo "console.hvc0 = append:$logs/console.log"
	echo "console.hvc1 = append:$logs/logcat.log"
	if [ "$stdin" -eq 1 ]; then echo "console.input = stdin"; else echo "console.input = none"; fi
	echo "adb.forward = 127.0.0.1:$adb_port"
	echo "log = append:$logs/runtime.log"
	[ -z "$extensions" ] || echo "extensions = $extensions"
	for o in ${ext_opts[@]+"${ext_opts[@]}"}; do  # bash 3.2: an empty array is unset
		case $o in
		*=*) echo "ext.${o%%=*} = ${o#*=}" ;;
		*) echo "run-android: --ext takes <name>.<key>=<value>" >&2; exit 2 ;;
		esac
	done
} >"$logs/vanrt.conf"

if [ -n "$launcher" ]; then
	# the freestanding kernel: no host-file consoles; its log is the
	# launcher's standard error
	# shellcheck disable=SC2206
	args=("umlmode=$mode" "mem=${mem}M" "vanrt=$logs/vanrt.conf" console=hvc0 $cmdline $append)
else
	# shellcheck disable=SC2206
	args=("umlmode=$mode" "mem=${mem}M" "vanrt=$logs/vanrt.conf" "uml_dir=$scratch/uml"
	      con0=null con=null stderr=1 console=stderr console=hvc0 $cmdline $append)
fi
[ -z "$initrd" ] || args=("initrd=$initrd" "${args[@]}")
run=("$kernel")
[ -z "$launcher" ] || run=("$launcher" --host-page "$host_page" --vcpus "$vcpus" "$kernel")
echo "run-android: timeout ${timeout_s}s: ${run[*]} ${args[*]}" | tee "$logs/command.txt"
: >"$logs/console.log"
: >"$logs/logcat.log"
: >"$logs/runtime.log"
start=$(date +%s)
# Each boot of the kernel logs one board line; a reboot is a second one.
boots() { grep -c '^van-rt: board: ' "$logs/runtime.log" || true; }
# A signal to the script stops the kernel too (it would run on until its
# timeout) and removes the scratch files.
pid=
on_signal() {
	set +e
	trap '' TERM INT HUP
	echo "run-android: $1: stopping the kernel" >>"$logs/command.txt"
	if [ -n "$pid" ]; then
		kill -TERM "$pid" 2>/dev/null
		wait "$pid" 2>/dev/null
	fi
	rm -rf "$scratch"
	exit "$2"
}
trap 'on_signal SIGTERM 143' TERM
trap 'on_signal SIGINT 130' INT
trap 'on_signal SIGHUP 129' HUP
set +e
# bash gives a background command /dev/null as its stdin: --stdin passes
# the script's own stdin explicitly (fd 3), which the kernel gets as its 0.
if [ "$stdin" -eq 1 ]; then
	exec 3<&0
else
	exec 3</dev/null
fi
(ulimit -c 0; TMPDIR=$scratch/tmp exec timeout -k 30 "$timeout_s" "${run[@]}" "${args[@]}" \
	<&3 3<&- >"$logs/kernel.log" 2>&1) &
pid=$!
exec 3<&-
rebooted=0
while kill -0 "$pid" 2>/dev/null; do
	if [ "$(boots)" -gt $((max_reboots + 1)) ]; then
		echo "run-android: the guest rebooted $(($(boots) - 1)) times; stopping the kernel" |
			tee -a "$logs/command.txt"
		rebooted=1
		kill -TERM "$pid" 2>/dev/null
		break
	fi
	sleep 1
done
wait "$pid"
rc=$?
set -e
[ "$rebooted" -eq 0 ] || rc=3
echo "run-android: kernel exited with status $rc after $(($(date +%s) - start)) s" | tee -a "$logs/command.txt"
rm -rf "$scratch"
exit "$rc"
