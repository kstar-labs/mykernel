#ifndef MYKERNEL_KD_CLASS_H
#define MYKERNEL_KD_CLASS_H

#include "kd.h"

/*
 * Single-device class backends for mykernel.
 * The boot path registers the virtio drivers first, then lwIP and klwext4
 * attach to the class devices through these getters.
 */
struct kd_netdev *mykernel_kd_netdev_get(void);
struct kd_blkdev *mykernel_kd_blkdev_get(void);

bool mykernel_kd_netdev_register(void *ctx, struct kd_netdev *dev);
void mykernel_kd_netdev_unregister(void *ctx, struct kd_netdev *dev);
bool mykernel_kd_blkdev_register(void *ctx, struct kd_blkdev *dev);
void mykernel_kd_blkdev_unregister(void *ctx, struct kd_blkdev *dev);

#endif /* MYKERNEL_KD_CLASS_H */
