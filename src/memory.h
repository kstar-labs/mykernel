#ifndef MYKERNEL_MEMORY_H
#define MYKERNEL_MEMORY_H

#include "kb.h"

/* Initialize the km physical page manager and slab allocator. */
void memory_init(const struct kb_boot_info *boot);

/* General kernel allocation API. Page functions return physical addresses. */
uint64_t mykernel_alloc_pages(size_t pages);
bool mykernel_free_pages(uint64_t pa, size_t pages);
uint64_t mykernel_total_pages(void);
uint64_t mykernel_free_page_count(void);
void *mykernel_kmalloc(size_t size);
bool mykernel_kfree(void *ptr);

#endif /* MYKERNEL_MEMORY_H */
