// SPDX-License-Identifier: GPL-2.0-or-later
//
// void van_call_on_stack(void* arg, void (*fn)(void*), void* top)
//
// Calls fn(arg) on the stack that ends at top (rounded down to 16 bytes)
// and returns on the caller's stack. A frame record on the caller's stack
// keeps the x29 chain valid across the switch; the caller's stack pointer
// is saved at the top of the new stack. The freestanding kernel's bridge
// runs the engine and the device models this way, never on a task's
// 16 KiB kernel stack.
#if defined(__APPLE__)
#define SYM(name) _##name
    .text
    .p2align 2
    .globl SYM(van_call_on_stack)
    .private_extern SYM(van_call_on_stack)
SYM(van_call_on_stack):
#else
#define SYM(name) name
    .section .note.GNU-stack,"",%progbits
    .text
    .p2align 2
    .globl SYM(van_call_on_stack)
    .hidden SYM(van_call_on_stack)
    .type SYM(van_call_on_stack), %function
SYM(van_call_on_stack):
#endif
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x3, sp
    and x2, x2, #~15
    str x3, [x2, #-16]!
    mov sp, x2
    blr x1
    ldr x3, [sp]
    mov sp, x3
    ldp x29, x30, [sp], #16
    ret
#if !defined(__APPLE__)
    .size SYM(van_call_on_stack), . - SYM(van_call_on_stack)
#endif
