ENTRY(_start)
SECTIONS
{
    . = KB_LOAD_BASE + KB_VMA_OFFSET;
    _skernel = .;
    INCLUDE "kb_boot.ld"
    .text : { *(.text .text.*) *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    _edata = .;
    .bss : { __bss_start = .; *(.bss .bss.*) *(COMMON) . = ALIGN(8); __bss_end = .; _ebss = .; }
}
