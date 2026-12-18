/*
 * x86_64 kt context switch and new-task trampoline.
 * Only SysV callee-saved GPRs and RSP are preserved; trap frames handle IRQ
 * register state on the interrupted stack.
 */
.section .text
.code64
.extern kt_task_bootstrap

.globl kt_port_context_switch
.type kt_port_context_switch, @function
kt_port_context_switch:
    /* rdi = prev, rsi = next; prev->sp is at offset 0. */
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, (%rdi)
    movq (%rsi), %rsp

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size kt_port_context_switch, . - kt_port_context_switch

.globl kt_task_entry_trampoline
.type kt_task_entry_trampoline, @function
kt_task_entry_trampoline:
    testq $0xF, %rsp
    jz 1f
    ud2
1:
    movq %r12, %rdi
    call kt_task_bootstrap
2:
    cli
    hlt
    jmp 2b
.size kt_task_entry_trampoline, . - kt_task_entry_trampoline

.section .note.GNU-stack, "", @progbits
