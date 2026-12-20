#if defined(__aarch64__)

/*
 * AArch64 kt context switch and new-task trampoline.
 * Kernel C is compiled with -mgeneral-regs-only, so callee-saved GPRs
 * x19-x30 are enough for a normal C context switch.
 */
.section .text
.globl mykernel_context_switch
.type mykernel_context_switch, @function
mykernel_context_switch:
    sub sp, sp, #96
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]

    mov x9, sp
    str x9, [x0]
    ldr x9, [x1]
    mov sp, x9

    ldp x29, x30, [sp, #80]
    ldp x27, x28, [sp, #64]
    ldp x25, x26, [sp, #48]
    ldp x23, x24, [sp, #32]
    ldp x21, x22, [sp, #16]
    ldp x19, x20, [sp, #0]
    add sp, sp, #96
    ret
.size mykernel_context_switch, . - mykernel_context_switch

.globl kt_task_entry_trampoline
.type kt_task_entry_trampoline, @function
kt_task_entry_trampoline:
    mov x0, x19
    bl kt_task_bootstrap
1:
    wfe
    b 1b
.size kt_task_entry_trampoline, . - kt_task_entry_trampoline

#endif /* __aarch64__ */
.section .note.GNU-stack, "", @progbits
