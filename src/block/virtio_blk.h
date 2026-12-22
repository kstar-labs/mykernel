#ifndef MYKERNEL_VIRTIO_BLK_H
#define MYKERNEL_VIRTIO_BLK_H

#include "ktypes.h"

/*
 * Legacy virtio-blk device backed by the kvirtio split-virtqueue core.
 *
 * The driver submits one request at a time, uses the block device interrupt to
 * wake the waiting task, and exposes synchronous 512-byte sector I/O plus an
 * explicit flush command. Buffers are kernel virtual addresses; the request
 * builder splits them at page boundaries and describes each physical page.
 */
bool mykernel_virtio_blk_init(void);
bool mykernel_virtio_blk_ready(void);
uint64_t mykernel_virtio_blk_sector_count(void);
uint32_t mykernel_virtio_blk_sector_size(void);

int mykernel_virtio_blk_read(uint64_t sector, void *buf, uint32_t count);
int mykernel_virtio_blk_write(uint64_t sector, const void *buf,
                              uint32_t count);
int mykernel_virtio_blk_flush(void);

/* Raw read/write/flush check on one reserved sector range. */
bool mykernel_virtio_blk_selftest(uint64_t sector);

#endif /* MYKERNEL_VIRTIO_BLK_H */
