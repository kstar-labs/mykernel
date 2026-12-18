#include "kb.h"
#include "memory.h"
#include "smp.h"

/* Keep file-backed .data non-empty for QEMU's Multiboot loader. */
static volatile uint32_t g_data_marker = 0x48454C4CU;

void kb_payload_entry(const struct kb_boot_info *boot)
{
    if (boot == NULL || boot->magic != KB_BOOT_INFO_MAGIC ||
        boot->version != KB_BOOT_INFO_VERSION) {
        kb_debug_puts("hello: invalid boot info\n");
        kb_system_poweroff();
    }
    if (g_data_marker != 0x48454C4CU) {
        kb_debug_puts("hello: .data was not loaded\n");
        kb_system_poweroff();
    }
    kb_debug_puts("mykernel: kb boot ok\n");
    memory_init(boot);
    kb_debug_puts("mykernel: memory init complete\n");
    smp_start_secondaries(boot);
    kb_debug_puts("mykernel: smp init complete\n");
    kb_system_poweroff();
}
