#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Busybox applet runs for the boot test. Prints the output of each case;
# make-test-rootfs.sh runs it natively on the build host with the rootfs's
# busybox (the expected output) and the guest's /init runs it again and
# compares. Every case is deterministic and independent of the host: no
# owners, process ids, host names, clocks, block counts or CPU counts.
#
#   busybox sh applets.sh <busybox> <empty scratch directory>
BB=$1
work=$2
[ -n "$BB" ] && [ -n "$work" ] || { echo "usage: applets.sh <busybox> <dir>" >&2; exit 2; }
export TZ=UTC LC_ALL=C
umask 022
cd "$work" || exit 1

case_() { echo "== $1"; }

case_ echo; $BB echo hello world
case_ printf; $BB printf '%d %s %x %05.2f %e\n' 42 str 255 3.14159 12345.678
case_ expr; $BB expr 6 \* 7; $BB expr length abcdef; $BB expr 17 % 5
case_ seq; $BB seq 1 3 20 | $BB paste -s -d,
case_ sort; $BB seq 1 50 | $BB sort -r | $BB head -n 5 | $BB paste -s -d' '
case_ sort-k; printf 'b 2\na 10\nc 1\n' | $BB sort -k2,2n
case_ uniq; printf 'b\na\nb\nc\na\n' | $BB sort | $BB uniq -c
case_ tr; echo Hello | $BB tr a-z A-Z; echo 'a  b   c' | $BB tr -s ' '
case_ cut; echo a:b:c:d | $BB cut -d: -f2,4; echo abcdef | $BB cut -c2-4
case_ sed; echo 'one two three' | $BB sed -e 's/two/2/' -e 's/^/>/'
case_ awk; $BB awk 'BEGIN { for (i = 1; i <= 5; i++) s += i * i; printf "%d %.6f %s\n", s, sqrt(s), substr("abcdef", 2, 3) }'
case_ grep; $BB seq 1 100 | $BB grep -c 7; $BB seq 1 30 | $BB grep -E '^(1|2)5$'
case_ wc; $BB seq 1 1000 | $BB wc
case_ head-tail; $BB seq 1 100 | $BB tail -n 3; $BB seq 1 100 | $BB head -c 10 | $BB od -c
$BB seq 1 5000 > f.txt
case_ md5sum; $BB md5sum f.txt
case_ sha1sum; $BB sha1sum f.txt
case_ sha256sum; $BB sha256sum f.txt
case_ sha512sum; $BB sha512sum f.txt
case_ sha3sum; $BB sha3sum f.txt
case_ base64; echo 'base64 text' | $BB base64; echo 'YmFzZTY0IHRleHQK' | $BB base64 -d
case_ od; printf 'ABC\001\377' | $BB od -An -tx1; printf '\000\000\000\000\000\000\360\077' | $BB od -An -tf8
case_ hexdump; printf 'ABC' | $BB hexdump -C; printf 'ABC' | $BB xxd
case_ gzip; $BB gzip -c f.txt > f.gz; $BB gunzip -c f.gz | $BB md5sum; $BB zcat f.gz | $BB wc -l
case_ bzip2; $BB bzip2 -c f.txt | $BB bunzip2 -c | $BB md5sum; $BB bzip2 -c f.txt | $BB md5sum
case_ tar; $BB mkdir -p d/sub; echo x > d/a; echo y > d/sub/b
$BB tar cf t.tar d; $BB tar tf t.tar | $BB sort; $BB rm -rf d; $BB tar xf t.tar; $BB cat d/a d/sub/b
case_ cpio; $BB find d | $BB sort | $BB cpio -o -H newc 2>/dev/null | $BB cpio -it 2>/dev/null | $BB sort
case_ dd; $BB dd if=/dev/zero bs=1k count=64 2>/dev/null | $BB md5sum
case_ cmp; $BB cp f.txt g.txt; echo extra >> g.txt; $BB cmp f.txt g.txt 2>&1; echo "status $?"
case_ diff; $BB diff f.txt g.txt; echo "status $?"
case_ find; $BB find d -type f | $BB sort; $BB ls -1 d; $BB ls -1R d
case_ stat; $BB touch -d '2020-02-03 04:05:06' d/a; $BB stat -c '%n %s %a %F %Y' d/a; $BB stat -c '%n %a %F' d/sub
case_ ln; $BB ln -s sub/b d/lnk; $BB readlink d/lnk; $BB cat d/lnk; $BB ln d/a d/hard; $BB stat -c '%h' d/a
case_ chmod; $BB chmod 640 d/a; $BB stat -c %a d/a; $BB chmod u+x,g-r d/a; $BB stat -c %a d/a
case_ mv-cp-rm; $BB cp -r d e; $BB mv e/a e/moved; $BB ls -1 e; $BB rm -r e; $BB ls -1
case_ truncate; $BB truncate -s 1000 h; $BB stat -c %s h; $BB truncate -s 10 h; $BB stat -c %s h
case_ basename; $BB basename /a/b/c.txt .txt; $BB dirname /a/b/c.txt
case_ test; $BB test 3 -lt 5 && echo yes; [ -d d ] && echo dir; $BB test -e nonexist || echo absent
case_ factor; $BB factor 1234567890 4294967297
case_ dc; echo '2 10 ^ p' | $BB dc
case_ bc; echo '2^64; scale=10; 4*a(1)' | $BB bc -l
case_ date; $BB date -u -d @0 '+%Y-%m-%d %H:%M:%S'; $BB date -u -d @1700000000
case_ cal; $BB cal 2 2024
case_ nl-fold; $BB seq 3 | $BB nl; echo abcdefghij | $BB fold -w 3
case_ rev-tac; echo abc | $BB rev; $BB seq 3 | $BB tac
case_ paste; $BB seq 1 3 > p1; $BB seq 2 4 > p2; $BB paste p1 p2
case_ xargs; $BB seq 1 5 | $BB xargs echo; $BB seq 1 6 | $BB xargs -n 2 echo
case_ yes; $BB yes ab | $BB head -n 3
case_ sh; $BB sh -c 'x=0; for i in $(seq 1 10); do x=$((x + i)); done; echo $x; f() { echo "args $#: $*"; }; f a b c'
case_ env; $BB env -i A=1 B=2 $BB env | $BB sort
case_ true-false; $BB true; echo $?; $BB false; echo $?
case_ sleep; $BB sleep 0.1; echo slept
case_ strings; printf 'abc\000defgh\000ij\000klmnop' | $BB strings
case_ tee; echo teed | $BB tee t1 > /dev/null; $BB cat t1
case_ uname; $BB uname -m
case_ hexdump-binary; $BB head -c 64 "$BB" | $BB od -An -tx1
case_ md5-binary; $BB md5sum < "$BB"
case_ unexpand; printf '        x\n' | $BB unexpand -a | $BB od -An -c; printf '\tx\n' | $BB expand | $BB od -An -c
case_ seq-float; $BB seq 0 0.25 1
case_ sort-u; printf '3\n1\n3\n2\n1\n' | $BB sort -un
echo "== end"
