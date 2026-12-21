#ifndef MYKERNEL_KLWEXT4_PORT_H
#define MYKERNEL_KLWEXT4_PORT_H

#include "ktypes.h"

/*
 * Stage 1 klwext4 integration:
 *   - host allocator and RAM block-device ops
 *   - one global mutex around all lwext4 API calls
 *   - a 16 MiB RAM disk formatted and mounted at /mnt/
 *
 * The filesystem remains mounted after initialization. A later VFS adapter can
 * reuse the same mount and lock.
 */
bool mykernel_klwext4_init(void);
bool mykernel_klwext4_selftest(void);

void mykernel_klwext4_lock(void);
void mykernel_klwext4_unlock(void);

#endif /* MYKERNEL_KLWEXT4_PORT_H */
