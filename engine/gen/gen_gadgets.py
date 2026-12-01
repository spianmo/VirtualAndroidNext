#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate the A64 gadget bank.

One source produces the assembly for Mach-O (Darwin) and ELF (Linux): the
emitted file is preprocessed by the C preprocessor, and a few macros at its top
handle symbol naming and sections.

Outputs (into --out):
  gadgets.S          the bank: van_enter, the shared tails and every gadget
  van_offsets.h      layout constants shared by the asm and the C++ side
  van_unit_abi.h     the region ABI of native units (register map, offsets, tails)
  gadget_list.inc    VAN_G(name) for every gadget, in bank order
  gadget_tables.inc  C++ lookup tables for the gadget families
  fp_tables.inc      FP/SIMD stub keys and per-form passthrough descriptors

Register plan (pinned, identical on both hosts):
  x20 van_cpu_state*  x21 stream cursor (after the current pair)
  x22 operand word    x23 read TLB   x24 write TLB  x25 van_cpu (vCPU block)
  x26 budget          x27 block stream base         x28 indirect table
  x29 frame pointer of van_enter (never written by gadgets)
  x16 next gadget; x0-x15, x17, x19, x30 scratch. x18 is never named.
  x19 also carries a result forward: a producer gadget (Bank.producers)
  leaves its result in x19 on every path, and a forward variant (_f,
  Bank.forwards) of a consumer takes its first source from x19; the
  translator chains them only between adjacent instructions.
Guest NZCV lives in the host NZCV while the stream runs: a gadget that is not
declared flag-setting contains no flag-setting instruction (checked here).

FP and Advanced SIMD instructions run as the host instruction: a family
gadget loads the guest V registers into host v0..v5 (and a general register
into x9), calls a stub `<instruction with renamed registers>; ret` from the
stub table (van_fp_stubs, 8 bytes per stub, index in operand bits 47:32), and
stores the results back. gen/a64_fpsimd.py lists the forms and their valid
encodings; there is one stub per valid encoding (registers excluded).

The generator checks its own output: no x18, no flag writes outside
flag-setting gadgets (helper calls restore NZCV through a tagged msr), stubs
that write NZCV are reached only from flag-setting families, and every gadget
name is unique. --check runs only these checks.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import a64_fpsimd  # noqa: E402

# ---------------------------------------------------------------------------
# Layout constants. The C++ side static_asserts its structs against these.
# ---------------------------------------------------------------------------
ST = {  # van_cpu_state (x20)
    "ST_X0": 0x000, "ST_SP": 0x0F8, "ST_PC": 0x100, "ST_PSTATE": 0x108,
    "ST_ZERO": 0x110, "ST_SINK": 0x118, "ST_TPIDR": 0x120,
    "ST_TPIDRRO": 0x128,
    # exclusive monitor: untagged VA, host address, size in bytes (0: open),
    # the value(s) LDXR/LDXP observed
    "ST_MON_VA": 0x130, "ST_MON_HOST": 0x138, "ST_MON_SIZE": 0x140,
    "ST_MON_VAL": 0x148, "ST_V": 0x200,
    # struct user_fpsimd_state order after the V registers
    "ST_FPSR": 0x400, "ST_FPCR": 0x404, "ST_SIZE": 0x410,
}
SLOT = {"SLOT_SP": 31, "SLOT_PC": 32, "SLOT_PSTATE": 33, "SLOT_ZERO": 34,
        "SLOT_SINK": 35}
VC = {  # van_cpu asm block (x25)
    "VC_PENDING": 0x00, "VC_RING_TOP": 0x04, "VC_RTLB": 0x08,
    "VC_WTLB": 0x10, "VC_BUDGET": 0x18, "VC_ITAB": 0x20,
    "VC_EXIT_CURSOR": 0x28, "VC_EXIT_BLOCK": 0x30, "VC_EXIT_LINK": 0x38,
    "VC_EXIT_RAW": 0x40, "VC_NZCV_SPILL": 0x48, "VC_STATE": 0x50,
    "VC_PRE_ENV": 0x58, "VC_RING": 0x80, "VC_ASM_SIZE": 0x800,
}
LK = {  # Link record
    "LK_GADGET": 0x00, "LK_OP": 0x08, "LK_PC": 0x10, "LK_SELF": 0x18,
    "LK_NINSN": 0x20, "LK_SIZE": 0x50,
}
REC = {  # call records
    "BL_RET_PC": 0x00, "BL_RET_LINK": 0x08, "BL_LINK": 0x10,
    "BLR_RET_PC": 0x00, "BLR_RET_LINK": 0x08, "BLR_RN": 0x10,
}
GEOM = {
    "RING_ENTRIES": 16, "ITAB_ENTRIES": 16384, "ITAB_BITS": 14, "TLB_BITS": 13,
    "TLB_ENTRIES": 8192,
}
CODE = {  # values returned in w0 to van_enter's caller
    "VC_EXIT_INSN": 16,    # vcpu->exit_raw describes an instruction exit
    "VC_EXIT_RESOLVE": 17, # vcpu->exit_link is an unresolved link
    "VC_EXIT_INDIRECT": 18,# state->pc is an indirect target not in the table
    "VC_EXIT_DISPATCH": 19,# state->pc is set; continue in the dispatcher
    "VC_EXIT_PENDING": 20, # pending bits at a transition; state->pc = target
    "VC_EXIT_BUDGET": 21,  # budget exhausted at a transition
    "VC_EXIT_PCALIGN": 22, # state->pc is a misaligned branch target
    "VC_EXIT_HELPER": 23,  # a helper filled vcpu's exit record
    "VC_EXIT_SPALIGN": 24, # state->pc is a load/store whose SP base is misaligned
    "VC_EXIT_SPALIGN_AT": 25,  # the entry before the cursor is such a load/store
    "VC_EXIT_RGN_STEP": 26,    # region code: run the instruction at state->pc on gadgets (exit block)
    "VC_EXIT_RGN_POLL": 27,    # region code: pending bits or budget at a poll; state->pc = next
    "VC_EXIT_RGN_RESOLVE": 28, # vcpu->exit_link is an unresolved exit link to an exit block (key mode 2)
}

# ---------------------------------------------------------------------------
# Region ABI (native units, VAN_UNIT_ABI_VERSION): the register map, the
# vCPU block's region area, bindings, the region return ring, the native
# target table and the tails unit code reaches through the vCPU block. Written
# to van_unit_abi.h for the engine and engine/codegen (VAN_RGN_*).
# ---------------------------------------------------------------------------
UNIT_ABI_VERSION = 2
# Host register of each guest register (x0..x30, SP) inside region code with
# the pinned map; None: the register lives in van_cpu_state. Chosen from the
# measured register use of an API 37.0 hot set (engine/README.md, Native units).
RGN_MAP = [0, 1, 2, 3, 4, None, None, None, 8, 9, 10, 11, None, None, None, None,
           5, None, None, 19, 6, 21, 22, 7, 12, 13, None, None, None, 14, 15, 28]
RGN_HOST_POOL = list(range(16)) + [19, 21, 22, 28]
RGN = {
    # vCPU block (x25)
    "VC_SPW_VA": 0x060, "VC_SPW_ADDEND": 0x068, "VC_RGN_SPILL": 0x180,
    "VC_RR_TOP": 0x200, "VC_NTAB": 0x208, "VC_RGN_LR": 0x210, "VC_RGN_X16": 0x218,
    "VC_RGN_X17": 0x220, "VC_RGN_FLAGS": 0x228, "VC_RGN_STAT": 0x280, "VC_RH": 0x300,
    "VC_RR": 0x400,
    # region return ring entry {guest return pc, host return address, binding}
    "RR_PC": 0x00, "RR_HOST": 0x08, "RR_BINDING": 0x10, "RR_SIZE": 0x20, "RR_ENTRIES": 32,
    "RR_WRAP_BITS": 10,
    # binding (x27): header, then link slots, IC slots and exit links
    "BND_VA": 0x00, "BND_CODE": 0x08, "BND_ENTRIES": 0x10, "BND_UNIT": 0x18, "BND_SLOTS": 0x80,
    "BND_ALIGN": 64, "SLOT_SIZE": 16,
    # entry record {native entry, binding}; native target table entry {pc, record}
    "REC_ENTRY": 0x00, "REC_BINDING": 0x08, "REC_SIZE": 16,
    "NT_BITS": 13, "NT_ENTRIES": 8192, "NT_SHIFT": 14,
    # limits
    "MAX_SLOTS": 4096, "MAX_CODE": 256 * 1024, "POLL_GAP": 1024, "STATS": 8,
    "PENDING_KILL": 0x80000000,
    # VC_RGN_STAT counters the tails write (index)
    "STAT_ENTERS": 0, "STAT_EXITS": 1, "STAT_STEPS": 2, "STAT_POLLS": 3, "STAT_INDIRECT": 4,
    "STAT_INSN": 5,
    # RH_FILL / RH_SPW descriptor: bits 7:0 size - 1, then
    "FILL_WRITE": 0x100, "FILL_RW": 0x200,
    # page memo (v2): TLB_MEMO_SLOTS entries {untagged page VA, addend} just
    # below each TLB array of a bank (read memo below the read TLB, write memo
    # below the write TLB), slot k at -16 * (k + 1) from x23 / x24: guest base
    # register k (0-30), SP at TLB_MEMO_SP; dropped with every flush of the bank
    "TLB_MEMO_SLOTS": 32, "TLB_MEMO_SP": 31,
}
RGN_WIDE = {  # 64-bit values
    "NO_PC": 0x00FFFFFFFFFFFFFC,      # no BranchAddr result equals it (bit 55 set, 63:56 clear)
    "TLB_INVALID": 0x8000000000000000,  # invalid TLB tag: fails every probe form
}
RH = {  # tails reached through VC_RH (index; address = VC_RH + 8 * index)
    "RH_EXIT": 0, "RH_STEP": 1, "RH_POLL": 2, "RH_INSN": 3, "RH_FILL": 4, "RH_RESOLVE": 5,
    "RH_INDIRECT": 6, "RH_LINK_RESOLVE": 7, "RH_LINK_GADGETS": 8, "RH_SPW": 9, "RH_COUNT": 16,
}
RGN_MAPS = {"PINNED": 0, "STATE": 1}  # VAN_UNIT_MAP_*


def code_hash(words: list[int]) -> int:
    """van_code_hash (engine/README.md, Code identity)."""
    m = (1 << 64) - 1

    def rotl(x: int, r: int) -> int:
        return ((x << r) | (x >> (64 - r))) & m
    n = len(words)
    h = 0x56414E434F444531 ^ ((n * 0x9E3779B97F4A7C15) & m)
    for w in words:
        k = rotl((w * 0x87C37B91114253D5) & m, 31) * 0x4CF5AD432745937F & m
        h = (rotl(h ^ k, 27) * 5 + 0x52DCE729) & m
    h ^= n
    h ^= h >> 33
    h = h * 0xFF51AFD7ED558CCD & m
    h ^= h >> 33
    h = h * 0xC4CEB9FE1A85EC53 & m
    h ^= h >> 33
    return h


def map_words(regmap: list) -> list[int]:
    return [UNIT_ABI_VERSION] + [0xFF if h is None else h for h in regmap]


def map_hashes() -> dict[str, int]:
    return {"PINNED": code_hash(map_words(RGN_MAP)), "STATE": code_hash(map_words([None] * 32))}


def check_map() -> list[str]:
    errors = []
    hosts = [h for h in RGN_MAP if h is not None]
    if len(RGN_MAP) != 32:
        errors.append("RGN_MAP: 32 entries (x0..x30, SP) expected")
    if len(hosts) != 20 or sorted(hosts) != sorted(RGN_HOST_POOL):
        errors.append(f"RGN_MAP: the 20 pinned registers must use each pool host once: {sorted(hosts)}")
    if RGN_MAP[31] is None:
        errors.append("RGN_MAP: SP must be pinned")
    if 18 in hosts or 18 in RGN_HOST_POOL:
        errors.append("RGN_MAP: host x18 is never named")
    if RGN["VC_RR"] % (1 << RGN["RR_WRAP_BITS"]) or \
            RGN["RR_ENTRIES"] * RGN["RR_SIZE"] != 1 << RGN["RR_WRAP_BITS"]:
        errors.append("region ring: 1 KiB, aligned to its size")
    if RGN["VC_RR"] + RGN["RR_ENTRIES"] * RGN["RR_SIZE"] != VC["VC_ASM_SIZE"]:
        errors.append("region ring: ends the vCPU block")
    if RGN["VC_SPW_VA"] + 8 != RGN["VC_SPW_ADDEND"] or RGN["VC_SPW_VA"] > 504:
        errors.append("SP window: one ldp from x25")
    if RGN["VC_RGN_SPILL"] + 8 * 16 - 16 > 504:
        errors.append("spill area: stp from x25")
    if RGN["TLB_MEMO_SLOTS"] * 16 > 512 or RGN["TLB_MEMO_SP"] >= RGN["TLB_MEMO_SLOTS"]:
        errors.append("page memo: every slot one ldp/stp below its TLB array")
    if RGN["VC_RH"] + 8 * RH["RH_COUNT"] > RGN["VC_RR"]:
        errors.append("tail table overlaps the ring")
    return errors


def unit_abi_header() -> list[str]:
    hdr = ["/* SPDX-License-Identifier: GPL-2.0-or-later */",
           "/* Generated by engine/gen/gen_gadgets.py. Do not edit. */",
           "/* Region ABI of native units (engine/README.md, Native units). */",
           "#pragma once", "",
           "#include \"van_offsets.h\"  /* VAN_LK_SIZE, VAN_VC_*, VAN_ST_* */", "",
           f"#define VAN_RGN_ABI_VERSION {UNIT_ABI_VERSION}", ""]
    names = [f"X{i}" for i in range(31)] + ["SP"]
    hdr += ["/* host register of each guest register with the pinned map; 0xff: in van_cpu_state */"]
    hdr += [f"#define VAN_RGN_HOST_{n} 0x{0xFF if h is None else h:x}" for n, h in zip(names, RGN_MAP)]
    hdr += ["#define VAN_RGN_MAP_INIT {" + ", ".join(
        "0xff" if h is None else str(h) for h in RGN_MAP) + "}", ""]
    hdr += ["/* assembler names of the pinned registers' hosts (hand-written units) */"]
    for n, h in zip(names, RGN_MAP):
        if h is not None:
            hdr.append(f"#define VAN_RGN_REG_{n} x{h}")
            hdr.append(f"#define VAN_RGN_REG_{'W' + n[1:] if n != 'SP' else 'WSP'} w{h}")
    hdr.append("")
    for k, v in RGN_MAPS.items():
        hdr.append(f"#define VAN_RGN_MAP_{k} {v}")
    for k, v in map_hashes().items():
        hdr.append(f"#define VAN_RGN_MAP_HASH_{k} 0x{v:016x}ull")
    hdr.append("")
    hdr += [f"#define VAN_RGN_{k} 0x{v:x}" for k, v in RGN.items()]
    hdr += [f"#define VAN_RGN_{k} 0x{v:016x}ull" for k, v in RGN_WIDE.items()]
    hdr += [f"#define VAN_RGN_{k} {v}" for k, v in RH.items()]
    hdr += ["",
            "/* binding offsets of link slot k, IC slot j and exit link e */",
            "#define VAN_RGN_BND_LINK(k) (VAN_RGN_BND_SLOTS + VAN_RGN_SLOT_SIZE * (k))",
            "#define VAN_RGN_BND_IC(nlinks, j) (VAN_RGN_BND_SLOTS + VAN_RGN_SLOT_SIZE * ((nlinks) + (j)))",
            "#define VAN_RGN_BND_EXIT(nlinks, nics, e) \\",
            "    (VAN_RGN_BND_SLOTS + VAN_RGN_SLOT_SIZE * ((nlinks) + (nics)) + VAN_LK_SIZE * (e))",
            "#define VAN_RGN_BND_SIZE(nlinks, nics, nexits) VAN_RGN_BND_EXIT(nlinks, nics, nexits)",
            "/* offset of page-memo slot k from its TLB array (x23 read, x24 write) */",
            "#define VAN_RGN_TLB_MEMO(k) (-16 * ((k) + 1))"]
    return hdr
