#ifndef MYKERNEL_KALG_ALLOC_H
#define MYKERNEL_KALG_ALLOC_H

#include "kalg.h"

/*
 * kalg allocator backed by mykernel kmalloc/kfree.
 *
 * mykernel_kmalloc takes the memory lock internally. Container operations must
 * therefore not be called while holding an allocator/container lock in a way
 * that violates lock ordering; prefer kalg_*_reserve() before taking a lock.
 *
 * km slab guarantees 16-byte alignment for small objects and page alignment
 * for large objects. This adapter rejects larger unsupported alignments.
 */
extern const struct kalg_allocator mykernel_kalg_allocator;

#endif /* MYKERNEL_KALG_ALLOC_H */
