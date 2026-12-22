/* SPDX-License-Identifier: MIT */
#ifndef VIRTIO_BLK_H
#define VIRTIO_BLK_H

#include "ktypes.h"

/* Register the virtio-blk legacy bus driver. Safe to call once at boot. */
bool virtio_blk_init(void);

#endif /* VIRTIO_BLK_H */
