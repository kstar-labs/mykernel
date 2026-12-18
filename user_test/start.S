.section .text
.code64
.globl _start
.type _start, @function
_start:
    movq (%rsp), %rax
    cmpq $1, %rax
    jne .Lbad_argc
    movq 8(%rsp), %rsi
    xorl %edx, %edx
.Lstrlen:
    cmpb $0, (%rsi,%rdx)
    je .Lwrite
    incq %rdx
    jmp .Lstrlen
.Lwrite:
    movl $1, %eax
    movl $1, %edi
    syscall
    movl $1, %eax
    movl $1, %edi
    leaq newline(%rip), %rsi
    movl $1, %edx
    syscall
    int $0x80
1:
    jmp 1b
.Lbad_argc:
    movl $1, %eax
    movl $1, %edi
    leaq bad_argc(%rip), %rsi
    movl $bad_argc_end - bad_argc, %edx
    syscall
    int $0x80
2:
    jmp 2b
.size _start, . - _start

.section .rodata
newline:
    .byte 10
bad_argc:
    .ascii "argc!=1\n"
bad_argc_end:

.section .note.GNU-stack, "", @progbits
