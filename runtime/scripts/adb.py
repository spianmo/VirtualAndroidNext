#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A minimal adb client for the runtime's adb forward (runtime/README.md).

The runtime forwards a host TCP port to the guest's adbd on vsock port 5555
(adb.forward, "van-rt: adb: listening on <host>:<port> -> ..."). This client
speaks the adb transport protocol on that port directly (no adb server, no
authentication: the stock images set ro.adb.secure=0), so the build server
needs no Android SDK.

    adb.py --port N shell '<command>'            run a command, print its output
    adb.py --port N service <name>               open a service (root:, unroot:), print its answer
    adb.py --port N push <file> <guest path>     copy a file (mode 0755) to the guest
    adb.py --port N [--timeout S] wait-boot      poll sys.boot_completed until 1 (within S)
    adb.py --runtime-log <runtime.log> ...       take the port from the runtime's log

Every operation is bounded (--timeout, default 30 s; per-connection 20 s).
Exit status: 0 on success, 1 on a protocol or connection error, 2 on usage,
3 when wait-boot times out.
"""
from __future__ import annotations

import argparse
import re
import socket
import struct
import sys
import time

A_CNXN = 0x4E584E43
A_OPEN = 0x4E45504F
A_OKAY = 0x59414B4F
A_CLSE = 0x45534C43
A_WRTE = 0x45545257
A_AUTH = 0x48545541
A_VERSION = 0x01000001
MAX_PAYLOAD = 256 * 1024
# the sync protocol's largest DATA chunk
SYNC_DATA_MAX = 64 * 1024


class AdbError(Exception):
    pass


def message(command: int, arg0: int, arg1: int, data: bytes = b"") -> bytes:
    """One adb message: the 24-byte header, then the payload."""
    checksum = sum(data) & 0xFFFFFFFF
    return struct.pack("<6I", command, arg0, arg1, len(data), checksum, command ^ 0xFFFFFFFF) + data


def parse_header(header: bytes) -> tuple[int, int, int, int]:
    command, arg0, arg1, length, _checksum, magic = struct.unpack("<6I", header)
    if magic != command ^ 0xFFFFFFFF:
        raise AdbError("bad message magic")
    if length > MAX_PAYLOAD:
        raise AdbError("message too long")
    return command, arg0, arg1, length


class Connection:
    def __init__(self, host: str, port: int, deadline: float):
        self.deadline = deadline
        timeout = max(0.1, min(20.0, deadline - time.monotonic()))
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.max_payload = 4096

    def close(self) -> None:
        self.sock.close()

    def _recv_exact(self, n: int) -> bytes:
        out = bytearray()
        while len(out) < n:
            left = self.deadline - time.monotonic()
            if left <= 0:
                raise AdbError("timed out")
            self.sock.settimeout(min(left, 20.0))
            try:
                chunk = self.sock.recv(n - len(out))
            except socket.timeout as e:
                raise AdbError("timed out") from e
            if not chunk:
                raise AdbError("connection closed")
            out += chunk
        return bytes(out)

    def send(self, command: int, arg0: int, arg1: int, data: bytes = b"") -> None:
        self.sock.sendall(message(command, arg0, arg1, data))

    def recv(self) -> tuple[int, int, int, bytes]:
        command, arg0, arg1, length = parse_header(self._recv_exact(24))
        return command, arg0, arg1, self._recv_exact(length) if length else b""

    def connect(self) -> str:
        self.send(A_CNXN, A_VERSION, MAX_PAYLOAD, b"host::\0")
        while True:
            command, _a0, a1, data = self.recv()
            if command == A_CNXN:
                # the smaller of the two maximum payloads (4096 for an old adbd)
                self.max_payload = max(4096, min(MAX_PAYLOAD, a1))
                return data.decode("utf-8", "replace").rstrip("\0")
            if command == A_AUTH:
                raise AdbError("the device wants authentication (ro.adb.secure=1)")

    def push(self, data: bytes, path: str, mode: int) -> None:
        """The sync service's SEND: the file in DATA chunks, then DONE; the
        device answers OKAY, or FAIL with a message."""
        local = 2
        self.send(A_OPEN, local, 0, b"sync:\0")
        remote = 0
        while not remote:
            command, arg0, arg1, _data = self.recv()
            if command == A_OKAY and arg1 == local:
                remote = arg0
            elif command == A_CLSE:
                raise AdbError("the device refused the sync service")
        name = f"{path},{mode}".encode()
        stream = bytearray(b"SEND" + struct.pack("<I", len(name)) + name)
        for i in range(0, len(data), SYNC_DATA_MAX):
            chunk = data[i:i + SYNC_DATA_MAX]
            stream += b"DATA" + struct.pack("<I", len(chunk)) + chunk
        stream += b"DONE" + struct.pack("<I", int(time.time()))
        reply = bytearray()
        for i in range(0, len(stream), self.max_payload):
            self.send(A_WRTE, local, remote, bytes(stream[i:i + self.max_payload]))
            # each write waits for the device's OKAY (adb's flow control)
            while True:
                command, arg0, arg1, payload = self.recv()
                if command == A_OKAY and arg1 == local:
                    break
                if command == A_WRTE and arg1 == local:
                    reply += payload
                    self.send(A_OKAY, local, arg0)
                elif command == A_CLSE:
                    raise AdbError("the device closed the sync service during the transfer")
        while len(reply) < 8:
            command, arg0, arg1, payload = self.recv()
            if command == A_WRTE and arg1 == local:
                reply += payload
                self.send(A_OKAY, local, arg0)
            elif command == A_CLSE:
                raise AdbError("the device closed the sync service before its answer")
        status, length = bytes(reply[:4]), struct.unpack("<I", reply[4:8])[0]
        if status != b"OKAY":
            raise AdbError(f"push {path}: {bytes(reply[8:8 + length]).decode('utf-8', 'replace')}")
        self.send(A_WRTE, local, remote, b"QUIT" + struct.pack("<I", 0))
        self.send(A_CLSE, local, remote)

    def shell(self, cmd: str) -> bytes:
        return self.service("shell:" + cmd)

    def service(self, name: str) -> bytes:
        """A service's stream (shell:<command>, root:, ...) until the device closes it"""
        local = 1
        self.send(A_OPEN, local, 0, name.encode() + b"\0")
        out = bytearray()
        remote = 0
        while True:
            command, arg0, arg1, data = self.recv()
            if command == A_OKAY and arg1 == local:
                remote = arg0
            elif command == A_WRTE and arg1 == local:
                out += data
                self.send(A_OKAY, local, arg0)
            elif command == A_CLSE and arg1 in (local, 0):
                if remote:
                    self.send(A_CLSE, local, remote)
                return bytes(out)


