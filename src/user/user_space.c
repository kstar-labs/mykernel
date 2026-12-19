/*
 * User address-space page-table root for the busybox path.
 *
 * Layout:
 *   - high PML4 entries are copied from the boot root, so the high-half kernel
 *     and high direct map stay available while a user process runs;
 *   - the low half gets its own PDPT.  The LAPIC/IOAPIC supervisor window from
 *     the boot root is kept at PDPT[3]; user mappings are installed in the
 *     otherwise private low half;
 *   - a fixed user stack is mapped near 2 GiB for the initial user image.
 */
#include "user_space.h"

#include "kb.h"
#include "km.h"
#include "memory.h"

#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

#define PTE_PRESENT 1ULL
#define PTE_WRITE   2ULL
#define PTE_USER    4ULL
#define PTE_HUGE    0x80ULL

static struct km_pgtable g_user_table;
static bool g_user_ready;

static uint64_t *ptable_ptr(uint64_t pa)
{
    return (uint64_t *)(uintptr_t)km_host_phys_to_virt(pa);
}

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

static void user_tlb_flush(void *ctx, uint64_t va, uint64_t size)
{
    uint64_t end;

    (void)ctx;
    if (size == 0U || va > ~(uint64_t)0 - size)
        return;
    end = va + size;
    va &= ~(KM_PAGE_SIZE - 1U);
    while (va < end) {
        __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
        va += KM_PAGE_SIZE;
    }
}

static const struct km_pgtable_page_ops g_user_page_ops = {
    .ctx = NULL,
    .alloc_table = user_table_alloc,
    .free_table = user_table_free,
    .flush_tlb = user_tlb_flush,
};

static bool clone_map_page(struct km_pgtable *child, uint64_t va, uint64_t pa,
                           bool write)
{
    struct km_pte_attrs attrs = {
        .read = true,
        .write = write,
        .execute = true,
        .user = true,
        .global = false,
        .accessed = false,
        .dirty = false,
    };

    return km_pgtable_map_page(child, &g_user_page_ops, va, pa, &attrs) == KM_OK;
}


static bool user_space_map_sigret_page(struct km_pgtable *table)
{
    static const uint8_t code[] = {
        0xB8U, 0x0FU, 0x00U, 0x00U, 0x00U, /* mov $15, %eax */
        0x0FU, 0x05U,                        /* syscall */
    };
    struct km_pte_attrs attrs;
    uint64_t pa;
    uint8_t *page;

    if (table == NULL || table->root_pa == 0U)
        return false;
    pa = mykernel_alloc_pages(1U);
    if (pa == 0U)
        return false;
    page = (uint8_t *)(uintptr_t)km_host_phys_to_virt(pa);
    for (uint64_t i = 0U; i < KM_PAGE_SIZE; i++)
        page[i] = 0U;
    for (uint64_t i = 0U; i < sizeof(code); i++)
        page[i] = code[i];
    attrs = (struct km_pte_attrs){
        .read = true,
        .write = false,
        .execute = true,
        .user = true,
        .global = false,
        .accessed = false,
        .dirty = false,
    };
    if (km_pgtable_map_page(table, &g_user_page_ops, USER_SIGRET_PAGE, pa,
                            &attrs) != KM_OK) {
        (void)mykernel_free_pages(pa, 1U);
        return false;
    }
    return true;
}

static bool user_space_map_page_in(struct km_pgtable *table, uint64_t va,
                                   bool write, bool execute)
{
    struct km_pte_attrs attrs;
    uint64_t pa;
    uint8_t *page;

    if (table == NULL || table->root_pa == 0U ||
        (va & (KM_PAGE_SIZE - 1U)) != 0U)
        return false;
    pa = mykernel_alloc_pages(1U);
    if (pa == 0U)
        return false;
    page = (uint8_t *)(uintptr_t)km_host_phys_to_virt(pa);
    for (uint64_t i = 0U; i < KM_PAGE_SIZE; i++)
        page[i] = 0U;
    attrs = (struct km_pte_attrs){
        .read = true,
        .write = write,
        .execute = execute,
        .user = true,
        .global = false,
        .accessed = false,
        .dirty = false,
    };
    if (km_pgtable_map_page(table, &g_user_page_ops, va, pa, &attrs) != KM_OK) {
        (void)mykernel_free_pages(pa, 1U);
        return false;
    }
    return true;
}

static void user_space_fail(const char *what, km_status_t status)
{
    kb_debug_puts("user: ");
    kb_debug_puts(what);
    kb_debug_puts(" failed, status=");
    kb_debug_hex64((uint64_t)status);
    kb_debug_puts("\n");
    kb_system_poweroff();
}

