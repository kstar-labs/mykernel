/*
 * kd class backend storage.
 *
 * This is deliberately small: kd class registration is the boundary between a
 * driver package and the host network/block stacks. The lwIP and klwext4 ports
 * attach later through the getters.
 */
#include "kd_class.h"

static struct kd_netdev *g_kd_netdev;
static struct kd_blkdev *g_kd_blkdev;

bool mykernel_kd_netdev_register(void *ctx, struct kd_netdev *dev)
{
    (void)ctx;
    if (dev == NULL)
        return false;
    if (g_kd_netdev != NULL && g_kd_netdev != dev)
        return false;
    g_kd_netdev = dev;
    return true;
}

void mykernel_kd_netdev_unregister(void *ctx, struct kd_netdev *dev)
{
    (void)ctx;
    if (g_kd_netdev == dev)
        g_kd_netdev = NULL;
}

bool mykernel_kd_blkdev_register(void *ctx, struct kd_blkdev *dev)
{
    (void)ctx;
    if (dev == NULL)
        return false;
    if (g_kd_blkdev != NULL && g_kd_blkdev != dev)
        return false;
    g_kd_blkdev = dev;
    return true;
}

void mykernel_kd_blkdev_unregister(void *ctx, struct kd_blkdev *dev)
{
    (void)ctx;
    if (g_kd_blkdev == dev)
        g_kd_blkdev = NULL;
}


struct kd_netdev *mykernel_kd_netdev_get(void)
{
    return g_kd_netdev;
}

struct kd_blkdev *mykernel_kd_blkdev_get(void)
{
    return g_kd_blkdev;
}

