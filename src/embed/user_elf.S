/* Embedded test user image; built by the user link target. */
.section .rodata.user_elf, "a", @progbits
.balign 16
.globl user_elf_start
user_elf_start:
#if defined(__aarch64__)
    .incbin "build/user-test-aarch64.elf"
#else
    .incbin "build/user-test.elf"
#endif
.globl user_elf_end
user_elf_end:

.section .note.GNU-stack, "", @progbits
