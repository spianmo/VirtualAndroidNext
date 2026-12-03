// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hand-written native units for the region runtime's tests (test_region.cc):
// host code for the guest pages that test builds, following the region ABI
// (engine/README.md, Native units) the way a generator would, instruction by
// instruction: guest registers of the pinned map in their hosts
// (VAN_RGN_REG_*, so a change of the map needs no edit here), probes through
// the TLBs with the fill helper, exits through the tails in the vCPU block,
// polls before backward branches, calls, returns, indirect branches and
// links, the region return ring, link slots, an inline cache and the native
// target table. Each guest instruction charges one when it has run.
//
// Units: A, B, C (pinned map) and S (state map) for pages A, B, C, S of
// test_region.cc; rgnu_<u>_tab lists the host address of each guest word's
// native entry (0: not covered). Every unit starts with an instruction that
// is never an entry (entry offset 0 means "not covered"). x18 is never named.
#include "van_unit_abi.h"

#if defined(__APPLE__)
#define SYM(name) _##name
#else
#define SYM(name) name
#endif

#define RH(k) [x25, #(VAN_RGN_VC_RH + 8 * (k))]

#define G0 VAN_RGN_REG_X0
#define G1 VAN_RGN_REG_X1
#define G2 VAN_RGN_REG_X2
#define G3 VAN_RGN_REG_X3
#define G8 VAN_RGN_REG_X8
#define G9 VAN_RGN_REG_X9
#define G10 VAN_RGN_REG_X10
#define G11 VAN_RGN_REG_X11
#define G30 VAN_RGN_REG_X30
#define GSP VAN_RGN_REG_SP

.if VAN_RGN_HOST_X5 != 0xff
.error "unit A keeps guest x5 in the register file"
.endif

// ---- the region ABI's sequences ------------------------------------------------

.macro CHG n                    // charge n guest instructions
    sub x26, x26, #\n
.endm

