/* BusyBox static ET_EXEC image used as the user init program. */
.section .rodata.busybox_elf, "a", @progbits
.balign 16
.globl busybox_elf_start
busybox_elf_start:
    .incbin "assets/busybox-x86_64"
.globl busybox_elf_end
busybox_elf_end:

.section .note.GNU-stack, "", @progbits
