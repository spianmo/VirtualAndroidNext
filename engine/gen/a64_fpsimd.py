#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""FP and Advanced SIMD forms of the decode table, with their passthrough data.

The `@fpsimd` line of src/decode/a64.tbl stands for the forms listed here, in
this order. Every form has a pattern in the table's syntax, a class, a status
and an emitter like any other row, plus what the gadget generator needs to
execute it as the host instruction:

  roles   register fields and what they name: vd vn vm va (V registers,
          renamed to host v0 v1 v2 v3), xd/xn (a general register, host x9),
          vtbl (TBL table list, host v1..v4), vidx (TBL index, host v5),
          vt (structure load/store list, host v0..v3), base (host x12),
          post (post-index register; 31 means an immediate)
  valid   predicate over the other fields: the allocated, in-profile
          encodings; every value it accepts becomes one stub (the host
          instruction with renamed registers, then `ret`)
  flags   the instruction writes NZCV

Only features of the CPU profile appear: FP, AdvSIMD, FP16, DotProd, RDM,
JSCVT, AES, PMULL, SHA1, SHA256, SHA512, SHA3. Encodings of other features
(FCMA, FHM, BF16, I8MM, FRINTTS, SM3, SM4, LRCPC3) have no row, so they decode
as unallocated and exit Undefined.
"""
from __future__ import annotations

import itertools
import re
from dataclasses import dataclass, field

HOST_REG = {"vd": 0, "vn": 1, "vm": 2, "va": 3, "xd": 9, "xn": 9, "vtbl": 1,
            "vidx": 5, "vt": 0, "base": 12, "post": 0}
OP_BYTE = {"vd": 0, "xd": 0, "vt": 0, "vn": 1, "xn": 1, "vtbl": 1, "base": 1,
           "vm": 2, "vidx": 2, "post": 2, "va": 3}


@dataclass
class FpForm:
    name: str
    cls: str
    emitter: str
    pattern: str
    roles: dict[str, str] = field(default_factory=dict)
    valid: object = None          # callable(fields) -> bool, or None (always)
    flags: bool = False
    keys_of: str = ""             # share the stub keys of another form (post-index)
    nregs: object = None          # vt list length: int or callable(fields)

    def family(self) -> str:
        kinds = set(self.roles.values())
        if self.emitter == "vstruct":
            return "vstruct"
        if "vtbl" in kinds:
            return "fp_tbl"
        if "xd" in kinds:
            return "fp_xv_f" if self.flags else "fp_xv"
        if "xn" in kinds:
            return "fp_vx"
        if self.flags:
            return "fp_cmp"
        if "va" in kinds:
            return "fp_dnma"
        if "vm" in kinds:
            return "fp_dnm"
        return "fp_dn"


FORMS: list[FpForm] = []
_names: set[str] = set()


def add(name, cls, pattern, roles, valid=None, emitter="fp", flags=False, **kw):
    if name in _names:
        raise SystemExit(f"a64_fpsimd: duplicate form {name}")
    _names.add(name)
    FORMS.append(FpForm(name, cls, emitter, pattern, roles, valid, flags, **kw))


def b(v: int, n: int) -> str:
    return format(v, f"0{n}b")


# ---- validity helpers --------------------------------------------------------
def NOT3(f): return f["size"] != 3
def Q3(f): return f["size"] != 3 or f["Q"] == 1
def S12(f): return f["size"] in (1, 2)
def S0(f): return f["size"] == 0
def S3(f): return f["size"] == 3
def FPQ(f): return f["sz"] == 0 or f["Q"] == 1
def SZ0(f): return f["sz"] == 0
def SZ1(f): return f["sz"] == 1
def ACR(f): return f["size"] != 3 and not (f["size"] == 2 and f["Q"] == 0)
def QONE(f): return f["Q"] == 1
def FT(f): return f["ftype"] != 2


DNM = {"rd": "vd", "rn": "vn", "rm": "vm"}
DN = {"rd": "vd", "rn": "vn"}

# ==== Advanced SIMD vector ======================================================
# three same: 0 Q U 01110 size 1 Rm opcode 1 Rn Rd
for U, opc, name, valid in [
        (0, 0b00000, "SHADD", NOT3), (0, 0b00001, "SQADD", Q3), (0, 0b00010, "SRHADD", NOT3),
        (0, 0b00100, "SHSUB", NOT3), (0, 0b00101, "SQSUB", Q3), (0, 0b00110, "CMGT", Q3),
        (0, 0b00111, "CMGE", Q3), (0, 0b01000, "SSHL", Q3), (0, 0b01001, "SQSHL", Q3),
        (0, 0b01010, "SRSHL", Q3), (0, 0b01011, "SQRSHL", Q3), (0, 0b01100, "SMAX", NOT3),
        (0, 0b01101, "SMIN", NOT3), (0, 0b01110, "SABD", NOT3), (0, 0b01111, "SABA", NOT3),
        (0, 0b10000, "ADD", Q3), (0, 0b10001, "CMTST", Q3), (0, 0b10010, "MLA", NOT3),
        (0, 0b10011, "MUL", NOT3), (0, 0b10100, "SMAXP", NOT3), (0, 0b10101, "SMINP", NOT3),
        (0, 0b10110, "SQDMULH", S12), (0, 0b10111, "ADDP", Q3),
        (1, 0b00000, "UHADD", NOT3), (1, 0b00001, "UQADD", Q3), (1, 0b00010, "URHADD", NOT3),
        (1, 0b00100, "UHSUB", NOT3), (1, 0b00101, "UQSUB", Q3), (1, 0b00110, "CMHI", Q3),
        (1, 0b00111, "CMHS", Q3), (1, 0b01000, "USHL", Q3), (1, 0b01001, "UQSHL", Q3),
        (1, 0b01010, "URSHL", Q3), (1, 0b01011, "UQRSHL", Q3), (1, 0b01100, "UMAX", NOT3),
        (1, 0b01101, "UMIN", NOT3), (1, 0b01110, "UABD", NOT3), (1, 0b01111, "UABA", NOT3),
        (1, 0b10000, "SUB", Q3), (1, 0b10001, "CMEQ", Q3), (1, 0b10010, "MLS", NOT3),
        (1, 0b10011, "PMUL", S0), (1, 0b10100, "UMAXP", NOT3), (1, 0b10101, "UMINP", NOT3),
        (1, 0b10110, "SQRDMULH", S12)]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 01110 size:2 1 rm:5 {b(opc, 5)} 1 rn:5 rd:5", DNM, valid)
for U, size, name in [(0, 0, "AND"), (0, 1, "BIC"), (0, 2, "ORR"), (0, 3, "ORN"),
                      (1, 0, "EOR"), (1, 1, "BSL"), (1, 2, "BIT"), (1, 3, "BIF")]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 01110 {b(size, 2)} 1 rm:5 00011 1 rn:5 rd:5", DNM)
# three same, single/double: size = a:sz
for U, a, opc, name in [
        (0, 0, 0b11000, "FMAXNM"), (0, 1, 0b11000, "FMINNM"), (0, 0, 0b11001, "FMLA"),
        (0, 1, 0b11001, "FMLS"), (0, 0, 0b11010, "FADD"), (0, 1, 0b11010, "FSUB"),
        (0, 0, 0b11011, "FMULX"), (0, 0, 0b11100, "FCMEQ"), (0, 0, 0b11110, "FMAX"),
        (0, 1, 0b11110, "FMIN"), (0, 0, 0b11111, "FRECPS"), (0, 1, 0b11111, "FRSQRTS"),
        (1, 0, 0b11000, "FMAXNMP"), (1, 1, 0b11000, "FMINNMP"), (1, 0, 0b11010, "FADDP"),
        (1, 1, 0b11010, "FABD"), (1, 0, 0b11011, "FMUL"), (1, 0, 0b11100, "FCMGE"),
        (1, 1, 0b11100, "FCMGT"), (1, 0, 0b11101, "FACGE"), (1, 1, 0b11101, "FACGT"),
        (1, 0, 0b11110, "FMAXP"), (1, 1, 0b11110, "FMINP"), (1, 0, 0b11111, "FDIV")]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 01110 {a} sz:1 1 rm:5 {b(opc, 5)} 1 rn:5 rd:5", DNM, FPQ)
# three same, FP16: 0 Q U 01110 a 10 Rm 00 opcode 1 Rn Rd
for U, a, opc, name in [
        (0, 0, 0, "FMAXNM"), (0, 0, 1, "FMLA"), (0, 0, 2, "FADD"), (0, 0, 3, "FMULX"),
        (0, 0, 4, "FCMEQ"), (0, 0, 6, "FMAX"), (0, 0, 7, "FRECPS"),
        (0, 1, 0, "FMINNM"), (0, 1, 1, "FMLS"), (0, 1, 2, "FSUB"), (0, 1, 6, "FMIN"),
        (0, 1, 7, "FRSQRTS"),
        (1, 0, 0, "FMAXNMP"), (1, 0, 2, "FADDP"), (1, 0, 3, "FMUL"), (1, 0, 4, "FCMGE"),
        (1, 0, 5, "FACGE"), (1, 0, 6, "FMAXP"), (1, 0, 7, "FDIV"),
        (1, 1, 0, "FMINNMP"), (1, 1, 2, "FABD"), (1, 1, 4, "FCMGT"), (1, 1, 5, "FACGT"),
        (1, 1, 6, "FMINP")]:
    add(f"{name}_vh", "simd", f"0 Q:1 {U} 01110 {a} 10 rm:5 00 {b(opc, 3)} 1 rn:5 rd:5", DNM)
# three-register extension: 0 Q U 01110 size 0 Rm 1 opcode 1 Rn Rd
add("SDOT_v", "simd", "0 Q:1 0 01110 10 0 rm:5 1 0010 1 rn:5 rd:5", DNM)
add("UDOT_v", "simd", "0 Q:1 1 01110 10 0 rm:5 1 0010 1 rn:5 rd:5", DNM)
add("SQRDMLAH_v", "simd", "0 Q:1 1 01110 size:2 0 rm:5 1 0000 1 rn:5 rd:5", DNM, S12)
add("SQRDMLSH_v", "simd", "0 Q:1 1 01110 size:2 0 rm:5 1 0001 1 rn:5 rd:5", DNM, S12)

# two-register miscellaneous: 0 Q U 01110 size 10000 opcode 10 Rn Rd
for U, opc, name, valid in [
        (0, 0b00000, "REV64", NOT3), (0, 0b00001, "REV16", S0), (0, 0b00010, "SADDLP", NOT3),
        (0, 0b00011, "SUQADD", Q3), (0, 0b00100, "CLS", NOT3), (0, 0b00101, "CNT", S0),
        (0, 0b00110, "SADALP", NOT3), (0, 0b00111, "SQABS", Q3), (0, 0b01000, "CMGT_z", Q3),
        (0, 0b01001, "CMEQ_z", Q3), (0, 0b01010, "CMLT_z", Q3), (0, 0b01011, "ABS", Q3),
        (0, 0b10010, "XTN", NOT3), (0, 0b10100, "SQXTN", NOT3),
        (1, 0b00000, "REV32", lambda f: f["size"] < 2), (1, 0b00010, "UADDLP", NOT3),
        (1, 0b00011, "USQADD", Q3), (1, 0b00100, "CLZ", NOT3), (1, 0b00110, "UADALP", NOT3),
        (1, 0b00111, "SQNEG", Q3), (1, 0b01000, "CMGE_z", Q3), (1, 0b01001, "CMLE_z", Q3),
        (1, 0b01011, "NEG", Q3), (1, 0b10010, "SQXTUN", NOT3), (1, 0b10011, "SHLL", NOT3),
        (1, 0b10100, "UQXTN", NOT3)]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 01110 size:2 10000 {b(opc, 5)} 10 rn:5 rd:5", DN, valid)
add("NOT_v", "simd", "0 Q:1 1 01110 00 10000 00101 10 rn:5 rd:5", DN)
add("RBIT_v", "simd", "0 Q:1 1 01110 01 10000 00101 10 rn:5 rd:5", DN)
for U, a, opc, name, valid in [
        (0, 0, 0b10110, "FCVTN", None), (0, 0, 0b10111, "FCVTL", None),
        (0, 0, 0b11000, "FRINTN", FPQ), (0, 0, 0b11001, "FRINTM", FPQ),
        (0, 0, 0b11010, "FCVTNS", FPQ), (0, 0, 0b11011, "FCVTMS", FPQ),
        (0, 0, 0b11100, "FCVTAS", FPQ), (0, 0, 0b11101, "SCVTF", FPQ),
        (0, 1, 0b01100, "FCMGT_z", FPQ), (0, 1, 0b01101, "FCMEQ_z", FPQ),
        (0, 1, 0b01110, "FCMLT_z", FPQ), (0, 1, 0b01111, "FABS", FPQ),
        (0, 1, 0b11000, "FRINTP", FPQ), (0, 1, 0b11001, "FRINTZ", FPQ),
        (0, 1, 0b11010, "FCVTPS", FPQ), (0, 1, 0b11011, "FCVTZS", FPQ),
        (0, 1, 0b11100, "URECPE", SZ0), (0, 1, 0b11101, "FRECPE", FPQ),
        (1, 0, 0b10110, "FCVTXN", SZ1), (1, 0, 0b11000, "FRINTA", FPQ),
        (1, 0, 0b11001, "FRINTX", FPQ), (1, 0, 0b11010, "FCVTNU", FPQ),
        (1, 0, 0b11011, "FCVTMU", FPQ), (1, 0, 0b11100, "FCVTAU", FPQ),
        (1, 0, 0b11101, "UCVTF", FPQ),
        (1, 1, 0b01100, "FCMGE_z", FPQ), (1, 1, 0b01101, "FCMLE_z", FPQ),
        (1, 1, 0b01111, "FNEG", FPQ), (1, 1, 0b11001, "FRINTI", FPQ),
        (1, 1, 0b11010, "FCVTPU", FPQ), (1, 1, 0b11011, "FCVTZU", FPQ),
        (1, 1, 0b11100, "URSQRTE", SZ0), (1, 1, 0b11101, "FRSQRTE", FPQ),
        (1, 1, 0b11111, "FSQRT", FPQ)]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 01110 {a} sz:1 10000 {b(opc, 5)} 10 rn:5 rd:5", DN, valid)
# two-register miscellaneous, FP16: 0 Q U 01110 a 1111 00 opcode 10 Rn Rd
FP16_MISC_V = [
    (0, 0, 0b11000, "FRINTN"), (0, 0, 0b11001, "FRINTM"), (0, 0, 0b11010, "FCVTNS"),
    (0, 0, 0b11011, "FCVTMS"), (0, 0, 0b11100, "FCVTAS"), (0, 0, 0b11101, "SCVTF"),
    (0, 1, 0b01100, "FCMGT_z"), (0, 1, 0b01101, "FCMEQ_z"), (0, 1, 0b01110, "FCMLT_z"),
    (0, 1, 0b01111, "FABS"), (0, 1, 0b11000, "FRINTP"), (0, 1, 0b11001, "FRINTZ"),
    (0, 1, 0b11010, "FCVTPS"), (0, 1, 0b11011, "FCVTZS"), (0, 1, 0b11101, "FRECPE"),
    (1, 0, 0b11000, "FRINTA"), (1, 0, 0b11001, "FRINTX"), (1, 0, 0b11010, "FCVTNU"),
    (1, 0, 0b11011, "FCVTMU"), (1, 0, 0b11100, "FCVTAU"), (1, 0, 0b11101, "UCVTF"),
    (1, 1, 0b01100, "FCMGE_z"), (1, 1, 0b01101, "FCMLE_z"), (1, 1, 0b01111, "FNEG"),
    (1, 1, 0b11001, "FRINTI"), (1, 1, 0b11010, "FCVTPU"), (1, 1, 0b11011, "FCVTZU"),
    (1, 1, 0b11101, "FRSQRTE"), (1, 1, 0b11111, "FSQRT")]
for U, a, opc, name in FP16_MISC_V:
    add(f"{name}_vh", "simd", f"0 Q:1 {U} 01110 {a} 1111 00 {b(opc, 5)} 10 rn:5 rd:5", DN)

# across lanes: 0 Q U 01110 size 11000 opcode 10 Rn Rd
for U, opc, name in [(0, 0b00011, "SADDLV"), (0, 0b01010, "SMAXV"), (0, 0b11010, "SMINV"),
                     (0, 0b11011, "ADDV"), (1, 0b00011, "UADDLV"), (1, 0b01010, "UMAXV"),
                     (1, 0b11010, "UMINV")]:
    add(f"{name}", "simd", f"0 Q:1 {U} 01110 size:2 11000 {b(opc, 5)} 10 rn:5 rd:5", DN, ACR)
for a, opc, name in [(0, 0b01100, "FMAXNMV"), (0, 0b01111, "FMAXV"),
                     (1, 0b01100, "FMINNMV"), (1, 0b01111, "FMINV")]:
    add(f"{name}_h", "simd", f"0 Q:1 0 01110 {a} 0 11000 {b(opc, 5)} 10 rn:5 rd:5", DN)
    add(f"{name}", "simd", f"0 Q:1 1 01110 {a} 0 11000 {b(opc, 5)} 10 rn:5 rd:5", DN, QONE)

# three different: 0 Q U 01110 size 1 Rm opcode 00 Rn Rd
for U, opc, name, valid in [
        (0, 0b0000, "SADDL", NOT3), (0, 0b0001, "SADDW", NOT3), (0, 0b0010, "SSUBL", NOT3),
        (0, 0b0011, "SSUBW", NOT3), (0, 0b0100, "ADDHN", NOT3), (0, 0b0101, "SABAL", NOT3),
        (0, 0b0110, "SUBHN", NOT3), (0, 0b0111, "SABDL", NOT3), (0, 0b1000, "SMLAL", NOT3),
        (0, 0b1001, "SQDMLAL", S12), (0, 0b1010, "SMLSL", NOT3), (0, 0b1011, "SQDMLSL", S12),
        (0, 0b1100, "SMULL", NOT3), (0, 0b1101, "SQDMULL", S12),
        (0, 0b1110, "PMULL", lambda f: f["size"] in (0, 3)),
        (1, 0b0000, "UADDL", NOT3), (1, 0b0001, "UADDW", NOT3), (1, 0b0010, "USUBL", NOT3),
        (1, 0b0011, "USUBW", NOT3), (1, 0b0100, "RADDHN", NOT3), (1, 0b0101, "UABAL", NOT3),
        (1, 0b0110, "RSUBHN", NOT3), (1, 0b0111, "UABDL", NOT3), (1, 0b1000, "UMLAL", NOT3),
        (1, 0b1010, "UMLSL", NOT3), (1, 0b1100, "UMULL", NOT3)]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 01110 size:2 1 rm:5 {b(opc, 4)} 00 rn:5 rd:5", DNM, valid)

# modified immediate (emitter computes the constant); before shift by immediate
add("SIMD_MODIMM", "simd", "0 Q:1 op:1 0111100000 abc:3 cmode:4 0 1 defgh:5 rd:5",
    {"rd": "vd"}, emitter="fp_modimm")
add("FMOV_vh_imm", "simd", "0 Q:1 0 0111100000 abc:3 1111 1 1 defgh:5 rd:5",
    {"rd": "vd"}, emitter="fp_modimm")


# shift by immediate: 0 Q U 011110 immh immb opcode 1 Rn Rd
def VR(f): return f["immh"] != 0 and (f["immh"] < 8 or f["Q"] == 1)
def VN(f): return 0 < f["immh"] < 8
def VF(f): return f["immh"] >= 2 and (f["immh"] < 8 or f["Q"] == 1)


for U, opc, name, valid in [
        (0, 0b00000, "SSHR", VR), (0, 0b00010, "SSRA", VR), (0, 0b00100, "SRSHR", VR),
        (0, 0b00110, "SRSRA", VR), (0, 0b01010, "SHL", VR), (0, 0b01110, "SQSHL_imm", VR),
        (0, 0b10000, "SHRN", VN), (0, 0b10001, "RSHRN", VN), (0, 0b10010, "SQSHRN", VN),
        (0, 0b10011, "SQRSHRN", VN), (0, 0b10100, "SSHLL", VN), (0, 0b11100, "SCVTF_fix", VF),
        (0, 0b11111, "FCVTZS_fix", VF),
        (1, 0b00000, "USHR", VR), (1, 0b00010, "USRA", VR), (1, 0b00100, "URSHR", VR),
        (1, 0b00110, "URSRA", VR), (1, 0b01000, "SRI", VR), (1, 0b01010, "SLI", VR),
        (1, 0b01100, "SQSHLU", VR), (1, 0b01110, "UQSHL_imm", VR), (1, 0b10000, "SQSHRUN", VN),
        (1, 0b10001, "SQRSHRUN", VN), (1, 0b10010, "UQSHRN", VN), (1, 0b10011, "UQRSHRN", VN),
        (1, 0b10100, "USHLL", VN), (1, 0b11100, "UCVTF_fix", VF), (1, 0b11111, "FCVTZU_fix", VF)]:
    add(f"{name}_v", "simd", f"0 Q:1 {U} 011110 immh:4 immb:3 {b(opc, 5)} 1 rn:5 rd:5", DN, valid)


# vector x indexed element: 0 Q U 01111 size L M Rm opcode H 0 Rn Rd
def elem_forms(prefix, scalar):
    top = "01 {U} 11111" if scalar else "0 Q:1 {U} 01111"
    sfx = "_se" if scalar else "_e"
    ints = ([(0, 0b0011, "SQDMLAL"), (0, 0b0111, "SQDMLSL"), (0, 0b1011, "SQDMULL"),
             (0, 0b1100, "SQDMULH"), (0, 0b1101, "SQRDMULH"), (1, 0b1101, "SQRDMLAH"),
             (1, 0b1111, "SQRDMLSH")] if scalar else
            [(0, 0b0010, "SMLAL"), (0, 0b0011, "SQDMLAL"), (0, 0b0110, "SMLSL"),
             (0, 0b0111, "SQDMLSL"), (0, 0b1000, "MUL"), (0, 0b1010, "SMULL"),
             (0, 0b1011, "SQDMULL"), (0, 0b1100, "SQDMULH"), (0, 0b1101, "SQRDMULH"),
             (1, 0b0000, "MLA"), (1, 0b0010, "UMLAL"), (1, 0b0100, "MLS"), (1, 0b0110, "UMLSL"),
             (1, 0b1010, "UMULL"), (1, 0b1101, "SQRDMLAH"), (1, 0b1111, "SQRDMLSH")])
    for U, opc, name in ints:
        add(f"{name}{sfx}_h", "simd",
            f"{top.format(U=U)} 01 L:1 M:1 rm:4 {b(opc, 4)} H:1 0 rn:5 rd:5", DNM)
        add(f"{name}{sfx}_s", "simd",
            f"{top.format(U=U)} 10 L:1 rm:5 {b(opc, 4)} H:1 0 rn:5 rd:5", DNM)
    if not scalar:
        for U, name in [(0, "SDOT"), (1, "UDOT")]:
            add(f"{name}_e", "simd", f"0 Q:1 {U} 01111 10 L:1 rm:5 1110 H:1 0 rn:5 rd:5", DNM)
    for U, opc, name in [(0, 0b0001, "FMLA"), (0, 0b0101, "FMLS"), (0, 0b1001, "FMUL"),
                         (1, 0b1001, "FMULX")]:
        add(f"{name}{sfx}_h", "simd",
            f"{top.format(U=U)} 00 L:1 M:1 rm:4 {b(opc, 4)} H:1 0 rn:5 rd:5", DNM)
        add(f"{name}{sfx}_s", "simd",
            f"{top.format(U=U)} 10 L:1 rm:5 {b(opc, 4)} H:1 0 rn:5 rd:5", DNM)
        dvalid = (lambda f: f["L"] == 0) if scalar else (lambda f: f["L"] == 0 and f["Q"] == 1)
        add(f"{name}{sfx}_d", "simd",
            f"{top.format(U=U)} 11 L:1 rm:5 {b(opc, 4)} H:1 0 rn:5 rd:5", DNM, dvalid)


elem_forms("", scalar=False)

# copy: 0 Q op 01110000 imm5 0 imm4 1 Rn Rd
def lsb5(v): return (v & -v).bit_length() - 1 if v & 0xF else 4   # 0 B, 1 H, 2 S, 3 D, 4 none


add("DUP_e", "simd", "0 Q:1 0 01110000 imm5:5 0 0000 1 rn:5 rd:5", DN,
    lambda f: lsb5(f["imm5"]) < 3 or (lsb5(f["imm5"]) == 3 and f["Q"] == 1))
add("DUP_g", "simd", "0 Q:1 0 01110000 imm5:5 0 0001 1 rn:5 rd:5", {"rd": "vd", "rn": "xn"},
    lambda f: lsb5(f["imm5"]) < 3 or (lsb5(f["imm5"]) == 3 and f["Q"] == 1))
add("SMOV", "simd", "0 Q:1 0 01110000 imm5:5 0 0101 1 rn:5 rd:5", {"rd": "xd", "rn": "vn"},
    lambda f: lsb5(f["imm5"]) < (3 if f["Q"] else 2))
add("UMOV", "simd", "0 Q:1 0 01110000 imm5:5 0 0111 1 rn:5 rd:5", {"rd": "xd", "rn": "vn"},
    lambda f: lsb5(f["imm5"]) == 3 if f["Q"] else lsb5(f["imm5"]) < 3)
add("INS_g", "simd", "0 1 0 01110000 imm5:5 0 0011 1 rn:5 rd:5", {"rd": "vd", "rn": "xn"},
    lambda f: lsb5(f["imm5"]) < 4)
add("INS_e", "simd", "0 1 1 01110000 imm5:5 0 imm4:4 1 rn:5 rd:5", DN,
    lambda f: lsb5(f["imm5"]) < 4)
# permute, extract, table lookup
for opc, name in [(1, "UZP1"), (2, "TRN1"), (3, "ZIP1"), (5, "UZP2"), (6, "TRN2"), (7, "ZIP2")]:
    add(name, "simd", f"0 Q:1 001110 size:2 0 rm:5 0 {b(opc, 3)} 10 rn:5 rd:5", DNM, Q3)
add("EXT", "simd", "0 Q:1 101110 00 0 rm:5 0 imm4:4 0 rn:5 rd:5", DNM,
    lambda f: f["Q"] == 1 or f["imm4"] < 8)
add("TBL", "simd", "0 Q:1 001110 00 0 rm:5 0 len:2 0 00 rn:5 rd:5",
    {"rd": "vd", "rn": "vtbl", "rm": "vidx"})
add("TBX", "simd", "0 Q:1 001110 00 0 rm:5 0 len:2 1 00 rn:5 rd:5",
    {"rd": "vd", "rn": "vtbl", "rm": "vidx"})

# ==== Advanced SIMD scalar ======================================================
add("DUP_s", "simd", "01 0 11110000 imm5:5 0 0000 1 rn:5 rd:5", DN, lambda f: lsb5(f["imm5"]) < 4)
for U, opc, name, valid in [
        (0, 0b00001, "SQADD", None), (0, 0b00101, "SQSUB", None), (0, 0b00110, "CMGT", S3),
        (0, 0b00111, "CMGE", S3), (0, 0b01000, "SSHL", S3), (0, 0b01001, "SQSHL", None),
        (0, 0b01010, "SRSHL", S3), (0, 0b01011, "SQRSHL", None), (0, 0b10000, "ADD", S3),
        (0, 0b10001, "CMTST", S3), (0, 0b10110, "SQDMULH", S12),
        (1, 0b00001, "UQADD", None), (1, 0b00101, "UQSUB", None), (1, 0b00110, "CMHI", S3),
        (1, 0b00111, "CMHS", S3), (1, 0b01000, "USHL", S3), (1, 0b01001, "UQSHL", None),
        (1, 0b01010, "URSHL", S3), (1, 0b01011, "UQRSHL", None), (1, 0b10000, "SUB", S3),
        (1, 0b10001, "CMEQ", S3), (1, 0b10110, "SQRDMULH", S12)]:
    add(f"{name}_s", "simd", f"01 {U} 11110 size:2 1 rm:5 {b(opc, 5)} 1 rn:5 rd:5", DNM, valid)
for U, a, opc, name in [(0, 0, 0b11011, "FMULX"), (0, 0, 0b11100, "FCMEQ"),
                        (0, 0, 0b11111, "FRECPS"), (0, 1, 0b11111, "FRSQRTS"),
                        (1, 1, 0b11010, "FABD"), (1, 0, 0b11100, "FCMGE"),
                        (1, 1, 0b11100, "FCMGT"), (1, 0, 0b11101, "FACGE"),
                        (1, 1, 0b11101, "FACGT")]:
    add(f"{name}_s", "simd", f"01 {U} 11110 {a} sz:1 1 rm:5 {b(opc, 5)} 1 rn:5 rd:5", DNM)
for U, a, opc, name in [(0, 0, 3, "FMULX"), (0, 0, 4, "FCMEQ"), (0, 0, 7, "FRECPS"),
                        (0, 1, 7, "FRSQRTS"), (1, 0, 4, "FCMGE"), (1, 0, 5, "FACGE"),
                        (1, 1, 2, "FABD"), (1, 1, 4, "FCMGT"), (1, 1, 5, "FACGT")]:
    add(f"{name}_sh", "simd", f"01 {U} 11110 {a} 10 rm:5 00 {b(opc, 3)} 1 rn:5 rd:5", DNM)
add("SQRDMLAH_s", "simd", "01 1 11110 size:2 0 rm:5 1 0000 1 rn:5 rd:5", DNM, S12)
add("SQRDMLSH_s", "simd", "01 1 11110 size:2 0 rm:5 1 0001 1 rn:5 rd:5", DNM, S12)
for U, opc, name, valid in [
        (0, 0b00011, "SUQADD", None), (0, 0b00111, "SQABS", None), (0, 0b01000, "CMGT_z", S3),
        (0, 0b01001, "CMEQ_z", S3), (0, 0b01010, "CMLT_z", S3), (0, 0b01011, "ABS", S3),
        (0, 0b10100, "SQXTN", NOT3),
        (1, 0b00011, "USQADD", None), (1, 0b00111, "SQNEG", None), (1, 0b01000, "CMGE_z", S3),
        (1, 0b01001, "CMLE_z", S3), (1, 0b01011, "NEG", S3), (1, 0b10010, "SQXTUN", NOT3),
        (1, 0b10100, "UQXTN", NOT3)]:
    add(f"{name}_s", "simd", f"01 {U} 11110 size:2 10000 {b(opc, 5)} 10 rn:5 rd:5", DN, valid)
FP_MISC_S = [
    (0, 0, 0b11010, "FCVTNS"), (0, 0, 0b11011, "FCVTMS"), (0, 0, 0b11100, "FCVTAS"),
    (0, 0, 0b11101, "SCVTF"), (0, 1, 0b01100, "FCMGT_z"), (0, 1, 0b01101, "FCMEQ_z"),
    (0, 1, 0b01110, "FCMLT_z"), (0, 1, 0b11010, "FCVTPS"), (0, 1, 0b11011, "FCVTZS"),
    (0, 1, 0b11101, "FRECPE"), (0, 1, 0b11111, "FRECPX"),
    (1, 0, 0b11010, "FCVTNU"), (1, 0, 0b11011, "FCVTMU"), (1, 0, 0b11100, "FCVTAU"),
    (1, 0, 0b11101, "UCVTF"), (1, 1, 0b01100, "FCMGE_z"), (1, 1, 0b01101, "FCMLE_z"),
    (1, 1, 0b11010, "FCVTPU"), (1, 1, 0b11011, "FCVTZU"), (1, 1, 0b11101, "FRSQRTE")]
for U, a, opc, name in FP_MISC_S:
    add(f"{name}_s", "simd", f"01 {U} 11110 {a} sz:1 10000 {b(opc, 5)} 10 rn:5 rd:5", DN)
    add(f"{name}_sh", "simd", f"01 {U} 11110 {a} 1111 00 {b(opc, 5)} 10 rn:5 rd:5", DN)
add("FCVTXN_s", "simd", "01 1 11110 0 sz:1 10000 10110 10 rn:5 rd:5", DN, SZ1)
# scalar pairwise
add("ADDP_s", "simd", "01 0 11110 11 11000 11011 10 rn:5 rd:5", DN)
for a, opc, name in [(0, 0b01100, "FMAXNMP"), (0, 0b01101, "FADDP"), (0, 0b01111, "FMAXP"),
                     (1, 0b01100, "FMINNMP"), (1, 0b01111, "FMINP")]:
    add(f"{name}_sh", "simd", f"01 0 11110 {a} 0 11000 {b(opc, 5)} 10 rn:5 rd:5", DN)
    add(f"{name}_s", "simd", f"01 1 11110 {a} sz:1 11000 {b(opc, 5)} 10 rn:5 rd:5", DN)
# scalar three different
for opc, name in [(0b1001, "SQDMLAL"), (0b1011, "SQDMLSL"), (0b1101, "SQDMULL")]:
    add(f"{name}_s", "simd", f"01 0 11110 size:2 1 rm:5 {b(opc, 4)} 00 rn:5 rd:5", DNM, S12)


# scalar shift by immediate: 01 U 111110 immh immb opcode 1 Rn Rd
def SD(f): return f["immh"] >= 8
def SA(f): return f["immh"] != 0
def SF(f): return f["immh"] >= 2


for U, opc, name, valid in [
        (0, 0b00000, "SSHR", SD), (0, 0b00010, "SSRA", SD), (0, 0b00100, "SRSHR", SD),
        (0, 0b00110, "SRSRA", SD), (0, 0b01010, "SHL", SD), (0, 0b01110, "SQSHL_imm", SA),
        (0, 0b10010, "SQSHRN", VN), (0, 0b10011, "SQRSHRN", VN), (0, 0b11100, "SCVTF_fix", SF),
        (0, 0b11111, "FCVTZS_fix", SF),
        (1, 0b00000, "USHR", SD), (1, 0b00010, "USRA", SD), (1, 0b00100, "URSHR", SD),
        (1, 0b00110, "URSRA", SD), (1, 0b01000, "SRI", SD), (1, 0b01010, "SLI", SD),
        (1, 0b01100, "SQSHLU", SA), (1, 0b01110, "UQSHL_imm", SA), (1, 0b10000, "SQSHRUN", VN),
        (1, 0b10001, "SQRSHRUN", VN), (1, 0b10010, "UQSHRN", VN), (1, 0b10011, "UQRSHRN", VN),
        (1, 0b11100, "UCVTF_fix", SF), (1, 0b11111, "FCVTZU_fix", SF)]:
    add(f"{name}_s", "simd", f"01 {U} 111110 immh:4 immb:3 {b(opc, 5)} 1 rn:5 rd:5", DN, valid)
elem_forms("", scalar=True)

# ==== cryptography ================================================================
for opc, name in [(0b00100, "AESE"), (0b00101, "AESD"), (0b00110, "AESMC"), (0b00111, "AESIMC")]:
    add(name, "crypto", f"01001110 00 10100 {b(opc, 5)} 10 rn:5 rd:5", DN)
for opc, name in [(0, "SHA1C"), (1, "SHA1P"), (2, "SHA1M"), (3, "SHA1SU0"), (4, "SHA256H"),
                  (5, "SHA256H2"), (6, "SHA256SU1")]:
    add(name, "crypto", f"01011110 00 0 rm:5 0 {b(opc, 3)} 00 rn:5 rd:5", DNM)
for opc, name in [(0, "SHA1H"), (1, "SHA1SU1"), (2, "SHA256SU0")]:
    add(name, "crypto", f"01011110 00 10100 {b(opc, 5)} 10 rn:5 rd:5", DN)
for opc, name in [(0, "SHA512H"), (1, "SHA512H2"), (2, "SHA512SU1"), (3, "RAX1")]:
    add(name, "crypto", f"11001110 011 rm:5 1 0 00 {b(opc, 2)} rn:5 rd:5", DNM)
add("SHA512SU0", "crypto", "11001110 110 00000 1000 00 rn:5 rd:5", DN)
add("EOR3", "crypto", "11001110 000 rm:5 0 ra:5 rn:5 rd:5", {**DNM, "ra": "va"})
add("BCAX", "crypto", "11001110 001 rm:5 0 ra:5 rn:5 rd:5", {**DNM, "ra": "va"})
add("XAR", "crypto", "11001110 100 rm:5 imm6:6 rn:5 rd:5", DNM)

# ==== scalar floating point ======================================================
XV = {"rd": "xd", "rn": "vn"}
VX = {"rd": "vd", "rn": "xn"}


def FIX(f): return f["ftype"] != 2 and (f["sf"] == 1 or f["scale"] >= 32)


add("SCVTF_fix_g", "fp", "sf:1 00 11110 ftype:2 0 00 010 scale:6 rn:5 rd:5", VX, FIX)
add("UCVTF_fix_g", "fp", "sf:1 00 11110 ftype:2 0 00 011 scale:6 rn:5 rd:5", VX, FIX)
add("FCVTZS_fix_g", "fp", "sf:1 00 11110 ftype:2 0 11 000 scale:6 rn:5 rd:5", XV, FIX)
add("FCVTZU_fix_g", "fp", "sf:1 00 11110 ftype:2 0 11 001 scale:6 rn:5 rd:5", XV, FIX)
for rmode, opc, name in [(0, 0, "FCVTNS"), (0, 1, "FCVTNU"), (0, 4, "FCVTAS"), (0, 5, "FCVTAU"),
                         (1, 0, "FCVTPS"), (1, 1, "FCVTPU"), (2, 0, "FCVTMS"), (2, 1, "FCVTMU"),
                         (3, 0, "FCVTZS"), (3, 1, "FCVTZU")]:
    add(f"{name}_g", "fp", f"sf:1 00 11110 ftype:2 1 {b(rmode, 2)} {b(opc, 3)} 000000 rn:5 rd:5",
        XV, FT)
add("SCVTF_g", "fp", "sf:1 00 11110 ftype:2 1 00 010 000000 rn:5 rd:5", VX, FT)
add("UCVTF_g", "fp", "sf:1 00 11110 ftype:2 1 00 011 000000 rn:5 rd:5", VX, FT)


def FMOVG(f): return (f["sf"], f["ftype"]) in ((0, 0), (1, 1), (0, 3), (1, 3))


add("FMOV_to_g", "fp", "sf:1 00 11110 ftype:2 1 00 110 000000 rn:5 rd:5", XV, FMOVG)
add("FMOV_from_g", "fp", "sf:1 00 11110 ftype:2 1 00 111 000000 rn:5 rd:5", VX, FMOVG)
add("FMOV_to_top", "fp", "1 00 11110 10 1 01 110 000000 rn:5 rd:5", XV)
add("FMOV_from_top", "fp", "1 00 11110 10 1 01 111 000000 rn:5 rd:5", VX)
add("FJCVTZS", "fp", "0 00 11110 01 1 11 110 000000 rn:5 rd:5", XV, flags=True)
for opc, name in [(0, "FMOV_r"), (1, "FABS"), (2, "FNEG"), (3, "FSQRT"), (8, "FRINTN"),
                  (9, "FRINTP"), (10, "FRINTM"), (11, "FRINTZ"), (12, "FRINTA"), (14, "FRINTX"),
                  (15, "FRINTI")]:
    add(f"{name}" if name == "FMOV_r" else f"{name}_f", "fp",
        f"000 11110 ftype:2 1 {b(opc, 6)} 10000 rn:5 rd:5", DN, FT)
add("FCVT_f", "fp", "000 11110 ftype:2 1 0001 opc:2 10000 rn:5 rd:5", DN,
    lambda f: f["ftype"] != 2 and f["opc"] != 2 and f["opc"] != f["ftype"])
for opc2, name, roles in [("00000", "FCMP", {"rn": "vn", "rm": "vm"}),
                          ("10000", "FCMPE", {"rn": "vn", "rm": "vm"}),
                          ("01000", "FCMP_z", {"rn": "vn"}), ("11000", "FCMPE_z", {"rn": "vn"})]:
    rm = "rm:5" if "rm" in roles else "-----"
    add(name, "fp", f"000 11110 ftype:2 1 {rm} 00 1000 rn:5 {opc2}", roles, FT, flags=True)
add("FMOV_imm", "fp", "000 11110 ftype:2 1 imm8:8 100 00000 rd:5", {"rd": "vd"}, FT,
    emitter="fmov_imm")
add("FCCMP", "fp", "000 11110 ftype:2 1 rm:5 cond:4 01 rn:5 0 nzcv:4",
    {"rn": "vn", "rm": "vm"}, FT, emitter="fccmp", flags=True)
add("FCCMPE", "fp", "000 11110 ftype:2 1 rm:5 cond:4 01 rn:5 1 nzcv:4",
    {"rn": "vn", "rm": "vm"}, FT, emitter="fccmp", flags=True)
for opc, name in [(0, "FMUL"), (1, "FDIV"), (2, "FADD"), (3, "FSUB"), (4, "FMAX"), (5, "FMIN"),
                  (6, "FMAXNM"), (7, "FMINNM"), (8, "FNMUL")]:
    add(f"{name}_f", "fp", f"000 11110 ftype:2 1 rm:5 {b(opc, 4)} 10 rn:5 rd:5", DNM, FT)
add("FCSEL", "fp", "000 11110 ftype:2 1 rm:5 cond:4 11 rn:5 rd:5", DNM, FT)
for o1, o0, name in [(0, 0, "FMADD"), (0, 1, "FMSUB"), (1, 0, "FNMADD"), (1, 1, "FNMSUB")]:
    add(name, "fp", f"000 11111 ftype:2 {o1} rm:5 {o0} ra:5 rn:5 rd:5", {**DNM, "ra": "va"}, FT)

# ==== FP/SIMD loads and stores ===================================================
VT = {"rt": "vt", "rn": "base"}
VT2 = {"rt": "vt", "rt2": "vt", "rn": "base"}
add("LDR_v_lit", "fpldst", "opc:2 011 1 00 imm19:19 rt:5", {"rt": "vt"},
    lambda f: f["opc"] != 3, emitter="vldst")
for L, ln in [(0, "ST"), (1, "LD")]:
    add(f"{ln}NP_v", "fpldst", f"opc:2 101 1 000 {L} imm7:7 rt2:5 rn:5 rt:5", VT2,
        lambda f: f["opc"] != 3, emitter="vldst")
    for mm, mode in [("01", "post"), ("10", "off"), ("11", "pre")]:
        add(f"{ln}P_v_{mode}", "fpldst", f"opc:2 101 1 0{mm} {L} imm7:7 rt2:5 rn:5 rt:5", VT2,
            lambda f: f["opc"] != 3, emitter="vldst")


def VSZ(f): return f["size"] == 0 or f["o1"] == 0


for L, ln in [(0, "ST"), (1, "LD")]:
    add(f"{ln}UR_v", "fpldst", f"size:2 111 1 00 o1:1 {L} 0 imm9:9 00 rn:5 rt:5", VT, VSZ,
        emitter="vldst")
    add(f"{ln}R_v_post", "fpldst", f"size:2 111 1 00 o1:1 {L} 0 imm9:9 01 rn:5 rt:5", VT, VSZ,
        emitter="vldst")
    add(f"{ln}R_v_pre", "fpldst", f"size:2 111 1 00 o1:1 {L} 0 imm9:9 11 rn:5 rt:5", VT, VSZ,
        emitter="vldst")
    add(f"{ln}R_v_reg", "fpldst",
        f"size:2 111 1 00 o1:1 {L} 1 rm:5 option:3 S:1 10 rn:5 rt:5", {**VT, "rm": "xn"},
        lambda f: VSZ(f) and (f["option"] & 2) != 0, emitter="vldst")
    add(f"{ln}R_v_uimm", "fpldst", f"size:2 111 1 01 o1:1 {L} imm12:12 rn:5 rt:5", VT, VSZ,
        emitter="vldst")

# structures: multiple (opcode, registers, name) and single (opcode, R, name)
MULTI = [(0b0000, 4, "4_m"), (0b0010, 4, "1_m4"), (0b0100, 3, "3_m"), (0b0110, 3, "1_m3"),
         (0b0111, 1, "1_m1"), (0b1000, 2, "2_m"), (0b1010, 2, "1_m2")]
for L, ln in [(0, "ST"), (1, "LD")]:
    for opc, regs, sfx in MULTI:
        interleaved = sfx[0] != "1"
        valid = (lambda f: f["size"] != 3 or f["Q"] == 1) if interleaved else None
        base = f"{ln}{sfx}"
        add(base, "fpldst", f"0 Q:1 0011000 {L} 000000 {b(opc, 4)} size:2 rn:5 rt:5",
            {"rt": "vt", "rn": "base"}, valid, emitter="vstruct", nregs=regs)
        add(f"{base}_post", "fpldst", f"0 Q:1 0011001 {L} 0 rm:5 {b(opc, 4)} size:2 rn:5 rt:5",
            {"rt": "vt", "rn": "base", "rm": "post"}, valid, emitter="vstruct", nregs=regs,
            keys_of=base)
SINGLE = [("b", 0b000, None), ("h", 0b010, lambda f: f["size"] & 1 == 0),
          ("s", 0b100, lambda f: f["size"] == 0 or (f["size"] == 1 and f["S"] == 0))]
for L, ln in [(0, "ST"), (1, "LD")]:
    singles = []
    for lane, opc, valid in SINGLE:
        for hi, R in itertools.product((0, 1), (0, 1)):
            selem = (hi << 1 | R) + 1
            singles.append((f"{ln}{selem}_l{lane}", opc | hi, R, valid, selem))
    if L:
        for hi, R in itertools.product((0, 1), (0, 1)):
            selem = (hi << 1 | R) + 1
            singles.append((f"LD{selem}R", 0b110 | hi, R, lambda f: f["S"] == 0, selem))
    for name, opc, R, valid, selem in singles:
        add(name, "fpldst", f"0 Q:1 0011010 {L} {R} 00000 {b(opc, 3)} S:1 size:2 rn:5 rt:5",
            {"rt": "vt", "rn": "base"}, valid, emitter="vstruct", nregs=selem)
        add(f"{name}_post", "fpldst", f"0 Q:1 0011011 {L} {R} rm:5 {b(opc, 3)} S:1 size:2 rn:5 rt:5",
            {"rt": "vt", "rn": "base", "rm": "post"}, valid, emitter="vstruct", nregs=selem,
            keys_of=name)


# ==== pattern helpers ===============================================================
FIELD = re.compile(r"^([A-Za-z][A-Za-z0-9]*):(\d+)$")


def parse(pattern: str):
    """(mask, value, fields[(name, lsb, width)], dontcare mask) of a pattern."""
    bits = []
    for tok in pattern.split():
        m = FIELD.match(tok)
        if m:
            bits += [m.group(1)] * int(m.group(2))
        else:
            bits += list(tok)
    if len(bits) != 32:
        raise SystemExit(f"a64_fpsimd: pattern has {len(bits)} bits: {pattern}")
    mask = value = dc = 0
    fields: dict[str, list[int]] = {}
    for i, c in enumerate(bits):
        pos = 31 - i
        if c in "01":
            mask |= 1 << pos
            value |= (c == "1") << pos
        elif c == "-":
            dc |= 1 << pos
        else:
            fields.setdefault(c, []).append(pos)
    out = [(n, min(p), len(p)) for n, p in fields.items()]
    return mask, value, out, dc


def regmask(form: FpForm) -> int:
    _, _, fields, dc = parse(form.pattern)
    m = dc
    for n, lsb, w in fields:
        if n in form.roles:
            m |= ((1 << w) - 1) << lsb
    return m


def key_fields(form: FpForm):
    _, _, fields, _ = parse(form.pattern)
    return [(n, lsb, w) for n, lsb, w in fields if n not in form.roles]


def keys(form: FpForm) -> list[int]:
    """All valid encodings of a stub-backed form with register fields zero."""
    _, value, _, _ = parse(form.pattern)
    kf = key_fields(form)
    out = []
    for vals in itertools.product(*[range(1 << w) for _, _, w in kf]):
        f = {n: v for (n, _, _), v in zip(kf, vals)}
        if form.valid and not form.valid(f):
            continue
        w = value
        for (n, lsb, _), v in zip(kf, vals):
            w |= v << lsb
        out.append(w)
    return sorted(out)


def stub_word(form: FpForm, key: int) -> int:
    """The host instruction a stub executes: registers renamed, post-index removed."""
    _, _, fields, _ = parse(form.pattern)
    w = key
    if form.emitter == "vstruct":
        w &= ~(1 << 23)          # post-index forms execute as the no-offset form
    for n, lsb, width in fields:
        role = form.roles.get(n)
        if role is None:
            continue
        w &= ~(((1 << width) - 1) << lsb)
        if role != "post":
            w |= HOST_REG[role] << lsb
    return w


def stub_forms() -> list[FpForm]:
    return [f for f in FORMS if f.emitter in ("fp", "vstruct") and not f.keys_of]


def form_by_name() -> dict[str, FpForm]:
    return {f.name: f for f in FORMS}
