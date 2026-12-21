#if defined(__x86_64__)
/*
 * Minimal SYSCALL entry.  The user-space test uses a fixed BSP kernel stack
 * top; the C dispatcher can modify the trap frame, and iretq returns to CPL3
 * with the updated RAX and the saved user RIP/RSP/RFLAGS.
 */
.section .text
.code64
.extern mykernel_syscall_dispatch
.extern mykernel_syscall_return_check
.extern g_syscall_kernel_rsp
.extern g_syscall_user_rsp

.globl mykernel_syscall_entry
.type mykernel_syscall_entry, @function
mykernel_syscall_entry:
    movq %rsp, g_syscall_user_rsp(%rip)
    movq g_syscall_kernel_rsp(%rip), %rsp

    pushq $0x2b
    pushq g_syscall_user_rsp(%rip)
    pushq %r11
    pushq $0x23
    pushq %rcx
    pushq $0
    pushq $0x80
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

    /*
     * SYSCALL clears IF through MSR_FMASK. The full user trap frame is now
     * saved, so re-enable IRQs before entering C. Timer IRQs observe the
     * syscall in kernel mode and only set need_resched. The IRQ return path
     * defers user-process scheduling; this entry consumes it at the syscall
     * return boundary below.
     */
    sti
    call mykernel_syscall_dispatch
    cli

    /* Schedule only at the syscall return boundary, with IRQs disabled. */
    movq %rbp, %rsp
    andq $-16, %rsp
    call mykernel_syscall_return_check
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
.size mykernel_syscall_entry, . - mykernel_syscall_entry


#endif /* __x86_64__ */
.section .note.GNU-stack, "", @progbits
