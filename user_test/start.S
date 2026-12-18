.section .text
.code64
.globl _start
.type _start, @function
_start:
    movl $1, %eax          /* write */
    movl $1, %edi
    leaq message(%rip), %rsi
    movl $message_end - message, %edx
    syscall
    int $0x80
1:
    jmp 1b
.size _start, . - _start

.section .rodata
message:
    .ascii "user: hello from embedded ELF\n"
message_end:

.section .note.GNU-stack, "", @progbits
