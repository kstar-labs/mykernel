#if defined(__x86_64__)
/*
 * x86_64 trap entry stubs. The frame layout must match struct trap_frame.
 */
.section .text
.code64
.extern trap_dispatch
.extern trap_return_check

.altmacro
.macro gen_stub n
    .balign 16
    .globl isr_\n
    .type isr_\n, @function
isr_\n:
    .if (\n == 8) || (\n == 10) || (\n == 11) || (\n == 12) || (\n == 13) || (\n == 14) || (\n == 17) || (\n == 21) || (\n == 29) || (\n == 30)
        pushq $\n
    .else
        pushq $0
        pushq $\n
    .endif
    jmp isr_common
.endm

.macro table_entry n
    .quad isr_\n
.endm

.set vector_index, 0
.rept 256
    gen_stub %vector_index
    .set vector_index, vector_index + 1
.endr

.section .rodata
.balign 8
.globl isr_stub_table
.type isr_stub_table, @object
isr_stub_table:
.set vector_index, 0
.rept 256
    table_entry %vector_index
    .set vector_index, vector_index + 1
.endr
.size isr_stub_table, . - isr_stub_table

.section .text
.balign 16
.globl isr_common
.type isr_common, @function
isr_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, %rbp
    andq $-16, %rsp
    movq %rbp, %rdi
    call trap_dispatch
    movq %rbp, %rdi
    call trap_return_check
    movq %rbp, %rsp

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax

    addq $16, %rsp
    iretq


#endif /* __x86_64__ */
.section .note.GNU-stack, "", @progbits
