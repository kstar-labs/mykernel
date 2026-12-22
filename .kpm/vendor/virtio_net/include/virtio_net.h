/* SPDX-License-Identifier: MIT */
#ifndef VIRTIO_NET_H
#define VIRTIO_NET_H

#include "ktypes.h"

/* Register the virtio-net legacy bus driver. Safe to call once at boot. */
bool virtio_net_init(void);

#endif /* VIRTIO_NET_H */
