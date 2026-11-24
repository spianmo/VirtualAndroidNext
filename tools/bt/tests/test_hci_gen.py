# SPDX-License-Identifier: GPL-2.0-or-later
"""tools-bt-hci-gen and devices-bt-hci-table: tools/bt/hci_gen.py.

Without --pdl (tools-bt-hci-gen): the generator on made-up packet
definitions that use every construct it reads (enums of several widths,
structs, the custom fields Address and ClassOfDevice, fixed and
variable-length arrays, reserved, size and count fields, fixed values,
comments; Command Complete and Command Status replies, a command with
both, one without an index, one of the vendor group, one outside the
command groups): the exact table, the header with the source and the
input's SHA-256, the left-out opcodes on stderr; a reply whose size is not
whole bytes, one too long for an event, and input without the OpCode enum
fail.

With --pdl and --table (devices-bt-hci-table): the generator on the real
input, with the source label of the table's header, writes exactly the
table in the repository.

usage: test_hci_gen.py --gen <hci_gen.py> [--pdl <hci_packets.pdl> --table <hci_table.inc>]
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile

PDL = """little_endian_packets

custom_field Address : 48 "hci/"
custom_field ClassOfDevice : 24 "hci/"

enum Enable : 8 {
  DISABLED = 0x00,
  ENABLED = 0x01,
}

enum ErrorCode: 8 {
  SUCCESS = 0x00,
  UNKNOWN_HCI_COMMAND = 0x01,
}

// a comment with a brace {
enum OpCode : 16 {
  NONE = 0x0000,
  INQUIRY = 0x0401,
  RESET = 0x0C03,
  READ_LOCAL_NAME = 0x0C14,
  READ_CLASS_OF_DEVICE = 0x0C23,
  READ_BD_ADDR = 0x1009,
  READ_STORED = 0x0C0D,
  LE_READ_BUFFER_SIZE_V1 = 0x2002,
  BOTH = 0x2003,
  NO_INDEX = 0x2004,
  TYPO = 0x0291,
  LE_GET_VENDOR_CAPABILITIES = 0xFD53,
}

enum OpCodeIndex : 16 {
  INQUIRY = 0,
  RESET = 55,
  READ_LOCAL_NAME = 63,
  READ_CLASS_OF_DEVICE = 90,
  READ_BD_ADDR = 151,
  READ_STORED = 63,
  LE_READ_BUFFER_SIZE_V1 = 251,
  BOTH = 252,
  TYPO = 167,
}

struct Pair {
  a : 8,
  b : 16,
}

packet Command {
  op_code : OpCode,
  _size_(_payload_) : 8,
  _payload_,
}

packet Event {
  event_code : 8,
  _size_(_payload_) : 8,
  _payload_,
}

packet CommandComplete : Event (event_code = 0x0e) {
  num_hci_command_packets : 8,
  command_op_code : OpCode,
  _payload_,
}

packet CommandStatus : Event (event_code = 0x0f) {
  status : ErrorCode,
  num_hci_command_packets : 8,
  command_op_code : OpCode,
  _payload_,
}

packet InquiryStatus : CommandStatus (command_op_code = INQUIRY) {
}

packet ResetComplete : CommandComplete (command_op_code = RESET) {
  status : ErrorCode,
}

packet ReadLocalNameComplete : CommandComplete (command_op_code = READ_LOCAL_NAME) {
  status : ErrorCode,
  local_name : 8[248],
}

packet ReadClassOfDeviceComplete : CommandComplete (command_op_code = READ_CLASS_OF_DEVICE) {
  status : ErrorCode,
  class_of_device : ClassOfDevice,
}

packet ReadBdAddrComplete : CommandComplete (command_op_code = READ_BD_ADDR) {
  status : ErrorCode,
  bd_addr : Address,
}

packet ReadStoredComplete : CommandComplete (command_op_code = READ_STORED) {
  status : ErrorCode,
  _count_(keys) : 8,
  _reserved_ : 7,
  _fixed_ = 0x1 : 1,
  keys : Pair[],
  pairs : Pair[2],
}

packet LeReadBufferSizeV1Complete : CommandComplete (command_op_code = LE_READ_BUFFER_SIZE_V1) {
  status : ErrorCode,
  le_data_packet_length : 16,
  total_num_le_packets : 8,
}

packet BothComplete : CommandComplete (command_op_code = BOTH) {
  status : ErrorCode,
  x : 8,
}

packet BothStatus : CommandStatus (command_op_code = BOTH) {
}

