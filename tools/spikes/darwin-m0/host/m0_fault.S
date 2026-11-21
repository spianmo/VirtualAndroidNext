// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: the faulting accesses of the `faults` probe, with labels the
// handlers recognise (an exception-table entry in miniature).
//
// uint64_t m0_fault_load(uint64_t addr): returns *(uint64_t *)addr; a fault
// at m0_fault_load_insn resumes at m0_fault_fixup, which returns -EFAULT.

	.text
	.p2align 2
	.globl _m0_fault_load
	.globl _m0_fault_load_insn
	.globl _m0_fault_fixup
_m0_fault_load:
_m0_fault_load_insn:
	ldr x0, [x0]
	ret
_m0_fault_fixup:
	mov x0, #-14
	ret
