/* Embedded test user image; built by the user link target. */
.section .rodata.user_elf, "a", @progbits
.balign 16
.globl user_elf_start
user_elf_start:
    .incbin "build/user-test.elf"
.globl user_elf_end
user_elf_end:

.section .note.GNU-stack, "", @progbits
