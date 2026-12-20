/* BusyBox static ET_EXEC image used as the user init program. */
.section .rodata.busybox_elf, "a", @progbits
.balign 16
.globl busybox_elf_start
busybox_elf_start:
#if defined(__aarch64__)
    .incbin "assets/busybox-aarch64"
#else
    .incbin "assets/busybox-x86_64"
#endif
.globl busybox_elf_end
busybox_elf_end:

.section .note.GNU-stack, "", @progbits
