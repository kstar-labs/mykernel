#ifndef MYKERNEL_KLWIP_TUNING_H
#define MYKERNEL_KLWIP_TUNING_H

/*
 * Allow the receive window to exceed 64 KiB. Without window scaling lwIP is
 * capped by the 16-bit window field, which limits the in-flight data volume
 * when the virtio-net worker or QEMU user networking adds latency.
 */
#define LWIP_WND_SCALE 1
#define TCP_RCV_SCALE 2
#define TCP_MSS 1460
#define TCP_WND (128 * TCP_MSS)

#endif /* MYKERNEL_KLWIP_TUNING_H */
