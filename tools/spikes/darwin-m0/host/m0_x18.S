// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: does the host kernel preserve the platform register (x18) of a
// user thread? The register is written and read only through instruction
// encodings, so no source line names it:
//   0xaa1303f2  orr x18, xzr, x19    (set it from x19)
//   0xaa1203e0  orr x0, xzr, x18     (read it into x0)
//
// uint64_t m0_x18_spin(uint64_t magic, uint64_t iters, uint64_t mode,
//                      uint64_t seen[2])
// Sets the register to magic, then runs iters iterations of: mode 0
// nothing, 1 a cheap system call, 2 a yield system call; and compares the
// register with magic. Returns how many times it differed (and sets it
// again each time); seen[0] is the last value found instead, seen[1] how
// many of them were zero.

#ifdef __APPLE__
#define SYM(n) _##n
#else
#define SYM(n) n
#endif

	.text
	.p2align 2
	.globl SYM(m0_x18_spin)
SYM(m0_x18_spin):
	stp x29, x30, [sp, #-64]!
	mov x29, sp
	stp x19, x20, [sp, #16]
	stp x21, x22, [sp, #32]
	stp x23, x24, [sp, #48]
	mov x19, x0		// magic
	mov x20, x1		// iterations left
	mov x21, x2		// mode
	mov x22, #0		// differences
	mov x23, x3		// seen[]
	mov x24, #0		// zero values seen
	str xzr, [x23]
	.inst 0xaa1303f2
1:	cbz x20, 9f
	sub x20, x20, #1
	cbz x21, 3f
	cmp x21, #1
	b.ne 2f
#ifdef __APPLE__
	mov x16, #20		// getpid
	svc #0x80
#else
	mov x8, #172		// getpid
	svc #0
#endif
	b 3f
#ifdef __APPLE__
2:	mov x0, #0		// swtch_pri(0): a Mach trap that yields
	mov x16, #-60
	svc #0x80
#else
2:	mov x8, #124		// sched_yield
	svc #0
#endif
3:	.inst 0xaa1203e0
	cmp x0, x19
	b.eq 1b
	add x22, x22, #1
	str x0, [x23]
	cbnz x0, 4f
	add x24, x24, #1
4:	.inst 0xaa1303f2
	b 1b
9:	mov x0, x22
	str x24, [x23, #8]
	ldp x23, x24, [sp, #48]
	ldp x21, x22, [sp, #32]
	ldp x19, x20, [sp, #16]
	ldp x29, x30, [sp], #64
	ret
#ifndef __APPLE__
	.section .note.GNU-stack, "", %progbits
#endif
