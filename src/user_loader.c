/* Load the embedded user ELF into the prepared user address space. */
#include "user_loader.h"

#include "elf_loader.h"
#include "kb.h"

extern char user_elf_start[];
extern char user_elf_end[];

static uint64_t g_user_entry;

void user_loader_init(void)
{
    uint64_t entry = 0U;

    if (!elf_load_user_image(user_elf_start,
                             (size_t)(user_elf_end - user_elf_start),
                             &entry)) {
        kb_debug_puts("elf: failed to load embedded user image\n");
        kb_system_poweroff();
    }
    g_user_entry = entry;
    kb_debug_puts("elf: loaded entry=");
    kb_debug_hex64(entry);
    kb_debug_puts("\n");
}

uint64_t user_loader_entry(void)
{
    return g_user_entry;
}