static bool user_lookup(uint64_t va, bool write,
                        struct km_pgtable_walk_result *walk)
{
    km_status_t status = km_pgtable_walk(&g_user_table, va, walk);

    if (status != KM_OK || !walk->mapped || !walk->attrs.user)
        return false;
    if (write && !walk->attrs.write)
        return false;
    return true;
}

uint64_t user_space_alloc_map_page(uint64_t va, bool write, bool execute)
{
    struct km_pte_attrs attrs;
    uint64_t pa;
    uint8_t *page;

    if (g_user_table.root_pa == 0U || (va & (KM_PAGE_SIZE - 1U)) != 0U)
        return 0U;
    pa = mykernel_alloc_pages(1U);
    if (pa == 0U)
        return 0U;
    page = (uint8_t *)(uintptr_t)km_host_phys_to_virt(pa);
    for (uint64_t i = 0U; i < KM_PAGE_SIZE; i++)
        page[i] = 0U;
    attrs = (struct km_pte_attrs){
        .read = true,
        .write = write,
        .execute = execute,
        .user = true,
        .global = false,
        .accessed = false,
        .dirty = false,
    };
    if (km_pgtable_map_page(&g_user_table, &g_user_page_ops, va, pa,
                            &attrs) != KM_OK) {
        (void)mykernel_free_pages(pa, 1U);
        return 0U;
    }
    return pa;
}

bool user_space_unmap_page(uint64_t va)
{
    struct km_pgtable_walk_result walk;
    uint64_t pa;

    if (g_user_table.root_pa == 0U || (va & (KM_PAGE_SIZE - 1U)) != 0U)
        return false;
    if (!user_lookup(va, false, &walk) || walk.leaf_size != KM_PAGE_SIZE)
        return false;
    pa = walk.leaf_pa + (va - walk.va_base);
    if (km_pgtable_unmap_page(&g_user_table, &g_user_page_ops, va) != KM_OK)
        return false;
    return mykernel_free_pages(pa, 1U);
}

uint64_t user_space_paddr(uint64_t va)
{
    struct km_pgtable_walk_result walk;

    if (!user_lookup(va, false, &walk) || walk.leaf_size != KM_PAGE_SIZE)
        return 0U;
    return walk.leaf_pa + (va - walk.va_base);
}

bool user_space_reprotect_page(uint64_t va, bool read, bool write,
                               bool execute)
{
    struct km_pgtable_walk_result walk;
    struct km_pte_attrs attrs;

    if (!user_lookup(va, false, &walk) || walk.leaf_size != KM_PAGE_SIZE)
        return false;
    attrs = walk.attrs;
    attrs.read = read;
    attrs.write = write;
    attrs.execute = execute;
    return km_pgtable_update_page(&g_user_table, &g_user_page_ops, va,
                                  walk.leaf_pa, &attrs) == KM_OK;
}

bool user_space_clone(struct km_pgtable *child)
{
    uint64_t *parent_root;
    uint64_t *child_root;
    uint64_t parent_low;
    uint64_t *parent_pdpt;
    uint64_t *child_pdpt;

    if (child == NULL || g_user_table.root_pa == 0U)
        return false;
    if (km_pgtable_alloc_root(child, &km_page_format_x86_64_4level,
                              &g_user_page_ops) != KM_OK)
        return false;
    parent_root = ptable_ptr(g_user_table.root_pa);
    child_root = ptable_ptr(child->root_pa);
    for (size_t i = 1U; i < 512U; i++)
        child_root[i] = parent_root[i];

    parent_low = parent_root[0] & PTE_ADDR_MASK;
    if (parent_low == 0U)
        return false;
    parent_pdpt = ptable_ptr(parent_low);
    for (size_t i = 0U; i < 512U; i++) {
        uint64_t pdpte;
        uint64_t *parent_pd;

        if (i == 3U)
            continue;
        pdpte = parent_pdpt[i];
        if ((pdpte & PTE_PRESENT) == 0U || (pdpte & PTE_HUGE) != 0U)
            continue;
        parent_pd = ptable_ptr(pdpte & PTE_ADDR_MASK);
        for (size_t j = 0U; j < 512U; j++) {
            uint64_t pde = parent_pd[j];
            uint64_t *parent_pt;

            if ((pde & PTE_PRESENT) == 0U || (pde & PTE_HUGE) != 0U)
                continue;
            parent_pt = ptable_ptr(pde & PTE_ADDR_MASK);
            for (size_t k = 0U; k < 512U; k++) {
                uint64_t pte = parent_pt[k];
                uint64_t old_pa;
                uint64_t new_pa;
                uint64_t va;
                const uint8_t *src;
                uint8_t *dst;

                if ((pte & PTE_PRESENT) == 0U || (pte & PTE_USER) == 0U)
                    continue;
                old_pa = pte & PTE_ADDR_MASK;
                new_pa = mykernel_alloc_pages(1U);
                if (new_pa == 0U)
                    return false;
                src = (const uint8_t *)(uintptr_t)km_host_phys_to_virt(old_pa);
                dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(new_pa);
                for (uint64_t n = 0U; n < KM_PAGE_SIZE; n++)
                    dst[n] = src[n];
                va = ((uint64_t)i << 30) | ((uint64_t)j << 21) |
                     ((uint64_t)k << 12);
                if (!clone_map_page(child, va, new_pa,
                                    (pte & PTE_WRITE) != 0U)) {
                    (void)mykernel_free_pages(new_pa, 1U);
                    return false;
                }
            }
        }
    }

    /* The LAPIC/IOAPIC window stays the shared supervisor boot window. */
    child_pdpt = ptable_ptr(child_root[0] & PTE_ADDR_MASK);
    child_pdpt[3] = parent_pdpt[3];
    return true;
}

