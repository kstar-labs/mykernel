/*
 * User address-space page-table root for the busybox path.
 *
 * Layout:
 *   - high PML4 entries are copied from the boot root, so the high-half kernel
 *     and high direct map stay available while a user process runs;
 *   - the low half gets its own PDPT.  The LAPIC/IOAPIC supervisor window from
 *     the boot root is kept at PDPT[3]; user mappings are installed in the
 *     otherwise private low half.
 *
 * This first cut only constructs and walks the root; it does not switch CR3.
 */
#include "user_space.h"

#include "kb.h"
#include "km.h"
#include "memory.h"

#define USER_TEST_VA 0x400000ULL
#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

static struct km_pgtable g_user_table;
static bool g_user_ready;
static uint64_t g_user_test_pa;

static km_status_t user_table_alloc(void *ctx, size_t bytes, size_t align,
                                    uint64_t *out_pa)
{
    uint64_t pa;

    (void)ctx;
    if (bytes != KM_PAGE_SIZE || align > KM_PAGE_SIZE)
        return KM_ERR_INVALID;
    pa = mykernel_alloc_pages(1U);
    if (pa == 0U)
        return KM_ERR_NOMEM;
    *out_pa = pa;
    return KM_OK;
}

static void user_table_free(void *ctx, uint64_t pa, size_t bytes)
{
    (void)ctx;
    if (bytes == KM_PAGE_SIZE)
        (void)mykernel_free_pages(pa, 1U);
}

static const struct km_pgtable_page_ops g_user_page_ops = {
    .ctx = NULL,
    .alloc_table = user_table_alloc,
    .free_table = user_table_free,
    .flush_tlb = NULL,
};

static void user_space_fail(const char *what, km_status_t status)
{
    kb_debug_puts("user: ");
    kb_debug_puts(what);
    kb_debug_puts(" failed, status=");
    kb_debug_hex64((uint64_t)status);
    kb_debug_puts("\n");
    kb_system_poweroff();
}

static void user_space_install_boot_low_window(uint64_t root_pa)
{
    uint64_t *root = (uint64_t *)(uintptr_t)km_host_phys_to_virt(root_pa);
    uint64_t low_pdpt_pa = root[0] & PTE_ADDR_MASK;
    uint64_t boot_pdpt_pa = kb_x86_64_boot_pml4[0] & PTE_ADDR_MASK;
    uint64_t *low_pdpt;
    uint64_t *boot_pdpt;

    if (low_pdpt_pa == 0U || boot_pdpt_pa == 0U) {
        kb_debug_puts("user: missing low PDPT\n");
        kb_system_poweroff();
    }
    low_pdpt = (uint64_t *)(uintptr_t)km_host_phys_to_virt(low_pdpt_pa);
    boot_pdpt = (uint64_t *)(uintptr_t)km_host_phys_to_virt(boot_pdpt_pa);
    low_pdpt[3] = boot_pdpt[3];
}

void user_space_init(void)
{
    struct km_pte_attrs attrs;
    struct km_pgtable_walk_result walk;
    uint64_t *root;
    uint64_t test_pa;
    km_status_t status;

    if (g_user_ready) {
        kb_debug_puts("user: page tables already initialized\n");
        return;
    }

    status = km_pgtable_alloc_root(&g_user_table,
                                   &km_page_format_x86_64_4level,
                                   &g_user_page_ops);
    if (status != KM_OK)
        user_space_fail("root allocation", status);

    root = (uint64_t *)(uintptr_t)km_host_phys_to_virt(g_user_table.root_pa);
    for (size_t i = 1U; i < 512U; i++)
        root[i] = kb_x86_64_boot_pml4[i];

    test_pa = mykernel_alloc_pages(1U);
    if (test_pa == 0U) {
        kb_debug_puts("user: test page allocation failed\n");
        kb_system_poweroff();
    }

    attrs = (struct km_pte_attrs){
        .read = true,
        .write = true,
        .execute = true,
        .user = true,
        .global = false,
        .accessed = false,
        .dirty = false,
    };
    status = km_pgtable_map_page(&g_user_table, &g_user_page_ops,
                                 USER_TEST_VA, test_pa, &attrs);
    if (status != KM_OK)
        user_space_fail("user page map", status);

    /* Keep the low LAPIC/IOAPIC supervisor window in the private low PDPT. */
    user_space_install_boot_low_window(g_user_table.root_pa);

    status = km_pgtable_walk(&g_user_table, USER_TEST_VA, &walk);
    if (status != KM_OK || !walk.mapped || walk.pa != test_pa ||
        !walk.attrs.user) {
        kb_debug_puts("user: low user mapping walk failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("user: low user map 0x400000 -> ");
    kb_debug_hex64(test_pa);
    kb_debug_puts("\n");

    status = km_pgtable_walk(&g_user_table,
                             (uint64_t)(uintptr_t)&kb_x86_64_boot_pml4[0],
                             &walk);
    if (status != KM_OK || !walk.mapped || walk.attrs.user) {
        kb_debug_puts("user: kernel high mapping walk failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("user: kernel high mapping kept supervisor\n");

    status = km_pgtable_walk(&g_user_table, 0xFEE00000ULL, &walk);
    if (status != KM_OK || !walk.mapped || walk.attrs.user) {
        kb_debug_puts("user: LAPIC low window walk failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("user: LAPIC low window kept supervisor\n");

    /*
     * Leave the low user mapping in place.  The ELF loader will replace or
     * extend it; keeping it here lets this commit verify the page-table root
     * without any CR3 switch.
     */
    g_user_test_pa = test_pa;
    g_user_ready = true;
    kb_debug_puts("user: page-table root ready\n");
}

uint64_t user_space_root_pa(void)
{
    return g_user_table.root_pa;
}

void user_space_prepare_ring3_test(void)
{
    volatile uint8_t *code;

    if (!g_user_ready || g_user_test_pa == 0U) {
        kb_debug_puts("user: ring3 test page not ready\n");
        kb_system_poweroff();
    }
    code = (volatile uint8_t *)(uintptr_t)km_host_phys_to_virt(g_user_test_pa);
    /* mov $39, %eax (getpid); syscall; int $0x80; jmp . */
    code[0] = 0xB8U;
    code[1] = 39U;
    code[2] = 0x00U;
    code[3] = 0x00U;
    code[4] = 0x00U;
    code[5] = 0x0FU;
    code[6] = 0x05U;
    code[7] = 0xCDU;
    code[8] = 0x80U;
    code[9] = 0xEBU;
    code[10] = 0xFEU;
    __asm__ volatile("mfence" : : : "memory");
}
