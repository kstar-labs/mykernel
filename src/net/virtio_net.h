#ifndef MYKERNEL_VIRTIO_NET_H
#define MYKERNEL_VIRTIO_NET_H

#include "kd.h"
#include "ktypes.h"

/* Probe the platform virtio-net transport and add an lwIP Ethernet netif. */
bool mykernel_virtio_net_init(struct kd_event *irq_event);

/* Poll received frames (called with the klwip lock held). */
uint32_t mykernel_virtio_net_poll_rx(void);

/* Coalesce TX queue notifications across a batch of lwIP operations. */
void mykernel_virtio_net_batch_begin(void);
void mykernel_virtio_net_batch_end(void);

#endif /* MYKERNEL_VIRTIO_NET_H */
