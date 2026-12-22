#ifndef MYKERNEL_KLWEXT4_PORT_H
#define MYKERNEL_KLWEXT4_PORT_H

#include "ktypes.h"

/*
 * klwext4 kernel integration:
 *   - host allocator and block-device ops
 *   - one global mutex around all lwext4 API calls
 *   - virtio-blk ext4 image mounted at /mnt/ when a device is present, with a
 *     16 MiB RAM disk fallback
 *
 * The filesystem remains mounted after initialization. The VFS adapter uses the
 * same mount and lock for user-visible /mnt operations.
 */
bool mykernel_klwext4_init(void);
bool mykernel_klwext4_selftest(void);

void mykernel_klwext4_lock(void);
void mykernel_klwext4_unlock(void);

/* Flush the active device cache after ext4_cache_flush(). Lock must be held. */
int mykernel_klwext4_flush_device(void);

/* Flush ext4 plus the device cache before shutdown. Takes the global lock. */
int mykernel_klwext4_sync(void);

#endif /* MYKERNEL_KLWEXT4_PORT_H */
