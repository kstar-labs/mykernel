#if defined(__x86_64__)
/* kproc address-space port backed by mykernel km page tables. */
#include "user_vm.h"

#include "kb.h"
#include "km.h"
#include "memory.h"
#include "user_layout.h"

#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL
#define PTE_PRESENT   1ULL
#define PTE_WRITE     2ULL
#define PTE_USER      4ULL
#define PTE_HUGE      0x80ULL
#define PTE_NX        (1ULL << 63)

static uint64_t *vm_table_ptr(uint64_t pa)
{
    return (uint64_t *)(uintptr_t)km_host_phys_to_virt(pa);
}

static km_status_t vm_table_alloc(void *ctx, size_t bytes, size_t align,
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

static void vm_table_free(void *ctx, uint64_t pa, size_t bytes)
{
    (void)ctx;
    if (bytes == KM_PAGE_SIZE)
        (void)mykernel_free_pages(pa, 1U);
}

static void vm_tlb_flush(void *ctx, uint64_t va, uint64_t size)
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

static const struct km_pgtable_page_ops g_vm_page_ops = {
    .ctx = NULL,
    .alloc_table = vm_table_alloc,
    .free_table = vm_table_free,
    .flush_tlb = vm_tlb_flush,
};

static bool vm_lookup(struct km_pgtable *table, uint64_t va, bool need_read,
                      bool need_write, struct km_pgtable_walk_result *walk)
{
    km_status_t status;

    if (table == NULL || table->root_pa == 0U || walk == NULL)
        return false;
    status = km_pgtable_walk(table, va, walk);
    if (status != KM_OK || !walk->mapped || !walk->attrs.user ||
        walk->leaf_size != KM_PAGE_SIZE)
        return false;
    if (need_read && !walk->attrs.read)
        return false;
    if (need_write && !walk->attrs.write)
        return false;
    return true;
}

static enum kproc_status vm_map_physical(struct km_pgtable *table, uint64_t va,
                                         uint64_t pa, bool read, bool write,
                                         bool execute)
{
    struct km_pte_attrs attrs = {
        .read = read,
        .write = write,
        .execute = execute,
        .user = true,
        .global = false,
        .accessed = false,
        .dirty = false,
    };

    if (km_pgtable_map_page(table, &g_vm_page_ops, va, pa, &attrs) != KM_OK)
        return KPROC_ERR_FAULT;
    return KPROC_OK;
}

static enum kproc_status vm_new_page(struct km_pgtable *table, uint64_t va,
                                     bool write, bool execute)
{
    struct km_pgtable_walk_result walk;
    struct km_pte_attrs attrs;
    uint64_t pa;
    uint8_t *page;

    if (table == NULL || table->root_pa == 0U ||
        (va & (KM_PAGE_SIZE - 1U)) != 0U)
        return KPROC_ERR_INVALID;
    if (km_pgtable_walk(table, va, &walk) == KM_OK && walk.mapped) {
        if (!walk.attrs.user || walk.leaf_size != KM_PAGE_SIZE)
            return KPROC_ERR_INVALID;
        attrs = walk.attrs;
        if (!attrs.read || (write && !attrs.write) ||
            (execute && !attrs.execute)) {
            attrs.read = true;
            attrs.write = attrs.write || write;
            attrs.execute = attrs.execute || execute;
            if (km_pgtable_update_page(table, &g_vm_page_ops, va,
                                       walk.leaf_pa, &attrs) != KM_OK)
                return KPROC_ERR_FAULT;
        }
        return KPROC_OK;
    }

    pa = mykernel_alloc_pages(1U);
    if (pa == 0U)
        return KPROC_ERR_NOMEM;
    page = (uint8_t *)(uintptr_t)km_host_phys_to_virt(pa);
    for (uint64_t i = 0U; i < KM_PAGE_SIZE; i++)
        page[i] = 0U;
    if (vm_map_physical(table, va, pa, true, write, execute) != KPROC_OK) {
        (void)mykernel_free_pages(pa, 1U);
        return KPROC_ERR_FAULT;
    }
    return KPROC_OK;
}

static void vm_destroy_table(struct km_pgtable *table);

static enum kproc_status vm_create(void **out_ctx)
{
    struct km_pgtable *table;
    uint64_t *root;
    enum kproc_status status;

    if (out_ctx == NULL)
        return KPROC_ERR_INVALID;
    table = mykernel_kmalloc(sizeof(*table));
    if (table == NULL)
        return KPROC_ERR_NOMEM;
    *table = (struct km_pgtable){ 0 };
    if (km_pgtable_alloc_root(table, &km_page_format_x86_64_4level,
                              &g_vm_page_ops) != KM_OK) {
        (void)mykernel_kfree(table);
        return KPROC_ERR_NOMEM;
    }
    root = vm_table_ptr(table->root_pa);
    for (size_t i = 1U; i < 512U; i++)
        root[i] = kb_x86_64_boot_pml4[i];

    status = vm_new_page(table, USER_SIGRET_PAGE, false, true);
    if (status != KPROC_OK) {
        vm_destroy_table(table);
        return status;
    }
    {
        struct km_pgtable_walk_result walk;

        if (km_pgtable_walk(table, USER_SIGRET_PAGE, &walk) != KM_OK) {
            vm_destroy_table(table);
            return KPROC_ERR_FAULT;
        }
        {
            static const uint8_t code[] = {
                0xB8U, 0x0FU, 0x00U, 0x00U, 0x00U, /* mov $15, %eax */
                0x0FU, 0x05U,                       /* syscall */
            };
            uint8_t *dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(
                walk.leaf_pa + (USER_SIGRET_PAGE - walk.va_base));

            for (uint64_t i = 0U; i < sizeof(code); i++)
                dst[i] = code[i];
        }
    }
    {
        uint64_t *root2 = vm_table_ptr(table->root_pa);
        uint64_t low_pdpt_pa = root2[0] & PTE_ADDR_MASK;
        uint64_t boot_pdpt_pa = kb_x86_64_boot_pml4[0] & PTE_ADDR_MASK;
        uint64_t *low_pdpt;
        uint64_t *boot_pdpt;

        if (low_pdpt_pa == 0U || boot_pdpt_pa == 0U) {
            vm_destroy_table(table);
            return KPROC_ERR_FAULT;
        }
        low_pdpt = vm_table_ptr(low_pdpt_pa);
        boot_pdpt = vm_table_ptr(boot_pdpt_pa);
        low_pdpt[3] = boot_pdpt[3];
    }
    *out_ctx = table;
    return KPROC_OK;
}

static void vm_destroy_table(struct km_pgtable *table)
{
    uint64_t *root;
    uint64_t low_pdpt_pa;
    uint64_t *low_pdpt;

    if (table == NULL)
        return;
    if (table->root_pa != 0U) {
        root = vm_table_ptr(table->root_pa);
        low_pdpt_pa = root[0] & PTE_ADDR_MASK;
        if (low_pdpt_pa != 0U) {
            low_pdpt = vm_table_ptr(low_pdpt_pa);
            for (size_t i = 0U; i < 512U; i++) {
                uint64_t pdpte;
                uint64_t *pd;

                if (i == 3U)
                    continue;
                pdpte = low_pdpt[i];
                if ((pdpte & PTE_PRESENT) == 0U ||
                    (pdpte & PTE_HUGE) != 0U)
                    continue;
                pd = vm_table_ptr(pdpte & PTE_ADDR_MASK);
                for (size_t j = 0U; j < 512U; j++) {
                    uint64_t pde = pd[j];
                    uint64_t *pt;

                    if ((pde & PTE_PRESENT) == 0U ||
                        (pde & PTE_HUGE) != 0U)
                        continue;
                    pt = vm_table_ptr(pde & PTE_ADDR_MASK);
                    for (size_t k = 0U; k < 512U; k++) {
                        uint64_t pte = pt[k];

                        if ((pte & PTE_PRESENT) == 0U ||
                            (pte & PTE_USER) == 0U)
                            continue;
                        (void)mykernel_free_pages(pte & PTE_ADDR_MASK, 1U);
                    }
                }
            }
            low_pdpt[3] = 0U;
        }
        for (size_t i = 1U; i < 512U; i++)
            root[i] = 0U;
        (void)km_pgtable_destroy(table, &g_vm_page_ops);
    }
    (void)mykernel_kfree(table);
}

static enum kproc_status vm_clone(void *ctx, void **out_ctx)
{
    struct km_pgtable *parent = (struct km_pgtable *)ctx;
    struct km_pgtable *child;
    uint64_t *parent_root;
    uint64_t *child_root;
    uint64_t parent_low;
    uint64_t *parent_pdpt;

    if (parent == NULL || out_ctx == NULL || parent->root_pa == 0U)
        return KPROC_ERR_INVALID;
    child = mykernel_kmalloc(sizeof(*child));
    if (child == NULL)
        return KPROC_ERR_NOMEM;
    *child = (struct km_pgtable){ 0 };
    if (km_pgtable_alloc_root(child, &km_page_format_x86_64_4level,
                              &g_vm_page_ops) != KM_OK) {
        (void)mykernel_kfree(child);
        return KPROC_ERR_NOMEM;
    }
    parent_root = vm_table_ptr(parent->root_pa);
    child_root = vm_table_ptr(child->root_pa);
    for (size_t i = 1U; i < 512U; i++)
        child_root[i] = parent_root[i];
    parent_low = parent_root[0] & PTE_ADDR_MASK;
    if (parent_low == 0U) {
        vm_destroy_table(child);
        return KPROC_ERR_INVALID;
    }
    parent_pdpt = vm_table_ptr(parent_low);
    for (size_t i = 0U; i < 512U; i++) {
        uint64_t pdpte;
        uint64_t *parent_pd;

        if (i == 3U)
            continue;
        pdpte = parent_pdpt[i];
        if ((pdpte & PTE_PRESENT) == 0U || (pdpte & PTE_HUGE) != 0U)
            continue;
        parent_pd = vm_table_ptr(pdpte & PTE_ADDR_MASK);
        for (size_t j = 0U; j < 512U; j++) {
            uint64_t pde = parent_pd[j];
            uint64_t *parent_pt;

            if ((pde & PTE_PRESENT) == 0U || (pde & PTE_HUGE) != 0U)
                continue;
            parent_pt = vm_table_ptr(pde & PTE_ADDR_MASK);
            for (size_t k = 0U; k < 512U; k++) {
                uint64_t pte = parent_pt[k];
                uint64_t old_pa;
                uint64_t new_pa;
                uint64_t va;
                const uint8_t *src;
                uint8_t *dst;

                if ((pte & PTE_PRESENT) == 0U ||
                    (pte & PTE_USER) == 0U)
                    continue;
                old_pa = pte & PTE_ADDR_MASK;
                new_pa = mykernel_alloc_pages(1U);
                if (new_pa == 0U) {
                    vm_destroy_table(child);
                    return KPROC_ERR_NOMEM;
                }
                src = (const uint8_t *)(uintptr_t)km_host_phys_to_virt(old_pa);
                dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(new_pa);
                for (uint64_t n = 0U; n < KM_PAGE_SIZE; n++)
                    dst[n] = src[n];
                va = ((uint64_t)i << 30) | ((uint64_t)j << 21) |
                     ((uint64_t)k << 12);
                if (vm_map_physical(child, va, new_pa, true,
                                    (pte & PTE_WRITE) != 0U,
                                    (pte & PTE_NX) == 0U) != KPROC_OK) {
                    (void)mykernel_free_pages(new_pa, 1U);
                    vm_destroy_table(child);
                    return KPROC_ERR_FAULT;
                }
            }
        }
    }
    {
        uint64_t *child_pdpt = vm_table_ptr(child_root[0] & PTE_ADDR_MASK);

        child_pdpt[3] = parent_pdpt[3];
    }
    *out_ctx = child;
    return KPROC_OK;
}

static enum kproc_status vm_destroy(void *ctx)
{
    vm_destroy_table((struct km_pgtable *)ctx);
    return KPROC_OK;
}

static enum kproc_status vm_map_page(void *ctx, uint64_t va, bool write,
                                     bool execute)
{
    return vm_new_page((struct km_pgtable *)ctx, va, write, execute);
}

static enum kproc_status vm_unmap_page(void *ctx, uint64_t va)
{
    struct km_pgtable *table = (struct km_pgtable *)ctx;
    struct km_pgtable_walk_result walk;
    uint64_t pa;

    if (table == NULL || table->root_pa == 0U ||
        (va & (KM_PAGE_SIZE - 1U)) != 0U)
        return KPROC_ERR_INVALID;
    if (!vm_lookup(table, va, false, false, &walk))
        return KPROC_OK;
    pa = walk.leaf_pa + (va - walk.va_base);
    if (km_pgtable_unmap_page(table, &g_vm_page_ops, va) != KM_OK)
        return KPROC_ERR_FAULT;
    (void)mykernel_free_pages(pa, 1U);
    return KPROC_OK;
}

static enum kproc_status vm_protect_page(void *ctx, uint64_t va, bool read,
                                         bool write, bool execute)
{
    struct km_pgtable *table = (struct km_pgtable *)ctx;
    struct km_pgtable_walk_result walk;
    struct km_pte_attrs attrs;

    if (!vm_lookup(table, va, false, false, &walk))
        return KPROC_ERR_FAULT;
    attrs = walk.attrs;
    attrs.read = read;
    attrs.write = write;
    attrs.execute = execute;
    if (km_pgtable_update_page(table, &g_vm_page_ops, va, walk.leaf_pa,
                               &attrs) != KM_OK)
        return KPROC_ERR_FAULT;
    return KPROC_OK;
}

static bool vm_copy(struct km_pgtable *table, uint64_t va, void *kdst,
                    const void *ksrc, size_t len, bool to_user, bool need_read,
                    bool need_write)
{
    uint8_t *dst = (uint8_t *)kdst;
    const uint8_t *src = (const uint8_t *)ksrc;

    if (len == 0U)
        return true;
    if ((to_user && src == NULL) || (!to_user && dst == NULL) ||
        len > ~(uint64_t)0 - va)
        return false;
    while (len != 0U) {
        struct km_pgtable_walk_result walk;
        uint64_t offset = va & (KM_PAGE_SIZE - 1U);
        uint64_t chunk = KM_PAGE_SIZE - offset;
        uint8_t *upage;

        if (chunk > len)
            chunk = len;
        if (!vm_lookup(table, va, need_read, need_write, &walk))
            return false;
        upage = (uint8_t *)(uintptr_t)km_host_phys_to_virt(
            walk.leaf_pa + (va - walk.va_base));
        if (to_user) {
            for (uint64_t i = 0U; i < chunk; i++)
                upage[i] = src[i];
            src += chunk;
        } else {
            for (uint64_t i = 0U; i < chunk; i++)
                dst[i] = upage[i];
            dst += chunk;
        }
        va += chunk;
        len -= (size_t)chunk;
    }
    return true;
}

static enum kproc_status vm_copy_to_user(void *ctx, uint64_t va,
                                         const void *src, size_t len)
{
    return vm_copy((struct km_pgtable *)ctx, va, NULL, src, len, true, false,
                   true)
               ? KPROC_OK
               : KPROC_ERR_FAULT;
}

static enum kproc_status vm_copy_from_user(void *ctx, uint64_t va, void *dst,
                                           size_t len)
{
    return vm_copy((struct km_pgtable *)ctx, va, dst, NULL, len, false, true,
                   false)
               ? KPROC_OK
               : KPROC_ERR_FAULT;
}

static enum kproc_status vm_write_user(void *ctx, uint64_t va,
                                       const void *src, size_t len)
{
    return vm_copy((struct km_pgtable *)ctx, va, NULL, src, len, true, false,
                   false)
               ? KPROC_OK
               : KPROC_ERR_FAULT;
}

static bool vm_page_present(void *ctx, uint64_t va)
{
    struct km_pgtable *table = (struct km_pgtable *)ctx;
    struct km_pgtable_walk_result walk;

    if (table == NULL)
        return false;
    return vm_lookup(table, va, false, false, &walk);
}

static enum kproc_status vm_copy_page(void *ctx, uint64_t src_va,
                                      uint64_t dst_va)
{
    struct km_pgtable *table = (struct km_pgtable *)ctx;
    struct km_pgtable_walk_result src_walk;
    struct km_pgtable_walk_result dst_walk;
    const uint8_t *src;
    uint8_t *dst;

    if (table == NULL || (src_va & (KM_PAGE_SIZE - 1U)) != 0U ||
        (dst_va & (KM_PAGE_SIZE - 1U)) != 0U)
        return KPROC_ERR_INVALID;
    if (!vm_lookup(table, src_va, true, false, &src_walk) ||
        !vm_lookup(table, dst_va, true, true, &dst_walk))
        return KPROC_ERR_FAULT;
    src = (const uint8_t *)(uintptr_t)km_host_phys_to_virt(src_walk.leaf_pa);
    dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(dst_walk.leaf_pa);
    for (uint64_t i = 0U; i < KM_PAGE_SIZE; i++)
        dst[i] = src[i];
    return KPROC_OK;
}

static const struct kproc_space_ops g_vm_ops = {
    .create = vm_create,
    .clone = vm_clone,
    .destroy = vm_destroy,
    .map_page = vm_map_page,
    .unmap_page = vm_unmap_page,
    .protect_page = vm_protect_page,
    .copy_to_user = vm_copy_to_user,
    .copy_from_user = vm_copy_from_user,
    .write_user = vm_write_user,
    .page_present = vm_page_present,
    .copy_page = vm_copy_page,
};

const struct kproc_space_ops *user_vm_ops(void)
{
    return &g_vm_ops;
}

struct km_pgtable *user_vm_current_table(void)
{
    struct kproc_process *process = kproc_process_current();

    if (process == NULL || process->space.ctx == NULL)
        return NULL;
    return (struct km_pgtable *)process->space.ctx;
}

bool user_vm_copy_from_user(void *dst, const void *src, size_t len)
{
    struct km_pgtable *table = user_vm_current_table();

    if (table == NULL)
        return false;
    return vm_copy(table, (uint64_t)(uintptr_t)src, dst, NULL, len, false,
                   true, false);
}

bool user_vm_copy_to_user(void *dst, const void *src, size_t len)
{
    struct km_pgtable *table = user_vm_current_table();

    if (table == NULL)
        return false;
    return vm_copy(table, (uint64_t)(uintptr_t)dst, NULL, src, len, true,
                   false, true);
}

bool user_vm_write_user(void *dst, const void *src, size_t len)
{
    struct km_pgtable *table = user_vm_current_table();

    if (table == NULL)
        return false;
    return vm_copy(table, (uint64_t)(uintptr_t)dst, NULL, src, len, true,
                   false, false);
}

bool user_vm_range_accessible(const void *ptr, size_t len)
{
    struct km_pgtable *table = user_vm_current_table();
    uint64_t va = (uint64_t)(uintptr_t)ptr;

    if (table == NULL)
        return false;
    if (len == 0U)
        return true;
    if (ptr == NULL || len > ~(uint64_t)0 - va)
        return false;
    while (len != 0U) {
        struct km_pgtable_walk_result walk;
        uint64_t chunk = KM_PAGE_SIZE - (va & (KM_PAGE_SIZE - 1U));

        if (chunk > len)
            chunk = len;
        if (!vm_lookup(table, va, true, false, &walk))
            return false;
        va += chunk;
        len -= (size_t)chunk;
    }
    return true;
}

int user_vm_copy_string_from_user(const char *src, char *dst, int maxlen)
{
    if (src == NULL || dst == NULL || maxlen <= 0)
        return -1;
    for (int i = 0; i < maxlen; i++) {
        if (!user_vm_copy_from_user(&dst[i], src + i, 1U))
            return -1;
        if (dst[i] == '\0')
            return i + 1;
    }
    dst[maxlen - 1] = '\0';
    return -1;
}

int user_vm_copy_string_to_user(const char *src, char *dst, int maxlen)
{
    if (src == NULL || dst == NULL || maxlen <= 0)
        return -1;
    for (int i = 0; i < maxlen; i++) {
        if (!user_vm_copy_to_user(dst + i, src + i, 1U))
            return -1;
        if (src[i] == '\0')
            return i + 1;
    }
    return -1;
}

#endif /* __x86_64__ */
