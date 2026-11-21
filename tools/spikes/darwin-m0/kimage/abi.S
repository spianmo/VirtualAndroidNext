// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: a call that passes an 8-bit argument with dirty upper bits, as
// AAPCS64 (Linux) allows and Darwin's ABI does not: Darwin callers extend
// sub-32-bit arguments to 32 bits and callees rely on it.
//
// uint64_t m0_call_u8_dirty(uint64_t fn): fn(x0 = 0xdeadbeef000001ff)

	.text
	.p2align 2
	.globl m0_call_u8_dirty
	.type m0_call_u8_dirty, %function
m0_call_u8_dirty:
	stp x29, x30, [sp, #-16]!
	mov x29, sp
	mov x16, x0
	movz x0, #0x01ff
	movk x0, #0xbeef, lsl #32
	movk x0, #0xdead, lsl #48
	blr x16
	ldp x29, x30, [sp], #16
	ret
	.size m0_call_u8_dirty, . - m0_call_u8_dirty
	.section .note.GNU-stack, "", %progbits
