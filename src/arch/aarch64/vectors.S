#if defined(__aarch64__)

/*
 * AArch64 exception vectors for mykernel.
 *
 * The trap frame layout matches struct trap_frame in src/arch/idt.h:
 * x0..x30, SP_EL0, ELR_EL1, SPSR_EL1, TPIDR_EL0, pad,
 * q0..q31, FPCR, FPSR.  Kernel C is compiled with -mgeneral-regs-only, but
 * user processes may use FP/SIMD, so the exception frame preserves it.
 */

.macro SAVE_REGS
    sub sp, sp, #816
    stp x0,  x1,  [sp, #0]
    stp x2,  x3,  [sp, #16]
    stp x4,  x5,  [sp, #32]
    stp x6,  x7,  [sp, #48]
    stp x8,  x9,  [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]

    mrs x9,  sp_el0
    mrs x10, elr_el1
    mrs x11, spsr_el1
    stp x30, x9,  [sp, #240]
    stp x10, x11, [sp, #256]
    mrs x9, tpidr_el0
    str x9, [sp, #272]
    str xzr, [sp, #280]

    mrs x9,  fpcr
    mrs x10, fpsr
    str x9,  [sp, #800]
    str x10, [sp, #808]

    stp q0,  q1,  [sp, #288]
    stp q2,  q3,  [sp, #320]
    stp q4,  q5,  [sp, #352]
    stp q6,  q7,  [sp, #384]
    stp q8,  q9,  [sp, #416]
    stp q10, q11, [sp, #448]
    stp q12, q13, [sp, #480]
    stp q14, q15, [sp, #512]
    stp q16, q17, [sp, #544]
    stp q18, q19, [sp, #576]
    stp q20, q21, [sp, #608]
    stp q22, q23, [sp, #640]
    stp q24, q25, [sp, #672]
    stp q26, q27, [sp, #704]
    stp q28, q29, [sp, #736]
    stp q30, q31, [sp, #768]
.endm

.macro RESTORE_REGS
    ldr x9,  [sp, #800]
    ldr x10, [sp, #808]
    msr fpcr, x9
    msr fpsr, x10

    ldp q0,  q1,  [sp, #288]
    ldp q2,  q3,  [sp, #320]
    ldp q4,  q5,  [sp, #352]
    ldp q6,  q7,  [sp, #384]
    ldp q8,  q9,  [sp, #416]
    ldp q10, q11, [sp, #448]
    ldp q12, q13, [sp, #480]
    ldp q14, q15, [sp, #512]
    ldp q16, q17, [sp, #544]
    ldp q18, q19, [sp, #576]
    ldp q20, q21, [sp, #608]
    ldp q22, q23, [sp, #640]
    ldp q24, q25, [sp, #672]
    ldp q26, q27, [sp, #704]
    ldp q28, q29, [sp, #736]
    ldp q30, q31, [sp, #768]

    ldr x9, [sp, #248]
    msr sp_el0, x9
    ldr x9, [sp, #256]
    msr elr_el1, x9
    ldr x9, [sp, #264]
    msr spsr_el1, x9
    ldr x9, [sp, #272]
    msr tpidr_el0, x9

    ldp x0,  x1,  [sp, #0]
    ldp x2,  x3,  [sp, #16]
    ldp x4,  x5,  [sp, #32]
    ldp x6,  x7,  [sp, #48]
    ldp x8,  x9,  [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x19, [sp, #144]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    add sp, sp, #816
.endm

.macro VECTOR_SLOT target
    .balign 128
    b \target
.endm

.section .text
.p2align 11
.globl mykernel_aarch64_vectors
.type mykernel_aarch64_vectors, @object
mykernel_aarch64_vectors:
    VECTOR_SLOT mykernel_unhandled_entry   /* Current EL, SP0: sync */
    VECTOR_SLOT mykernel_unhandled_entry   /* Current EL, SP0: IRQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Current EL, SP0: FIQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Current EL, SP0: SError */

    VECTOR_SLOT mykernel_el1_sync_entry    /* Current EL, SPx: sync */
    VECTOR_SLOT mykernel_el1_irq_entry     /* Current EL, SPx: IRQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Current EL, SPx: FIQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Current EL, SPx: SError */

    VECTOR_SLOT mykernel_el0_sync_entry    /* Lower EL AArch64: sync */
    VECTOR_SLOT mykernel_el0_irq_entry     /* Lower EL AArch64: IRQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Lower EL AArch64: FIQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Lower EL AArch64: SError */

    VECTOR_SLOT mykernel_unhandled_entry   /* Lower EL AArch32: sync */
    VECTOR_SLOT mykernel_unhandled_entry   /* Lower EL AArch32: IRQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Lower EL AArch32: FIQ */
    VECTOR_SLOT mykernel_unhandled_entry   /* Lower EL AArch32: SError */
    .balign 2048
.size mykernel_aarch64_vectors, . - mykernel_aarch64_vectors

.p2align 2
mykernel_el1_sync_entry:
    SAVE_REGS
    mov x0, sp
    bl mykernel_aarch64_handle_el1_sync
    b mykernel_exception_return

mykernel_el1_irq_entry:
    SAVE_REGS
    mov x0, sp
    bl mykernel_aarch64_handle_el1_irq
    b mykernel_exception_return

mykernel_el0_sync_entry:
    SAVE_REGS
    mov x0, sp
    bl mykernel_aarch64_handle_el0_sync
    b mykernel_exception_return

mykernel_el0_irq_entry:
    SAVE_REGS
    mov x0, sp
    bl mykernel_aarch64_handle_el0_irq
    b mykernel_exception_return

mykernel_unhandled_entry:
    SAVE_REGS
    mov x0, sp
    bl mykernel_aarch64_handle_unhandled
    b mykernel_exception_return

.p2align 2
mykernel_exception_return:
    RESTORE_REGS
    eret

#endif /* __aarch64__ */
.section .note.GNU-stack, "", @progbits
