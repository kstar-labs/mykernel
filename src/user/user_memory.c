/* Linux user memory host port: kproc handles brk/mmap, host handles files. */
#include "user_memory.h"

#include "km.h"
#include "kproc.h"
#include "ramfs.h"
#include "user_layout.h"
#include "user_vm.h"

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

static struct kproc_process *current_process(void)
{
    return kproc_process_current();
}

static uint64_t brk_current_of(const struct kproc_process *process)
{
    if (process == NULL)
        return USER_BRK_BASE;
    return process->brk_current != 0U ? process->brk_current
                                      : process->brk_base;
}

static int memory_status(enum kproc_status status)
{
    switch (status) {
    case KPROC_OK:
        return 0;
    case KPROC_ERR_NOMEM:
        return -ENOMEM;
    case KPROC_ERR_FAULT:
        return -EFAULT;
    case KPROC_ERR_UNSUPPORTED:
        return -ENOSYS;
    case KPROC_ERR_RANGE:
    case KPROC_ERR_INVALID:
    default:
        return -EINVAL;
    }
}

void *user_memory_brk(void *addr)
{
    struct kproc_process *process = current_process();
    uint64_t old = brk_current_of(process);
    uint64_t out = old;
    enum kproc_status status;

    if (process == NULL)
        return (void *)(uintptr_t)old;
    status = kproc_process_brk(process, (uint64_t)(uintptr_t)addr, &out);
    if (status != KPROC_OK)
        return (void *)(uintptr_t)old;
    return (void *)(uintptr_t)out;
}

void *user_memory_sbrk(int64_t increment)
{
    struct kproc_process *process = current_process();
    uint64_t old;
    uint64_t want;

    if (process == NULL)
        return (void *)(uintptr_t)(intptr_t)-ENOMEM;
    old = brk_current_of(process);
    if (increment > 0) {
        if ((uint64_t)increment > ~(uint64_t)0 - old)
            return (void *)(uintptr_t)(intptr_t)-ENOMEM;
        want = old + (uint64_t)increment;
    } else {
        uint64_t dec = (uint64_t)(-increment);

        if (dec > old - process->brk_base)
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
    struct kproc_process *process = current_process();
    const uint8_t *file_data = NULL;
    uint64_t file_size = 0U;
    uint64_t size;
    uint64_t base = 0U;
    bool file_mapping = (flags & KPROC_MAP_ANONYMOUS) == 0;
    enum kproc_status status;

    if (process == NULL)
        return (uint64_t)(int64_t)-ENOMEM;
    if (len == 0U)
        return (uint64_t)(int64_t)-EINVAL;
    size = align_up_page(len);
    if (size == 0U)
        return (uint64_t)(int64_t)-ENOMEM;
    if (file_mapping) {
        int rc;

        if ((offset & (KM_PAGE_SIZE - 1U)) != 0U)
            return (uint64_t)(int64_t)-EINVAL;
        rc = ramfs_fd_file_data(fd, &file_data, &file_size);
        if (rc < 0)
            return (uint64_t)(int64_t)rc;
    }
    status = kproc_process_mmap(process, addr, len, (uint32_t)prot,
                                (uint32_t)flags | KPROC_MAP_ANONYMOUS, &base);
    if (status != KPROC_OK)
        return (uint64_t)(int64_t)memory_status(status);
    if (file_mapping && prot != 0) {
        for (uint64_t page = 0U; page < size; page += KM_PAGE_SIZE) {
            uint64_t copy;
            enum kproc_status copy_status;

            if (offset + page >= file_size)
                break;
            copy = file_size - (offset + page);
            if (copy > KM_PAGE_SIZE)
                copy = KM_PAGE_SIZE;
            copy_status = kproc_space_write_user(&process->space, base + page,
                                                 file_data + offset + page,
                                                 (size_t)copy);
            if (copy_status != KPROC_OK) {
                (void)kproc_process_munmap(process, base, size);
                return (uint64_t)(int64_t)-EFAULT;
            }
        }
    }
    return base;
}

uint64_t user_memory_munmap(uint64_t addr, uint64_t len)
{
    struct kproc_process *process = current_process();

    if (process == NULL)
        return (uint64_t)(int64_t)-ENOMEM;
    return (uint64_t)(int64_t)memory_status(
        kproc_process_munmap(process, addr, len));
}

uint64_t user_memory_mprotect(uint64_t addr, uint64_t len, int prot)
{
    struct kproc_process *process = current_process();

    if (process == NULL)
        return (uint64_t)(int64_t)-ENOMEM;
    return (uint64_t)(int64_t)memory_status(
        kproc_process_mprotect(process, addr, len, (uint32_t)prot));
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
            if (user_vm_current_paddr(va) != 0U) {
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
        uint64_t opa = user_vm_current_paddr(old_addr + off);
        uint64_t npa = user_vm_current_paddr(target + off);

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
