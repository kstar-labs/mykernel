#include "kb.h"

extern char user_elf_start[];
extern char user_elf_end[];
#include "memory.h"
#include "cpu.h"
#include "ks_port.h"
#include "user_loader.h"
#include "kt_demo.h"
#include "tss.h"
#include "user_space.h"

/* Keep file-backed .data non-empty for QEMU's Multiboot loader. */
static volatile uint32_t g_data_marker = 0x48454C4CU;

void kb_payload_entry(const struct kb_boot_info *boot)
{
    if (boot == NULL || boot->magic != KB_BOOT_INFO_MAGIC ||
        boot->version != KB_BOOT_INFO_VERSION) {
        kb_debug_puts("mykernel: invalid boot info\n");
        kb_system_poweroff();
    }
    if (g_data_marker != 0x48454C4CU) {
        kb_debug_puts("mykernel: .data was not loaded\n");
        kb_system_poweroff();
    }
    kb_debug_puts("mykernel: kb boot ok\n");
    mykernel_cpu_enable_sse();
    kb_debug_puts("elf: embedded test image bytes=");
    kb_debug_hex64((uint64_t)(user_elf_end - user_elf_start));
    kb_debug_puts("\n");
    memory_init(boot);
    kb_debug_puts("mykernel: memory init complete\n");
    user_space_init();
    user_loader_init();
    tss_init();
    tss_set_rsp0((uintptr_t)kb_x86_64_boot_stack_top);
    ks_port_init();
    mykernel_kt_start(boot);
    kb_debug_puts("mykernel: unexpected kt return\n");
    kb_system_poweroff();
}
