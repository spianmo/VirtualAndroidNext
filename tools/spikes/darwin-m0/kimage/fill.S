// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: text filler, so the image's executable segment has the size of
// a real kernel's (M0_FILL_WORDS instructions), and a function at its very
// end, so the loader's alias is executed in its last page. Linked last.

#ifndef M0_FILL_WORDS
#define M0_FILL_WORDS 0
#endif

	.section .text.zfill, "ax", %progbits
	.p2align 2
	.fill M0_FILL_WORDS, 4, 0xd503201f	// nop
	.globl m0_fill_tail
	.type m0_fill_tail, %function
m0_fill_tail:
	add x0, x0, #1
	ret
	.size m0_fill_tail, . - m0_fill_tail
	.section .note.GNU-stack, "", %progbits
