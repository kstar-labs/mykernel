/* Minimal user break and anonymous mmap host operations. */
#include "user_memory.h"

#include "km.h"
#include "user_space.h"

#define USER_BRK_BASE   0x0000000070000000ULL
#define USER_MAP_BASE   0x0000000060000000ULL
#define USER_MAP_LIMIT  0x000000007F000000ULL
#define MAP_FIXED       0x10U
#define MAP_ANONYMOUS   0x20U
#define ENOMEM          12
#define EINVAL          22
#define ENOSYS          38

static uint64_t g_brk_current = USER_BRK_BASE;
static uint64_t g_map_next = USER_MAP_BASE;

static uint64_t align_up_page(uint64_t value)
{
    if (value > ~(uint64_t)0 - (KM_PAGE_SIZE - 1U))
        return 0U;
    return (value + KM_PAGE_SIZE - 1U) & ~(KM_PAGE_SIZE - 1U);
}

void *user_memory_brk(void *addr)
{
    uint64_t old = g_brk_current;
    uint64_t new_addr = (uint64_t)(uintptr_t)addr;

    if (new_addr == 0U)
        return (void *)(uintptr_t)old;
    if (new_addr < USER_BRK_BASE || new_addr > USER_MAP_LIMIT)
        return (void *)(uintptr_t)old;
    if (new_addr > old) {
        uint64_t start = align_up_page(old);
        uint64_t end = align_up_page(new_addr);
        uint64_t va;

        if (end == 0U || end > USER_MAP_LIMIT)
            return (void *)(uintptr_t)old;
        for (va = start; va < end; va += KM_PAGE_SIZE) {
            if (user_space_alloc_map_page(va, true, true) == 0U) {
                for (uint64_t undo = start; undo < va; undo += KM_PAGE_SIZE)
                    (void)user_space_unmap_page(undo);
                return (void *)(uintptr_t)old;
            }
        }
        g_brk_current = new_addr;
        return (void *)(uintptr_t)new_addr;
    } else if (new_addr < old) {
        uint64_t start = align_up_page(new_addr);
        uint64_t end = align_up_page(old);
        uint64_t va;

        for (va = start; va < end; va += KM_PAGE_SIZE)
            (void)user_space_unmap_page(va);
        g_brk_current = new_addr;
        return (void *)(uintptr_t)new_addr;
    }
    return (void *)(uintptr_t)old;
}

void *user_memory_sbrk(int64_t increment)
{
    uint64_t old = g_brk_current;
    uint64_t want;

    if (increment > 0) {
        if ((uint64_t)increment > ~(uint64_t)0 - old)
            return (void *)(uintptr_t)(intptr_t)-ENOMEM;
        want = old + (uint64_t)increment;
    } else {
        uint64_t dec = (uint64_t)(-increment);

        if (dec > old - USER_BRK_BASE)
            return (void *)(uintptr_t)(intptr_t)-ENOMEM;
        want = old - dec;
    }
    if (user_memory_brk((void *)(uintptr_t)want) != (void *)(uintptr_t)want)
        return (void *)(uintptr_t)(intptr_t)-ENOMEM;
    return (void *)(uintptr_t)old;
}

uint64_t user_memory_mmap(uint64_t addr, uint64_t len, int prot, int flags,
                          int fd, uint64_t offset)
{
    uint64_t old_next = g_map_next;
    uint64_t pages;
    uint64_t size;
    uint64_t base;

    (void)prot;
    (void)fd;
    (void)offset;
    if ((flags & MAP_ANONYMOUS) == 0U)
        return (uint64_t)(int64_t)-ENOSYS;
    if (len == 0U)
        return (uint64_t)(int64_t)-EINVAL;
    if (len > ~(uint64_t)0 - (KM_PAGE_SIZE - 1U))
        return (uint64_t)(int64_t)-ENOMEM;
    size = (len + KM_PAGE_SIZE - 1U) & ~(KM_PAGE_SIZE - 1U);
    pages = size / KM_PAGE_SIZE;
    if (pages == 0U)
        return (uint64_t)(int64_t)-EINVAL;

    if ((flags & MAP_FIXED) != 0U) {
        base = addr & ~(KM_PAGE_SIZE - 1U);
        if (base == 0U || base > USER_MAP_LIMIT ||
            size > USER_MAP_LIMIT - base)
            return (uint64_t)(int64_t)-EINVAL;
    } else {
        base = align_up_page(g_map_next);
        if (base == 0U || base < USER_MAP_BASE || base > USER_MAP_LIMIT ||
            size > USER_MAP_LIMIT - base)
            return (uint64_t)(int64_t)-ENOMEM;
        g_map_next = base + size;
    }

    for (uint64_t va = base; va < base + size; va += KM_PAGE_SIZE) {
        if (user_space_alloc_map_page(va, true, true) == 0U) {
            for (uint64_t undo = base; undo < va; undo += KM_PAGE_SIZE)
                (void)user_space_unmap_page(undo);
            if ((flags & MAP_FIXED) == 0U)
                g_map_next = old_next;
            return (uint64_t)(int64_t)-ENOMEM;
        }
    }
    return base;
}

uint64_t user_memory_munmap(uint64_t addr, uint64_t len)
{
    uint64_t base;
    uint64_t end;

    if (len == 0U)
        return (uint64_t)(int64_t)-EINVAL;
    if (len > ~(uint64_t)0 - addr)
        return (uint64_t)(int64_t)-EINVAL;
    base = addr & ~(KM_PAGE_SIZE - 1U);
    end = align_up_page(addr + len);
    if (end == 0U)
        return (uint64_t)(int64_t)-EINVAL;
    for (uint64_t va = base; va < end; va += KM_PAGE_SIZE)
        (void)user_space_unmap_page(va);
    return 0U;
}

uint64_t user_memory_mprotect(uint64_t addr, uint64_t len, int prot)
{
    (void)addr;
    (void)len;
    (void)prot;
    return 0U;
}

uint64_t user_memory_mremap(uint64_t old_addr, uint64_t old_size,
                            uint64_t new_size, int flags, uint64_t new_addr)
{
    (void)old_addr;
    (void)old_size;
    (void)new_size;
    (void)flags;
    (void)new_addr;
    return (uint64_t)(int64_t)-ENOSYS;
}
