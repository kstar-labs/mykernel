/*
 * mykernel 内存初始化示例。
 *
 * 目前只做 km 的 bitmap PMM：从 kb 的 Multiboot 内存地图中取出可用区间，
 * 保留内核映像，然后初始化页分配器并分配/释放一页做基本检查。
 */
#include "memory.h"

#include "kb.h"
#include "km.h"

#define MEMORY_ARENA_SIZE      (256U * 1024U)
#define MEMORY_SLAB_ARENA_SIZE (128U * 1024U)
#define MEMORY_LOW_LIMIT       (1ULL << 20)   /* low 1 MiB: firmware / Multiboot data */
#if defined(__aarch64__)
#define MEMORY_IDENTITY_LIMIT  (1ULL << 31)   /* QEMU virt RAM starts at 0x40000000 */
#else
#define MEMORY_IDENTITY_LIMIT  (1ULL << 30)   /* kb initial 0..1 GiB identity map */
#endif

extern char _skernel[];
extern char _ebss[];

static uint8_t g_memory_arena[MEMORY_ARENA_SIZE] KM_ALIGNED(4096);
static uint8_t g_slab_arena[MEMORY_SLAB_ARENA_SIZE] KM_ALIGNED(16);
static struct km_pmm g_memory_pmm;
static struct km_slab g_memory_slab;
static struct km_page_provider g_page_provider;
static uint32_t g_memory_lock;

static uint64_t memory_lock_irq(void)
{
    uint64_t flags;

#if defined(__aarch64__)
    __asm__ volatile("mrs %0, daif\n"
                     "msr daifset, #2\n"
                     : "=r"(flags) : : "memory");
#else
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
#endif
    while (__atomic_exchange_n(&g_memory_lock, 1U, __ATOMIC_ACQUIRE) != 0U) {
#if defined(__aarch64__)
        __asm__ volatile("yield" ::: "memory");
#else
        __asm__ volatile("pause");
#endif
    }
    return flags;
}

static void memory_unlock_irq(uint64_t flags)
{
    __atomic_store_n(&g_memory_lock, 0U, __ATOMIC_RELEASE);
#if defined(__aarch64__)
    __asm__ volatile("msr daif, %0" : : "r"(flags) : "memory");
#else
    __asm__ volatile("pushq %0; popfq" : : "r"(flags) : "memory", "cc");
#endif
}

uint64_t mykernel_alloc_pages(size_t pages)
{
    uint64_t flags = memory_lock_irq();
    uint64_t pa = 0U;
    km_status_t status = km_pmm_alloc_pages(&g_memory_pmm, pages, &pa);

    memory_unlock_irq(flags);
    return status == KM_OK ? pa : 0U;
}

bool mykernel_free_pages(uint64_t pa, size_t pages)
{
    uint64_t flags = memory_lock_irq();
    km_status_t status = km_pmm_free_pages(&g_memory_pmm, pa, pages);

    memory_unlock_irq(flags);
    return status == KM_OK;
}

uint64_t mykernel_total_pages(void)
{
    uint64_t flags = memory_lock_irq();
    struct km_pmm_stats stats;
    km_status_t status = km_pmm_get_stats(&g_memory_pmm, &stats);

    memory_unlock_irq(flags);
    return status == KM_OK ? stats.managed_pages : 0U;
}

uint64_t mykernel_free_page_count(void)
{
    uint64_t flags = memory_lock_irq();
    struct km_pmm_stats stats;
    km_status_t status = km_pmm_get_stats(&g_memory_pmm, &stats);

    memory_unlock_irq(flags);
    return status == KM_OK ? stats.free_pages : 0U;
}

void *mykernel_kmalloc(size_t size)
{
    uint64_t flags;
    void *ptr = NULL;
    km_status_t status;

    if (g_memory_slab.state == NULL)
        return NULL;
    flags = memory_lock_irq();
    status = km_slab_alloc(&g_memory_slab, size, &ptr);
    memory_unlock_irq(flags);
    return status == KM_OK ? ptr : NULL;
}

bool mykernel_kfree(void *ptr)
{
    uint64_t flags;
    km_status_t status;

    if (g_memory_slab.state == NULL)
        return false;
    flags = memory_lock_irq();
    status = km_slab_free(&g_memory_slab, ptr);
    memory_unlock_irq(flags);
    return status == KM_OK;
}

static void memory_fail(const char *what, km_status_t status)
{
    kb_debug_puts("memory: ");
    kb_debug_puts(what);
    kb_debug_puts(" failed, status=");
    kb_debug_hex64((uint64_t)status);
    kb_debug_puts("\n");
    kb_system_poweroff();
}

static void memory_print_u64(uint64_t value)
{
    char digits[21];
    size_t count = 0U;

    if (value == 0U) {
        kb_debug_putc('0');
        return;
    }
    while (value != 0U) {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    }
    while (count != 0U)
        kb_debug_putc(digits[--count]);
}

static size_t memory_collect_usable(const struct kb_boot_info *boot,
                                    struct km_mem_range *out, size_t capacity)
{
    size_t count = 0U;