DESC = {  # slow-path access descriptors (van_h_mem)
    "D_SIZE_MASK": 0x7, "D_SIGNED": 0x8, "D_DEST64": 0x10, "D_STORE": 0x20,
    "D_PAIR": 0x40, "D_WB_PRE": 0x80, "D_WB_POST": 0x100,
    "D_ORDERED": 0x200, "D_LITERAL": 0x400, "D_VREG": 0x800,
    # van_h_addr: bytes-1 in bits 7:0, then
    "A_WRITE": 0x100, "A_BOUNCE": 0x200, "A_ALIGN_SHIFT": 12,
}

CONDS = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge",
         "lt", "gt", "le"]
UNTAG = "#0x00ffffffffffffff"
PAGE_MASK = "#0xfffffffffffff000"

NEXT = ["ldp x16, x22, [x21], #16", "br x16"]


def follow() -> list[str]:
    """Enter the target of the link in x22: poll the pending word, charge the
    budget, branch to the target's first gadget. Inlined into every gadget
    that takes a direct link, so that each has its own indirect branch;
    uses local label 4."""
    return [f"ldr w9, [x25, #{VC['VC_PENDING']}]",
            f"ldr x10, [x22, #{LK['LK_NINSN']}]",
            "cbnz w9, S(van_follow_pending)",
            "sub x26, x26, x10",
            "tbnz x26, #63, 4f",
            f"ldp x16, x21, [x22, #{LK['LK_GADGET']}]",
            "sub x27, x21, #8", "ldr x22, [x21], #8", "br x16",
            "4:", "b S(van_follow_budget)"]
FLAG_SETTERS = re.compile(
    r"^\s*(adds|subs|adcs|sbcs|ands|bics|negs|ngcs|cmp|cmn|tst|ccmp|ccmn|"
    r"fcmp|fcmpe|fccmp|fccmpe|setf8|setf16|rmif|cfinv|axflag|xaflag)\b|"
    r"^\s*msr\s+nzcv\b")
X18 = re.compile(r"\b[xw]18\b")

# Pair gadgets: the hottest adjacent pairs of gadgets of a boot's hot set
# (an API 37.0 boot on 4 vCPUs, entries times executed pairs) whose first
# gadget falls through to the next entry, each run as one gadget; pairs of
# FP/SIMD stub calls are left out (two stub calls in one gadget made the
# FMLA loop slower). Appended to the bank in this order.
PAIRS: list[tuple[str, str]] = [
    ("mov_x", "mov_x"),
    ("ldpx_off_sp", "ldpx_off_sp"),
    ("stpx_off_sp", "stpx_off_sp"),
    ("ldrx_off", "ldrx_off"),
    ("ldrx_off", "ldrx_off_f"),
    ("mov_x", "ldrx_off"),
    ("mov_x", "bl"),
    ("subs_none_x", "mov_x"),
    ("ldrx_off", "cbz_x_f"),
    ("ldrx_off", "cbnz_x_f"),
    ("ldrx_off", "add_imm_x"),
    ("add_imm_x", "ret"),
    ("ldpx_off_sp", "add_imm_x"),
    ("movc", "ldrx_off"),
    ("ldrb_off", "strb_off"),
    ("add_imm_x", "br"),
    ("lsr_amt_w", "sub_none_w"),
    ("mov_x", "movc"),
    ("ldrw_off", "tbnz_f"),
    ("ldrx_off", "ldrw_reg_lsl_s2"),
    ("ldrx_off", "sub_none_x"),
    ("mov_w", "mov_w"),
    ("strx_off", "ldrx_off"),
    ("strb_off", "ldrb_off"),
    ("ldrx_off", "mov_w"),
    ("lsl_amt_w", "orr_lsl_w"),
    ("ldrb_post", "lsl_amt_w"),
    ("movc", "movc"),
    ("ldrw_off", "ldrw_off"),
    ("mov_x", "bcc_eq"),
    ("ldrx_off", "mov_x"),
    ("bfm_x", "br"),
    ("ldrw_off", "ldrw_off_f"),
    ("csel_w_cs", "csel_w_cs"),
    ("ldrx_off", "ldrw_off"),
    ("ldrw_off", "ldrx_off"),
    ("add_imm_x", "add_imm_x"),
    ("mov_w", "ldrx_off"),
    ("lsrv_x", "lsrv_x"),
    ("ldrx_off", "fcb_cmp_reg_x_ne"),
    ("udiv_x", "msub_x"),
    ("ldrx_off_f", "ldrx_off_f"),
    ("ldpx_post_sp", "ret"),
    ("movc", "b"),
    ("movc", "mov_x"),
    ("ldrw_reg_lsl_s2", "cbz_w_f"),
    ("ldpx_off_sp_c", "ldpx_off_sp"),
    ("sub_none_w", "subs_none_w"),
    ("add_imm_w", "tbz"),
    ("mov_w", "ldrw_reg_uxtw_s2"),
    ("eor_none_w_f", "fcb_cmp_imm_w_ls_f"),
    ("ldrw_reg_uxtw_s2", "eor_none_w_f"),
    ("ldrh_pre", "bfm_x"),
    ("ldrx_off", "blr"),
    ("add_imm_x", "mov_x"),
    ("sub_imm_x", "stpx_off_sp_c"),
    ("subs_none_w", "csel_w_cs"),
    ("mov_x", "strx_off"),
    ("msub_x", "ldrx_off"),
    ("ldrx_off", "movc"),
    ("ldrx_off", "udiv_x"),
    ("csel_w_cs", "cbnz_w"),
    ("ldrx_off", "strx_off"),
    ("lsrv_x", "and_none_w"),
    ("orr_lsl_w", "lsr_amt_w"),
    ("ldpw_off", "ldrx_off"),
    ("and_none_w", "tbz_f"),
    ("ldrx_reg_uxtw_s3", "lsrv_w"),
    ("lsrv_w", "lsrv_x"),
    ("and_none_w", "ldrx_reg_uxtw_s3"),
    ("stpx_off_sp", "mov_x"),
    ("add_imm_x", "and_none_w"),
    ("strh_reg_lsl_s1", "lsr_amt_w"),
    ("stpq_v_off", "stpq_v_off"),
    ("sub_none_x", "lsr_amt_x_f"),
    ("strw_reg_lsl_s0", "add_imm_x"),
    ("ldrw_off", "cbz_w_f"),
    ("ubfm_w", "ldrw_reg_uxtw_s2"),
    ("strx_off", "bl"),
    ("csel_w_cs", "csel_x_cs"),
    ("strx_off_sp", "stpx_off_sp"),
    ("ldrx_off_f", "fcb_cmp_reg_x_hi_f"),
    ("add_imm_x", "cbz_w"),
    ("stpx_off_sp", "add_imm_x"),
    ("sub_imm_w", "strw_reg_lsl_s0"),
    ("strb_off", "bcc_cc"),
    ("ldrb_off", "fcb_cmp_imm_w_eq_f"),
    ("strw_reg_uxtw_s2", "strw_reg_uxtw_s2"),
    ("ldrx_off", "fcb_cmp_reg_x_hi_f"),
    ("subs_imm_w", "add_imm_x"),
    ("ldrw_off", "mov_x"),
    ("mov_x", "mov_w"),
    ("ldrw_reg_uxtw_s2", "ubfm_w"),
    ("stpx_off_sp_c", "stpx_off_sp"),
    ("orr_imm_x", "sub_none_w"),
    ("ldrh_reg_lsl_s1", "csel_w_cs"),
    ("csel_x_cs", "strh_reg_lsl_s1"),
    ("sub_none_w", "ldrh_reg_lsl_s1"),
    ("add_imm_x", "movc"),
    ("mov_w", "mov_x"),
    ("sub_imm_w", "add_imm_x"),
    ("ldrx_off", "ldrw_off_f"),
    ("strw_reg_lsl_s0", "sub_imm_w"),
    ("ldrx_off", "b"),
    ("mov_x", "bcc_ne"),
    ("ldrb_off", "sub_imm_w"),
    ("mov_x", "b"),
    ("sub_imm_x", "ldrw_off_f"),
    ("ldrw_off", "ldrx_off_f"),
    ("add_imm_x", "subs_imm_w"),
    ("ldrx_off_f", "blr"),
    ("sub_none_w", "lsl_amt_x"),
    ("lsl_amt_x", "sub_lsr_w"),
    ("subs_imm_x", "bcc_hi"),
    ("ldrx_off", "add_none_x_f"),
    ("ldpx_off_sp_c", "ldrx_off_sp"),
    ("add_imm_x", "mov_w"),
    ("sub_lsr_w", "add_lsr_w"),
    ("ldrb_off", "ldrw_off"),
    ("mov_x", "ldrw_off"),
    ("ldpx_off", "ldpx_off"),
    ("ldrb_post", "subs_imm_x"),
    ("ldpx_off", "subs_none_x"),
    ("mov_w", "movc"),
    ("add_none_x", "add_none_x"),
    ("stpx_pre_sp_c", "strx_off_sp"),
    ("add_imm_x", "mrs_tpidr"),
    ("ldrw_off", "tbz_f"),
    ("add_imm_x", "ldrb_off"),
    ("ldrw_off_f", "tbnz_f"),
    ("strw_off", "ldrx_off"),
    ("madd_w", "subs_none_w"),
    ("subs_none_w", "bcc_cs"),
    ("ldrb_off", "fcb_cmp_imm_w_ne_f"),
    ("movc", "bl"),
    ("ldrx_off_sp", "ldpx_off_sp"),
    ("ldrx_off", "fcb_cmp_reg_x_ls_f"),
    ("lsr_amt_x_f", "lsr_amt_x"),
    ("movc", "ldrb_off_f"),
    ("lsr_amt_w", "ldrw_reg_uxtw_s2"),
    ("stpx_off_sp", "ldrx_off"),
    ("ldrb_off_f", "cbz_w_f"),
    ("ldrw_off_f", "strx_pre_sp_c"),
    ("rev_x", "rev_x"),
    ("ldrx_off", "add_none_x"),
    ("ldrx_off", "sub_imm_x"),
    ("ldrx_off", "ldpx_off"),
    ("add_none_x_f", "strx_off"),
    ("ldrx_off_f", "subs_none_x"),
    ("strx_off", "strx_off"),
    ("ldrb_off", "tbnz_f"),
    ("add_imm_x", "b"),
    ("mov_x", "ldpx_off_sp_c"),
    ("stpx_pre_sp_c", "stpx_off_sp"),
    ("subs_imm_x", "add_imm_x"),
    ("mov_x", "add_imm_x"),
    ("add_lsr_w", "orr_imm_x"),
    ("lslv_x", "add_imm_x"),
    ("mov_w", "bl"),
    ("lsr_amt_x", "lsr_amt_x"),
]