bool user_space_destroy_clone(struct km_pgtable *child)
{
    uint64_t *child_root;
    uint64_t child_low;
    uint64_t *child_pdpt;

    if (child == NULL || child->root_pa == 0U)
        return false;
    child_root = ptable_ptr(child->root_pa);
    child_low = child_root[0] & PTE_ADDR_MASK;
    if (child_low != 0U) {
        child_pdpt = ptable_ptr(child_low);
        for (size_t i = 0U; i < 512U; i++) {
            uint64_t pdpte;
            uint64_t *child_pd;

            if (i == 3U)
                continue;
            pdpte = child_pdpt[i];
            if ((pdpte & PTE_PRESENT) == 0U || (pdpte & PTE_HUGE) != 0U)
                continue;
            child_pd = ptable_ptr(pdpte & PTE_ADDR_MASK);
            for (size_t j = 0U; j < 512U; j++) {
                uint64_t pde = child_pd[j];
                uint64_t *child_pt;

                if ((pde & PTE_PRESENT) == 0U || (pde & PTE_HUGE) != 0U)
                    continue;
                child_pt = ptable_ptr(pde & PTE_ADDR_MASK);
                for (size_t k = 0U; k < 512U; k++) {
                    uint64_t pte = child_pt[k];

                    if ((pte & PTE_PRESENT) == 0U ||
                        (pte & PTE_USER) == 0U)
                        continue;
                    (void)mykernel_free_pages(pte & PTE_ADDR_MASK, 1U);
                }
            }
        }
    }
    /* Clear shared kernel entries and the shared LAPIC window before destroy. */
    if (child_low != 0U) {
        child_pdpt = ptable_ptr(child_low);
        child_pdpt[3] = 0U;
    }
    for (size_t i = 1U; i < 512U; i++)
        child_root[i] = 0U;
    return km_pgtable_destroy(child, &g_user_page_ops) == KM_OK;
}

void user_space_get_table(struct km_pgtable *out)
{
    if (out != NULL)
        *out = g_user_table;
}

void user_space_set_table(const struct km_pgtable *in)
{
    if (in != NULL)
        g_user_table = *in;
}

bool user_space_copy_from_user(void *dst, const void *src, size_t len)
{
    uint64_t va = (uint64_t)(uintptr_t)src;
    uint8_t *kdst = (uint8_t *)dst;

    if (len == 0U)
        return true;
    if (dst == NULL || src == NULL || len > ~(uint64_t)0 - va)
        return false;
    while (len != 0U) {
        struct km_pgtable_walk_result walk;
        uint64_t offset = va & (KM_PAGE_SIZE - 1U);
        uint64_t chunk = KM_PAGE_SIZE - offset;
        const uint8_t *usrc;

        if (chunk > len)
            chunk = len;
        if (!user_lookup(va, false, &walk))
            return false;
        usrc = (const uint8_t *)(uintptr_t)km_host_phys_to_virt(
            walk.leaf_pa + (va - walk.va_base));
        for (uint64_t i = 0U; i < chunk; i++)
            kdst[i] = usrc[i];
        va += chunk;
        kdst += chunk;
        len -= (size_t)chunk;
    }
    return true;
}

