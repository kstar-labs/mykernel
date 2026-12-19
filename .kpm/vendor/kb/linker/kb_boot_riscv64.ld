/*
 * kb RISC-V 64 boot linker fragment.
 *
 * Include inside SECTIONS after the payload has set its virtual image base:
 *
 *     . = KB_LOAD_BASE + KB_VMA_OFFSET;
 *     _skernel = .;
 *     INCLUDE "kb_boot_riscv64.ld"
 *     .text : AT(ADDR(.text) - KB_VMA_OFFSET) { ... }
 *
 * Required input symbols:
 *   KB_LOAD_BASE  physical address at which the raw kernel image is loaded
 *   KB_VMA_OFFSET virtual address offset (VA = PA + KB_VMA_OFFSET)
 *   _skernel      VMA of the image start; must equal KB_LOAD_BASE + KB_VMA_OFFSET
 *   _ebss         VMA end of BSS
 *   __bss_start/__bss_end VMA bounds cleared by the RISC-V entry code
 *
 * Optional input symbols (platform/target supplied; QEMU RV64 defaults shown):
 *   KB_PHYS_MAP_BASE  0           base of the initial physical map
 *   KB_PHYS_MAP_END   0x90000000  end of the initial physical map
 *   __global_pointer$             RISC-V small-data GP anchor
 *
 * First version uses a raw binary loaded at KB_LOAD_BASE; there is no RISC-V
 * Image header. OpenSBI enters the entry point with a0=boot hartid, a1=DTB PA.
 */

PROVIDE(KB_PHYS_MAP_BASE = 0);
PROVIDE(KB_PHYS_MAP_END = 0x90000000);
PROVIDE(__global_pointer$ = _skernel + 0x800);

/* Symbols consumed by entry.S / boot.c / ap.c. */
__kb_vma_offset = KB_VMA_OFFSET;
__kb_load_base = KB_LOAD_BASE;
__kb_image_size = (_ebss - KB_VMA_OFFSET) - KB_LOAD_BASE;

/* Physical aliases used before MMU is enabled. */
__kb_pa_entry = kb_riscv64_entry - KB_VMA_OFFSET;
__kb_pa_ap_entry = kb_riscv64_ap_entry - KB_VMA_OFFSET;
__kb_pa_trap_entry = kb_riscv64_trap_entry - KB_VMA_OFFSET;
__kb_pa_bss_start = __bss_start - KB_VMA_OFFSET;
__kb_pa_bss_end = __bss_end - KB_VMA_OFFSET;
__kb_pa_boot_stacks = kb_riscv64_boot_stacks - KB_VMA_OFFSET;
__kb_pa_boot_stack_top = kb_riscv64_boot_stacks + 16384 - KB_VMA_OFFSET;
__kb_pa_boot_info = kb_riscv64_boot_info_storage - KB_VMA_OFFSET;
__kb_pa_saved_hartid = kb_riscv64_saved_hartid - KB_VMA_OFFSET;
__kb_pa_saved_dtb = kb_riscv64_saved_dtb - KB_VMA_OFFSET;
__kb_pa_page_table_root = kb_riscv64_page_table_root - KB_VMA_OFFSET;
__kb_pa_global_pointer = __global_pointer$ - KB_VMA_OFFSET;

.kb.boot.text : AT(KB_LOAD_BASE)
{
    KEEP(*(.text.boot.entry))
    KEEP(*(.text.boot))
}

.kb.boot.data ALIGN(0x1000) : AT(ALIGN(LOADADDR(.kb.boot.text) + SIZEOF(.kb.boot.text), 0x1000))
{
    KEEP(*(.data.boot))
}

ASSERT(_skernel == KB_LOAD_BASE + KB_VMA_OFFSET,
       "kb: _skernel must equal KB_LOAD_BASE + KB_VMA_OFFSET")
ASSERT(ADDR(.kb.boot.text) == _skernel,
       "kb: RISC-V boot code must start at _skernel")
ASSERT(LOADADDR(.kb.boot.text) == KB_LOAD_BASE,
       "kb: boot code must be the first physical image section")
ASSERT(kb_riscv64_entry == _skernel,
       "kb: RISC-V entry must start at _skernel")
ASSERT(ADDR(.kb.boot.data) - KB_VMA_OFFSET == LOADADDR(.kb.boot.data),
       "kb: boot data LMA must be VMA - KB_VMA_OFFSET")

/* Sv39, 4 KiB granule, 2 MiB megapage initial map. */
ASSERT((KB_VMA_OFFSET & 0x1FFFFF) == 0,
       "kb: KB_VMA_OFFSET must be 2 MiB aligned")
ASSERT(KB_PHYS_MAP_END > KB_PHYS_MAP_BASE,
       "kb: KB_PHYS_MAP_END must be greater than KB_PHYS_MAP_BASE")
ASSERT(KB_VMA_OFFSET == 0 ||
           (KB_VMA_OFFSET >= 0xffffffc000000000 &&
            ((KB_VMA_OFFSET & 0x7FFFFFFFFF) + KB_PHYS_MAP_END <= 0x8000000000)),
       "kb: high VMA offset must be a valid Sv39 high address whose initial physical map stays inside the 39-bit VA space")

ASSERT((KB_LOAD_BASE & 0xFFF) == 0,
       "kb: KB_LOAD_BASE must be 4 KiB aligned")
ASSERT(KB_LOAD_BASE >= KB_PHYS_MAP_BASE,
       "kb: KB_LOAD_BASE must be inside KB_PHYS_MAP_BASE..KB_PHYS_MAP_END")
ASSERT(KB_LOAD_BASE < KB_PHYS_MAP_END,
       "kb: KB_LOAD_BASE must be inside KB_PHYS_MAP_BASE..KB_PHYS_MAP_END")
ASSERT((_skernel - KB_VMA_OFFSET) == KB_LOAD_BASE,
       "kb: physical image start must equal KB_LOAD_BASE")
ASSERT((_ebss - KB_VMA_OFFSET) <= KB_PHYS_MAP_END,
       "kb: image and BSS must fit in the initial physical map")
ASSERT((_ebss - KB_VMA_OFFSET) > KB_LOAD_BASE,
       "kb: image size must be positive")

ASSERT((__bss_start & 7) == 0 && (__bss_end & 7) == 0,
       "kb: BSS bounds must be 8-byte aligned")
ASSERT(__bss_start <= __bss_end,
       "kb: invalid BSS bounds")
