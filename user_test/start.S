.section .text
.code64
.globl _start
.type _start, @function
_start:
    xorq %rbp, %rbp
    movq (%rsp), %rdi
    leaq 8(%rsp), %rsi
    andq $-16, %rsp
    call user_test_main
    movl %eax, %edi
    movl $60, %eax
    syscall
1:
    jmp 1b
.size _start, . - _start

.section .note.GNU-stack, "", @progbits