class Bank:
    def __init__(self) -> None:
        self.gadgets: list[tuple[str, list[str], bool]] = []
        self.names: set[str] = set()
        self.tables: list[tuple[str, str]] = []  # (C++ decl, initializer)
        self.producers: list[str] = []  # gadgets that leave their result in x19
        self.pending_fwd: list = []
        self.forwards: list[tuple[str, str, int]] = []  # (gadget, forward variant, source byte)
        self.pairs: list[tuple[str, str, str]] = []  # (first, second, pair gadget)
        self.late: set[str] = set()  # gadgets emitted after the stub table (region heads)

    def add(self, name: str, lines: list[str], sets_flags: bool = False) -> str:
        if name in self.names:
            raise SystemExit(f"duplicate gadget {name}")
        self.names.add(name)
        self.gadgets.append((name, lines, sets_flags))
        return name

    def producer(self, name: str, lines: list[str], sets_flags: bool = False,
                 fwd: tuple[str, int] | None = None) -> str:
        """A gadget that leaves its result in x19; with fwd = (register,
        operand byte lsb), also its forward variant name_f."""
        self.add(name, lines, sets_flags)
        self.producers.append(name)
        if fwd:
            self.forward(name, lines, sets_flags, fwd, producer=True)
        return name

    def forward(self, name: str, lines: list[str], sets_flags: bool, fwd: tuple[str, int],
                producer: bool = False) -> None:
        """Queue the forward variant of name (added at the end of the bank)."""
        self.pending_fwd.append((name, forward_src(lines, fwd[0], fwd[1]), sets_flags, fwd[1], producer))

    def add_forwards(self) -> None:
        for name, lines, sets_flags, lsb, producer in self.pending_fwd:
            self.add(f"{name}_f", lines, sets_flags)
            if producer:
                self.producers.append(f"{name}_f")
            self.forwards.append((name, f"{name}_f", lsb // 8))
        self.pending_fwd = []

    def add_pairs(self, pairs: list[tuple[str, str]]) -> None:
        """A gadget per pair (a, b) that runs a's entry and then b's: a's
        body with b's inlined where a continues on its main path (its other
        continuations branch there), b's local labels renumbered."""
        body = {n: (lines, sf) for n, lines, sf in self.gadgets}
        for a, b in pairs:
            la, fa = body[a]
            lb, fb = body[b]
            if "60:" in la or not any(la[i:i + 2] == NEXT for i in range(len(la))):
                raise SystemExit(f"pair {a} + {b}: {a} has no continuation")
            if any(x.startswith(("add x21", "sub x21", "mov x21")) for x in la):
                raise SystemExit(f"pair {a} + {b}: {a} skips entries")
            lb = [renumber(x) for x in lb]
            out, inlined, i = [], False, 0
            while i < len(la):
                if la[i:i + 2] == NEXT:
                    out += ["b 60b"] if inlined else ["60:", NEXT[0]] + lb
                    inlined = True
                    i += 2
                else:
                    out.append(la[i])
                    i += 1
            name = self.add(f"pair_{a}__{b}", out, fa or fb)
            if b in self.producers:
                self.producers.append(name)
            self.pairs.append((a, b, name))

    def table(self, cname: str, dims: list[int], names) -> None:
        def init(x):
            if isinstance(x, list):
                return "{" + ", ".join(init(y) for y in x) + "}"
            return "G_" + x
        shape = "".join(f"[{d}]" for d in dims)
        self.tables.append((f"inline constexpr Gid {cname}{shape}", init(names)))


def renumber(line: str) -> str:
    """A gadget line with its numeric local labels N moved to 1N."""
    if re.fullmatch(r"\d:", line):
        return "1" + line
    code, sep, comment = line.partition("//")
    return re.sub(r"\b(\d)([fb])\b", r"1\1\2", code) + sep + comment


def ldslot(dst: str, tmp: str, lsb: int) -> list[str]:
    """Load the guest register whose slot is the operand byte at lsb."""
    if lsb == 0:
        return [f"and {tmp}, x22, #0xff", f"ldr {dst}, [x20, {tmp}, lsl #3]"]
    return [f"ubfx {tmp}, x22, #{lsb}, #8", f"ldr {dst}, [x20, {tmp}, lsl #3]"]


def stslot(src: str, tmp: str, lsb: int) -> list[str]:
    if lsb == 0:
        return [f"and {tmp}, x22, #0xff", f"str {src}, [x20, {tmp}, lsl #3]"]
    return [f"ubfx {tmp}, x22, #{lsb}, #8", f"str {src}, [x20, {tmp}, lsl #3]"]


def call_helper(fn: str, setup: list[str], after: list[str] | None = None) -> list[str]:
    """Call an AAPCS helper fn(vcpu, x1, x2, x3, cursor, block) -> w0.

    w0 == 0 continues with the next entry (after running `after`); anything
    else is an exit code handed to van_leave. The cursor must be at the end
    of the current entry.
    """
    return (["mrs x17, nzcv", f"str x17, [x25, #{VC['VC_NZCV_SPILL']}]"]
            + setup
            + ["mov x0, x25", "mov x4, x21", "mov x5, x27", f"bl S({fn})",
               f"ldr x17, [x25, #{VC['VC_NZCV_SPILL']}]",
               "msr nzcv, x17 // nzcv-restore",
               "cbz w0, 9f", "b S(van_leave)", "9:"] + (after or []) + NEXT)


# A producer's slow path: the helper wrote the result slot (operand byte 0).
RELOAD19 = ["and x2, x22, #0xff", "ldr x19, [x20, x2, lsl #3]"]


def produce(lines: list[str], reg: str) -> list[str]:
    """Insert `mov x19, reg` before the store of the result register reg to
    slot byte 0 (the first `str reg, [x20, x2, lsl #3]`)."""
    store = f"str {reg}, [x20, x2, lsl #3]"
    i = lines.index(store)
    return lines[:i] + [f"mov x19, {reg}"] + lines[i:]


def forward_src(lines: list[str], dst: str, lsb: int) -> list[str]:
    """The forward variant of a gadget body: its load of the operand-byte
    slot at lsb into dst becomes a copy of x19."""
    sel = f"and {{t}}, x22, #0xff" if lsb == 0 else f"ubfx {{t}}, x22, #{lsb}, #8"
    for i in range(len(lines) - 1):
        m = lines[i + 1]
        if m.startswith(f"ldr {dst}, [x20, ") and m.endswith(", lsl #3]"):
            t = m[len(f"ldr {dst}, [x20, "):-len(", lsl #3]")]
            if lines[i] == sel.format(t=t):
                return lines[:i] + [f"mov {dst}, x19"] + lines[i + 2:]
    raise SystemExit(f"forward_src: no load of {dst} from byte {lsb}")


def probe(tlb: str, size: int, miss: str) -> list[str]:
    """TLB probe for the untagged address in x10; addend ends in x14.

    Index by the first byte's page, tag by the last byte's page, so an
    access that crosses a page never hits.
    """
    out = []
    if size > 1:
        out += [f"add x11, x10, #{size - 1}", f"and x11, x11, {PAGE_MASK}"]
    else:
        out += [f"and x11, x10, {PAGE_MASK}"]
    out += [f"ubfx x12, x10, #12, #{GEOM['TLB_BITS']}",
            f"add x12, {tlb}, x12, lsl #4",
            "ldp x13, x14, [x12]",
            "eor x13, x13, x11",
            f"cbnz x13, {miss}"]
    return out


def r(sf: int, n: int) -> str:
    return f"{'x' if sf else 'w'}{n}"


def inst_crc(c: int, sz: int, rd: int, rn: int, rm: int) -> str:
    sf = 1 if sz == 3 else 0
    word = (0x1AC04000 | (sf << 31) | (rm << 16) | (c << 12) | (sz << 10)
            | (rn << 5) | rd)
    return f".inst 0x{word:08x} // crc32{'c' if c else ''}{'bhwx'[sz]}"


def inst_ldapr(sz: int, rt: int, rn: int) -> str:
    word = 0x38BFC000 | (sz << 30) | (rn << 5) | rt
    return f".inst 0x{word:08x} // ldapr{'bh  '[sz].strip()}"


# ---------------------------------------------------------------------------
# Gadget families
# ---------------------------------------------------------------------------

def gen_core(b: Bank) -> None:
    b.add("nop", NEXT)
    # Unresolved link: reached through a link whose op points at link->self.
    b.add("unresolved", [
        f"str x22, [x25, #{VC['VC_EXIT_LINK']}]",
        f"ldr x9, [x22, #{LK['LK_PC']}]",
        f"str x9, [x20, #{ST['ST_PC']}]",
        f"mov w0, #{CODE['VC_EXIT_RESOLVE']}",
        "b S(van_leave)"])
    # Instruction exit (SVC/BRK/HLT/UDF/undefined): op = pc; extra = raw.
    b.add("exit_insn", [
        "ldr x9, [x21], #16",
        f"str x22, [x20, #{ST['ST_PC']}]",
        f"str x9, [x25, #{VC['VC_EXIT_RAW']}]",
        f"mov w0, #{CODE['VC_EXIT_INSN']}",
        "b S(van_leave)"])
    # SP alignment check before a load or store with SP as its base, as
    # SCTLR_EL1.SA0 makes the hardware do: op = pc of the access.
    b.add("sp_check", [
        f"ldr x9, [x20, #{ST['ST_SP']}]",
        "and x9, x9, #15",
        "cbnz x9, 1f"] + NEXT + [
        "1:",
        f"str x22, [x20, #{ST['ST_PC']}]",
        f"mov w0, #{CODE['VC_EXIT_SPALIGN']}",
        "b S(van_leave)"])
    # Direct branch / block-end goto: op = Link*.
    b.add("b", follow())
    bcc = [b.add(f"bcc_{c}", [f"b.{c} 1f"] + NEXT + ["1:"] + follow()) for c in CONDS]
    b.table("kBcc", [14], bcc)

    ring_push = [  # push {x10 ret_pc, x11 ret_link}
        f"ldr w12, [x25, #{VC['VC_RING_TOP']}]",
        "add w12, w12, #1",
        f"and w12, w12, #{GEOM['RING_ENTRIES'] - 1}",
        f"str w12, [x25, #{VC['VC_RING_TOP']}]",
        f"add x13, x25, #{VC['VC_RING']}",
        "add x13, x13, x12, lsl #4",
        "stp x10, x11, [x13]"]
    # BL: op = &BlRec {ret_pc, ret_link, Link target}.
    b.add("bl", [
        f"ldp x10, x11, [x22, #{REC['BL_RET_PC']}]",
        f"str x10, [x20, #{8 * 30}]"] + ring_push + [
        f"add x22, x22, #{REC['BL_LINK']}"] + follow())
    # BR: op = rn slot.  BranchAddr: sign-extend from bit 55 (TBI).
    b.add("br", ldslot("x9", "x2", 0) + [
        "lsl x9, x9, #8", "asr x9, x9, #8", "b S(van_indirect)"])
    # BLR: op = &BlrRec {ret_pc, ret_link, rn}; the target is read first.
    b.add("blr", [
        f"ldr x9, [x22, #{REC['BLR_RN']}]",
        "ldr x9, [x20, x9, lsl #3]",
        f"ldp x10, x11, [x22, #{REC['BLR_RET_PC']}]",
        f"str x10, [x20, #{8 * 30}]"] + ring_push + [
        "lsl x9, x9, #8", "asr x9, x9, #8", "b S(van_indirect)"])
    # RET: op = rn slot; pop the ring, follow on a match.
    b.add("ret", ldslot("x9", "x2", 0) + [
        "lsl x9, x9, #8", "asr x9, x9, #8",
        f"ldr w11, [x25, #{VC['VC_RING_TOP']}]",
        f"add x12, x25, #{VC['VC_RING']}",
        "add x12, x12, x11, lsl #4",
        "ldp x13, x14, [x12]",
        "sub w11, w11, #1",
        f"and w11, w11, #{GEOM['RING_ENTRIES'] - 1}",
        f"str w11, [x25, #{VC['VC_RING_TOP']}]",
        "eor x13, x13, x9",
        "cbnz x13, 1f",
        "mov x22, x14"] + follow() + [
        "1:",
        "b S(van_indirect)"])
    # CBZ/CBNZ: op = (Link* << 8) | rt.
    for sf in (0, 1):
        for name, insn in (("cbz", "cbz"), ("cbnz", "cbnz")):
            body = ldslot("x9", "x2", 0) + [
                f"{insn} {r(sf, 9)}, 1f"] + NEXT + [
                "1:", "lsr x22, x22, #8"] + follow()
            b.add(f"{name}_{'x' if sf else 'w'}", body)
            b.forward(f"{name}_{'x' if sf else 'w'}", body, False, ("x9", 0))
    # TBZ/TBNZ: op = (Link* << 16) | (bit << 8) | rt.
    for name in ("tbz", "tbnz"):
        body = ldslot("x9", "x2", 0) + [
            "ubfx x10, x22, #8, #8", "lsr x9, x9, x10",
            f"{name} x9, #0, 1f"] + NEXT + [
            "1:", "lsr x22, x22, #16"] + follow()
        b.add(name, body)
        b.forward(name, body, False, ("x9", 0))


def gen_moves(b: Bank) -> None:
    # movc: op = rd | (value << 8), value sign-extended from 56 bits.
    b.producer("movc", produce(["asr x9, x22, #8"] + stslot("x9", "x2", 0) + NEXT, "x9"))
    # movc64: op = rd; extra = value.
    b.add("movc64", ["ldr x9, [x21], #16"] + stslot("x9", "x2", 0) + NEXT)
    # movc2: op = rd1 | rd2 << 8; extra = {v1, v2}.
    b.add("movc2", ["ldp x9, x10, [x21], #16"] + stslot("x9", "x2", 0)
          + stslot("x10", "x3", 8) + NEXT)
    b.producer("mov_x", produce(ldslot("x9", "x3", 8) + stslot("x9", "x2", 0) + NEXT, "x9"), fwd=("x9", 8))
    b.producer("mov_w", produce(ldslot("x9", "x3", 8) + ["mov w9, w9"]
                                + stslot("x9", "x2", 0) + NEXT, "x9"), fwd=("x9", 8))
    movk = []
    for sf, hws in ((0, 2), (1, 4)):
        row = []
        for hw in range(hws):
            body = (ldslot("x9", "x2", 0)
                    + ["lsr x10, x22, #16", f"bfi x9, x10, #{16 * hw}, #16"]
                    + ([] if sf else ["mov w9, w9"])
                    + ["str x9, [x20, x2, lsl #3]"] + NEXT)
            row.append(b.add(f"movk_{'x' if sf else 'w'}{hw}", body))
        movk.append(row + [row[0]] * (4 - len(row)))
    b.table("kMovk", [2, 4], movk)


ADDSUB = ["add", "adds", "sub", "subs"]
LOGIC = ["and", "bic", "orr", "orn", "eor", "eon", "ands", "bics"]
SHIFTS = ["lsl", "lsr", "asr", "ror"]
EXTS = ["uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx"]
EXT_CODE = {
    "uxtb": ["and x10, x10, #0xff"], "uxth": ["and x10, x10, #0xffff"],
    "uxtw": ["mov w10, w10"], "uxtx": [],
    "sxtb": ["sxtb x10, w10"], "sxth": ["sxth x10, w10"],
    "sxtw": ["sxtw x10, w10"], "sxtx": [],
}


def flags_of(op: str) -> bool:
    return op in ("adds", "subs", "ands", "bics", "adcs", "sbcs")


def gen_alu(b: Bank) -> None:
    # Operand: rd[7:0] rn[15:8] rm[23:16] amt/ra[31:24] imm[63:32].
    t = []
    for op in ADDSUB:
        row = []
        for sf in (0, 1):
            body = (ldslot("x9", "x3", 8) + ["lsr x10, x22, #32",
                    f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                    + stslot("x9", "x2", 0) + NEXT)
            name = f"{op}_imm_{'x' if sf else 'w'}"
            row.append(b.producer(name, produce(body, "x9"), flags_of(op), fwd=("x9", 8)))
        t.append(row)
    b.table("kAddSubImm", [4, 2], t)

    # Shifted register: index 0 = no shift, 1..3 = lsl/lsr/asr (by amount).
    t = []
    for op in ADDSUB:
        rows = []
        for sh in ["none"] + SHIFTS[:3]:
            row = []
            for sf in (0, 1):
                pre = [] if sh == "none" else [
                    "ubfx x5, x22, #24, #8", f"{sh} {r(sf, 10)}, {r(sf, 10)}, {r(sf, 5)}"]
                body = (ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16) + pre
                        + [f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                        + stslot("x9", "x2", 0) + NEXT)
                row.append(b.producer(f"{op}_{sh}_{'x' if sf else 'w'}", produce(body, "x9"), flags_of(op),
                                      fwd=("x9", 8)))
            rows.append(row)
        t.append(rows)
    b.table("kAddSubShift", [4, 4, 2], t)

    t = []
    for op in ADDSUB:
        rows = []
        for ext in EXTS:
            row = []
            for sf in (0, 1):
                body = (ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                        + EXT_CODE[ext] + ["ubfx x5, x22, #24, #8",
                                           "lsl x10, x10, x5",
                                           f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                        + stslot("x9", "x2", 0) + NEXT)
                row.append(b.add(f"{op}_ext_{ext}_{'x' if sf else 'w'}", body, flags_of(op)))
            rows.append(row)
        t.append(rows)
    b.table("kAddSubExt", [4, 8, 2], t)

    t = []
    for op in ["adc", "adcs", "sbc", "sbcs"]:
        row = []
        for sf in (0, 1):
            body = (ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                    + [f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                    + stslot("x9", "x2", 0) + NEXT)
            row.append(b.add(f"{op}_{'x' if sf else 'w'}", body, flags_of(op)))
        t.append(row)
    b.table("kAdc", [4, 2], t)

    # Logical shifted register: shift index 0 = none, 1..4 = lsl/lsr/asr/ror.
    t = []
    for op in LOGIC:
        rows = []
        for sh in ["none"] + SHIFTS:
            row = []
            for sf in (0, 1):
                pre = [] if sh == "none" else [
                    "ubfx x5, x22, #24, #8", f"{sh} {r(sf, 10)}, {r(sf, 10)}, {r(sf, 5)}"]
                body = (ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16) + pre
                        + [f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                        + stslot("x9", "x2", 0) + NEXT)
                row.append(b.producer(f"{op}_{sh}_{'x' if sf else 'w'}", produce(body, "x9"), flags_of(op),
                                      fwd=("x9", 8)))
            rows.append(row)
        t.append(rows)
    b.table("kLogicShift", [8, 5, 2], t)

    # Logical immediate: W mask in imm[63:32]; X mask in an extra word.
    t = []
    for op in ["and", "orr", "eor", "ands"]:
        row = []
        for sf in (0, 1):
            src = ["ldr x10, [x21], #16"] if sf else ["lsr x10, x22, #32"]
            body = (src + ldslot("x9", "x3", 8)
                    + [f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                    + stslot("x9", "x2", 0) + NEXT)
            row.append(b.producer(f"{op}_imm_{'x' if sf else 'w'}", produce(body, "x9"), flags_of(op),
                                  fwd=("x9", 8)))
        t.append(row)
    b.table("kLogicImm", [4, 2], t)

    # Bitfield moves, exact by the architecture's formula with precomputed
    # masks: ubfm/bfm extra = {wmask & tmask}; sbfm extra = {w&t, tmask}.
    # op: rd | rn << 8 | R << 16 | (datasize-1-S) << 24.
    bf = []
    for sf in (0, 1):
        top = 63 if sf else 31
        u = b.add(f"ubfm_{'x' if sf else 'w'}",
                  ["ldr x11, [x21], #16"] + ldslot("x9", "x3", 8)
                  + ["ubfx x4, x22, #16, #8", f"ror {r(sf, 9)}, {r(sf, 9)}, {r(sf, 4)}",
                     f"and {r(sf, 9)}, {r(sf, 9)}, {r(sf, 11)}"]
                  + stslot("x9", "x2", 0) + NEXT)
        s = b.add(f"sbfm_{'x' if sf else 'w'}",
                  ["ldp x11, x12, [x21], #16"] + ldslot("x9", "x3", 8)
                  + ["ubfx x4, x22, #16, #8", f"ror {r(sf, 10)}, {r(sf, 9)}, {r(sf, 4)}",
                     f"and {r(sf, 10)}, {r(sf, 10)}, {r(sf, 11)}",
                     "ubfx x5, x22, #24, #8", f"lsl {r(sf, 9)}, {r(sf, 9)}, {r(sf, 5)}",
                     f"asr {r(sf, 9)}, {r(sf, 9)}, #{top}",
                     f"bic {r(sf, 9)}, {r(sf, 9)}, {r(sf, 12)}",
                     f"orr {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                  + stslot("x9", "x2", 0) + NEXT)
        f = b.add(f"bfm_{'x' if sf else 'w'}",
                  ["ldr x11, [x21], #16"] + ldslot("x9", "x3", 8)
                  + ["ubfx x4, x22, #16, #8", f"ror {r(sf, 9)}, {r(sf, 9)}, {r(sf, 4)}",
                     f"and {r(sf, 9)}, {r(sf, 9)}, {r(sf, 11)}"]
                  + ldslot("x12", "x2", 0)
                  + [f"bic {r(sf, 12)}, {r(sf, 12)}, {r(sf, 11)}",
                     f"orr {r(sf, 9)}, {r(sf, 9)}, {r(sf, 12)}",
                     "str x9, [x20, x2, lsl #3]"] + NEXT)
        bf.append([s, f, u])
    b.table("kBitfield", [2, 3], bf)  # [sf][opc]

    # Shift by an immediate amount (op: rd | rn << 8 | amt << 16).
    t = []
    for sh in SHIFTS:
        row = []
        for sf in (0, 1):
            row.append(b.producer(f"{sh}_amt_{'x' if sf else 'w'}",
                                  produce(ldslot("x9", "x3", 8)
                                          + ["ubfx x4, x22, #16, #8",
                                             f"{sh} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 4)}"]
                                          + stslot("x9", "x2", 0) + NEXT, "x9"), fwd=("x9", 8)))
        t.append(row)
    b.table("kShiftAmt", [4, 2], t)

    # EXTR with lsb != 0 (op: rd | rn | rm | lsb << 24).
    t = []
    for sf in (0, 1):
        t.append(b.add(f"extr_{'x' if sf else 'w'}",
                       ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                       + ["ubfx x5, x22, #24, #8",
                          f"lsr {r(sf, 10)}, {r(sf, 10)}, {r(sf, 5)}",
                          f"neg {r(sf, 6)}, {r(sf, 5)}",
                          f"lsl {r(sf, 9)}, {r(sf, 9)}, {r(sf, 6)}",
                          f"orr {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                       + stslot("x9", "x2", 0) + NEXT))
    b.table("kExtr", [2], t)

    # Two-register ops: variable shifts, divides.
    def two(name, insn, sf):
        return b.add(name, ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                     + [f"{insn} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}"]
                     + stslot("x9", "x2", 0) + NEXT)
    t = []
    for sh in SHIFTS:
        t.append([two(f"{sh}v_{'x' if sf else 'w'}", sh, sf) for sf in (0, 1)])
    b.table("kShiftVar", [4, 2], t)
    t = []
    for op in ["udiv", "sdiv"]:
        t.append([two(f"{op}_{'x' if sf else 'w'}", op, sf) for sf in (0, 1)])
    b.table("kDiv", [2, 2], t)

    # CRC32/CRC32C: op rd | rn | rm. [c][sz]
    t = []
    for c in (0, 1):
        row = []
        for sz in range(4):
            row.append(b.add(f"crc32{'c' if c else ''}{'bhwx'[sz]}",
                             ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                             + [inst_crc(c, sz, 9, 9, 10)]
                             + stslot("x9", "x2", 0) + NEXT))
        t.append(row)
    b.table("kCrc", [2, 4], t)

    # Three-source multiply (op: rd | rn | rm | ra << 24).
    def three(name, insn):
        return b.add(name, ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                     + ldslot("x11", "x5", 24) + [insn]
                     + stslot("x9", "x2", 0) + NEXT)
    t = []
    for op in ["madd", "msub"]:
        t.append([three(f"{op}_{'x' if sf else 'w'}",
                        f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}, {r(sf, 11)}")
                  for sf in (0, 1)])
    b.table("kMadd", [2, 2], t)
    long_ops = []
    for op in ["smaddl", "smsubl", "umaddl", "umsubl"]:
        long_ops.append(three(op, f"{op} x9, w9, w10, x11"))
    b.table("kMulLong", [4], long_ops)
    b.table("kMulHigh", [2], [two("smulh", "smulh", 1), two("umulh", "umulh", 1)])

    # One-source ops (op: rd | rn << 8).
    def one(name, insn, sf):
        return b.add(name, ldslot("x9", "x3", 8)
                     + [f"{insn} {r(sf, 9)}, {r(sf, 9)}"]
                     + stslot("x9", "x2", 0) + NEXT)
    one_tab = []
    for op in ["rbit", "rev16", "rev", "clz", "cls"]:
        one_tab.append([one(f"{op}_{'x' if sf else 'w'}", op, sf) for sf in (0, 1)])
    b.table("kOneSrc", [5, 2], one_tab)
    b.table("kRev32", [1], [one("rev32_x", "rev32", 1)])

    # CCMP/CCMN: op: rn << 8 | rm-or-imm5 << 16 | (nzcv << 28) << 32.
    t = []
    for op in ["ccmn", "ccmp"]:
        rows = []
        for kind in ("reg", "imm"):
            sfr = []
            for sf in (0, 1):
                conds = []
                for c in CONDS:
                    src = (ldslot("x10", "x4", 16) if kind == "reg"
                           else ["ubfx x10, x22, #16, #8"])
                    body = (ldslot("x9", "x3", 8) + src
                            + [f"b.{c} 1f", "lsr x11, x22, #32", "msr nzcv, x11"]
                            + NEXT + ["1:",
                                      f"{'cmn' if op == 'ccmn' else 'cmp'} {r(sf, 9)}, {r(sf, 10)}"]
                            + NEXT)
                    conds.append(b.add(f"{op}_{kind}_{'x' if sf else 'w'}_{c}", body, True))
                sfr.append(conds)
            rows.append(sfr)
        t.append(rows)
    b.table("kCcmp", [2, 2, 2, 14], t)  # [op][imm][sf][cond]

    t = []
    for op in ["csel", "csinc", "csinv", "csneg"]:
        rows = []
        for sf in (0, 1):
            conds = []
            for c in CONDS:
                body = (ldslot("x9", "x3", 8) + ldslot("x10", "x4", 16)
                        + [f"{op} {r(sf, 9)}, {r(sf, 9)}, {r(sf, 10)}, {c}"]
                        + stslot("x9", "x2", 0) + NEXT)
                conds.append(b.producer(f"{op}_{'x' if sf else 'w'}_{c}", produce(body, "x9")))
            rows.append(conds)
        t.append(rows)
    b.table("kCsel", [4, 2, 14], t)


# Load/store kinds: name -> (size_log2, host instruction on x10+x14, store, signed, dest64)
LDST = [
    ("strb", 0, "strb w15, [x10, x14]", True, False, False),
    ("ldrb", 0, "ldrb w15, [x10, x14]", False, False, False),
    ("ldrsbx", 0, "ldrsb x15, [x10, x14]", False, True, True),
    ("ldrsbw", 0, "ldrsb w15, [x10, x14]", False, True, False),
    ("strh", 1, "strh w15, [x10, x14]", True, False, False),
    ("ldrh", 1, "ldrh w15, [x10, x14]", False, False, False),
    ("ldrshx", 1, "ldrsh x15, [x10, x14]", False, True, True),
    ("ldrshw", 1, "ldrsh w15, [x10, x14]", False, True, False),
    ("strw", 2, "str w15, [x10, x14]", True, False, False),
    ("ldrw", 2, "ldr w15, [x10, x14]", False, False, False),
    ("ldrswx", 2, "ldrsw x15, [x10, x14]", False, True, True),
    ("strx", 3, "str x15, [x10, x14]", True, False, False),
    ("ldrx", 3, "ldr x15, [x10, x14]", False, False, False),
]
MODES = ["off", "pre", "post", "reg_uxtw", "reg_lsl", "reg_sxtw", "reg_sxtx"]
REG_EXT = {"reg_uxtw": "w11, uxtw", "reg_lsl": "x11, lsl",
           "reg_sxtw": "w11, sxtw", "reg_sxtx": "x11, sxtx"}


def desc_of(size, store, signed, dest64, pair=False, wb=None, ordered=False,
            literal=False) -> int:
    d = size
    if signed:
        d |= DESC["D_SIGNED"]
    if dest64:
        d |= DESC["D_DEST64"]
    if store:
        d |= DESC["D_STORE"]
    if pair:
        d |= DESC["D_PAIR"]
    if wb == "pre":
        d |= DESC["D_WB_PRE"]
    if wb == "post":
        d |= DESC["D_WB_POST"]
    if ordered:
        d |= DESC["D_ORDERED"]
    if literal:
        d |= DESC["D_LITERAL"]
    return d


def address(mode: str, shift: int) -> list[str]:
    """Tagged address into x9 (operand: rt | rn << 8 | rm << 16 | off << 24)."""
    if mode == "lit":
        return ["ldr x9, [x21], #16"]
    out = ldslot("x9", "x3", 8)
    if mode in ("off", "pre"):
        out += ["add x9, x9, x22, asr #24"]
    elif mode.startswith("reg"):
        out += ldslot("x11", "x4", 16) + [f"add x9, x9, {REG_EXT[mode]} #{shift}"]
    return out


def writeback(mode: str) -> list[str]:
    if mode == "pre":
        return stslot("x9", "x3", 8)
    if mode == "post":
        return ["add x11, x9, x22, asr #24"] + stslot("x11", "x3", 8)
    return []


def gen_ldst(b: Bank) -> None:
    t = []
    for name, size, insn, store, signed, dest64 in LDST:
        rows = []
        for mode in MODES:
            variants = []
            for s in (0, 1):
                shift = size if (mode.startswith("reg") and s) else 0
                if s and (not mode.startswith("reg") or size == 0):
                    variants.append(variants[0])
                    continue
                wb = mode if mode in ("pre", "post") else None
                desc = desc_of(size, store, signed, dest64, wb=wb)
                gname = f"{name}_{mode}" + (f"_s{shift}" if mode.startswith("reg") else "")
                body = address(mode, shift)
                if store:
                    body += ldslot("x15", "x2", 0)
                body += ["and x10, x9, " + UNTAG]
                body += probe("x24" if store else "x23", 1 << size, "1f")
                body += [insn] + writeback(mode)
                if not store:
                    body += ["mov x19, x15"] + stslot("x15", "x2", 0)
                body += NEXT + ["1:"] + call_helper("van_h_mem", [
                    "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"], None if store else RELOAD19)
                if store:
                    variants.append(b.add(gname, body))
                else:
                    variants.append(b.producer(gname, body, fwd=("x9", 8) if mode == "off" else None))
            rows.append(variants)
        t.append(rows)
    b.table("kLdSt", [len(LDST), len(MODES), 2], t)

    # Literal loads: op = rt; extra = {address}.
    lit = []
    for name, size, insn, signed, dest64 in [
            ("ldrw", 2, "ldr w15, [x10, x14]", False, False),
            ("ldrx", 3, "ldr x15, [x10, x14]", False, False),
            ("ldrswx", 2, "ldrsw x15, [x10, x14]", True, True)]:
        desc = desc_of(size, False, signed, dest64, literal=True)
        body = (address("lit", 0) + ["mov x10, x9"] + probe("x23", 1 << size, "1f")
                + [insn] + stslot("x15", "x2", 0) + NEXT + ["1:"]
                + call_helper("van_h_mem", ["mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"]))
        lit.append(b.add(f"{name}_lit", body))
    b.table("kLdLit", [3], lit)

    # Pairs: op = rt | rn << 8 | rt2 << 16 | off << 24.
    pairs = [
        ("stpw", 2, "stp w6, w7, [x12]", True, False, False),
        ("ldpw", 2, "ldp w6, w7, [x12]", False, False, False),
        ("ldpsw", 2, "ldpsw x6, x7, [x12]", False, True, True),
        ("stpx", 3, "stp x6, x7, [x12]", True, False, False),
        ("ldpx", 3, "ldp x6, x7, [x12]", False, False, False),
    ]
    t = []
    for name, size, insn, store, signed, dest64 in pairs:
        row = []
        for mode in ("off", "pre", "post"):
            wb = mode if mode != "off" else None
            desc = desc_of(size, store, signed, dest64, pair=True, wb=wb)
            body = address(mode, 0)
            if store:
                body += ldslot("x6", "x2", 0) + ldslot("x7", "x4", 16)
            body += ["and x10, x9, " + UNTAG]
            body += probe("x24" if store else "x23", 2 << size, "1f")
            body += ["add x12, x10, x14", insn] + writeback(mode)
            if not store:
                body += stslot("x6", "x2", 0) + stslot("x7", "x4", 16)
            body += NEXT + ["1:"] + call_helper("van_h_mem", [
                "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
            row.append(b.add(f"{name}_{mode}", body))
        t.append(row)
    b.table("kLdStPair", [len(pairs), 3], t)

    # Load-acquire / store-release / LDAPR: op = rt | rn << 8. Misaligned
    # addresses go to the slow path, which raises the alignment exit.
    t = []
    for kind in ("stlr", "ldar", "ldapr"):
        row = []
        for size in range(4):
            store = kind == "stlr"
            desc = desc_of(size, store, False, False, ordered=True)
            if kind == "ldapr":
                insn = inst_ldapr(size, 15, 12)
            else:
                sfx = "bh"[size] if size < 2 else ""
                reg = "x15" if size == 3 else "w15"
                insn = f"{kind}{sfx} {reg}, [x12]"
            body = ldslot("x9", "x3", 8)
            if store:
                body += ldslot("x15", "x2", 0)
            body += ["and x10, x9, " + UNTAG]
            if size:
                body += [f"and x11, x10, #{(1 << size) - 1}", "cbnz x11, 1f"]
            body += probe("x24" if store else "x23", 1 << size, "1f")
            body += ["add x12, x10, x14", insn]
            if not store:
                body += stslot("x15", "x2", 0)
            body += NEXT + ["1:"] + call_helper("van_h_mem", [
                "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
            row.append(b.add(f"{kind}{'bhwx'[size]}", body))
        t.append(row)
    b.table("kOrdered", [3, 4], t)


def gen_system(b: Bank) -> None:
    b.add("mrs_nzcv", ["mrs x9, nzcv"] + stslot("x9", "x2", 0) + NEXT)
    b.add("msr_nzcv", ldslot("x9", "x2", 0) + ["msr nzcv, x9"] + NEXT, True)
    b.add("mrs_tpidr", [f"ldr x9, [x20, #{ST['ST_TPIDR']}]"] + stslot("x9", "x2", 0) + NEXT)
    b.add("msr_tpidr", ldslot("x9", "x2", 0) + [f"str x9, [x20, #{ST['ST_TPIDR']}]"] + NEXT)
    b.add("mrs_tpidrro", [f"ldr x9, [x20, #{ST['ST_TPIDRRO']}]"] + stslot("x9", "x2", 0) + NEXT)
    b.add("mrs_fpcr", [f"ldr w9, [x20, #{ST['ST_FPCR']}]"] + stslot("x9", "x2", 0) + NEXT)
    b.add("msr_fpcr", ldslot("x9", "x2", 0) + [
        "movz w10, #0x07c8, lsl #16", "and w9, w9, w10",
        f"str w9, [x20, #{ST['ST_FPCR']}]", "msr fpcr, x9"] + NEXT)
    b.add("mrs_fpsr", ["mrs x9, fpsr"] + stslot("x9", "x2", 0) + NEXT)
    b.add("msr_fpsr", ldslot("x9", "x2", 0) + [
        "movz w10, #0x0800, lsl #16", "movk w10, #0x009f", "and w9, w9, w10",
        "msr fpsr, x9"] + NEXT)
    b.add("mrs_cntvct", ["mrs x9, cntvct_el0"] + stslot("x9", "x2", 0) + NEXT)
    b.add("mrs_cntvctss", ["isb", "mrs x9, cntvct_el0"] + stslot("x9", "x2", 0) + NEXT)
    b.add("mrs_cntfrq", ["mrs x9, cntfrq_el0"] + stslot("x9", "x2", 0) + NEXT)
    dmb = [b.add(f"dmb_{crm}", [f".inst 0x{0xD50330BF | (crm << 8):08x} // dmb #{crm}"] + NEXT)
           for crm in range(16)]
    dsb = [b.add(f"dsb_{crm}", [f".inst 0x{0xD503309F | (crm << 8):08x} // dsb #{crm}"] + NEXT)
           for crm in range(16)]
    b.table("kDmb", [16], dmb)
    b.table("kDsb", [16], dsb)
    b.add("isb", ["isb"] + NEXT)
    b.add("clrex", MON_CLEAR + ["clrex"] + NEXT)
    # DC ZVA: op = rt. Zero the 64-byte block through the write TLB.
    b.add("dc_zva", ldslot("x9", "x2", 0)
          + ["and x10, x9, #0x00ffffffffffffc0"]
          + probe("x24", 64, "1f")
          + ["add x12, x10, x14", "stp xzr, xzr, [x12]", "stp xzr, xzr, [x12, #16]",
             "stp xzr, xzr, [x12, #32]", "stp xzr, xzr, [x12, #48]"]
          + NEXT + ["1:"] + call_helper("van_h_dc_zva", ["mov x1, x9", "mov x2, x22", "mov w3, #0"]))
    # IC IVAU: op = rt. Always ends in the dispatcher (or a fault).
    b.add("ic_ivau", ldslot("x9", "x2", 0)
          + call_helper("van_h_ic_ivau", ["mov x1, x9", "mov x2, x22", "mov w3, #0"]))


def gen_fused(b: Bank) -> None:
    # Compare + B.cond: op = rn << 8 | rm << 16 | imm << 32; extra = {Link*, mask}.
    kinds = [
        ("cmp_imm_w", 0, "lsr x10, x22, #32", "cmp"),
        ("cmp_imm_x", 1, "lsr x10, x22, #32", "cmp"),
        ("cmn_imm_w", 0, "lsr x10, x22, #32", "cmn"),
        ("cmn_imm_x", 1, "lsr x10, x22, #32", "cmn"),
        ("cmp_reg_w", 0, None, "cmp"),
        ("cmp_reg_x", 1, None, "cmp"),
        ("cmn_reg_w", 0, None, "cmn"),
        ("cmn_reg_x", 1, None, "cmn"),
        ("tst_reg_w", 0, None, "tst"),
        ("tst_reg_x", 1, None, "tst"),
        ("tst_imm_w", 0, "lsr x10, x22, #32", "tst"),
        ("tst_imm_x", 1, "mask", "tst"),
    ]
    t = []
    for kname, sf, src, insn in kinds:
        row = []
        for c in CONDS:
            body = ["ldp x13, x10, [x21], #16"] + ldslot("x9", "x3", 8)
            if src is None:
                body += ldslot("x10", "x4", 16)
            elif src != "mask":
                body += [src]
            body += [f"{insn} {r(sf, 9)}, {r(sf, 10)}", f"b.{c} 1f"] + NEXT + [
                "1:", "mov x22, x13"] + follow()
            row.append(b.add(f"fcb_{kname}_{c}", body, True))
            b.forward(f"fcb_{kname}_{c}", body, True, ("x9", 8))
        t.append(row)
    b.table("kFusedCmpBr", [len(kinds), 14], t)

    # ADRP + LDR Xt/Wt, [Xd, #lo12]: op = rd | rt << 8; extra = {addr, page}.
    # On a TLB miss it falls into the original two entries behind it.
    t = []
    for sf in (0, 1):
        size = 8 if sf else 4
        body = (["ldp x9, x15, [x21], #16", "mov x10, x9"]
                + probe("x23", size, "1f")
                + [f"ldr {r(sf, 8)}, [x10, x14]"]
                + stslot("x15", "x2", 0) + stslot("x8", "x3", 8)
                + ["add x21, x21, #32"] + NEXT + ["1:"] + NEXT)
        t.append(b.add(f"adrp_ldr_{'x' if sf else 'w'}", body))
    b.table("kAdrpLdr", [2], t)


# ---------------------------------------------------------------------------
# FP and Advanced SIMD
# ---------------------------------------------------------------------------

VOFF = ST["ST_V"]
STUB_CALL = ["lsr x8, x22, #32", "adr x16, LOCAL(van_fp_stubs)", "add x16, x16, x8, lsl #3",
             "blr x16"]


def vaddr(dst: str, lsb: int) -> list[str]:
    """dst = state + 16 * (operand byte at lsb); the V register is [dst, #VOFF]."""
    sel = f"and {dst}, x22, #0xff" if lsb == 0 else f"ubfx {dst}, x22, #{lsb}, #8"
    return [sel, f"add {dst}, x20, {dst}, lsl #4"]


def call_addr_helper(fn: str, desc: list[str], cont: list[str]) -> list[str]:
    """Call fn(vcpu, va = x9, op, desc, cursor, block) -> host address or exit code.

    An address (>= 4096) continues with x12 = host address, x9 = va and
    x10 = untagged va, then `cont`; an exit code leaves the stream.
    """
    return (["mrs x17, nzcv", f"str x17, [x25, #{VC['VC_NZCV_SPILL']}]", "mov x19, x9",
             "mov x1, x9", "mov x2, x22"] + desc
            + ["mov x0, x25", "mov x4, x21", "mov x5, x27", f"bl S({fn})",
               f"ldr x17, [x25, #{VC['VC_NZCV_SPILL']}]", "msr nzcv, x17 // nzcv-restore",
               "lsr x10, x0, #12", "cbz x10, 8f", "mov x12, x0", "mov x9, x19",
               f"and x10, x9, {UNTAG}"] + cont + ["8:", "b S(van_leave)"])


def mov32(reg: str, v: int) -> list[str]:
    out = [f"movz {reg}, #0x{v & 0xffff:x}"]
    if v >> 16:
        out.append(f"movk {reg}, #0x{v >> 16:x}, lsl #16")
    return out


class Stubs:
    """The stub table: one entry per valid encoding of each stub-backed form."""

    def __init__(self) -> None:
        self.words: list[int] = []
        self.flags: list[bool] = []
        self.keys: list[int] = []
        self.ranges: dict[str, tuple[int, int]] = {}
        for f in a64_fpsimd.stub_forms():
            ks = a64_fpsimd.keys(f)
            self.ranges[f.name] = (len(self.keys), len(ks))
            for k in ks:
                self.keys.append(k)
                self.words.append(a64_fpsimd.stub_word(f, k))
                self.flags.append(f.flags)
        if len(self.words) >= 1 << 16:
            raise SystemExit("too many FP/SIMD stubs for a 16-bit index")

    def asm(self) -> list[str]:
        out = ["    .p2align 4", "    .globl S(van_fp_stubs)", "    PRIVATE S(van_fp_stubs)",
               "S(van_fp_stubs):", "LOCAL(van_fp_stubs):"]
        for w in self.words:
            out += [f"    .inst 0x{w:08x}", "    ret"]
        return out


def gen_fpsimd(b: Bank) -> None:
    ld_d = vaddr("x2", 0) + [f"ldr q0, [x2, #{VOFF}]"]
    ld_n = vaddr("x3", 8) + [f"ldr q1, [x3, #{VOFF}]"]
    ld_m = vaddr("x4", 16) + [f"ldr q2, [x4, #{VOFF}]"]
    ld_a = vaddr("x5", 24) + [f"ldr q3, [x5, #{VOFF}]"]
    st_d = [f"str q0, [x2, #{VOFF}]"]
    # Operand: d[7:0] n[15:8] m[23:16] a[31:24] stub[47:32]; general
    # registers are state slots (31 resolved at translation).
    b.add("fp_dn", ld_d + ld_n + STUB_CALL + st_d + NEXT)
    b.add("fp_dnm", ld_d + ld_n + ld_m + STUB_CALL + st_d + NEXT)
    b.add("fp_dnma", ld_d + ld_n + ld_m + ld_a + STUB_CALL + st_d + NEXT)
    b.add("fp_cmp", ld_n + ld_m + STUB_CALL + NEXT, True)
    b.add("fp_xv", ld_n + STUB_CALL + stslot("x9", "x2", 0) + NEXT)
    b.add("fp_xv_f", ld_n + STUB_CALL + stslot("x9", "x2", 0) + NEXT, True)
    b.add("fp_vx", ld_d + ldslot("x9", "x3", 8) + STUB_CALL + st_d + NEXT)
    tbl = ld_d + ["ubfx x3, x22, #8, #8"]
    for k in range(4):
        tbl += [f"add x6, x3, #{k}", "and x6, x6, #31", "add x6, x20, x6, lsl #4",
                f"ldr q{1 + k}, [x6, #{VOFF}]"]
    tbl += vaddr("x4", 16) + [f"ldr q5, [x4, #{VOFF}]"]
    b.add("fp_tbl", tbl + STUB_CALL + st_d + NEXT)
    # FCCMP/FCCMPE: op = n << 8 | m << 16 | nzcv << 24 | FCMP(E) stub << 32.
    fcc = [b.add(f"fp_fccmp_{c}", [f"b.{c} 1f", "ubfx x9, x22, #24, #4", "lsl x9, x9, #28",
                                   "msr nzcv, x9"] + NEXT + ["1:"] + ld_n + ld_m + STUB_CALL + NEXT,
                 True) for c in CONDS]
    b.table("kFccmp", [14], fcc)
    # Constants (MOVI/MVNI/FMOV immediate; ORR/BIC immediate): op = d; extra = {lo, hi}.
    cst = ["ldp x9, x10, [x21], #16"] + vaddr("x2", 0) + [f"add x2, x2, #{VOFF}"]
    b.add("fp_vset", cst + ["stp x9, x10, [x2]"] + NEXT)
    b.add("fp_vorr64", cst + ["ldr x11, [x2]", "orr x11, x11, x9", "stp x11, xzr, [x2]"] + NEXT)
    b.add("fp_vorr128", cst + ["ldp x11, x12, [x2]", "orr x11, x11, x9", "orr x12, x12, x10",
                               "stp x11, x12, [x2]"] + NEXT)
    b.add("fp_vbic64", cst + ["ldr x11, [x2]", "bic x11, x11, x9", "stp x11, xzr, [x2]"] + NEXT)
    b.add("fp_vbic128", cst + ["ldp x11, x12, [x2]", "bic x11, x11, x9", "bic x12, x12, x10",
                               "stp x11, x12, [x2]"] + NEXT)


VLDST = [  # name, size_log2, store
    ("strb_v", 0, True), ("ldrb_v", 0, False), ("strh_v", 1, True), ("ldrh_v", 1, False),
    ("strs_v", 2, True), ("ldrs_v", 2, False), ("strd_v", 3, True), ("ldrd_v", 3, False),
    ("strq_v", 4, True), ("ldrq_v", 4, False)]
VREG = "bhsdq"


def gen_vldst(b: Bank) -> None:
    """FP/SIMD LDR/STR/LDP/STP: host instructions on host v15 (v14 for pairs)."""
    t = []
    for name, size, store in VLDST:
        insn = f"{'str' if store else 'ldr'} {VREG[size]}15, [x10, x14]"
        rows = []
        for mode in MODES:
            variants = []
            for sh in (0, 1):
                shift = size if (mode.startswith("reg") and sh) else 0
                if sh and (not mode.startswith("reg") or size == 0):
                    variants.append(variants[0])
                    continue
                wb = mode if mode in ("pre", "post") else None
                desc = desc_of(size, store, False, False, wb=wb) | DESC["D_VREG"]
                gname = f"{name}_{mode}" + (f"_s{shift}" if mode.startswith("reg") else "")
                body = address(mode, shift)
                if store:
                    body += vaddr("x2", 0) + [f"ldr q15, [x2, #{VOFF}]"]
                body += ["and x10, x9, " + UNTAG]
                body += probe("x24" if store else "x23", 1 << size, "1f")
                body += [insn] + writeback(mode)
                if not store:
                    body += vaddr("x2", 0) + [f"str q15, [x2, #{VOFF}]"]
                body += NEXT + ["1:"] + call_helper("van_h_mem", [
                    "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
                variants.append(b.add(gname, body))
            rows.append(variants)
        t.append(rows)
    b.table("kVLdSt", [len(VLDST), len(MODES), 2], t)

    lit = []
    for size in (2, 3, 4):
        desc = desc_of(size, False, False, False, literal=True) | DESC["D_VREG"]
        body = (address("lit", 0) + ["mov x10, x9"] + probe("x23", 1 << size, "1f")
                + [f"ldr {VREG[size]}15, [x10, x14]"] + vaddr("x2", 0)
                + [f"str q15, [x2, #{VOFF}]"] + NEXT + ["1:"]
                + call_helper("van_h_mem", ["mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"]))
        lit.append(b.add(f"ldr{VREG[size]}_v_lit", body))
    b.table("kVLdLit", [3], lit)

    t = []
    for size in (2, 3, 4):
        for store in (True, False):
            row = []
            for mode in ("off", "pre", "post"):
                wb = mode if mode != "off" else None
                desc = desc_of(size, store, False, False, pair=True, wb=wb) | DESC["D_VREG"]
                r = VREG[size]
                insn = f"{'stp' if store else 'ldp'} {r}14, {r}15, [x12]"
                body = address(mode, 0)
                if store:
                    body += (vaddr("x2", 0) + [f"ldr q14, [x2, #{VOFF}]"]
                             + vaddr("x4", 16) + [f"ldr q15, [x4, #{VOFF}]"])
                body += ["and x10, x9, " + UNTAG]
                body += probe("x24" if store else "x23", 2 << size, "1f")
                body += ["add x12, x10, x14", insn] + writeback(mode)
                if not store:
                    body += (vaddr("x2", 0) + [f"str q14, [x2, #{VOFF}]"]
                             + vaddr("x4", 16) + [f"str q15, [x4, #{VOFF}]"])
                body += NEXT + ["1:"] + call_helper("van_h_mem", [
                    "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
                row.append(b.add(f"{'stp' if store else 'ldp'}{r}_v_{mode}", body))
            t.append(row)
    b.table("kVLdStPair", [6, 3], t)  # [size-2][load][mode]: index (size-2)*2 + load


def gen_vstruct(b: Bank) -> None:
    """LD1-LD4/ST1-ST4 (multiple, single lane, replicate) through stubs.

    op = t | n << 8 | m << 16 (post-index slot) | (bytes-1) << 24 | stub << 32.
    The access goes through the TLB (or van_h_addr, which bounces a page
    crossing through a per-vCPU buffer); the stub is the instruction on [x12]
    with the list in host v0..v(k-1).
    """
    t = []
    for load in (0, 1):
        per_k = []
        for k in (1, 2, 3, 4):
            per_wb = []
            for wb in ("none", "imm", "reg"):
                ldv = ["and x4, x22, #0x1f"]
                for i in range(k):
                    ldv += ([f"add x5, x4, #{i}", "and x5, x5, #31"] if i else ["mov x5, x4"])
                    ldv += ["add x5, x20, x5, lsl #4", f"ldr q{i}, [x5, #{VOFF}]"]
                stv = []
                for i in range(k):
                    stv += ([f"add x5, x4, #{i}", "and x5, x5, #31"] if i else ["mov x5, x4"])
                    stv += ["add x5, x20, x5, lsl #4", f"str q{i}, [x5, #{VOFF}]"]
                wbc = []
                if wb == "imm":
                    wbc = ["ubfx x11, x22, #24, #8", "add x11, x11, #1", "add x9, x9, x11"]
                elif wb == "reg":
                    wbc = ldslot("x11", "x6", 16) + ["add x9, x9, x11"]
                if wbc:
                    wbc += stslot("x9", "x3", 8)

                def access(commit: bool) -> list[str]:
                    out = ldv + STUB_CALL
                    if load:
                        out += ["and x4, x22, #0x1f"] + stv
                    if commit:
                        out += ["mov x0, x25", "bl S(van_h_commit)",
                                f"ldr x17, [x25, #{VC['VC_NZCV_SPILL']}]",
                                "msr nzcv, x17 // nzcv-restore", "mov x9, x19"]
                    return out + wbc + NEXT

                tlb = "x23" if load else "x24"
                body = (ldslot("x9", "x3", 8) + [f"and x10, x9, {UNTAG}",
                        "ubfx x11, x22, #24, #8", "add x11, x10, x11", f"and x11, x11, {PAGE_MASK}",
                        f"ubfx x12, x10, #12, #{GEOM['TLB_BITS']}", f"add x12, {tlb}, x12, lsl #4",
                        "ldp x13, x14, [x12]", "eor x13, x13, x11", "cbnz x13, 1f",
                        "add x12, x10, x14"] + access(False) + ["1:"])
                flags = DESC["A_BOUNCE"] | (0 if load else DESC["A_WRITE"])
                desc = ["ubfx x3, x22, #24, #8"] + mov32("w6", flags) + ["orr w3, w3, w6"]
                cont = access(not load)
                body += call_addr_helper("van_h_addr", desc, cont)
                per_wb.append(b.add(f"v{'ld' if load else 'st'}{k}_{wb}", body))
            per_k.append(per_wb)
        t.append(per_k)
    b.table("kVStruct", [2, 4, 3], t)  # [load][k-1][none/imm/reg]


# ---------------------------------------------------------------------------
# Atomics, exclusives, RCpc with offset
# ---------------------------------------------------------------------------

SZ = "bhwx"


def lse_word(size, A, R, o3, opc, rs, rn, rt):
    return (0x38200000 | size << 30 | A << 23 | R << 22 | rs << 16 | o3 << 15 | opc << 12
            | rn << 5 | rt)


def cas_word(size, L, o0, rs, rn, rt):
    return 0x08A07C00 | size << 30 | L << 22 | rs << 16 | o0 << 15 | rn << 5 | rt


def casp_word(sz, L, o0, rs, rn, rt):
    return 0x08207C00 | sz << 30 | L << 22 | rs << 16 | o0 << 15 | rn << 5 | rt


def align_check(size_log2: int, target: str) -> list[str]:
    if size_log2 == 0:
        return []
    return [f"and x11, x10, #{(1 << size_log2) - 1}", f"cbnz x11, {target}"]


def addr_desc(size_log2: int, write: bool, align: int) -> list[str]:
    d = ((1 << size_log2) - 1) | (DESC["A_WRITE"] if write else 0) | (align << DESC["A_ALIGN_SHIFT"])
    return mov32("w3", d)


LSE_OPS = ["ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin", "swp"]


def gen_atomics(b: Bank) -> None:
    # LSE LD<op>/SWP: op = rt (write slot) | rn << 8 | rs (read slot) << 16.
    t = []
    for k, opname in enumerate(LSE_OPS):
        o3, opc = (1, 0) if opname == "swp" else (0, k)
        per_a = []
        for A in (0, 1):
            per_r = []
            for R in (0, 1):
                per_s = []
                for size in range(4):
                    word = lse_word(size, A, R, o3, opc, 15, 12, 8)
                    sfx = ("a" if A else "") + ("l" if R else "")
                    core = ["2:"] + ldslot("x15", "x4", 16) + [
                        f".inst 0x{word:08x} // {opname}{sfx}{SZ[size]}"] + stslot("x8", "x2", 0) + NEXT
                    body = (ldslot("x9", "x3", 8) + [f"and x10, x9, {UNTAG}"]
                            + align_check(size, "1f") + probe("x24", 1 << size, "1f")
                            + ["add x12, x10, x14"] + core + ["1:"]
                            + call_addr_helper("van_h_addr", addr_desc(size, True, size), ["b 2b"]))
                    per_s.append(b.add(f"{opname}{sfx}_{SZ[size]}", body))
                per_r.append(per_s)
            per_a.append(per_r)
        t.append(per_a)
    b.table("kLse", [len(LSE_OPS), 2, 2, 4], t)

    # CAS: op = rs_w | rn << 8 | rt_r << 16 | rs_r << 24.
    t = []
    for L in (0, 1):
        per_o = []
        for o0 in (0, 1):
            per_s = []
            for size in range(4):
                word = cas_word(size, L, o0, 15, 12, 8)
                sfx = ("a" if L else "") + ("l" if o0 else "")
                core = (["2:"] + ldslot("x15", "x5", 24) + ldslot("x8", "x4", 16)
                        + [f".inst 0x{word:08x} // cas{sfx}{SZ[size]}"] + stslot("x15", "x2", 0) + NEXT)
                body = (ldslot("x9", "x3", 8) + [f"and x10, x9, {UNTAG}"]
                        + align_check(size, "1f") + probe("x24", 1 << size, "1f")
                        + ["add x12, x10, x14"] + core + ["1:"]
                        + call_addr_helper("van_h_addr", addr_desc(size, True, size), ["b 2b"]))
                per_s.append(b.add(f"cas{sfx}_{SZ[size]}", body))
            per_o.append(per_s)
        t.append(per_o)
    b.table("kCas", [2, 2, 4], t)

    # CASP: op = s_w | s1_w << 8 | rn << 16 | t_r << 24 | t1_r << 32 | s_r << 40 | s1_r << 48.
    t = []
    for L in (0, 1):
        per_o = []
        for o0 in (0, 1):
            per_s = []
            for sz in (0, 1):
                word = casp_word(sz, L, o0, 4, 12, 6)
                sfx = ("a" if L else "") + ("l" if o0 else "")
                size = 3 if sz else 2  # log2 of the pair
                core = (["2:"] + ldslot("x4", "x7", 40) + ldslot("x5", "x7", 48)
                        + ldslot("x6", "x8", 24) + ["ubfx x8, x22, #32, #8", "ldr x7, [x20, x8, lsl #3]"]
                        + [f".inst 0x{word:08x} // casp{sfx} {'x' if sz else 'w'}"]
                        + stslot("x4", "x2", 0) + stslot("x5", "x3", 8) + NEXT)
                body = (ldslot("x9", "x3", 16) + [f"and x10, x9, {UNTAG}"]
                        + align_check(size + 1, "1f") + probe("x24", 2 << size, "1f")
                        + ["add x12, x10, x14"] + core + ["1:"]
                        + call_addr_helper("van_h_addr", addr_desc(size + 1, True, size + 1), ["b 2b"]))
                per_s.append(b.add(f"casp{sfx}_{'x' if sz else 'w'}", body))
            per_o.append(per_s)
        t.append(per_o)
    b.table("kCasp", [2, 2, 2], t)


def mon_set(size_bytes: int, val: str) -> list[str]:
    """Monitor = {untagged va x10, host x12, size, value}."""
    return [f"stp x10, x12, [x20, #{ST['ST_MON_VA']}]", f"mov x11, #{size_bytes}",
            f"str x11, [x20, #{ST['ST_MON_SIZE']}]", f"str {val}, [x20, #{ST['ST_MON_VAL']}]"]


MON_CLEAR = [f"str xzr, [x20, #{ST['ST_MON_SIZE']}]"]


def gen_exclusives(b: Bank) -> None:
    # LDXR/LDAXR: op = rt_w | rn << 8. A read access; records the monitor.
    t = []
    for o0 in (0, 1):
        row = []
        for size in range(4):
            mn = ("ldaxr" if o0 else "ldxr") + ("bh"[size] if size < 2 else "")
            reg = "x15" if size == 3 else "w15"
            core = (["2:", f"{mn} {reg}, [x12]"] + stslot("x15", "x2", 0)
                    + mon_set(1 << size, "x15") + NEXT)
            body = (ldslot("x9", "x3", 8) + [f"and x10, x9, {UNTAG}"] + align_check(size, "1f")
                    + probe("x23", 1 << size, "1f") + ["add x12, x10, x14"] + core + ["1:"]
                    + call_addr_helper("van_h_addr", addr_desc(size, False, size), ["b 2b"]))
            row.append(b.add(f"{mn}_{SZ[size]}", body))
        t.append(row)
    b.table("kLdxr", [2, 4], t)

    # LDXP/LDAXP: op = rt_w | rn << 8 | rt2_w << 16.
    t = []
    for o0 in (0, 1):
        row = []
        for sz in (0, 1):
            mn = "ldaxp" if o0 else "ldxp"
            r = "x" if sz else "w"
            size = 3 if sz else 2
            if sz:
                mon = [f"stp x10, x12, [x20, #{ST['ST_MON_VA']}]", "mov x11, #16",
                       f"str x11, [x20, #{ST['ST_MON_SIZE']}]",
                       f"stp x15, x8, [x20, #{ST['ST_MON_VAL']}]"]
            else:
                mon = ["orr x7, x15, x8, lsl #32"] + mon_set(8, "x7")
            core = (["2:", f"{mn} {r}15, {r}8, [x12]"] + stslot("x15", "x2", 0)
                    + stslot("x8", "x4", 16) + mon + NEXT)
            body = (ldslot("x9", "x3", 8) + [f"and x10, x9, {UNTAG}"] + align_check(size + 1, "1f")
                    + probe("x23", 2 << size, "1f") + ["add x12, x10, x14"] + core + ["1:"]
                    + call_addr_helper("van_h_addr", addr_desc(size + 1, False, size + 1), ["b 2b"]))
            row.append(b.add(f"{mn}_{r}", body))
        t.append(row)
    b.table("kLdxp", [2, 2], t)

    # STXR/STLXR: op = s_w | rn << 8 | t_r << 16. Host CAS of the observed value.
    def stx(name, size_log2, nbytes, cas_lines):
        fail = ["5:", "mov x9, #1"] + stslot("x9", "x2", 0) + MON_CLEAR + NEXT
        core = (["3:", f"ldr x8, [x20, #{ST['ST_MON_HOST']}]", "eor x8, x8, x12", "cbnz x8, 5f"]
                + cas_lines + ["cbnz x8, 5f", "str xzr, [x20, x2, lsl #3]"]
                + MON_CLEAR + NEXT)
        return (ldslot("x9", "x3", 8) + [f"and x10, x9, {UNTAG}"] + align_check(size_log2, "1f")
                + [f"ldr x11, [x20, #{ST['ST_MON_VA']}]", "eor x11, x11, x10", "cbnz x11, 5f",
                   f"ldr x11, [x20, #{ST['ST_MON_SIZE']}]", f"eor x11, x11, #{nbytes}",
                   "cbnz x11, 5f"]
                + probe("x24", nbytes, "1f") + ["add x12, x10, x14", "and x2, x22, #0xff"] + core
                + fail + ["1:"]
                + call_addr_helper("van_h_addr", addr_desc(size_log2, True, size_log2),
                                   ["and x2, x22, #0xff", "b 3b"]))

    t = []
    for o0 in (0, 1):
        row = []
        for size in range(4):
            mn = ("stlxr" if o0 else "stxr") + ("bh"[size] if size < 2 else "")
            word = cas_word(size, 0, o0, 15, 12, 7)
            cas = ([f"ldr x15, [x20, #{ST['ST_MON_VAL']}]", "mov x6, x15"] + ldslot("x7", "x4", 16)
                   + [f".inst 0x{word:08x} // cas{'l' if o0 else ''}{SZ[size]}", "eor x8, x15, x6"])
            row.append(b.add(f"{mn}_{SZ[size]}", stx(mn, size, 1 << size, cas)))
        t.append(row)
    b.table("kStxr", [2, 4], t)

    # STXP/STLXP: op = s_w | rn << 8 | t_r << 16 | t2_r << 24.
    t = []
    for o0 in (0, 1):
        row = []
        for sz in (0, 1):
            mn = "stlxp" if o0 else "stxp"
            if sz:
                word = casp_word(1, 0, o0, 4, 12, 6)
                cas = ([f"ldp x4, x5, [x20, #{ST['ST_MON_VAL']}]", "mov x14, x4", "mov x15, x5"]
                       + ldslot("x6", "x8", 16) + ldslot("x7", "x8", 24)
                       + [f".inst 0x{word:08x} // casp{'l' if o0 else ''} x",
                          "eor x8, x4, x14", "eor x9, x5, x15", "orr x8, x8, x9"])
                row.append(b.add(f"{mn}_x", stx(mn, 4, 16, cas)))
            else:
                word = cas_word(3, 0, o0, 15, 12, 7)
                cas = ([f"ldr x15, [x20, #{ST['ST_MON_VAL']}]", "mov x6, x15"]
                       + ldslot("x7", "x4", 16) + ldslot("x8", "x5", 24)
                       + ["bfi x7, x8, #32, #32",
                          f".inst 0x{word:08x} // cas{'l' if o0 else ''}x", "eor x8, x15, x6"])
                row.append(b.add(f"{mn}_w", stx(mn, 3, 8, cas)))
        t.append(row)
    b.table("kStxp", [2, 2], t)

    # Fused LL/SC compare-and-swap loop (ART):
    #   L: ld[a]xr Rt, [Xn]; cmp Rt, Re; b.ne F; st[l]xr Ws, Rv, [Xn]; cbnz Ws, L
    # op = t_w | n << 8 | e_r << 16 | v_r << 24 | s_w << 32; extra = {fail Link*, skip bytes}.
    # Any miss or misalignment falls into the unfused entries behind the head.
    t = []
    for acq in (0, 1):
        row = []
        for rel in (0, 1):
            per = []
            for sf in (0, 1):
                size = 3 if sf else 2
                word = cas_word(size, acq, rel, 15, 12, 7)
                r = "x" if sf else "w"
                body = (["ldp x5, x6, [x21], #16"] + ldslot("x9", "x3", 8)
                        + [f"and x10, x9, {UNTAG}"] + align_check(size, "9f")
                        + probe("x24", 1 << size, "9f") + ["add x12, x10, x14"]
                        + ldslot("x15", "x4", 16) + ["mov x8, x15"] + ldslot("x7", "x4", 24)
                        + [f".inst 0x{word:08x} // cas{'a' if acq else ''}{'l' if rel else ''}{SZ[size]}"]
                        + stslot("x15", "x2", 0)
                        + [f"cmp {r}15, {r}8", "b.ne 5f", "ubfx x2, x22, #32, #8",
                           "str xzr, [x20, x2, lsl #3]"] + MON_CLEAR
                        + ["add x21, x21, x6"] + NEXT
                        + ["5:"] + mon_set(1 << size, "x15") + ["mov x22, x5", "b S(van_follow)"]
                        + ["9:"] + NEXT)
                per.append(b.add(f"casloop_{'a' if acq else ''}{'l' if rel else ''}_{r}", body, True))
            row.append(per)
        t.append(row)
    b.table("kCasLoop", [2, 2, 2], t)


def gen_ordered_off(b: Bank) -> None:
    """LDAPUR*/STLUR*: op = rt | rn << 8 | off << 24 (ldst_op); kinds as kLdSt."""
    t = []
    for k, (name, size, _insn, store, signed, dest64) in enumerate(LDST):
        opc = [0, 1, 2, 3][k % 4] if size < 2 else (k - 8 if size == 2 else k - 11)
        word = 0x19000000 | size << 30 | opc << 22 | 12 << 5 | 15
        desc = desc_of(size, store, signed, dest64, ordered=True)
        body = ldslot("x9", "x3", 8) + ["add x9, x9, x22, asr #24"]
        if store:
            body += ldslot("x15", "x2", 0)
        body += [f"and x10, x9, {UNTAG}"] + align_check(size, "1f")
        body += probe("x24" if store else "x23", 1 << size, "1f")
        body += ["add x12, x10, x14", f".inst 0x{word:08x} // {'stlur' if store else 'ldapur'} {name}"]
        if not store:
            body += stslot("x15", "x2", 0)
        body += NEXT + ["1:"] + call_helper("van_h_mem", [
            "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
        t.append(b.add(f"{'stlur' if store else 'ldapur'}_{name}", body))
    b.table("kOrderedOff", [len(LDST)], t)


def fp_tables(stubs: "Stubs") -> list[str]:
    """fp_tables.inc: stub keys and the per-form passthrough descriptors."""
    kind_of = {"vd": 1, "vn": 1, "vm": 1, "va": 1, "vt": 1, "vtbl": 1, "vidx": 1,
               "xn": 2, "xd": 3, "base": 4, "post": 5}
    out = ["// SPDX-License-Identifier: GPL-2.0-or-later",
           "// Generated by engine/gen/gen_gadgets.py from gen/a64_fpsimd.py. Do not edit.",
           "", f"inline constexpr uint32_t kFpStubCount = {len(stubs.keys)};",
           "inline constexpr uint32_t kFpKeys[] = {"]
    for i in range(0, len(stubs.keys), 8):
        out.append("    " + ", ".join(f"0x{k:08x}u" for k in stubs.keys[i:i + 8]) + ",")
    out += ["};", "", "inline constexpr FpInfo kFpInfo[] = {"]
    by_name = a64_fpsimd.form_by_name()
    idx = {}
    for f in a64_fpsimd.FORMS:
        src = by_name[f.keys_of] if f.keys_of else f
        first, count = stubs.ranges.get(src.name, (0, 0))
        _, _, fields, _ = a64_fpsimd.parse(f.pattern)
        roles = []
        for n, lsb, w in fields:
            role = f.roles.get(n)
            if role:
                roles.append(f"{{{lsb}, {w}, {kind_of[role]}, {a64_fpsimd.OP_BYTE[role]}}}")
        while len(roles) < 4:
            roles.append("{0, 0, 0, 0}")
        nregs = f.nregs if isinstance(f.nregs, int) else 0
        fam = f.family() if f.emitter == "fp" else ""
        gid = f"G_{fam}" if fam else "G_COUNT"
        rm = a64_fpsimd.regmask(f) | ((1 << 23) if f.keys_of else 0)
        idx[f.name] = len(idx)
        out.append(f"    {{F_{f.name}, {gid}, {first}, {count}, 0x{rm:08x}u, {nregs}, "
                   f"{int(f.flags)}, {{{', '.join(roles)}}}}},")
    out += ["};", "", "inline constexpr int16_t kFpInfoOf(FormId f) {", "    switch (f) {"]
    for name, i in idx.items():
        out.append(f"    case F_{name}: return {i};")
    out += ["    default: return -1;", "    }", "}", ""]
    return out


# ---------------------------------------------------------------------------
# Shared tails and the entry trampoline (hand-written, not gadgets)
# ---------------------------------------------------------------------------

def tails() -> list[str]:
    st, vc, lk = ST, VC, LK
    out = []
    out += ["VFUNC S(van_enter)",
            "// w0 van_enter(van_cpu* x0, van_cpu_state* x1, void* gadget x2, const uint64_t* op x3)",
            "stp x29, x30, [sp, #-160]!", "mov x29, sp",
            "stp x19, x20, [sp, #16]", "stp x21, x22, [sp, #32]",
            "stp x23, x24, [sp, #48]", "stp x25, x26, [sp, #64]",
            "stp x27, x28, [sp, #80]", "stp d8, d9, [sp, #96]",
            "stp d10, d11, [sp, #112]", "stp d12, d13, [sp, #128]",
            "stp d14, d15, [sp, #144]",
            "mov x25, x0", "mov x20, x1",
            f"ldp x23, x24, [x25, #{vc['VC_RTLB']}]",
            f"ldp x26, x28, [x25, #{vc['VC_BUDGET']}]",
            f"ldr x9, [x20, #{st['ST_PSTATE']}]",
            "and x9, x9, #0xf0000000",
            "msr nzcv, x9 // nzcv-restore",
            "mov x21, x3", "sub x27, x21, #8", "ldr x22, [x21], #8", "br x2",
            "VEND S(van_enter)", ""]
    out += ["VFUNC S(van_leave)",
            "// w0 = exit code. Every exit path of the stream ends here.",
            "mrs x9, nzcv",
            f"ldr x10, [x20, #{st['ST_PSTATE']}]",
            "and x10, x10, #0xffffffff0fffffff", "orr x10, x10, x9",
            f"str x10, [x20, #{st['ST_PSTATE']}]",
            f"str x26, [x25, #{vc['VC_BUDGET']}]",
            f"stp x21, x27, [x25, #{vc['VC_EXIT_CURSOR']}]",
            "ldp d14, d15, [sp, #144]", "ldp d12, d13, [sp, #128]",
            "ldp d10, d11, [sp, #112]", "ldp d8, d9, [sp, #96]",
            "ldp x27, x28, [sp, #80]", "ldp x25, x26, [sp, #64]",
            "ldp x23, x24, [sp, #48]", "ldp x21, x22, [sp, #32]",
            "ldp x19, x20, [sp, #16]", "ldp x29, x30, [sp], #160", "ret",
            "VEND S(van_leave)", ""]
    out += ["VFUNC S(van_follow)",
            "// x22 = Link*: poll pending, charge the budget, enter the target.",
            f"ldr w9, [x25, #{vc['VC_PENDING']}]",
            f"ldr x10, [x22, #{lk['LK_NINSN']}]",
            "cbnz w9, 1f",
            "sub x26, x26, x10",
            "tbnz x26, #63, 2f",
            f"ldp x16, x21, [x22, #{lk['LK_GADGET']}]",
            "sub x27, x21, #8", "ldr x22, [x21], #8", "br x16",
            "1:", "b S(van_follow_pending)",
            "2:", "b S(van_follow_budget)",
            "VEND S(van_follow)", ""]
    out += ["VFUNC S(van_follow_pending)",
            "// x22 = Link*: pending bits at a transition; state->pc = its target.",
            f"ldr x9, [x22, #{lk['LK_PC']}]", f"str x9, [x20, #{st['ST_PC']}]",
            f"mov w0, #{CODE['VC_EXIT_PENDING']}", "b S(van_leave)",
            "VEND S(van_follow_pending)", ""]
    out += ["VFUNC S(van_follow_budget)",
            "// x22 = Link*, x10 = its charge: the budget ran out at a transition.",
            "add x26, x26, x10",
            f"ldr x9, [x22, #{lk['LK_PC']}]", f"str x9, [x20, #{st['ST_PC']}]",
            f"mov w0, #{CODE['VC_EXIT_BUDGET']}", "b S(van_leave)",
            "VEND S(van_follow_budget)", ""]
    out += ["VFUNC S(van_indirect)",
            "// x9 = branch target (canonical): alignment, then the per-mm table.",
            "and x10, x9, #3", "cbnz x10, 2f",
            "eor x10, x9, x9, lsr #14",  # slot: target bits 2.. xor bits 16..
            f"ubfx x10, x10, #2, #{GEOM['ITAB_BITS']}",
            "add x10, x28, x10, lsl #4",
            "ldp x11, x12, [x10]",
            "eor x11, x11, x9", "cbnz x11, 1f",
            "mov x22, x12"] + follow() + [
            "1:", f"str x9, [x20, #{st['ST_PC']}]",
            f"mov w0, #{CODE['VC_EXIT_INDIRECT']}", "b S(van_leave)",
            "2:", f"str x9, [x20, #{st['ST_PC']}]",
            f"mov w0, #{CODE['VC_EXIT_PCALIGN']}", "b S(van_leave)",
            "VEND S(van_indirect)", ""]
    return out


PRELUDE = """\
// SPDX-License-Identifier: GPL-2.0-or-later
// Generated by engine/gen/gen_gadgets.py. Do not edit.
#if defined(__APPLE__)
#define S(name) _##name
#define G(name) _van_g_##name
#define LOCAL(name) L##name
#define PRIVATE .private_extern
.macro VFUNC name
    .p2align 4
    .globl \\name
    .private_extern \\name
\\name:
.endm
.macro VEND name
.endm
    .text
#else
#define S(name) name
#define G(name) van_g_##name
#define LOCAL(name) .L##name
#define PRIVATE .hidden
.macro VFUNC name
    .p2align 4
    .globl \\name
    .hidden \\name
    .type \\name, %function
\\name:
.endm
.macro VEND name
    .size \\name, . - \\name
.endm
    .section .note.GNU-stack,"",%progbits
    .text
#endif
"""


def check(b: Bank, asm_tail: list[str], stubs: "Stubs | None" = None) -> list[str]:
    errors = []
    if stubs is not None:
        # A flag-writing form must run through a flag-setting family, and a
        # flag-preserving family must never call a flag-writing stub.
        flag_families = {n for n, _, sf in b.gadgets if sf}
        for f in a64_fpsimd.FORMS:
            if f.emitter != "fp":
                continue
            fam = f.family()
            if fam not in b.names:
                errors.append(f"{f.name}: family {fam} has no gadget")
            elif f.flags != (fam in flag_families):
                errors.append(f"{f.name}: flags {f.flags} but family {fam} is "
                              f"{'flag-setting' if fam in flag_families else 'flag-preserving'}")
    for name, lines, sets_flags in b.gadgets:
        for line in lines:
            code = line.split("//")[0]
            if X18.search(code):
                errors.append(f"{name}: names x18: {line}")
            if FLAG_SETTERS.search(code) and not sets_flags and "nzcv-restore" not in line:
                errors.append(f"{name}: flag-setting instruction in a flag-preserving gadget: {line}")
        if "9:" in lines and lines.count("9:") != 1:
            errors.append(f"{name}: label 9 defined more than once")
    for line in asm_tail:
        if X18.search(line.split("//")[0]):
            errors.append(f"tails: names x18: {line}")
    return errors


def gen_cache_va(b: Bank) -> None:
    # DC CVAC/CVAU/CIVAC: op = rt. Nothing to maintain, but the address must
    # translate for reading (a miss goes to the helper, which faults or fills).
    b.add("dc_va", ldslot("x9", "x2", 0)
          + ["and x10, x9, #0x00ffffffffffffff"]
          + probe("x23", 1, "1f")
          + NEXT + ["1:"] + call_helper("van_h_dc_va", ["mov x1, x9", "mov x2, x22", "mov w3, #0"]))


def address_sp(mode: str, check: bool) -> list[str]:
    """Tagged address into x9 for a base of SP (its displacement baked in),
    after the SP alignment check when check is set (fails to label 7)."""
    out = [f"ldr x9, [x20, #{ST['ST_SP']}]"]
    if check:
        out += ["and x11, x9, #15", "cbnz x11, 7f"]
    if mode in ("off", "pre"):
        out += ["add x9, x9, x22, asr #24"]
    return out


def writeback_sp(mode: str) -> list[str]:
    if mode == "pre":
        return [f"str x9, [x20, #{ST['ST_SP']}]"]
    if mode == "post":
        return ["add x11, x9, x22, asr #24", f"str x11, [x20, #{ST['ST_SP']}]"]
    return []


SP_FAIL = ["7:", f"mov w0, #{CODE['VC_EXIT_SPALIGN_AT']}", "b S(van_leave)"]


def gen_sp_access(b: Bank) -> None:
    """Loads and stores with SP as their base (immediate offset, pre- and
    post-index): SP's displacement baked in, and with SP's alignment check
    folded in for the first such access of a block (_c). Same operands and
    slow paths as the generic gadgets; a misaligned SP leaves with
    VC_EXIT_SPALIGN_AT, the PC from the cursor."""
    sp_modes = ("off", "pre", "post")
    for check in (False, True):
        sfx = "_c" if check else ""
        t = []
        for name, size, insn, store, signed, dest64 in LDST:
            row = []
            for mode in sp_modes:
                desc = desc_of(size, store, signed, dest64, wb=None if mode == "off" else mode)
                body = address_sp(mode, check)
                if store:
                    body += ldslot("x15", "x2", 0)
                body += ["and x10, x9, " + UNTAG]
                body += probe("x24" if store else "x23", 1 << size, "1f")
                body += [insn] + writeback_sp(mode)
                if not store:
                    body += ["mov x19, x15"] + stslot("x15", "x2", 0)
                body += NEXT + ["1:"] + call_helper("van_h_mem", [
                    "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"], None if store else RELOAD19)
                if check:
                    body += SP_FAIL
                if store:
                    row.append(b.add(f"{name}_{mode}_sp{sfx}", body))
                else:
                    row.append(b.producer(f"{name}_{mode}_sp{sfx}", body))
            t.append(row)
        b.table(f"kLdStSp{'C' if check else ''}", [len(LDST), 3], t)

        pairs = [
            ("stpw", 2, "stp w6, w7, [x12]", True, False, False),
            ("ldpw", 2, "ldp w6, w7, [x12]", False, False, False),
            ("ldpsw", 2, "ldpsw x6, x7, [x12]", False, True, True),
            ("stpx", 3, "stp x6, x7, [x12]", True, False, False),
            ("ldpx", 3, "ldp x6, x7, [x12]", False, False, False),
        ]
        t = []
        for name, size, insn, store, signed, dest64 in pairs:
            row = []
            for mode in sp_modes:
                desc = desc_of(size, store, signed, dest64, pair=True, wb=None if mode == "off" else mode)
                body = address_sp(mode, check)
                if store:
                    body += ldslot("x6", "x2", 0) + ldslot("x7", "x4", 16)
                body += ["and x10, x9, " + UNTAG]
                body += probe("x24" if store else "x23", 2 << size, "1f")
                body += ["add x12, x10, x14", insn] + writeback_sp(mode)
                if not store:
                    body += stslot("x6", "x2", 0) + stslot("x7", "x4", 16)
                body += NEXT + ["1:"] + call_helper("van_h_mem", [
                    "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
                if check:
                    body += SP_FAIL
                row.append(b.add(f"{name}_{mode}_sp{sfx}", body))
            t.append(row)
        b.table(f"kLdStPairSp{'C' if check else ''}", [len(pairs), 3], t)

        t = []
        for name, size, store in VLDST:
            vinsn = f"{'str' if store else 'ldr'} {VREG[size]}15, [x10, x14]"
            row = []
            for mode in sp_modes:
                desc = desc_of(size, store, False, False, wb=None if mode == "off" else mode) | DESC["D_VREG"]
                body = address_sp(mode, check)
                if store:
                    body += vaddr("x2", 0) + [f"ldr q15, [x2, #{VOFF}]"]
                body += ["and x10, x9, " + UNTAG]
                body += probe("x24" if store else "x23", 1 << size, "1f")
                body += [vinsn] + writeback_sp(mode)
                if not store:
                    body += vaddr("x2", 0) + [f"str q15, [x2, #{VOFF}]"]
                body += NEXT + ["1:"] + call_helper("van_h_mem", [
                    "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
                if check:
                    body += SP_FAIL
                row.append(b.add(f"{name}_{mode}_sp{sfx}", body))
            t.append(row)
        b.table(f"kVLdStSp{'C' if check else ''}", [len(VLDST), 3], t)

        t = []
        for size in (2, 3, 4):
            for store in (True, False):
                row = []
                for mode in sp_modes:
                    desc = desc_of(size, store, False, False, pair=True,
                                   wb=None if mode == "off" else mode) | DESC["D_VREG"]
                    r = VREG[size]
                    insn = f"{'stp' if store else 'ldp'} {r}14, {r}15, [x12]"
                    body = address_sp(mode, check)
                    if store:
                        body += (vaddr("x2", 0) + [f"ldr q14, [x2, #{VOFF}]"]
                                 + vaddr("x4", 16) + [f"ldr q15, [x4, #{VOFF}]"])
                    body += ["and x10, x9, " + UNTAG]
                    body += probe("x24" if store else "x23", 2 << size, "1f")
                    body += ["add x12, x10, x14", insn] + writeback_sp(mode)
                    if not store:
                        body += (vaddr("x2", 0) + [f"str q14, [x2, #{VOFF}]"]
                                 + vaddr("x4", 16) + [f"str q15, [x4, #{VOFF}]"])
                    body += NEXT + ["1:"] + call_helper("van_h_mem", [
                        "mov x1, x9", "mov x2, x22", f"mov w3, #{desc}"])
                    if check:
                        body += SP_FAIL
                    row.append(b.add(f"{'stp' if store else 'ldp'}{r}_v_{mode}_sp{sfx}", body))
                t.append(row)
        b.table(f"kVLdStPairSp{'C' if check else ''}", [6, 3], t)


def gen_block_head(b: Bank) -> None:
    # Block entry counter (profiling engines): op = &counter. A plain
    # increment; blocks that several vCPUs enter at once may lose counts.
    b.add("count", ["ldr x9, [x22]", "add x9, x9, #1", "str x9, [x22]"] + NEXT)
    # Precompiled code: op = fn; data = {ctx, entry pc}. Calls
    # fn(state, env, ctx) with NZCV in state->pstate and pc = entry pc; it
    # returns {pc x0, reason x1}. NEXT, or FALLBACK at another pc, continues
    # at pc like an indirect branch; FALLBACK at the entry runs the block's
    # own stream, which follows this entry. Flag-setting: the code's NZCV
    # comes back from state->pstate.
    b.add("pre_call", [
        "ldp x2, x19, [x21], #16",
        "mrs x9, nzcv",
        f"ldr x10, [x20, #{ST['ST_PSTATE']}]",
        "and x10, x10, #0xffffffff0fffffff", "orr x10, x10, x9",
        f"str x10, [x20, #{ST['ST_PSTATE']}]",
        f"str x19, [x20, #{ST['ST_PC']}]",
        "mov x0, x20",
        f"ldr x1, [x25, #{VC['VC_PRE_ENV']}]",
        "blr x22",
        f"ldr x9, [x20, #{ST['ST_PSTATE']}]",
        "and x9, x9, #0xf0000000",
        "msr nzcv, x9",
        "cbz x1, 1f",
        "eor x9, x0, x19",
        "cbnz x9, 1f"] + NEXT + [
        "1:",
        "lsl x9, x0, #8", "asr x9, x9, #8",
        "b S(van_indirect)"], True)


# ---------------------------------------------------------------------------
# Region runtime (native units, engine/README.md "Native units"): the head
# gadgets that enter a unit, and the tails and trampolines unit code reaches
# through the vCPU block's VC_RH table. Emitted after the stub table, so the
# existing bank keeps its layout.
# ---------------------------------------------------------------------------

def rgn_moves(op: str) -> list[str]:
    """Loads (op 'ld') or stores ('st') of the pinned map's guest registers
    between their hosts and van_cpu_state, ldp/stp for adjacent slots."""
    regs = [(g, h) for g, h in enumerate(RGN_MAP) if h is not None]
    out, i = [], 0
    while i < len(regs):
        g, h = regs[i]
        if i + 1 < len(regs) and regs[i + 1][0] == g + 1:
            out.append(f"{op}p x{h}, x{regs[i + 1][1]}, [x20, #0x{8 * g:x}]")
            i += 2
        else:
            out.append(f"{op}r x{h}, [x20, #0x{8 * g:x}]")
            i += 1
    return out


def rgn_stat(k: str) -> list[str]:
    off = RGN["VC_RGN_STAT"] + 8 * RGN[f"STAT_{k}"]
    return [f"ldr x10, [x25, #{off}]", "add x10, x10, #1", f"str x10, [x25, #{off}]"]


def gen_region(b: Bank) -> None:
    # Head of a block whose first instruction a unit covers (after count):
    # op = native entry; data = {binding, the block's charge}. Refunds the
    # charge (region code charges what it runs), loads the pinned registers
    # (pinned map) and branches into the unit; nothing of the block follows.
    stat = [f"ldr x9, [x25, #{RGN['VC_RGN_STAT'] + 8 * RGN['STAT_ENTERS']}]", "add x9, x9, #1",
            f"str x9, [x25, #{RGN['VC_RGN_STAT'] + 8 * RGN['STAT_ENTERS']}]"]
    head = ["ldp x27, x9, [x21]", "add x26, x26, x9"] + stat + ["mov x16, x22"]
    b.add("rgn_enter", head + rgn_moves("ld") + ["br x16"])
    b.add("rgn_enter_s", head + ["br x16"])
    # An unresolved exit link of a binding whose target is an exit block: as
    # `unresolved`, with the run loop told the target's key mode by the code.
    b.add("unresolved_x", [
        f"str x22, [x25, #{VC['VC_EXIT_LINK']}]",
        f"ldr x9, [x22, #{LK['LK_PC']}]",
        f"str x9, [x20, #{ST['ST_PC']}]",
        f"mov w0, #{CODE['VC_EXIT_RGN_RESOLVE']}",
        "b S(van_leave)"])
    b.late.update({"rgn_enter", "rgn_enter_s", "unresolved_x"})


def rgn_tails() -> list[str]:
    st, vc = ST, VC
    rh = {k: RGN["VC_RH"] + 8 * v for k, v in RH.items() if k != "RH_COUNT"}
    spill = [f"stp x{2 * i}, x{2 * i + 1}, [x25, #{RGN['VC_RGN_SPILL'] + 16 * i}]" for i in range(8)]
    reload = [f"ldp x{2 * i}, x{2 * i + 1}, [x25, #{RGN['VC_RGN_SPILL'] + 16 * i}]" for i in range(8)]
    nzcv_save = ["mrs x9, nzcv", f"str x9, [x25, #{vc['VC_NZCV_SPILL']}]"]
    nzcv_load = [f"ldr x9, [x25, #{vc['VC_NZCV_SPILL']}]", "msr nzcv, x9 // nzcv-restore"]
    pc_of_word = [f"ldr x9, [x27, #{RGN['BND_VA']}]", "add x9, x9, w17, uxtw #2",
                  f"str x9, [x20, #{st['ST_PC']}]"]
    itab = f"ldr x28, [x25, #{vc['VC_ITAB']}]"
    out = []

    def fn(name: str, body: list[str], comment: str) -> None:
        out.extend([f"VFUNC S({name})", f"// {comment}"] + body + [f"VEND S({name})", ""])

    for sfx, wb in (("p", rgn_moves("st")), ("s", [])):
        m = "pinned map" if sfx == "p" else "state map"
        fn(f"van_rgn_exit_{sfx}", wb + rgn_stat("EXITS") + [itab, "mov x22, x17", "b S(van_follow)"],
           f"RH_EXIT ({m}): x17 = exit link in the binding; continue in gadget code through it")
        fn(f"van_rgn_step_{sfx}", wb + pc_of_word + rgn_stat("STEPS")
           + [f"mov w0, #{CODE['VC_EXIT_RGN_STEP']}", "b S(van_leave)"],
           f"RH_STEP ({m}): w17 = word; the run loop runs it in its exit block")
        fn(f"van_rgn_poll_{sfx}", wb + pc_of_word + rgn_stat("POLLS")
           + [f"mov w0, #{CODE['VC_EXIT_RGN_POLL']}", "b S(van_leave)"],
           f"RH_POLL ({m}): w17 = word of the transfer not taken; pending bits or budget")
        fn(f"van_rgn_insn_{sfx}", wb + pc_of_word + [f"str x16, [x25, #{vc['VC_EXIT_RAW']}]"]
           + rgn_stat("INSN") + [f"mov w0, #{CODE['VC_EXIT_INSN']}", "b S(van_leave)"],
           f"RH_INSN ({m}): x16 = exit raw, w17 = word of the instruction")
        fn(f"van_rgn_indirect_{sfx}", wb + rgn_stat("INDIRECT") + ["mov x9, x16", itab, "b S(van_indirect)"],
           f"RH_INDIRECT ({m}): x16 = BranchAddr target; the gadget path's indirect branch")
        fn(f"van_rgn_link_gadgets_{sfx}", wb + rgn_stat("EXITS") + ["mov x22, x27", itab, "b S(van_follow)"],
           f"RH_LINK_GADGETS ({m}): from a link slot, x27 = the owner's exit link")
        fn(f"van_rgn_gadget_target_{sfx}", ["mov x16, x27", f"b S(van_rgn_indirect_{sfx})"],
           f"entry of the record of an uncovered indirect target ({m}): x27 = the target; RH_INDIRECT")
    # Trampolines (both maps): host x0-x15, x30 and NZCV saved in the vCPU
    # block; the C helper keeps x19-x28 (AAPCS64).
    fn("van_rgn_fill", spill + [f"str x30, [x25, #{RGN['VC_RGN_LR']}]",
                                f"str x17, [x25, #{RGN['VC_RGN_X17']}]"] + nzcv_save
       + ["mov x0, x25", "mov x1, x16", "mov x2, x17", "bl S(van_rgn_fill_c)", "mov x16, x0"]
       + nzcv_load + [f"ldr x17, [x25, #{RGN['VC_RGN_X17']}]", f"ldr x30, [x25, #{RGN['VC_RGN_LR']}]"]
       + reload + ["ret"],
       "RH_FILL (call): x16 = untagged va, x17 = descriptor; x16 = 0 when the TLB holds the page now")
    fn("van_rgn_spw", spill + [f"str x30, [x25, #{RGN['VC_RGN_LR']}]",
                               f"str x17, [x25, #{RGN['VC_RGN_X17']}]"] + nzcv_save
       + ["mov x0, x25", "mov x1, x16", "mov x2, x17", "bl S(van_rgn_spw_c)", "mov x16, x0"]
       + nzcv_load + [f"ldr x17, [x25, #{RGN['VC_RGN_X17']}]", f"ldr x30, [x25, #{RGN['VC_RGN_LR']}]"]
       + reload + ["ret"],
       "RH_SPW (call): x16 = untagged va of an SP access, x17 = descriptor; x16 = 0 when the window covers it")
    fn("van_rgn_resolve", spill + [f"str x30, [x25, #{RGN['VC_RGN_LR']}]",
                                   f"str x16, [x25, #{RGN['VC_RGN_X16']}]"] + nzcv_save
       + ["mov x0, x25", "mov x1, x16", "mov x2, x17", "mov x3, x27", "bl S(van_rgn_resolve_c)",
          "mov x17, x0"]
       + nzcv_load + [f"ldr x16, [x25, #{RGN['VC_RGN_X16']}]", f"ldr x30, [x25, #{RGN['VC_RGN_LR']}]"]
       + reload + ["ret"],
       "RH_RESOLVE (call): x16 = target, x17 = IC slot or 0; x17 = entry record or 0")
    fn("van_rgn_link_resolve", spill + [f"str x30, [x25, #{RGN['VC_RGN_LR']}]"] + nzcv_save
       + ["mov x0, x25", "mov x1, x27", "mov x2, x17", "bl S(van_rgn_link_resolve_c)", "mov x17, x0"]
       + nzcv_load + [f"ldr x30, [x25, #{RGN['VC_RGN_LR']}]"] + reload
       + ["ldp x16, x27, [x17]", "br x16"],
       "RH_LINK_RESOLVE: an unresolved link slot, x17 = the slot, x27 = its owner; x30 kept")
    # An empty region ring entry's host address: a RET matched it only if its
    # register held VAN_RGN_NO_PC, whose BranchAddr is -4.
    fn("van_rgn_ring_empty", [f"ldr x17, [x25, #{rh['RH_INDIRECT']}]", "mov x16, #-4", "br x17"],
       "host return address of an empty region ring entry: the indirect path to BranchAddr(NO_PC)")
    return out


def check_region(tail: list[str]) -> list[str]:
    """rgn_enter loads and the pinned tails store exactly the pinned map."""
    errors = []
    want = {(8 * g, h) for g, h in enumerate(RGN_MAP) if h is not None}

    def moved(lines: list[str], op: str) -> set:
        got = set()
        for line in lines:
            m = re.fullmatch(rf"{op}p x(\d+), x(\d+), \[x20, #0x([0-9a-f]+)\]", line)
            if m:
                off = int(m.group(3), 16)
                got |= {(off, int(m.group(1))), (off + 8, int(m.group(2)))}
            m = re.fullmatch(rf"{op}r x(\d+), \[x20, #0x([0-9a-f]+)\]", line)
            if m:
                got.add((int(m.group(2), 16), int(m.group(1))))
        return got
    if moved(rgn_moves("ld"), "ld") != want:
        errors.append("rgn_enter: loads differ from the pinned map")
    for name in ("exit", "step", "poll", "insn", "indirect", "link_gadgets"):
        start = tail.index(f"VFUNC S(van_rgn_{name}_p)")
        body = tail[start:tail.index(f"VEND S(van_rgn_{name}_p)")]
        if moved(body, "st") != want:
            errors.append(f"van_rgn_{name}_p: write-back differs from the pinned map")
        sbody = tail[tail.index(f"VFUNC S(van_rgn_{name}_s)"):tail.index(f"VEND S(van_rgn_{name}_s)")]
        if moved(sbody, "st"):
            errors.append(f"van_rgn_{name}_s: the state map writes nothing back")
    return errors


def build() -> tuple[Bank, list[str]]:
    # New families go last: moving existing gadgets changes host branch
    # prediction (docs/optimization-history.md).
    b = Bank()
    gen_core(b)
    gen_moves(b)
    gen_alu(b)
    gen_ldst(b)
    gen_system(b)
    gen_fused(b)
    gen_fpsimd(b)
    gen_vldst(b)
    gen_vstruct(b)
    gen_atomics(b)
    gen_exclusives(b)
    gen_ordered_off(b)
    gen_cache_va(b)
    gen_block_head(b)
    gen_sp_access(b)
    b.add_forwards()
    b.add_pairs(PAIRS)
    gen_region(b)
    return b, tails() + rgn_tails()


def write_outputs(b: Bank, tail: list[str], out: Path, stubs: "Stubs") -> None:
    out.mkdir(parents=True, exist_ok=True)

    def indent(lines: list[str]) -> list[str]:
        return ["    " + line if line and not line.startswith(("VFUNC", "VEND", "//")) and not line.endswith(":")
                else line for line in lines]

    def gadget(name: str, lines: list[str]) -> list[str]:
        return ([f"VFUNC G({name})"] + [line if line.endswith(":") else "    " + line for line in lines]
                + [f"VEND G({name})"])
    # The region's gadgets and tails follow the stub table: the bank before
    # it keeps its layout.
    split = next((i for i, line in enumerate(tail) if line.startswith("VFUNC S(van_rgn_")), len(tail))
    asm = [PRELUDE] + indent(tail[:split])
    for name, lines, _ in b.gadgets:
        if name not in b.late:
            asm += gadget(name, lines)
    asm += stubs.asm()
    for name, lines, _ in b.gadgets:
        if name in b.late:
            asm += gadget(name, lines)
    asm += indent(tail[split:])
    (out / "gadgets.S").write_text("\n".join(asm) + "\n")
    (out / "fp_tables.inc").write_text("\n".join(fp_tables(stubs)) + "\n")

    consts = {}
    for d in (ST, SLOT, VC, LK, REC, GEOM, CODE, DESC):
        consts.update(d)
    hdr = ["/* SPDX-License-Identifier: GPL-2.0-or-later */",
           "/* Generated by engine/gen/gen_gadgets.py. Do not edit. */",
           "#pragma once", ""]
    hdr += [f"#define VAN_{k} 0x{v:x}" for k, v in consts.items()]
    (out / "van_offsets.h").write_text("\n".join(hdr) + "\n")
    (out / "van_unit_abi.h").write_text("\n".join(unit_abi_header()) + "\n")

    lst = ["// SPDX-License-Identifier: GPL-2.0-or-later",
           "// Generated by engine/gen/gen_gadgets.py. Do not edit."]
    lst += [f"VAN_G({name})" for name, _, _ in b.gadgets]
    (out / "gadget_list.inc").write_text("\n".join(lst) + "\n")

    tab = ["// SPDX-License-Identifier: GPL-2.0-or-later",
           "// Generated by engine/gen/gen_gadgets.py. Do not edit."]
    tab += [f"{decl} = {init};" for decl, init in b.tables]
    tab += ["// Gadgets that leave their result in x19 (result forwarding).",
            "inline constexpr Gid kFwdProducers[] = {" + ", ".join(f"G_{n}" for n in b.producers) + "};",
            "// {gadget, its forward variant, operand byte of the source it takes from x19}",
            "inline constexpr struct { Gid g, f; uint8_t byte; } kFwdVariants[] = {"
            + ", ".join(f"{{G_{g}, G_{f}, {byte}}}" for g, f, byte in b.forwards) + "};",
            "// {first gadget, second gadget, the pair gadget that runs both entries}",
            "inline constexpr struct { Gid a, b, p; } kPairs[] = {"
            + (", ".join(f"{{G_{x}, G_{y}, G_{p}}}" for x, y, p in b.pairs) or "{G_COUNT, G_COUNT, G_COUNT}")
            + "};"]
    (out / "gadget_tables.inc").write_text("\n".join(tab) + "\n")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path)
    ap.add_argument("--check", action="store_true", help="only run the self-checks")
    args = ap.parse_args()
    b, tail = build()
    stubs = Stubs()
    errors = check(b, tail, stubs) + check_map() + check_region(tail)
    for e in errors:
        print(e, file=sys.stderr)
    if errors:
        return 1
    if args.check:
        print(f"{len(b.gadgets)} gadgets, {len(stubs.words)} stubs, region map "
              f"0x{map_hashes()['PINNED']:016x}, checks passed")
        return 0
    if not args.out:
        ap.error("--out is required")
    write_outputs(b, tail, args.out, stubs)
    return 0


if __name__ == "__main__":
    sys.exit(main())