def shell(host: str, port: int, cmd: str, timeout: float) -> bytes:
    conn = Connection(host, port, time.monotonic() + timeout)
    try:
        conn.connect()
        return conn.shell(cmd)
    finally:
        conn.close()


def service(host: str, port: int, name: str, timeout: float) -> bytes:
    conn = Connection(host, port, time.monotonic() + timeout)
    try:
        conn.connect()
        return conn.service(name)
    finally:
        conn.close()


def push(host: str, port: int, data: bytes, path: str, timeout: float) -> None:
    conn = Connection(host, port, time.monotonic() + timeout)
    try:
        conn.connect()
        conn.push(data, path, 0o100755)
    finally:
        conn.close()


def port_from_log(path: str) -> int:
    pattern = re.compile(r"^van-rt: adb: listening on [^:]+:(\d+) -> ")
    port = 0
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = pattern.match(line)
            if m:
                port = int(m.group(1))  # the last boot's
    if not port:
        raise AdbError(f"no adb line in {path}")
    return port


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--runtime-log", help="read the port from the runtime's log")
    ap.add_argument("--timeout", type=float, default=30.0)
    sub = ap.add_subparsers(dest="op", required=True)
    sp = sub.add_parser("shell")
    sp.add_argument("command")
    vp = sub.add_parser("service")
    vp.add_argument("name")
    pp = sub.add_parser("push")
    pp.add_argument("file")
    pp.add_argument("path")
    wp = sub.add_parser("wait-boot")
    wp.add_argument("--interval", type=float, default=5.0)
    args = ap.parse_args()
    try:
        port = args.port or (port_from_log(args.runtime_log) if args.runtime_log else 0)
        if not port:
            print("adb.py: --port or --runtime-log is required", file=sys.stderr)
            return 2
        if args.op == "shell":
            sys.stdout.buffer.write(shell(args.host, port, args.command, args.timeout))
            return 0
        if args.op == "service":
            sys.stdout.buffer.write(service(args.host, port, args.name, args.timeout))
            return 0
        if args.op == "push":
            with open(args.file, "rb") as f:
                data = f.read()
            push(args.host, port, data, args.path, args.timeout)
            return 0
        start = time.monotonic()
        deadline = start + args.timeout
        last = ""
        while time.monotonic() < deadline:
            try:
                value = shell(args.host, port, "getprop sys.boot_completed",
                              min(20.0, max(1.0, deadline - time.monotonic()))).decode().strip()
            except (OSError, AdbError) as e:
                value = f"({e})"
            if value != last:
                print(f"adb.py: {time.monotonic() - start:.0f} s: sys.boot_completed={value}", flush=True)
                last = value
            if value == "1":
                return 0
            time.sleep(min(args.interval, max(0.0, deadline - time.monotonic())))
        print(f"adb.py: sys.boot_completed is not 1 after {args.timeout:.0f} s", file=sys.stderr)
        return 3
    except (OSError, AdbError) as e:
        print(f"adb.py: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
