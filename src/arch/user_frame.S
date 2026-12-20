#if defined(__x86_64__)
/*
 * Enter ring3 from an existing trap frame on a fresh kernel stack.
 * rdi = struct trap_frame *, rsi = user root CR3, rdx = kernel stack top.
 */
.section .text
.code64
.globl mykernel_enter_user_frame
.type mykernel_enter_user_frame, @function
mykernel_enter_user_frame:
    movq %rsi, %cr3
    movq %rdx, %rsp

    pushq 168(%rdi)   /* ss */
    pushq 160(%rdi)   /* user rsp */
    pushq 152(%rdi)   /* rflags */
    pushq 144(%rdi)   /* cs */
    pushq 136(%rdi)   /* user rip */

    movw $0x2b, %ax
    movw %ax, %ds
    movw %ax, %es

    movq 0(%rdi), %r15
    movq 8(%rdi), %r14
    movq 16(%rdi), %r13
    movq 24(%rdi), %r12
    movq 32(%rdi), %r11
    movq 40(%rdi), %r10
    movq 48(%rdi), %r9
    movq 56(%rdi), %r8
    movq 64(%rdi), %rbp
    movq 80(%rdi), %rsi
    movq 88(%rdi), %rdx
    movq 96(%rdi), %rcx
    movq 104(%rdi), %rbx
    movq 112(%rdi), %rax
    movq 72(%rdi), %rdi
    iretq
.size mykernel_enter_user_frame, . - mykernel_enter_user_frame


#endif /* __x86_64__ */
.section .note.GNU-stack, "", @progbits