.macro POLL w                   // pending bits and budget before the transfer at word w
    ldr w16, [x25, #VAN_VC_PENDING]
    cbnz w16, 1f
    tbz x26, #63, 2f
1:  mov w17, #\w
    ldr x16, RH(VAN_RGN_RH_POLL)
    br x16
2:
.endm

.macro STEP w                   // X2: the instruction at word w runs on gadget code
    mov w17, #\w
    ldr x16, RH(VAN_RGN_RH_STEP)
    br x16
.endm

.macro XEXIT off                // X1 through the exit link at binding offset off
    mov x17, #\off
    add x17, x27, x17
    ldr x16, RH(VAN_RGN_RH_EXIT)
    br x16
.endm

.macro SVC0 w                   // X4: svc #0 at word w
    movz x16, #0x0001
    movk x16, #0xd400, lsl #16
    movk x16, #0x0100, lsl #32
    mov w17, #\w
    ldr x30, RH(VAN_RGN_RH_INSN)
    br x30
.endm

// ldr Xdst, [Xbase, #off] (64-bit): probe the read TLB, fill on a miss, X2
// when the fill cannot (fault, page crossing)
.macro LDX dst, base, off, w
1:  add x16, \base, #\off
    and x16, x16, #0x00ffffffffffffff
    ubfx x17, x16, #12, #13
    add x17, x23, x17, lsl #4
    ldp x30, x17, [x17]
    sub x30, x16, x30
    add x30, x30, #7
    lsr x30, x30, #12
    cbnz x30, 2f
    ldr \dst, [x16, x17]
    b 3f
2:  mov x17, #7
    ldr x30, RH(VAN_RGN_RH_FILL)
    blr x30
    cbz x16, 1b
    STEP \w
3:
.endm

.macro STX src, base, off, w    // str Xsrc, [Xbase, #off]
1:  add x16, \base, #\off
    and x16, x16, #0x00ffffffffffffff
    ubfx x17, x16, #12, #13
    add x17, x24, x17, lsl #4
    ldp x30, x17, [x17]
    sub x30, x16, x30
    add x30, x30, #7
    lsr x30, x30, #12
    cbnz x30, 2f
    str \src, [x16, x17]
    b 3f
2:  mov x17, #(VAN_RGN_FILL_WRITE | 7)
    ldr x30, RH(VAN_RGN_RH_FILL)
    blr x30
    cbz x16, 1b
    STEP \w
3:
.endm

.macro SPCHK w                  // SP alignment before an SP-based access (gadgets raise it)
    and x16, GSP, #15
    cbz x16, 1f
    STEP \w
1:
.endm

// str Xsrc, [sp, #-dec]!: the SP window, RH_SPW, then the write TLB's probe
.macro STSP_PRE src, dec, w
    SPCHK \w
1:  sub x16, GSP, #\dec
    and x16, x16, #0x00ffffffffffffff
    ldp x30, x17, [x25, #VAN_RGN_VC_SPW_VA]
    sub x30, x16, x30
    add x30, x30, #7
    lsr x30, x30, #12
    cbnz x30, 2f
    str \src, [x16, x17]
    sub GSP, GSP, #\dec
    b 4f
2:  mov x17, #(VAN_RGN_FILL_WRITE | 7)
    ldr x30, RH(VAN_RGN_RH_SPW)
    blr x30
    cbz x16, 1b
3:  sub x16, GSP, #\dec
    and x16, x16, #0x00ffffffffffffff
    ubfx x17, x16, #12, #13
    add x17, x24, x17, lsl #4
    ldp x30, x17, [x17]
    sub x30, x16, x30
    add x30, x30, #7
    lsr x30, x30, #12
    cbnz x30, 5f
    str \src, [x16, x17]
    sub GSP, GSP, #\dec
    b 4f
5:  mov x17, #(VAN_RGN_FILL_WRITE | 7)
    ldr x30, RH(VAN_RGN_RH_FILL)
    blr x30
    cbz x16, 3b
    STEP \w
4:
.endm

// ldr Xdst, [sp], #inc
.macro LDSP_POST dst, inc, w
    SPCHK \w
1:  and x16, GSP, #0x00ffffffffffffff
    ldp x30, x17, [x25, #VAN_RGN_VC_SPW_VA]
    sub x30, x16, x30
    add x30, x30, #7
    lsr x30, x30, #12
    cbnz x30, 2f
    ldr \dst, [x16, x17]
    add GSP, GSP, #\inc
    b 4f
2:  mov x17, #7
    ldr x30, RH(VAN_RGN_RH_SPW)
    blr x30
    cbz x16, 1b
3:  and x16, GSP, #0x00ffffffffffffff
    ubfx x17, x16, #12, #13
    add x17, x23, x17, lsl #4
    ldp x30, x17, [x17]
    sub x30, x16, x30
    add x30, x30, #7
    lsr x30, x30, #12
    cbnz x30, 5f
    ldr \dst, [x16, x17]
    add GSP, GSP, #\inc
    b 4f
5:  mov x17, #7
    ldr x30, RH(VAN_RGN_RH_FILL)
    blr x30
    cbz x16, 3b
    STEP \w
4:
.endm

// Push {page + 4r, host 9f, binding} on the region ring and set guest x30
// (pinned map); clobbers x16, x17, x30. The call that follows ends at 9:.
.macro RPUSH r
    ldr x16, [x25, #VAN_RGN_VC_RR_TOP]
    ldr x30, [x27, #VAN_RGN_BND_VA]
    add x17, x16, #32
    bfxil x16, x17, #0, #10
    add G30, x30, #(4 * \r)
    adr x17, 9f
    stp G30, x17, [x16]
    str x27, [x16, #16]
    str x16, [x25, #VAN_RGN_VC_RR_TOP]
.endm

.macro CALL_LOCAL target, r     // bl to a word of this unit
    RPUSH \r
    bl \target
9:
.endm

.macro CALL_LINK k, r           // bl to another page through link slot k
    RPUSH \r
    add x17, x27, #(VAN_RGN_BND_SLOTS + 16 * \k)
    ldp x16, x27, [x17]
    blr x16
9:
.endm

.macro JLINK k                  // b to another page through link slot k
    add x17, x27, #(VAN_RGN_BND_SLOTS + 16 * \k)
    ldp x16, x27, [x17]
    br x16
.endm

// x16 = BranchAddr target: the native table, then the resolver (IC slot at
// x27 + icoff, or none for 0), then X5; ends in br (call 0) or at 8: with
// x16, x27 the native entry and binding (call 1)
.macro LOOKUP icoff, call
    eor x17, x16, x16, lsr #VAN_RGN_NT_SHIFT
    ubfx x17, x17, #2, #VAN_RGN_NT_BITS
    ldr x30, [x25, #VAN_RGN_VC_NTAB]
    add x17, x30, x17, lsl #4
    ldp x30, x17, [x17]
    eor x30, x30, x16
    cbnz x30, 6f
    ldp x16, x27, [x17]
.if \call
    b 8f
.else
    br x16
.endif
6:
.if \icoff
    add x17, x27, #\icoff
.else
    mov x17, #0
.endif
    ldr x30, RH(VAN_RGN_RH_RESOLVE)
    blr x30
    cbz x17, 7f
    ldp x16, x27, [x17]
.if \call
    b 8f
.else
    br x16
.endif
7:  ldr x30, RH(VAN_RGN_RH_INDIRECT)
    br x30
.endm

// ret (guest x30 in host Xn): poll, the ring's top against Xn, host ret on a
// match; else pop anyway and look the target up
.macro RET_RING w, xn
    POLL \w
    CHG 1
    ldr x17, [x25, #VAN_RGN_VC_RR_TOP]
    ldp x16, x30, [x17]
    eor x16, x16, \xn
    cbnz x16, 5f
    ldr x27, [x17, #16]
    sub x16, x17, #32
    bfxil x17, x16, #0, #10
    str x17, [x25, #VAN_RGN_VC_RR_TOP]
    ret
5:  sub x16, x17, #32
    bfxil x17, x16, #0, #10
    str x17, [x25, #VAN_RGN_VC_RR_TOP]
    sbfx x16, \xn, #0, #56
    LOOKUP 0, 0
.endm

// blr Xn through IC slot icoff: the target first, then the ring push (x17
// and x30 only), then the IC, the native table, the resolver, X5
.macro BLR_IC xn, icoff, r, w
    POLL \w
    CHG 1
    sbfx x16, \xn, #0, #56
    ldr x17, [x25, #VAN_RGN_VC_RR_TOP]
    add x30, x17, #32
    bfxil x17, x30, #0, #10
    ldr x30, [x27, #VAN_RGN_BND_VA]
    add G30, x30, #(4 * \r)
    adr x30, 9f
    stp G30, x30, [x17]
    str x27, [x17, #16]
    str x17, [x25, #VAN_RGN_VC_RR_TOP]
    add x17, x27, #\icoff
    ldp x30, x17, [x17]
    eor x30, x30, x16
    cbnz x30, 10f
    ldp x16, x27, [x17]
    b 8f
10: LOOKUP \icoff, 1
8:  blr x16
9:
.endm

// br Xn to a word of this page: the unit's entry table (32-bit, signed); another page or a
// misaligned target: the lookup
.macro BR_LOCAL xn, w
    POLL \w
    CHG 1
    sbfx x16, \xn, #0, #56
    ldr x30, [x27, #VAN_RGN_BND_VA]
    eor x17, x16, x30
    and x17, x17, #0xfffffffffffff003
    cbnz x17, 11f
    ldr x30, [x27, #VAN_RGN_BND_ENTRIES]
    ubfx x17, x16, #2, #10
    ldrsw x17, [x30, x17, lsl #2]
    cbz w17, 11f
    ldr x30, [x27, #VAN_RGN_BND_CODE]
    add x16, x30, x17, lsl #2
    br x16
11: LOOKUP 0, 0
.endm

    .text
    .p2align 4

// ---- unit A (pinned map) ---------------------------------------------------------
// exits: e0 {12, STEP} (w3 is not covered), e1 {4096, BLOCK} (link 0)
// binding: link 0 at 0x80, exit links at 0x90 and 0xe0
    .globl SYM(rgnu_a)
SYM(rgnu_a):
    brk #0x5a
ua_w0:  add G0, G0, #1                  // add x0, x0, #1
        CHG 1
ua_w1:  add G1, G1, G0                  // add x1, x1, x0
        CHG 1
ua_w2:  eor G2, G1, G0                  // eor x2, x1, x0
        CHG 1
        XEXIT 0x90                      // w3 (mrs x9, midr_el1): not covered
ua_w4:  add G0, G0, G9                  // add x0, x0, x9
        CHG 1
ua_w5:  CHG 1                           // svc #0
        SVC0 5
ua_w6:  LDX G2, G3, 0, 6                // ldr x2, [x3]
        CHG 1
ua_w7:  add G2, G2, G1                  // add x2, x2, x1
        CHG 1
ua_w8:  STX G2, G3, 0, 8                // str x2, [x3]
        CHG 1
ua_w9:  add G3, G3, #8                  // add x3, x3, #8
        CHG 1
ua_w10: subs G8, G8, #1                 // subs x8, x8, #1
        CHG 1
ua_w11: POLL 11                         // b.ne w6
        CHG 1
        b.ne ua_w6
ua_w12: CHG 1                           // svc #0
        SVC0 12
ua_w13: LDX G2, G3, 4, 13               // ldur x2, [x3, #4]
        CHG 1
ua_w14: str G2, [x20, #(8 * 5)]         // mov x5, x2 (x5 in the register file)
        CHG 1
ua_w15: CHG 1                           // svc #0
        SVC0 15
ua_w16: POLL 16                         // b B+0 (link 0)
        CHG 1
        JLINK 0
ua_w17: add G0, G0, #1                  // add x0, x0, #1
        CHG 1
ua_w18: subs G8, G8, #1                 // subs x8, x8, #1
        CHG 1
ua_w19: POLL 19                         // b.ne w17
        CHG 1
        b.ne ua_w17
ua_w20: CHG 1                           // svc #0
        SVC0 20
    .globl SYM(rgnu_a_end)
SYM(rgnu_a_end):

// ---- unit B (pinned map) ---------------------------------------------------------
// links: 0 {4096 (C+0), exit 0}; IC slot 0 (blr x11 at w18); exits: e0 {4096, BLOCK}
// binding: link 0 at 0x80, IC 0 at 0x90, exit link at 0xa0
    .p2align 4
    .globl SYM(rgnu_b)
SYM(rgnu_b):
    brk #0x5b
ub_w0:  add G0, G0, #100                // add x0, x0, #100
        CHG 1
ub_w1:  POLL 1                          // bl w4
        CHG 1
        CALL_LOCAL ub_w4, 2
ub_w2:  add G0, G0, G1                  // add x0, x0, x1
        CHG 1
ub_w3:  CHG 1                           // svc #0
        SVC0 3
ub_w4:  add G1, G1, #7                  // add x1, x1, #7
        CHG 1
ub_w5:  RET_RING 5, G30                 // ret
ub_w6:  POLL 6                          // bl w8
        CHG 1
        CALL_LOCAL ub_w8, 7
ub_w7:  CHG 1                           // svc #0
        SVC0 7
ub_w8:  STSP_PRE G30, 16, 8             // str x30, [sp, #-16]!
        CHG 1
ub_w9:  add G10, G10, #1                // add x10, x10, #1
        CHG 1
ub_w10: subs G9, G9, #1                 // subs x9, x9, #1
        CHG 1
ub_w11: CHG 1                           // b.eq w13 (forward)
        b.eq ub_w13
ub_w12: POLL 12                         // bl w8
        CHG 1
        CALL_LOCAL ub_w8, 13
ub_w13: LDSP_POST G30, 16, 13           // ldr x30, [sp], #16
        CHG 1
ub_w14: RET_RING 14, G30                // ret
ub_w15: POLL 15                         // bl C+0 (link 0)
        CHG 1
        CALL_LINK 0, 16
ub_w16: add G0, G0, #1                  // add x0, x0, #1
        CHG 1
ub_w17: CHG 1                           // svc #0
        SVC0 17
ub_w18: BLR_IC G11, 0x90, 19, 18        // blr x11
ub_w19: add G0, G0, #1                  // add x0, x0, #1
        CHG 1
ub_w20: CHG 1                           // svc #0
        SVC0 20
ub_w21: BR_LOCAL G11, 21                // br x11
ub_w22: add G0, G0, #1                  // add x0, x0, #1
        CHG 1
ub_w23: CHG 1                           // svc #0
        SVC0 23
ub_w24: add G0, G0, #2                  // add x0, x0, #2
        CHG 1
ub_w25: CHG 1                           // svc #0
        SVC0 25
ub_w26: POLL 26                         // bl w28
        CHG 1
        CALL_LOCAL ub_w28, 27
ub_w27: CHG 1                           // svc #0
        SVC0 27
ub_w28: ldr x16, [x27, #VAN_RGN_BND_VA] // adr x30, w30
        add G30, x16, #(4 * 30)
        CHG 1
ub_w29: RET_RING 29, G30                // ret
ub_w30: add G0, G0, #5                  // add x0, x0, #5
        CHG 1
ub_w31: CHG 1                           // svc #0
        SVC0 31
    .globl SYM(rgnu_b_end)
SYM(rgnu_b_end):

// ---- unit C (pinned map) ---------------------------------------------------------
// w4 (mrs x9, midr_el1) is not covered; no links, IC slots or exits
    .p2align 4
    .globl SYM(rgnu_c)
SYM(rgnu_c):
    brk #0x5c
uc_w0:  add G0, G0, G1                  // add x0, x0, x1
        CHG 1
uc_w1:  RET_RING 1, G30                 // ret
uc_w2:  add G0, G0, G0                  // add x0, x0, x0
        CHG 1
uc_w3:  RET_RING 3, G30                 // ret
uc_w5:  RET_RING 5, G30                 // ret
    .globl SYM(rgnu_c_end)
SYM(rgnu_c_end):

// ---- unit S (state map: every guest register in van_cpu_state) ------------------
// exits: e0 {28, STEP} (w7 is not covered); binding: exit link at 0x80
.macro SLD h, g
    ldr \h, [x20, #(8 * \g)]
.endm
.macro SST h, g
    str \h, [x20, #(8 * \g)]
.endm
    .p2align 4
    .globl SYM(rgnu_s)
SYM(rgnu_s):
    brk #0x53
us_w0:  SLD x0, 0                       // add x0, x0, #1
        add x0, x0, #1
        SST x0, 0
        CHG 1
us_w1:  SLD x3, 3                       // ldr x2, [x3]
        LDX x2, x3, 0, 1
        SST x2, 2
        CHG 1
us_w2:  SLD x2, 2                       // add x2, x2, x1
        SLD x1, 1
        add x2, x2, x1
        SST x2, 2
        CHG 1
us_w3:  SLD x3, 3                       // str x2, [x3]
        SLD x2, 2
        STX x2, x3, 0, 3
        CHG 1
us_w4:  SLD x3, 3                       // add x3, x3, #8
        add x3, x3, #8
        SST x3, 3
        CHG 1
us_w5:  SLD x8, 8                       // subs x8, x8, #1
        subs x8, x8, #1
        SST x8, 8
        CHG 1
us_w6:  POLL 6                          // b.ne w1
        CHG 1
        b.ne us_w1
        XEXIT 0x80                      // w7 (mrs x9, midr_el1): not covered
us_w8:  POLL 8                          // bl w10
        CHG 1
        ldr x16, [x25, #VAN_RGN_VC_RR_TOP]
        ldr x30, [x27, #VAN_RGN_BND_VA]
        add x17, x16, #32
        bfxil x16, x17, #0, #10
        add x30, x30, #(4 * 9)
        SST x30, 30
        adr x17, 9f
        stp x30, x17, [x16]
        str x27, [x16, #16]
        str x16, [x25, #VAN_RGN_VC_RR_TOP]
        bl us_w10
9:
us_w9:  CHG 1                           // svc #0
        SVC0 9
us_w10: SLD x0, 0                       // add x0, x0, #3
        add x0, x0, #3
        SST x0, 0
        CHG 1
us_w11: POLL 11                         // ret
        CHG 1
        SLD x0, 30
        ldr x17, [x25, #VAN_RGN_VC_RR_TOP]
        ldp x16, x30, [x17]
        eor x16, x16, x0
        cbnz x16, 5f
        ldr x27, [x17, #16]
        sub x16, x17, #32
        bfxil x17, x16, #0, #10
        str x17, [x25, #VAN_RGN_VC_RR_TOP]
        ret
5:      sub x16, x17, #32
        bfxil x17, x16, #0, #10
        str x17, [x25, #VAN_RGN_VC_RR_TOP]
        sbfx x16, x0, #0, #56
        LOOKUP 0, 0
    .globl SYM(rgnu_s_end)
SYM(rgnu_s_end):

// ---- entry tables: the native entry of each guest word, or 0 ---------------------
    .data
    .p2align 3
    .globl SYM(rgnu_a_tab)
SYM(rgnu_a_tab):
    .quad ua_w0, ua_w1, ua_w2, 0, ua_w4, ua_w5, ua_w6, ua_w7, ua_w8, ua_w9, ua_w10, ua_w11
    .quad ua_w12, ua_w13, ua_w14, ua_w15, ua_w16, ua_w17, ua_w18, ua_w19, ua_w20
    .globl SYM(rgnu_b_tab)
SYM(rgnu_b_tab):
    .quad ub_w0, ub_w1, ub_w2, ub_w3, ub_w4, ub_w5, ub_w6, ub_w7, ub_w8, ub_w9, ub_w10, ub_w11
    .quad ub_w12, ub_w13, ub_w14, ub_w15, ub_w16, ub_w17, ub_w18, ub_w19, ub_w20, ub_w21, ub_w22
    .quad ub_w23, ub_w24, ub_w25, ub_w26, ub_w27, ub_w28, ub_w29, ub_w30, ub_w31
    .globl SYM(rgnu_c_tab)
SYM(rgnu_c_tab):
    .quad uc_w0, uc_w1, uc_w2, uc_w3, 0, uc_w5
    .globl SYM(rgnu_s_tab)
SYM(rgnu_s_tab):
    .quad us_w0, us_w1, us_w2, us_w3, us_w4, us_w5, us_w6, 0, us_w8, us_w9, us_w10, us_w11
#if !defined(__APPLE__)
    .section .note.GNU-stack,"",%progbits
#endif
