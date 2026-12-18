/*
 * kb x86_64 boot linker fragment.
 *
 * Include inside SECTIONS after the payload has set its virtual image base:
 *
 *     . = KB_LOAD_BASE + KB_VMA_OFFSET;
 *     _skernel = .;
 *     INCLUDE "kb_boot.ld";
 *     .text : AT(ADDR(.text) - KB_VMA_OFFSET) { ... }
 *
 * Required input symbols:
 *   KB_LOAD_BASE  physical address at which the loader places the image
 *   KB_VMA_OFFSET virtual address offset (VA = PA + KB_VMA_OFFSET)
 *   _skernel      VMA of the image start; must equal KB_LOAD_BASE + KB_VMA_OFFSET
 *   _edata/_ebss  VMA ends of file-backed data and BSS, used by the
 *                 Multiboot1 physical header fields in entry.S
 *
 * The payload remains responsible for its own output sections. When
 * KB_VMA_OFFSET != 0, high sections must use AT(ADDR(section) - KB_VMA_OFFSET).
 * kb itself only defines the boot code/data output sections and the absolute
 * symbols consumed by the boot assembly and C boot path.
 */

/* Symbols consumed by entry.S / ap_trampoline.S / boot.c. */
__kb_vma_offset = KB_VMA_OFFSET;
__kb_vma_enabled = (KB_VMA_OFFSET != 0);
__kb_high_pml4_index = (KB_VMA_OFFSET >> 39) & 0x1FF;
__kb_high_pdpt_index = (KB_VMA_OFFSET >> 30) & 0x1FF;
__kb_high_start_pd = (KB_VMA_OFFSET >> 21) & 0x1FF;

/*
 * Physical aliases for symbols used before paging. 32-bit boot code cannot
 * subtract the 64-bit VMA offset at assembly time, so the fragment supplies
 * the already-resolved physical symbols.
 */
__kb_pa_multiboot_header = kb_x86_64_multiboot_header - KB_VMA_OFFSET;
__kb_pa_image_start = _skernel - KB_VMA_OFFSET;
__kb_pa_image_end = _edata - KB_VMA_OFFSET;
__kb_pa_bss_end = _ebss - KB_VMA_OFFSET;
__kb_pa_entry = _start - KB_VMA_OFFSET;
__kb_pa_saved_magic = kb_x86_64_saved_magic - KB_VMA_OFFSET;
__kb_pa_saved_info = kb_x86_64_saved_info - KB_VMA_OFFSET;
__kb_pa_boot_gdt = kb_x86_64_boot_gdt - KB_VMA_OFFSET;
__kb_pa_boot_gdtr32 = kb_x86_64_boot_gdtr32 - KB_VMA_OFFSET;
__kb_pa_boot_stack_top = kb_x86_64_boot_stack_top - KB_VMA_OFFSET;
__kb_pa_boot_pml4 = kb_x86_64_boot_pml4 - KB_VMA_OFFSET;
__kb_pa_boot_pdpt = kb_x86_64_boot_pdpt - KB_VMA_OFFSET;
__kb_pa_boot_pd0 = kb_x86_64_boot_pd0 - KB_VMA_OFFSET;
__kb_pa_boot_pd3 = kb_x86_64_boot_pd3 - KB_VMA_OFFSET;
__kb_pa_boot_pdpt_high = kb_x86_64_boot_pdpt_high - KB_VMA_OFFSET;
__kb_pa_boot_pd_high0 = kb_x86_64_boot_pd_high0 - KB_VMA_OFFSET;
__kb_pa_boot_pd_high1 = kb_x86_64_boot_pd_high1 - KB_VMA_OFFSET;
__kb_pa_boot64_phys = boot64_phys - KB_VMA_OFFSET;

/*
 * Physical image layout starts with the Multiboot header and the pre-MMU
 * entry code. The boot data (GDT, initial page tables) follows it and is
 * linked with the same VMA/LMA offset.
 */
.kb.boot.text : AT(KB_LOAD_BASE)
{
    KEEP(*(.text.boot))
}

.kb.boot.data : AT(ALIGN(LOADADDR(.kb.boot.text) + SIZEOF(.kb.boot.text), 0x1000))
{
    KEEP(*(.data.boot))
}

ASSERT(_skernel == KB_LOAD_BASE + KB_VMA_OFFSET,
       "kb: _skernel must equal KB_LOAD_BASE + KB_VMA_OFFSET")
ASSERT(LOADADDR(.kb.boot.text) == KB_LOAD_BASE,
       "kb: boot code must be the first physical image section")
ASSERT(kb_x86_64_multiboot_header == _skernel,
       "kb: Multiboot header must start at _skernel")
ASSERT(ADDR(.kb.boot.data) - KB_VMA_OFFSET == LOADADDR(.kb.boot.data),
       "kb: boot data LMA must be VMA - KB_VMA_OFFSET")

/* The initial identity/high map uses 2 MiB pages over physical 0..1 GiB. */
ASSERT((KB_LOAD_BASE & 0x1FFFFF) == 0,
       "kb: KB_LOAD_BASE must be 2 MiB aligned")
ASSERT((KB_VMA_OFFSET & 0x1FFFFF) == 0,
       "kb: KB_VMA_OFFSET must be 2 MiB aligned")
ASSERT(KB_LOAD_BASE < 0x40000000,
       "kb: KB_LOAD_BASE must be inside the initial physical 1 GiB map")
ASSERT(KB_VMA_OFFSET == 0 || ((KB_VMA_OFFSET >> 39) & 0x1FF) != 0,
       "kb: KB_VMA_OFFSET must not overlap the low identity PML4 entry")
ASSERT(KB_VMA_OFFSET == 0 ||
           (KB_VMA_OFFSET & 0x7FFFFFFFFF) + 0x40000000 <= 0x8000000000,
       "kb: high direct map must not cross a 512 GiB PML4 boundary")
ASSERT(_ebss - KB_VMA_OFFSET <= 0x40000000,
       "kb: image and BSS must fit in the initial physical 1 GiB map")
