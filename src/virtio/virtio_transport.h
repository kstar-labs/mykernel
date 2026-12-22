#ifndef MYKERNEL_VIRTIO_TRANSPORT_H
#define MYKERNEL_VIRTIO_TRANSPORT_H

#include "ktypes.h"
#include "kd.h"
#include "kvirtio.h"

/*
 * Platform transport owned by mykernel and consumed by kvirtio.
 *
 * The kvirtio core knows only the transport callbacks and split virtqueues.
 * Device discovery, PCI/MMIO register access and IRQ routing live here so the
 * same code can later drive virtio-net and virtio-blk devices.
 */
struct mykernel_virtio_transport {
    struct kvirtio_transport_ops ops;
    struct kd_irq irq;
    uint32_t irq_vector;
#if defined(__x86_64__)
    uint16_t io_base;
    uint32_t irq_gsi;
#else
    uintptr_t mmio_base;
    uint32_t irq_spi;
#endif
};

/* Find one legacy virtio device of device_id and initialize transport ops. */
bool mykernel_virtio_transport_probe(struct mykernel_virtio_transport *transport,
                                     uint32_t device_id);

/*
 * Arm and register the platform IRQ path. `vector` is the x86 LAPIC vector;
 * AArch64 derives the INTID from the virtio-mmio slot and ignores it.
 */
bool mykernel_virtio_transport_register_irq(
    struct mykernel_virtio_transport *transport, uint32_t vector,
    void (*handler)(void *), void *arg);

/* Return the transport-owned kd IRQ object for this device. */
struct kd_irq *mykernel_virtio_transport_irq(
    struct mykernel_virtio_transport *transport);

#endif /* MYKERNEL_VIRTIO_TRANSPORT_H */
