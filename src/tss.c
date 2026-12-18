/* Minimal x86_64 BSP TSS for ring3 privilege transitions. */
#include "tss.h"

#include "kb.h"

#define TSS_SELECTOR 0x30U

struct tss64 {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} PACKED;

_Static_assert(sizeof(struct tss64) == 104U, "x86_64 TSS must be 104 bytes");

static struct tss64 g_bsp_tss __attribute__((aligned(16)));

static void tss_install_descriptor(void)
{
    uint64_t base = (uint64_t)(uintptr_t)&g_bsp_tss;
    uint64_t limit = (uint64_t)sizeof(g_bsp_tss) - 1U;

    kb_x86_64_boot_gdt[6] = (limit & 0xFFFFU) |
                            ((base & 0xFFFFU) << 16) |
                            (((base >> 16) & 0xFFU) << 32) |
                            ((uint64_t)0x89U << 40) |
                            (((limit >> 16) & 0x0FU) << 48) |
                            (((base >> 24) & 0xFFU) << 56);
    kb_x86_64_boot_gdt[7] = base >> 32;
}

void tss_init(void)
{
    uint16_t tr = 0U;

    g_bsp_tss.reserved0 = 0U;
    g_bsp_tss.reserved1 = 0U;
    g_bsp_tss.reserved2 = 0U;
    g_bsp_tss.reserved3 = 0U;
    g_bsp_tss.iomap_base = (uint16_t)sizeof(g_bsp_tss);
    g_bsp_tss.rsp1 = 0U;
    g_bsp_tss.rsp2 = 0U;
    for (uint32_t i = 0U; i < 7U; i++)
        g_bsp_tss.ist[i] = 0U;

    tss_install_descriptor();
    __asm__ volatile("mfence" : : : "memory");
    __asm__ volatile("ltr %0" : : "r"((uint16_t)TSS_SELECTOR));
    __asm__ volatile("str %0" : "=r"(tr));
    if (tr != TSS_SELECTOR) {
        kb_debug_puts("tss: TR load failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("tss: BSP TSS loaded, TR=");
    kb_debug_hex64(tr);
    kb_debug_puts("\n");
}

void tss_set_rsp0(uintptr_t rsp0)
{
    g_bsp_tss.rsp0 = (uint64_t)rsp0;
}

uintptr_t tss_get_rsp0(void)
{
    return (uintptr_t)g_bsp_tss.rsp0;
}
