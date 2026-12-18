/* Load the embedded user ELF into the prepared user address space. */
#include "user_loader.h"

#include "elf_loader.h"
#include "kb.h"
#include "user_stack.h"

extern char busybox_elf_start[];
extern char busybox_elf_end[];

static const char *const g_argv[] = { "/bin/sh", "-c", "read x < /hello; echo \"$x\"", NULL };
static const char *const g_envp[] = {
    "PATH=/bin:/sbin:/usr/bin:/usr/sbin",
    "HOME=/",
    "TERM=linux",
    NULL,
};

static uint64_t g_user_entry;
static uint64_t g_user_rsp;

void user_loader_init(void)
{
    uint64_t entry = 0U;
    uint64_t phdr = 0U;
    uint64_t rsp = 0U;
    uint16_t phnum = 0U;

    if (!elf_load_user_image(busybox_elf_start,
                             (size_t)(busybox_elf_end - busybox_elf_start),
                             &entry, &phdr, &phnum)) {
        kb_debug_puts("elf: failed to load embedded user image\n");
        kb_system_poweroff();
    }
    if (!user_stack_build(g_argv, g_envp, entry, phdr, phnum, &rsp)) {
        kb_debug_puts("elf: failed to build user stack\n");
        kb_system_poweroff();
    }
    g_user_entry = entry;
    g_user_rsp = rsp;
    kb_debug_puts("elf: loaded entry=");
    kb_debug_hex64(entry);
    kb_debug_puts(" rsp=");
    kb_debug_hex64(rsp);
    kb_debug_puts("\n");
}

uint64_t user_loader_entry(void)
{
    return g_user_entry;
}

uint64_t user_loader_rsp(void)
{
    return g_user_rsp;
}
