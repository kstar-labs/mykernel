.section .text
.code64
.globl mykernel_setjmp
.type mykernel_setjmp, @function
mykernel_setjmp:
    movq %rbx, 0(%rdi)
    movq %rbp, 8(%rdi)
    movq %r12, 16(%rdi)
    movq %r13, 24(%rdi)
    movq %r14, 32(%rdi)
    movq %r15, 40(%rdi)
    leaq 8(%rsp), %rax
    movq %rax, 48(%rdi)
    movq (%rsp), %rax
    movq %rax, 56(%rdi)
    xorl %eax, %eax
    ret
.size mykernel_setjmp, . - mykernel_setjmp

.globl mykernel_longjmp
.type mykernel_longjmp, @function
mykernel_longjmp:
    movq %rsi, %rax
    movq 0(%rdi), %rbx
    movq 8(%rdi), %rbp
    movq 16(%rdi), %r12
    movq 24(%rdi), %r13
    movq 32(%rdi), %r14
    movq 40(%rdi), %r15
    movq 48(%rdi), %rsp
    movq 56(%rdi), %rdx
    jmp *%rdx
.size mykernel_longjmp, . - mykernel_longjmp

.section .note.GNU-stack, "", @progbits
