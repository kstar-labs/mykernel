.section .text
.globl _start
.type _start, @function
_start:
    mov x29, xzr
    mov x30, xzr
    ldr x0, [sp]          /* argc */
    add x1, sp, #8        /* argv */
    bl user_test_main
    mov x8, #94           /* exit_group */
    svc #0
1:
    b 1b
.size _start, . - _start

.section .note.GNU-stack, "", @progbits