bool user_space_copy_to_user(void *dst, const void *src, size_t len)
{
    uint64_t va = (uint64_t)(uintptr_t)dst;
    const uint8_t *ksrc = (const uint8_t *)src;

    if (len == 0U)
        return true;
    if (dst == NULL || src == NULL || len > ~(uint64_t)0 - va)
        return false;
    while (len != 0U) {
        struct km_pgtable_walk_result walk;
        uint64_t offset = va & (KM_PAGE_SIZE - 1U);
        uint64_t chunk = KM_PAGE_SIZE - offset;
        uint8_t *udst;

        if (chunk > len)
            chunk = len;
        if (!user_lookup(va, true, &walk))
            return false;
        udst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(
            walk.leaf_pa + (va - walk.va_base));
        for (uint64_t i = 0U; i < chunk; i++)
            udst[i] = ksrc[i];
        va += chunk;
        ksrc += chunk;
        len -= (size_t)chunk;
    }
    return true;
}

bool user_space_range_accessible(const void *ptr, size_t len)
{
    uint64_t va = (uint64_t)(uintptr_t)ptr;

    if (len == 0U)
        return true;
    if (ptr == NULL || len > ~(uint64_t)0 - va)
        return false;
    while (len != 0U) {
        struct km_pgtable_walk_result walk;
        uint64_t chunk = KM_PAGE_SIZE - (va & (KM_PAGE_SIZE - 1U));

        if (chunk > len)
            chunk = len;
        if (!user_lookup(va, false, &walk))
            return false;
        va += chunk;
        len -= (size_t)chunk;
    }
    return true;
}

int user_space_copy_string_from_user(const char *src, char *dst, int maxlen)
{
    if (src == NULL || dst == NULL || maxlen <= 0)
        return -1;
    for (int i = 0; i < maxlen; i++) {
        if (!user_space_copy_from_user(&dst[i], src + i, 1U))
            return -1;
        if (dst[i] == '\0')
            return i + 1;
    }
    dst[maxlen - 1] = '\0';
    return -1;
}

int user_space_copy_string_to_user(const char *src, char *dst, int maxlen)
{
    if (src == NULL || dst == NULL || maxlen <= 0)
        return -1;
    for (int i = 0; i < maxlen; i++) {
        if (!user_space_copy_to_user(dst + i, src + i, 1U))
            return -1;
        if (src[i] == '\0')
            return i + 1;
    }
    return -1;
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
    struct km_pgtable_walk_result walk;
    uint64_t *root;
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

    for (uint32_t i = 0U; i < USER_STACK_PAGES; i++) {
        uint64_t va = USER_STACK_TOP - (uint64_t)(i + 1U) * KM_PAGE_SIZE;

        if (user_space_alloc_map_page(va, true, true) == 0U) {
            kb_debug_puts("user: stack mapping failed\n");
            kb_system_poweroff();
        }
    }
    if (!user_space_map_sigret_page(&g_user_table)) {
        kb_debug_puts("user: sigreturn page mapping failed\n");
        kb_system_poweroff();
    }

    /* Keep the low LAPIC/IOAPIC supervisor window in the private low PDPT. */
    user_space_install_boot_low_window(g_user_table.root_pa);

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
    kb_debug_puts("user: stack mapped at ");
    kb_debug_hex64(USER_STACK_TOP - (uint64_t)USER_STACK_PAGES * KM_PAGE_SIZE);
    kb_debug_puts("\n");

    g_user_ready = true;
    kb_debug_puts("user: page-table root ready\n");
}

uint64_t user_space_root_pa(void)
{
    return g_user_table.root_pa;
}

uint64_t user_space_stack_top(void)
{
    return USER_STACK_TOP;
}

bool user_space_create(struct km_pgtable *out)
{
    struct km_pgtable table;
    uint64_t *root;

    if (out == NULL)
        return false;
    if (km_pgtable_alloc_root(&table, &km_page_format_x86_64_4level,
                              &g_user_page_ops) != KM_OK)
        return false;
    root = ptable_ptr(table.root_pa);
    for (size_t i = 1U; i < 512U; i++)
        root[i] = kb_x86_64_boot_pml4[i];
    for (uint32_t i = 0U; i < USER_STACK_PAGES; i++) {
        uint64_t va = USER_STACK_TOP - (uint64_t)(i + 1U) * KM_PAGE_SIZE;

        if (!user_space_map_page_in(&table, va, true, true)) {
            (void)user_space_destroy_clone(&table);
            return false;
        }
    }
    if (!user_space_map_sigret_page(&table)) {
        (void)user_space_destroy_clone(&table);
        return false;
    }
    user_space_install_boot_low_window(table.root_pa);
    *out = table;
    return true;
}
