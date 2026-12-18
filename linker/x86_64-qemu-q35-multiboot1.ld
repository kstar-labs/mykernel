OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

SECTIONS
{
    . = KB_LOAD_BASE + KB_VMA_OFFSET;
    _skernel = .;

    INCLUDE "kb_boot.ld"

    .text : AT(ADDR(.text) - KB_VMA_OFFSET) ALIGN(4096)
    {
        *(.text .text.*) *(.rodata .rodata.*)
    }

    .data : AT(ADDR(.data) - KB_VMA_OFFSET) ALIGN(4096)
    {
        *(.data .data.*)
    }
    _edata = .;

    .bss : AT(ADDR(.bss) - KB_VMA_OFFSET) ALIGN(4096)
    {
        __bss_start = .;
        *(.bss .bss.*) *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
        _ebss = .;
    }
}

ASSERT(LOADADDR(.text) == ADDR(.text) - KB_VMA_OFFSET,
       "mykernel: .text LMA must be VMA - KB_VMA_OFFSET")
ASSERT(LOADADDR(.data) == ADDR(.data) - KB_VMA_OFFSET,
       "mykernel: .data LMA must be VMA - KB_VMA_OFFSET")
ASSERT(LOADADDR(.bss) == ADDR(.bss) - KB_VMA_OFFSET,
       "mykernel: .bss LMA must be VMA - KB_VMA_OFFSET")
