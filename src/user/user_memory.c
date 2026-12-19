/* Minimal user break and anonymous mmap host operations. */
#include "user_memory.h"

#include "km.h"
#include "ramfs.h"
#include "user_process.h"
#include "user_space.h"
#define PROT_READ       0x1
#define PROT_WRITE      0x2
#define PROT_EXEC       0x4
#define MREMAP_MAYMOVE   1
#define MREMAP_FIXED     2
#define MREMAP_DONTUNMAP 4

static uint64_t align_up_page(uint64_t value)
{
    if (value > ~(uint64_t)0 - (KM_PAGE_SIZE - 1U))
        return 0U;
    return (value + KM_PAGE_SIZE - 1U) & ~(KM_PAGE_SIZE - 1U);
}

void *user_memory_brk(void *addr)
{
    uint64_t old = user_process_brk_current();
    uint64_t new_addr = (uint64_t)(uintptr_t)addr;

    if (new_addr == 0U)
        return (void *)(uintptr_t)old;
    if (new_addr < USER_BRK_BASE || new_addr > USER_MAP_BASE)
        return (void *)(uintptr_t)old;
    if (new_addr > old) {
        uint64_t start = align_up_page(old);
        uint64_t end = align_up_page(new_addr);
        uint64_t va;

        if (end == 0U || end > USER_MAP_BASE)
            return (void *)(uintptr_t)old;
        for (va = start; va < end; va += KM_PAGE_SIZE) {
            if (user_space_alloc_map_page(va, true, true) == 0U) {
                for (uint64_t undo = start; undo < va; undo += KM_PAGE_SIZE)
                    (void)user_space_unmap_page(undo);
                return (void *)(uintptr_t)old;
            }
        }
        user_process_set_brk_current(new_addr);
        return (void *)(uintptr_t)new_addr;
    } else if (new_addr < old) {
        uint64_t start = align_up_page(new_addr);
        uint64_t end = align_up_page(old);
        uint64_t va;

        for (va = start; va < end; va += KM_PAGE_SIZE)
            (void)user_space_unmap_page(va);
        user_process_set_brk_current(new_addr);
        return (void *)(uintptr_t)new_addr;
    }
    return (void *)(uintptr_t)old;
}

