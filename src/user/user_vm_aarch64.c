#if defined(__aarch64__)

/* kproc address-space port backed by mykernel km AArch64 page tables. */
#include "user_vm.h"

#include "kalg_alloc.h"

#include "kb.h"
#include "km.h"
#include "memory.h"
#include "user_layout.h"

struct vm_page {
    uint64_t va;
    uint64_t pa;
};

struct vm_state {
    struct km_pgtable table;
    struct kalg_vec pages;
};

static void vm_destroy_state(struct vm_state *state);

static struct vm_state *vm_state(struct km_pgtable *table)
{
    return (struct vm_state *)table;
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
        uint64_t operand = va >> 12;

        __asm__ volatile("tlbi vae1is, %0" : : "r"(operand) : "memory");
        va += KM_PAGE_SIZE;
    }
    __asm__ volatile("dsb ish\n"
                     "isb\n"
                     :
                     :
                     : "memory");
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

static bool vm_state_pages_init(struct vm_state *state)
{
    return kalg_vec_init(&state->pages, sizeof(struct vm_page),
                         _Alignof(struct vm_page),
                         &mykernel_kalg_allocator) == KALG_OK;
}

static bool state_add_page(struct vm_state *state, uint64_t va, uint64_t pa)
{
    struct vm_page page;

    page.va = va;
    page.pa = pa;
    return kalg_vec_push(&state->pages, &page) == KALG_OK;
}

static bool state_remove_page(struct vm_state *state, uint64_t va)
{
    size_t count = kalg_vec_len(&state->pages);

    for (size_t i = 0U; i < count; i++) {
        const struct vm_page *page = kalg_vec_cat(&state->pages, i);

        if (page->va == va)
            return kalg_vec_remove_swap(&state->pages, i);
    }
    return false;
}

static enum kproc_status vm_map_existing(struct vm_state *state, uint64_t va,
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

    if (km_pgtable_map_page(&state->table, &g_vm_page_ops, va, pa, &attrs) !=
        KM_OK)
        return KPROC_ERR_FAULT;
    if (!state_add_page(state, va, pa)) {
        (void)km_pgtable_unmap_page(&state->table, &g_vm_page_ops, va);
        return KPROC_ERR_NOMEM;
    }
    return KPROC_OK;
}

