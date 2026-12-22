#ifndef MYKERNEL_KV_PLATFORM_H
#define MYKERNEL_KV_PLATFORM_H

#include "ktypes.h"

/*
 * Initialize the kvirtio bus with mykernel's PCI/virtio-mmio and IRQ platform
 * services, register the virtio driver packages and probe all devices.
 */
bool mykernel_virtio_init(void);

#endif /* MYKERNEL_KV_PLATFORM_H */
