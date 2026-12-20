#include "kalg_alloc.h"

#include "km.h"
#include "memory.h"

static void *mykernel_kalg_alloc(void *ctx, size_t size, size_t align)
{
    (void)ctx;
    if (size == 0U || align == 0U)
        return NULL;
    if (size <= KM_SLAB_MAX_SMALL) {
        if (align > KM_SLAB_MIN_ALIGN)
            return NULL;
    } else if (align > KM_PAGE_SIZE) {
        return NULL;
    }
    return mykernel_kmalloc(size);
}

static void mykernel_kalg_free(void *ctx, void *ptr, size_t size,
                               size_t align)
{
    (void)ctx;
    (void)size;
    (void)align;
    if (ptr != NULL)
        (void)mykernel_kfree(ptr);
}

const struct kalg_allocator mykernel_kalg_allocator = {
    .ctx = NULL,
    .alloc = mykernel_kalg_alloc,
    .free = mykernel_kalg_free,
};