static enum kproc_status vm_map_new_page(struct vm_state *state, uint64_t va,
                                         bool write, bool execute)
{
    struct km_pgtable_walk_result walk;
    struct km_pte_attrs attrs;
    uint64_t pa;
    uint8_t *page;

    if ((va & (KM_PAGE_SIZE - 1U)) != 0U)
        return KPROC_ERR_INVALID;
    if (km_pgtable_walk(&state->table, va, &walk) == KM_OK && walk.mapped) {
        if (!walk.attrs.user || walk.leaf_size != KM_PAGE_SIZE)
            return KPROC_ERR_INVALID;
        attrs = walk.attrs;
        if (!attrs.read || (write && !attrs.write) ||
            (execute && !attrs.execute)) {
            attrs.read = true;
            attrs.write = attrs.write || write;
            attrs.execute = attrs.execute || execute;
            if (km_pgtable_update_page(&state->table, &g_vm_page_ops, va,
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
    if (vm_map_existing(state, va, pa, true, write, execute) != KPROC_OK) {
        (void)mykernel_free_pages(pa, 1U);
        return KPROC_ERR_FAULT;
    }
    return KPROC_OK;
}

static void vm_sync_icache(uint64_t pa)
{
    uintptr_t base = (uintptr_t)km_host_phys_to_virt(pa);

    for (uintptr_t p = base; p < base + KM_PAGE_SIZE; p += 64U)
        __asm__ volatile("dc cvau, %0" : : "r"(p) : "memory");
    __asm__ volatile("dsb ish\n"
                     "ic iallu\n"
                     "dsb ish\n"
                     "isb\n"
                     :
                     :
                     : "memory");
}

static enum kproc_status vm_create_sigret(struct vm_state *state)
{
    static const uint32_t code[] = {
        0xd2801168U, /* mov x8, #139 (rt_sigreturn) */
        0xd4000001U, /* svc #0 */
    };
    struct km_pgtable_walk_result walk;
    enum kproc_status status;
    uint8_t *dst;

    status = vm_map_new_page(state, USER_SIGRET_PAGE, false, true);
    if (status != KPROC_OK)
        return status;
    if (km_pgtable_walk(&state->table, USER_SIGRET_PAGE, &walk) != KM_OK ||
        !walk.mapped)
        return KPROC_ERR_FAULT;
    dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(
        walk.leaf_pa + (USER_SIGRET_PAGE - walk.va_base));
    for (size_t i = 0U; i < sizeof(code); i++)
        dst[i] = ((const uint8_t *)code)[i];
    vm_sync_icache(walk.leaf_pa);
    return KPROC_OK;
}

static enum kproc_status vm_create(void **out_ctx)
{
    struct vm_state *state;
    enum kproc_status status;

    if (out_ctx == NULL)
        return KPROC_ERR_INVALID;
    state = (struct vm_state *)mykernel_kmalloc(sizeof(*state));
    if (state == NULL)
        return KPROC_ERR_NOMEM;
    *state = (struct vm_state){ 0 };
    if (!vm_state_pages_init(state)) {
        (void)mykernel_kfree(state);
        return KPROC_ERR_NOMEM;
    }
    if (km_pgtable_alloc_root(&state->table, &km_page_format_aarch64_4k,
                              &g_vm_page_ops) != KM_OK) {
        kalg_vec_destroy(&state->pages);
        (void)mykernel_kfree(state);
        return KPROC_ERR_NOMEM;
    }
    status = vm_create_sigret(state);
    if (status != KPROC_OK) {
        vm_destroy_state(state);
        return status;
    }
    *out_ctx = &state->table;
    return KPROC_OK;
}

static void vm_destroy_state(struct vm_state *state)
{
    if (state == NULL)
        return;
    for (size_t i = 0U; i < kalg_vec_len(&state->pages); i++) {
        const struct vm_page *page = kalg_vec_cat(&state->pages, i);

        (void)mykernel_free_pages(page->pa, 1U);
    }
    if (state->table.root_pa != 0U)
        (void)km_pgtable_destroy(&state->table, &g_vm_page_ops);
    kalg_vec_destroy(&state->pages);
    (void)mykernel_kfree(state);
}

static enum kproc_status vm_clone(void *ctx, void **out_ctx)
{
    struct vm_state *parent = vm_state((struct km_pgtable *)ctx);
    struct vm_state *child;
    enum kproc_status status;

    if (ctx == NULL || out_ctx == NULL)
        return KPROC_ERR_INVALID;
    child = (struct vm_state *)mykernel_kmalloc(sizeof(*child));
    if (child == NULL)
        return KPROC_ERR_NOMEM;
    *child = (struct vm_state){ 0 };
    if (!vm_state_pages_init(child)) {
        (void)mykernel_kfree(child);
        return KPROC_ERR_NOMEM;
    }
    if (km_pgtable_alloc_root(&child->table, &km_page_format_aarch64_4k,
                              &g_vm_page_ops) != KM_OK) {
        kalg_vec_destroy(&child->pages);
        (void)mykernel_kfree(child);
        return KPROC_ERR_NOMEM;
    }
    for (size_t i = 0U; i < kalg_vec_len(&parent->pages); i++) {
        const struct vm_page *parent_page = kalg_vec_cat(&parent->pages, i);
        uint64_t va = parent_page->va;
        uint64_t old_pa = parent_page->pa;
        uint64_t new_pa;
        const uint8_t *src;
        uint8_t *dst;
        struct km_pgtable_walk_result walk;

        if (km_pgtable_walk(&parent->table, va, &walk) != KM_OK ||
            !walk.mapped || !walk.attrs.user ||
            walk.leaf_size != KM_PAGE_SIZE) {
            vm_destroy_state(child);
            return KPROC_ERR_FAULT;
        }
        new_pa = mykernel_alloc_pages(1U);
        if (new_pa == 0U) {
            vm_destroy_state(child);
            return KPROC_ERR_NOMEM;
        }
        src = (const uint8_t *)(uintptr_t)km_host_phys_to_virt(old_pa);
        dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(new_pa);
        for (uint64_t n = 0U; n < KM_PAGE_SIZE; n++)
            dst[n] = src[n];
        status = vm_map_existing(child, va, new_pa, walk.attrs.read,
                                 walk.attrs.write, walk.attrs.execute);
        if (status != KPROC_OK) {
            (void)mykernel_free_pages(new_pa, 1U);
            vm_destroy_state(child);
            return status;
        }
    }
    *out_ctx = &child->table;
    return KPROC_OK;
}

static enum kproc_status vm_destroy(void *ctx)
{
    if (ctx != NULL)
        vm_destroy_state(vm_state((struct km_pgtable *)ctx));
    return KPROC_OK;
}

static enum kproc_status vm_map_page(void *ctx, uint64_t va, bool write,
                                     bool execute)
{
    return vm_map_new_page(vm_state((struct km_pgtable *)ctx), va, write,
                           execute);
}

static enum kproc_status vm_unmap_page(void *ctx, uint64_t va)
{
    struct vm_state *state = vm_state((struct km_pgtable *)ctx);
    struct km_pgtable_walk_result walk;
    uint64_t pa;

    if (ctx == NULL || (va & (KM_PAGE_SIZE - 1U)) != 0U)
        return KPROC_ERR_INVALID;
    if (!vm_lookup(&state->table, va, false, false, &walk))
        return KPROC_OK;
    pa = walk.leaf_pa + (va - walk.va_base);
    if (km_pgtable_unmap_page(&state->table, &g_vm_page_ops, va) != KM_OK)
        return KPROC_ERR_FAULT;
    (void)state_remove_page(state, va);
    (void)mykernel_free_pages(pa, 1U);
    return KPROC_OK;
}

static enum kproc_status vm_protect_page(void *ctx, uint64_t va, bool read,
                                         bool write, bool execute)
{
    struct vm_state *state = vm_state((struct km_pgtable *)ctx);
    struct km_pgtable_walk_result walk;
    struct km_pte_attrs attrs;

    if (!read)
        return KPROC_ERR_UNSUPPORTED;
    if (!vm_lookup(&state->table, va, false, false, &walk))
        return KPROC_ERR_FAULT;
    attrs = walk.attrs;
    attrs.read = read;
    attrs.write = write;
    attrs.execute = execute;
    if (km_pgtable_update_page(&state->table, &g_vm_page_ops, va, walk.leaf_pa,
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
    struct vm_state *state = vm_state((struct km_pgtable *)ctx);
    struct km_pgtable_walk_result walk;

    if (ctx == NULL)
        return false;
    return vm_lookup(&state->table, va, false, false, &walk);
}

static enum kproc_status vm_copy_page(void *ctx, uint64_t src_va,
                                      uint64_t dst_va)
{
    struct vm_state *state = vm_state((struct km_pgtable *)ctx);
    struct km_pgtable_walk_result src_walk;
    struct km_pgtable_walk_result dst_walk;
    const uint8_t *src;
    uint8_t *dst;

    if (ctx == NULL || (src_va & (KM_PAGE_SIZE - 1U)) != 0U ||
        (dst_va & (KM_PAGE_SIZE - 1U)) != 0U)
        return KPROC_ERR_INVALID;
    if (!vm_lookup(&state->table, src_va, true, false, &src_walk) ||
        !vm_lookup(&state->table, dst_va, true, true, &dst_walk))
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

#endif /* __aarch64__ */