packet NoIndexComplete : CommandComplete (command_op_code = NO_INDEX) {
  status : ErrorCode,
  enable : Enable,
}

packet TypoStatus : CommandStatus (command_op_code = TYPO) {
}

packet NoneComplete : CommandComplete (command_op_code = NONE) {
}

packet VendorCapsComplete : CommandComplete (command_op_code = LE_GET_VENDOR_CAPABILITIES) {
  status : ErrorCode,
  _payload_,
}
"""

TABLE = [
    '{0x0401, HciReply::Status, 0, 0, "INQUIRY"},',
    '{0x0c03, HciReply::Complete, 1, 55, "RESET"},',
    '{0x0c0d, HciReply::Complete, 9, 63, "READ_STORED"},',
    '{0x0c14, HciReply::Complete, 249, 63, "READ_LOCAL_NAME"},',
    '{0x0c23, HciReply::Complete, 4, 90, "READ_CLASS_OF_DEVICE"},',
    '{0x1009, HciReply::Complete, 7, 151, "READ_BD_ADDR"},',
    '{0x2002, HciReply::Complete, 4, 251, "LE_READ_BUFFER_SIZE_V1"},',
    '{0x2003, HciReply::Status, 0, 252, "BOTH"},',
    '{0x2004, HciReply::Complete, 2, -1, "NO_INDEX"},',
]

failures = 0


def check(what, ok, detail=""):
    global failures
    if ok:
        print(f"ok: {what}")
    else:
        failures += 1
        print(f"FAIL: {what}" + (f": {detail}" if detail else ""))


def run(gen, pdl, source):
    return subprocess.run([sys.executable, "-I", gen, "--source", source, pdl], capture_output=True,
                          text=True, stdin=subprocess.DEVNULL, timeout=120)


def synthetic(gen):
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "hci_packets.pdl")
        with open(path, "w", encoding="utf-8") as f:
            f.write(PDL)
        digest = hashlib.sha256(PDL.encode()).hexdigest()
        r = run(gen, path, "made-up packets")
        check("exit status 0", r.returncode == 0, r.stderr)
        lines = r.stdout.splitlines()
        check("SPDX first", lines[:1] == ["// SPDX-License-Identifier: GPL-2.0-or-later"], lines[:1])
        check("source in the header", "// Source: made-up packets" in lines)
        check("input digest in the header", f"// Input SHA-256: {digest}" in lines)
        body = [l for l in lines if not l.startswith("//")]
        check("the table", body == TABLE, "\n".join(body))
        check("left out on stderr", "left out TYPO 0x0291" in r.stderr and "left out NONE 0x0000" in r.stderr
              and "LE_GET_VENDOR" not in r.stderr, r.stderr)
        check("count on stderr", f"hci_gen: {len(TABLE)} commands" in r.stderr, r.stderr)
        for what, old, new in [
            ("a reply that is not whole bytes", "  enable : Enable,\n", "  enable : Enable,\n  odd : 3,\n"),
            ("a reply too long for an event", "  local_name : 8[248],", "  local_name : 8[252],"),
            ("no OpCode enum", "enum OpCode : 16", "enum OpCodes : 16"),
            ("an unknown type", "  x : 8,", "  x : Unknown,"),
        ]:
            with open(path, "w", encoding="utf-8") as f:
                f.write(PDL.replace(old, new, 1))
            r = run(gen, path, "made-up packets")
            check(f"fails on {what}", r.returncode == 1 and not r.stdout, r.stderr)
        r = run(gen, os.path.join(tmp, "missing.pdl"), "x")
        check("fails on a missing input", r.returncode == 1)


def regenerate(gen, pdl, table):
    with open(table, encoding="utf-8") as f:
        want = f.read()
    m = re.search(r"^// Source: (.*)$", want, re.M)
    if not m:
        check("the table names its source", False)
        return
    with open(pdl, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    check("the table is of this input", f"// Input SHA-256: {digest}" in want)
    r = run(gen, pdl, m.group(1))
    check("exit status 0", r.returncode == 0, r.stderr)
    check("the generator writes the table", r.stdout == want)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gen", required=True)
    ap.add_argument("--pdl")
    ap.add_argument("--table")
    a = ap.parse_args()
    if bool(a.pdl) != bool(a.table):
        ap.error("--pdl and --table go together")
    if a.pdl:
        regenerate(a.gen, a.pdl, a.table)
    else:
        synthetic(a.gen)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