    for (uint32_t i = 0U; i < boot->memory_region_count; i++) {
        const struct kb_memory_region *region = &boot->memory_regions[i];
        uint64_t start = region->base;
        uint64_t end;

        if (region->type != KB_MEMORY_USABLE || region->size == 0U)
            continue;
        if (region->size > ~(uint64_t)0 - start)
            end = ~(uint64_t)0;
        else
            end = start + region->size;
        if (start < MEMORY_LOW_LIMIT)
            start = MEMORY_LOW_LIMIT;
        if (end > MEMORY_IDENTITY_LIMIT)
            end = MEMORY_IDENTITY_LIMIT;
        if (end <= start)
            continue;
        if (count >= capacity) {
            kb_debug_puts("memory: too many usable regions\n");
            kb_system_poweroff();
        }
        out[count].start = start;
        out[count].end = end;
        count++;
    }
    return count;
}

void memory_init(const struct kb_boot_info *boot)
{
    struct km_mem_range usable[KB_CONFIG_MAX_MEMORY_REGIONS];
    struct km_pmm_reserved reserved[1];
    struct km_pmm_config config;
    struct km_pmm_stats stats;
    struct km_pmm_stats after;
    uint64_t kernel_start;
    uint64_t kernel_end;
    uint64_t page = 0U;
    size_t usable_count;
    size_t required = 0U;
    km_status_t status;

    if (boot == NULL || boot->memory_regions == NULL ||
        boot->memory_region_count == 0U) {
        kb_debug_puts("memory: missing boot memory map\n");
        kb_system_poweroff();
    }
    kb_debug_puts("memory: km ");
    kb_debug_puts(km_version());
    kb_debug_puts("\n");

    usable_count = memory_collect_usable(boot, usable, KM_ARRAY_SIZE(usable));
    if (usable_count == 0U) {
        kb_debug_puts("memory: no usable range in the direct map\n");
        kb_system_poweroff();
    }

    kernel_start = km_host_virt_to_phys(_skernel);
    kernel_end = km_host_virt_to_phys(_ebss);
    reserved[0].start = kernel_start;
    reserved[0].end = kernel_end;
    reserved[0].tag = "kernel image";

    config.usable = usable;
    config.usable_count = usable_count;
    config.reserved = reserved;
    config.reserved_count = 1U;
    config.reserved_capacity = 1U;

    status = km_pmm_metadata_size(&config, &required);
    if (status != KM_OK)
        memory_fail("metadata size", status);
    if (required > sizeof(g_memory_arena)) {
        kb_debug_puts("memory: metadata arena too small, required=");
        memory_print_u64((uint64_t)required);
        kb_debug_puts("\n");
        kb_system_poweroff();
    }
    status = km_pmm_init(&g_memory_pmm, &config, g_memory_arena,
                         sizeof(g_memory_arena));
    if (status != KM_OK)
        memory_fail("pmm init", status);
    status = km_pmm_get_stats(&g_memory_pmm, &stats);
    if (status != KM_OK)
        memory_fail("pmm stats", status);

    kb_debug_puts("memory: usable ranges=");
    memory_print_u64((uint64_t)usable_count);
    kb_debug_puts(" managed pages=");
    memory_print_u64(stats.managed_pages);
    kb_debug_puts(" free pages=");
    memory_print_u64(stats.free_pages);
    kb_debug_puts(" reserved pages=");
    memory_print_u64(stats.reserved_pages);
    kb_debug_puts("\n");

    status = km_pmm_alloc_pages(&g_memory_pmm, 1U, &page);
    if (status != KM_OK)
        memory_fail("pmm alloc", status);
    kb_debug_puts("memory: allocated page=");
    kb_debug_hex64(page);
    kb_debug_puts("\n");
    status = km_pmm_free_pages(&g_memory_pmm, page, 1U);
    if (status != KM_OK)
        memory_fail("pmm free", status);
    status = km_pmm_get_stats(&g_memory_pmm, &after);
    if (status != KM_OK)
        memory_fail("pmm post-free stats", status);
    kb_debug_puts("memory: free pages after test=");
    memory_print_u64(after.free_pages);
    kb_debug_puts("\n");

    status = km_pmm_page_provider(&g_memory_pmm, &g_page_provider);
    if (status != KM_OK)
        memory_fail("page provider", status);
    {
        struct km_slab_config slab_config;

        slab_config.pages = g_page_provider;
        slab_config.slab_order = 1U;
        slab_config.max_order = 4U;
        slab_config.max_slabs = 64U;
        /* klwext4's 64-block bcache allocates one 4 KiB buffer per large
         * allocation record. Leave headroom for filesystem metadata and
         * temporary buffers in addition to the cache. */
        slab_config.max_large = 128U;
        status = km_slab_metadata_size(&slab_config, &required);
        if (status != KM_OK)
            memory_fail("slab metadata size", status);
        if (required > sizeof(g_slab_arena)) {
            kb_debug_puts("memory: slab arena too small, required=");
            memory_print_u64((uint64_t)required);
            kb_debug_puts("\n");
            kb_system_poweroff();
        }
        status = km_slab_init(&g_memory_slab, &slab_config, g_slab_arena,
                              sizeof(g_slab_arena));
        if (status != KM_OK)
            memory_fail("slab init", status);
    }
    {
        void *small = mykernel_kmalloc(64U);
        void *large = mykernel_kmalloc(4096U);

        if (small == NULL || large == NULL) {
            kb_debug_puts("memory: slab allocation test failed\n");
            kb_system_poweroff();
        }
        if (!mykernel_kfree(small) || !mykernel_kfree(large)) {
            kb_debug_puts("memory: slab free test failed\n");
            kb_system_poweroff();
        }
    }
    kb_debug_puts("memory: slab/kmalloc ready\n");
}