void *user_memory_sbrk(int64_t increment)
{
    uint64_t old = user_process_brk_current();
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
    const uint8_t *file_data = NULL;
    uint64_t file_size = 0U;
    uint64_t size;
    uint64_t base;
    uint64_t old_next = user_process_map_next();
    uint64_t stack_bottom = USER_STACK_TOP -
                            (uint64_t)USER_STACK_PAGES * KM_PAGE_SIZE;
    bool write = (prot & PROT_WRITE) != 0;

    if (len == 0U)
        return (uint64_t)(int64_t)-EINVAL;
    if (len > ~(uint64_t)0 - (KM_PAGE_SIZE - 1U))
        return (uint64_t)(int64_t)-ENOMEM;
    size = align_up_page(len);
    if (size == 0U)
        return (uint64_t)(int64_t)-ENOMEM;
    if ((flags & MAP_ANONYMOUS) == 0U) {
        int rc;

        if ((offset & (KM_PAGE_SIZE - 1U)) != 0U)
            return (uint64_t)(int64_t)-EINVAL;
        rc = ramfs_fd_file_data(fd, &file_data, &file_size);
        if (rc < 0)
            return (uint64_t)(int64_t)rc;
    }
    if ((flags & MAP_FIXED) != 0U) {
        if ((addr & (KM_PAGE_SIZE - 1U)) != 0U)
            return (uint64_t)(int64_t)-EINVAL;
        base = addr;
        if (base < KM_PAGE_SIZE || base > stack_bottom ||
            size > stack_bottom - base)
            return (uint64_t)(int64_t)-EINVAL;
    } else {
        base = align_up_page(user_process_map_next());
        if (base == 0U || base < USER_MAP_BASE || base > stack_bottom ||
            size > stack_bottom - base)
            return (uint64_t)(int64_t)-ENOMEM;
    }

    if (prot == 0) {
        if ((flags & MAP_FIXED) != 0U) {
            for (uint64_t va = base; va < base + size; va += KM_PAGE_SIZE)
                (void)user_space_unmap_page(va);
        }
        if (base + size > old_next)
            user_process_set_map_next(base + size);
        return base;
    }
    if ((flags & MAP_FIXED) != 0U) {
        for (uint64_t va = base; va < base + size; va += KM_PAGE_SIZE) {
            if (user_space_paddr(va) != 0U)
                (void)user_space_unmap_page(va);
        }
    }
    for (uint64_t page = 0U; page < size; page += KM_PAGE_SIZE) {
        uint64_t va = base + page;
        uint64_t pa;
        uint8_t *dst;

        pa = user_space_alloc_map_page(va, write, true);
        if (pa == 0U) {
            for (uint64_t undo = base; undo < va; undo += KM_PAGE_SIZE)
                (void)user_space_unmap_page(undo);
            if ((flags & MAP_FIXED) == 0U)
                user_process_set_map_next(old_next);
            return (uint64_t)(int64_t)-ENOMEM;
        }
        if (file_data == NULL)
            continue;
        dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(pa);
        if (offset + page < file_size) {
            uint64_t copy = file_size - (offset + page);
            if (copy > KM_PAGE_SIZE)
                copy = KM_PAGE_SIZE;
            for (uint64_t i = 0U; i < copy; i++)
                dst[i] = file_data[offset + page + i];
        }
    }
    if (base + size > old_next)
        user_process_set_map_next(base + size);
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
    if (end >= user_process_map_next()) {
        uint64_t next = base;

        while (next > USER_MAP_BASE &&
               user_space_paddr(next - KM_PAGE_SIZE) == 0U)
            next -= KM_PAGE_SIZE;
        user_process_set_map_next(next);
    }
    return 0U;
}

uint64_t user_memory_mprotect(uint64_t addr, uint64_t len, int prot)
{
    uint64_t size;
    uint64_t end;
    uint64_t stack_bottom = USER_STACK_TOP -
                            (uint64_t)USER_STACK_PAGES * KM_PAGE_SIZE;

    if ((addr & (KM_PAGE_SIZE - 1U)) != 0U)
        return (uint64_t)(int64_t)-EINVAL;
    if (len == 0U)
        return 0U;
    if (len > ~(uint64_t)0 - addr)
        return (uint64_t)(int64_t)-EINVAL;
    size = align_up_page(len);
    if (size == 0U)
        return (uint64_t)(int64_t)-ENOMEM;
    end = addr + size;
    if (end < addr || addr < KM_PAGE_SIZE || end > stack_bottom)
        return (uint64_t)(int64_t)-ENOMEM;

    if ((prot & (PROT_READ | PROT_WRITE | PROT_EXEC)) == 0) {
        for (uint64_t va = addr; va < end; va += KM_PAGE_SIZE)
            (void)user_space_unmap_page(va);
        return 0U;
    }
    for (uint64_t va = addr; va < end; va += KM_PAGE_SIZE) {
        bool write = (prot & PROT_WRITE) != 0;
        bool read = (prot & (PROT_READ | PROT_WRITE | PROT_EXEC)) != 0;

        if (user_space_paddr(va) == 0U) {
            if (user_space_alloc_map_page(va, write, true) == 0U)
                return (uint64_t)(int64_t)-ENOMEM;
        }
        if (!user_space_reprotect_page(va, read, write, true))
            return (uint64_t)(int64_t)-ENOMEM;
    }
    return 0U;
}

