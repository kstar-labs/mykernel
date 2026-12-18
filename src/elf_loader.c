/* Minimal ELF64 ET_EXEC loader for the static busybox path. */
#include "elf_loader.h"

#include "km.h"
#include "user_space.h"

#define ET_EXEC 2U
#define EM_X86_64 62U
#define PT_LOAD 1U
#define PF_X 1U
#define PF_W 2U
#define PF_R 4U
#define ELF_CLASS64 2U
#define ELF_DATA_LSB 1U
#define ELF_VERSION_CURRENT 1U
#define USER_VA_LIMIT 0x0000800000000000ULL

struct elf64_ehdr {
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} PACKED;

struct elf64_phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} PACKED;

_Static_assert(sizeof(struct elf64_ehdr) == 64U, "bad ELF64 header size");
_Static_assert(sizeof(struct elf64_phdr) == 56U, "bad ELF64 phdr size");

static bool elf_range_ok(uint64_t offset, uint64_t size, size_t image_size)
{
    return offset <= (uint64_t)image_size &&
           size <= (uint64_t)image_size - offset;
}

bool elf_load_user_image(const void *image, size_t image_size,
                         uint64_t *out_entry, uint64_t *out_phdr,
                         uint16_t *out_phnum)
{
    const uint8_t *bytes = (const uint8_t *)image;
    const struct elf64_ehdr *eh;
    uint64_t table_size;
    uint64_t phdr_va = 0U;
    bool loaded = false;

    if (image == NULL || out_entry == NULL || image_size < sizeof(*eh))
        return false;
    eh = (const struct elf64_ehdr *)bytes;
    if (eh->e_ident[0] != 0x7FU || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F')
        return false;
    if (eh->e_ident[4] != ELF_CLASS64 || eh->e_ident[5] != ELF_DATA_LSB ||
        eh->e_ident[6] != ELF_VERSION_CURRENT)
        return false;
    if (eh->e_type != ET_EXEC || eh->e_machine != EM_X86_64 ||
        eh->e_version != ELF_VERSION_CURRENT || eh->e_ehsize != sizeof(*eh) ||
        eh->e_phentsize < sizeof(struct elf64_phdr) || eh->e_phnum == 0U)
        return false;

    table_size = (uint64_t)eh->e_phnum * (uint64_t)eh->e_phentsize;
    if (table_size / eh->e_phentsize != eh->e_phnum ||
        !elf_range_ok(eh->e_phoff, table_size, image_size))
        return false;

    for (uint16_t i = 0U; i < eh->e_phnum; i++) {
        const struct elf64_phdr *ph = (const struct elf64_phdr *)
            (bytes + eh->e_phoff + (uint64_t)i * eh->e_phentsize);
        uint64_t seg_file_end;
        uint64_t page_end;
        uint64_t page_va;

        if (ph->p_type != PT_LOAD || ph->p_memsz == 0U)
            continue;
        if (ph->p_filesz > ph->p_memsz ||
            ph->p_memsz > ~(uint64_t)0 - ph->p_vaddr)
            return false;
        seg_file_end = ph->p_vaddr + ph->p_filesz;
        if (!elf_range_ok(ph->p_offset, ph->p_filesz, image_size))
            return false;
        if (phdr_va == 0U && ph->p_offset <= eh->e_phoff &&
            table_size <= ph->p_filesz &&
            eh->e_phoff - ph->p_offset <= ph->p_filesz - table_size)
            phdr_va = ph->p_vaddr + (eh->e_phoff - ph->p_offset);
        if (ph->p_vaddr < KM_PAGE_SIZE || seg_file_end > USER_VA_LIMIT ||
            ph->p_vaddr + ph->p_memsz > USER_VA_LIMIT)
            return false;
        if (ph->p_memsz > ~(uint64_t)0 - (KM_PAGE_SIZE - 1U))
            return false;
        page_end = (ph->p_vaddr + ph->p_memsz + KM_PAGE_SIZE - 1U) &
                   ~(KM_PAGE_SIZE - 1U);
        if (page_end > USER_VA_LIMIT)
            return false;

        for (page_va = ph->p_vaddr & ~(KM_PAGE_SIZE - 1U);
             page_va < page_end; page_va += KM_PAGE_SIZE) {
            uint64_t pa;
            uint64_t copy_start;
            uint64_t copy_end;
            uint64_t page_limit = page_va + KM_PAGE_SIZE;

            /*
             * EFER.NXE is not enabled yet, so every user page must be
             * executable (an NX bit without NXE is a reserved PTE bit).
             */
            pa = user_space_alloc_map_page(page_va,
                                           (ph->p_flags & PF_W) != 0U,
                                           true);
            if (pa == 0U)
                return false;
            copy_start = page_va > ph->p_vaddr ? page_va : ph->p_vaddr;
            copy_end = page_limit < seg_file_end ? page_limit : seg_file_end;
            if (copy_start < copy_end) {
                const uint8_t *src = bytes + ph->p_offset +
                                     (copy_start - ph->p_vaddr);
                uint8_t *dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(pa) +
                               (copy_start - page_va);

                for (uint64_t n = 0U; n < copy_end - copy_start; n++)
                    dst[n] = src[n];
            }
        }
        loaded = true;
    }
    if (!loaded || eh->e_entry == 0U || eh->e_entry >= USER_VA_LIMIT)
        return false;
    if (out_phdr != NULL)
        *out_phdr = phdr_va;
    if (out_phnum != NULL)
        *out_phnum = eh->e_phnum;
    *out_entry = eh->e_entry;
    return true;
}