uint64_t user_memory_mremap(uint64_t old_addr, uint64_t old_size,
                            uint64_t new_size, int flags,
                            uint64_t new_addr)
{
    uint64_t old_sz;
    uint64_t new_sz;
    uint64_t copy_sz;
    uint64_t target;
    uint64_t map_flags = MAP_PRIVATE | MAP_ANONYMOUS;

    if ((old_addr & (KM_PAGE_SIZE - 1U)) != 0U ||
        old_size == 0U || new_size == 0U)
        return (uint64_t)(int64_t)-EINVAL;
    if ((flags & ~(MREMAP_MAYMOVE | MREMAP_FIXED |
                   MREMAP_DONTUNMAP)) != 0)
        return (uint64_t)(int64_t)-EINVAL;
    if ((flags & MREMAP_FIXED) != 0 &&
        (flags & MREMAP_MAYMOVE) == 0)
        return (uint64_t)(int64_t)-EINVAL;
    if ((flags & MREMAP_DONTUNMAP) != 0 &&
        (flags & MREMAP_MAYMOVE) == 0)
        return (uint64_t)(int64_t)-EINVAL;
    old_sz = align_up_page(old_size);
    new_sz = align_up_page(new_size);
    if (old_sz == 0U || new_sz == 0U ||
        old_addr + old_sz < old_addr || old_addr + new_sz < old_addr)
        return (uint64_t)(int64_t)-EINVAL;
    if (new_sz == old_sz && (flags & MREMAP_FIXED) == 0)
        return old_addr;
    if (new_sz <= old_sz &&
        ((flags & MREMAP_FIXED) == 0 || new_addr == old_addr)) {
        if (new_sz < old_sz && (flags & MREMAP_DONTUNMAP) == 0) {
            uint64_t rc = user_memory_munmap(old_addr + new_sz,
                                             old_sz - new_sz);

            if ((int64_t)rc < 0)
                return rc;
        }
        return old_addr;
    }
    if (new_sz > old_sz &&
        ((flags & MREMAP_FIXED) == 0 || new_addr == old_addr)) {
        bool tail_free = true;

        for (uint64_t va = old_addr + old_sz; va < old_addr + new_sz;
             va += KM_PAGE_SIZE) {
            if (user_space_paddr(va) != 0U) {
                tail_free = false;
                break;
            }
        }
        if (tail_free) {
            uint64_t rc = user_memory_mmap(
                old_addr + old_sz, new_sz - old_sz,
                PROT_READ | PROT_WRITE,
                MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

            if ((int64_t)rc < 0)
                return rc;
            return old_addr;
        }
        if (new_addr == old_addr || (flags & MREMAP_MAYMOVE) == 0)
            return (uint64_t)(int64_t)-ENOMEM;
    }
    if ((flags & MREMAP_FIXED) != 0) {
        if (new_addr < KM_PAGE_SIZE ||
            new_addr + new_sz < new_addr ||
            new_addr + new_sz > USER_MAP_LIMIT)
            return (uint64_t)(int64_t)-EINVAL;
        if (new_addr < old_addr + old_sz && old_addr < new_addr + new_sz)
            return (uint64_t)(int64_t)-EINVAL;
        target = new_addr;
        map_flags |= MAP_FIXED;
    } else {
        target = 0U;
    }
    {
        uint64_t rc = user_memory_mmap(
            target, new_sz, PROT_READ | PROT_WRITE, (int)map_flags, -1, 0);

        if ((int64_t)rc < 0)
            return rc;
        if ((flags & MREMAP_FIXED) == 0)
            target = rc;
    }
    copy_sz = old_sz < new_sz ? old_sz : new_sz;
    for (uint64_t off = 0U; off < copy_sz; off += KM_PAGE_SIZE) {
        uint64_t opa = user_space_paddr(old_addr + off);
        uint64_t npa = user_space_paddr(target + off);

        if (opa == 0U || npa == 0U)
            continue;
        {
            uint8_t *dst = (uint8_t *)(uintptr_t)km_host_phys_to_virt(npa);
            const uint8_t *src =
                (const uint8_t *)(uintptr_t)km_host_phys_to_virt(opa);

            for (uint64_t i = 0U; i < KM_PAGE_SIZE; i++)
                dst[i] = src[i];
        }
    }
    if ((flags & MREMAP_DONTUNMAP) == 0) {
        uint64_t rc = user_memory_munmap(old_addr, old_sz);

        if ((int64_t)rc < 0)
            return rc;
    }
    return target;
}
