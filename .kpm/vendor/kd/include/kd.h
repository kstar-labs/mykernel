/* SPDX-License-Identifier: MIT */
#ifndef KD_H
#define KD_H

#include "ktypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KD_VERSION_MAJOR 0
#define KD_VERSION_MINOR 2
#define KD_VERSION_PATCH 0
#define KD_VERSION_STRING "0.2.0"

#define KD_NS_PER_US  1000ULL
#define KD_NS_PER_MS  1000000ULL
#define KD_NS_PER_SEC 1000000000ULL
#define KD_WAIT_FOREVER UINT64_MAX

/* Portable driver-facing status codes. Return negative values from drivers. */
#define KD_OK        0
#define KD_EPERM     1
#define KD_ENOENT    2
#define KD_EIO       5
#define KD_ENOMEM    12
#define KD_EBUSY     16
#define KD_ENODEV    19
#define KD_EINVAL    22
#define KD_ENOTSUP   95

enum kd_dma_dir {
    KD_DMA_TO_DEVICE = 0,
    KD_DMA_FROM_DEVICE = 1,
    KD_DMA_BIDIRECTIONAL = 2,
};

struct kd_host;
struct kd_worker_attr;
struct kd_event;
struct kd_netdev;
struct kd_blkdev;
struct kd_bus;
struct kd_device;
struct kd_driver;

/*
 * Host-provided runtime contract.
 *
 * The driver sees only the kd_* API. The host owns the actual scheduler,
 * memory allocator, DMA translation, IRQ controller and synchronization
 * implementation. This is the portability boundary.
 *
 * Event semantics: a kd_event is a binary event. signal sets the event and
 * wakes waiters; a successful wait consumes the event. A wait that times out
 * leaves the event in its current state.
 *
 * The host callbacks may be NULL when the corresponding operation is not
 * supported. The wrapper then fails without calling through NULL.
 */
struct kd_host_ops {
    void *(*alloc)(void *ctx, size_t size);
    void (*free)(void *ctx, void *ptr);
    uint64_t (*now_ns)(void *ctx);
    void (*log)(void *ctx, const char *text);

    bool (*dma_map)(void *ctx, void *va, size_t len, enum kd_dma_dir dir,
                    uint64_t *dma);
    void (*dma_unmap)(void *ctx, uint64_t dma, size_t len,
                      enum kd_dma_dir dir);
    bool (*dma_alloc)(void *ctx, size_t size, size_t align,
                      void **cpu, uint64_t *dma);
    void (*dma_free)(void *ctx, void *cpu, uint64_t dma, size_t size);

    void *(*event_create)(void *ctx);
    void (*event_destroy)(void *ctx, void *handle);
    bool (*event_wait)(void *ctx, void *handle, uint64_t timeout_ns);
    void (*event_signal)(void *ctx, void *handle);

    void *(*mutex_create)(void *ctx);
    void (*mutex_destroy)(void *ctx, void *handle);
    void (*mutex_lock)(void *ctx, void *handle);
    void (*mutex_unlock)(void *ctx, void *handle);

    void *(*worker_create)(void *ctx, const struct kd_worker_attr *attr,
                           void (*entry)(void *), void *arg);
    void (*worker_destroy)(void *ctx, void *handle);

    bool (*netdev_register)(void *ctx, struct kd_netdev *dev);
    void (*netdev_unregister)(void *ctx, struct kd_netdev *dev);
    bool (*blkdev_register)(void *ctx, struct kd_blkdev *dev);
    void (*blkdev_unregister)(void *ctx, struct kd_blkdev *dev);
};

struct kd_host {
    const struct kd_host_ops *ops;
    void *ctx;
};

struct kd_worker_attr {
    const char *name;
    uint32_t cpu;
    bool pinned;
    int32_t priority;
};

struct kd_event {
    struct kd_host *host;
    void *handle;
};

struct kd_mutex {
    struct kd_host *host;
    void *handle;
};

struct kd_worker {
    struct kd_host *host;
    void *handle;
};

/*
 * Network-device class contract.
 *
 * Drivers implement tx/poll_rx. The host network stack owns the netif,
 * worker, locking and protocol stack, and consumes these operations. tx takes
 * a scatter/gather list so an lwIP pbuf chain can be copied straight into a
 * driver DMA buffer without an intermediate frame copy. poll_rx returns a
 * frame length, 0 when no frame is ready, or a negative error code.
 */
struct kd_net_segment {
    const void *data;
    size_t len;
};

struct kd_netdev_ops {
    int (*tx)(void *ctx, const struct kd_net_segment *segments,
              size_t segment_count, size_t total_len);
    int (*poll_rx)(void *ctx, uint8_t *frame, size_t maxlen);
    void (*poll_done)(void *ctx);
    void (*tx_batch_begin)(void *ctx);
    void (*tx_batch_end)(void *ctx);
};

struct kd_netdev {
    const struct kd_netdev_ops *ops;
    void *ctx;
    struct kd_host *host;
    struct kd_event *irq_event;
    uint8_t mac[6];
    uint16_t mtu;
    char name[2];
    void *class_data;
    bool registered;
};

/*
 * Block-device class contract. The host block layer or filesystem adapter
 * consumes these synchronous operations.
 */
struct kd_blkdev_ops {
    int (*read)(void *ctx, uint64_t sector, void *buf, uint32_t count);
    int (*write)(void *ctx, uint64_t sector, const void *buf,
                 uint32_t count);
    int (*flush)(void *ctx);
    uint64_t (*sector_count)(void *ctx);
    uint32_t (*sector_size)(void *ctx);
};

struct kd_blkdev {
    const struct kd_blkdev_ops *ops;
    void *ctx;
    struct kd_host *host;
    char name[16];
    void *class_data;
    bool registered;
};

/*
 * IRQ source. A bus/transport provides this object; the driver never needs to
 * know whether the underlying interrupt is an IOAPIC vector, a GIC INTID, a
 * platform IRQ or something else.
 */
struct kd_irq_ops {
    bool (*request)(void *ctx, void (*handler)(void *), void *arg);
    void (*ack)(void *ctx);
    void (*free)(void *ctx);
};

struct kd_irq {
    const struct kd_irq_ops *ops;
    void *ctx;
};

/*
 * Minimal device/driver/bus model.
 *
 * A bus instance is just a serialized list of devices and drivers. Drivers
 * supply match/probe/remove callbacks; the bus core does not know PCI, virtio,
 * device trees or class-specific semantics. Probes run in process context with
 * the bus lock held.
 */
struct kd_device {
    const char *name;
    struct kd_host *host;
    struct kd_bus *bus;
    struct kd_driver *driver;
    struct kd_irq *irq;
    void *bus_data;
    void *driver_data;
    uint32_t id;
    bool bound;
    bool failed;
    struct kd_device *next;
};

struct kd_driver {
    const char *name;
    bool (*match)(const struct kd_device *dev,
                  const struct kd_driver *drv);
    int (*probe)(struct kd_device *dev, const struct kd_driver *drv);
    void (*remove)(struct kd_device *dev, const struct kd_driver *drv);
    struct kd_bus *bus;
    struct kd_driver *next;
};

struct kd_bus {
    const char *name;
    struct kd_host *host;
    struct kd_mutex *lock;
    struct kd_device *devices;
    struct kd_driver *drivers;
    bool initialized;
};

static inline bool kd_host_valid(const struct kd_host *host)
{
    return host != NULL && host->ops != NULL;
}

static inline void *kd_alloc(struct kd_host *host, size_t size)
{
    if (!kd_host_valid(host) || host->ops->alloc == NULL)
        return NULL;
    return host->ops->alloc(host->ctx, size);
}

static inline void kd_free(struct kd_host *host, void *ptr)
{
    if (!kd_host_valid(host) || host->ops->free == NULL || ptr == NULL)
        return;
    host->ops->free(host->ctx, ptr);
}

static inline uint64_t kd_now_ns(struct kd_host *host)
{
    if (!kd_host_valid(host) || host->ops->now_ns == NULL)
        return 0U;
    return host->ops->now_ns(host->ctx);
}

static inline void kd_log(struct kd_host *host, const char *text)
{
    if (text == NULL || !kd_host_valid(host) || host->ops->log == NULL)
        return;
    host->ops->log(host->ctx, text);
}

static inline void kd_log_hex64(struct kd_host *host, uint64_t value)
{
    static const char digits[] = "0123456789abcdef";
    char text[19];

    text[0] = '0';
    text[1] = 'x';
    for (uint32_t i = 0U; i < 16U; i++) {
        uint32_t shift = (15U - i) * 4U;

        text[2U + i] = digits[(value >> shift) & 0x0FU];
    }
    text[18] = '\0';
    kd_log(host, text);
}

static inline bool kd_dma_map(struct kd_host *host, void *va, size_t len,
                              enum kd_dma_dir dir, uint64_t *dma)
{
    if (!kd_host_valid(host) || host->ops->dma_map == NULL || dma == NULL)
        return false;
    return host->ops->dma_map(host->ctx, va, len, dir, dma);
}

static inline void kd_dma_unmap(struct kd_host *host, uint64_t dma, size_t len,
                                enum kd_dma_dir dir)
{
    if (!kd_host_valid(host) || host->ops->dma_unmap == NULL)
        return;
    host->ops->dma_unmap(host->ctx, dma, len, dir);
}

static inline bool kd_dma_alloc(struct kd_host *host, size_t size,
                                size_t align, void **cpu, uint64_t *dma)
{
    if (!kd_host_valid(host) || host->ops->dma_alloc == NULL ||
        cpu == NULL || dma == NULL)
        return false;
    return host->ops->dma_alloc(host->ctx, size, align, cpu, dma);
}

static inline void kd_dma_free(struct kd_host *host, void *cpu, uint64_t dma,
                               size_t size)
{
    if (!kd_host_valid(host) || host->ops->dma_free == NULL)
        return;
    host->ops->dma_free(host->ctx, cpu, dma, size);
}

static inline struct kd_event *kd_event_create(struct kd_host *host)
{
    struct kd_event *event;
    void *handle;

    if (!kd_host_valid(host) || host->ops->alloc == NULL ||
        host->ops->event_create == NULL)
        return NULL;
    event = host->ops->alloc(host->ctx, sizeof(*event));
    if (event == NULL)
        return NULL;
    handle = host->ops->event_create(host->ctx);
    if (handle == NULL) {
        host->ops->free(host->ctx, event);
        return NULL;
    }
    event->host = host;
    event->handle = handle;
    return event;
}

static inline void kd_event_destroy(struct kd_event *event)
{
    struct kd_host *host;

    if (event == NULL)
        return;
    host = event->host;
    if (kd_host_valid(host) && host->ops->event_destroy != NULL &&
        event->handle != NULL)
        host->ops->event_destroy(host->ctx, event->handle);
    if (kd_host_valid(host) && host->ops->free != NULL)
        host->ops->free(host->ctx, event);
}

static inline bool kd_event_wait(struct kd_event *event)
{
    if (event == NULL || !kd_host_valid(event->host) ||
        event->host->ops->event_wait == NULL)
        return false;
    return event->host->ops->event_wait(event->host->ctx, event->handle,
                                        KD_WAIT_FOREVER);
}

static inline bool kd_event_wait_timeout(struct kd_event *event,
                                         uint64_t timeout_ns)
{
    if (event == NULL || !kd_host_valid(event->host) ||
        event->host->ops->event_wait == NULL)
        return false;
    return event->host->ops->event_wait(event->host->ctx, event->handle,
                                        timeout_ns);
}

static inline void kd_event_signal(struct kd_event *event)
{
    if (event == NULL || !kd_host_valid(event->host) ||
        event->host->ops->event_signal == NULL)
        return;
    event->host->ops->event_signal(event->host->ctx, event->handle);
}

static inline struct kd_mutex *kd_mutex_create(struct kd_host *host)
{
    struct kd_mutex *mutex;
    void *handle;

    if (!kd_host_valid(host) || host->ops->alloc == NULL ||
        host->ops->mutex_create == NULL)
        return NULL;
    mutex = host->ops->alloc(host->ctx, sizeof(*mutex));
    if (mutex == NULL)
        return NULL;
    handle = host->ops->mutex_create(host->ctx);
    if (handle == NULL) {
        host->ops->free(host->ctx, mutex);
        return NULL;
    }
    mutex->host = host;
    mutex->handle = handle;
    return mutex;
}

static inline void kd_mutex_destroy(struct kd_mutex *mutex)
{
    struct kd_host *host;

    if (mutex == NULL)
        return;
    host = mutex->host;
    if (kd_host_valid(host) && host->ops->mutex_destroy != NULL &&
        mutex->handle != NULL)
        host->ops->mutex_destroy(host->ctx, mutex->handle);
    if (kd_host_valid(host) && host->ops->free != NULL)
        host->ops->free(host->ctx, mutex);
}

static inline void kd_mutex_lock(struct kd_mutex *mutex)
{
    if (mutex == NULL || !kd_host_valid(mutex->host) ||
        mutex->host->ops->mutex_lock == NULL)
        return;
    mutex->host->ops->mutex_lock(mutex->host->ctx, mutex->handle);
}

static inline void kd_mutex_unlock(struct kd_mutex *mutex)
{
    if (mutex == NULL || !kd_host_valid(mutex->host) ||
        mutex->host->ops->mutex_unlock == NULL)
        return;
    mutex->host->ops->mutex_unlock(mutex->host->ctx, mutex->handle);
}

static inline struct kd_worker *kd_worker_create(
    struct kd_host *host, const struct kd_worker_attr *attr,
    void (*entry)(void *), void *arg)
{
    struct kd_worker *worker;
    void *handle;

    if (!kd_host_valid(host) || host->ops->alloc == NULL ||
        host->ops->worker_create == NULL || entry == NULL)
        return NULL;
    worker = host->ops->alloc(host->ctx, sizeof(*worker));
    if (worker == NULL)
        return NULL;
    handle = host->ops->worker_create(host->ctx, attr, entry, arg);
    if (handle == NULL) {
        host->ops->free(host->ctx, worker);
        return NULL;
    }
    worker->host = host;
    worker->handle = handle;
    return worker;
}

static inline void kd_worker_destroy(struct kd_worker *worker)
{
    struct kd_host *host;

    if (worker == NULL)
        return;
    host = worker->host;
    if (kd_host_valid(host) && host->ops->worker_destroy != NULL &&
        worker->handle != NULL)
        host->ops->worker_destroy(host->ctx, worker->handle);
    if (kd_host_valid(host) && host->ops->free != NULL)
        host->ops->free(host->ctx, worker);
}

static inline bool kd_irq_request(struct kd_irq *irq,
                                  void (*handler)(void *), void *arg)
{
    if (irq == NULL || irq->ops == NULL || irq->ops->request == NULL ||
        handler == NULL)
        return false;
    return irq->ops->request(irq->ctx, handler, arg);
}

static inline void kd_irq_ack(struct kd_irq *irq)
{
    if (irq == NULL || irq->ops == NULL || irq->ops->ack == NULL)
        return;
    irq->ops->ack(irq->ctx);
}

static inline void kd_irq_free(struct kd_irq *irq)
{
    if (irq == NULL || irq->ops == NULL || irq->ops->free == NULL)
        return;
    irq->ops->free(irq->ctx);
}

static inline bool kd_device_irq_valid(const struct kd_device *dev)
{
    return dev != NULL && dev->irq != NULL;
}

static inline void kd_device_init(struct kd_device *dev, const char *name,
                                  uint32_t id, struct kd_irq *irq,
                                  void *bus_data)
{
    if (dev == NULL)
        return;
    dev->name = name;
    dev->host = NULL;
    dev->bus = NULL;
    dev->driver = NULL;
    dev->irq = irq;
    dev->bus_data = bus_data;
    dev->driver_data = NULL;
    dev->id = id;
    dev->bound = false;
    dev->failed = false;
    dev->next = NULL;
}

static inline bool kd_bus_init(struct kd_bus *bus, struct kd_host *host,
                               const char *name)
{
    if (bus == NULL || !kd_host_valid(host))
        return false;
    if (bus->initialized)
        return true;
    bus->name = name != NULL ? name : "bus";
    bus->host = host;
    bus->devices = NULL;
    bus->drivers = NULL;
    bus->lock = kd_mutex_create(host);
    if (bus->lock == NULL)
        return false;
    bus->initialized = true;
    return true;
}

static inline bool kd_bus_register_device(struct kd_bus *bus,
                                          struct kd_device *dev)
{
    struct kd_driver *drv;

    if (bus == NULL || dev == NULL || !bus->initialized ||
        bus->lock == NULL)
        return false;
    kd_mutex_lock(bus->lock);
    if (dev->bus != NULL) {
        kd_mutex_unlock(bus->lock);
        return false;
    }
    dev->bus = bus;
    dev->host = bus->host;
    dev->driver = NULL;
    dev->bound = false;
    dev->failed = false;
    dev->next = bus->devices;
    bus->devices = dev;

    for (drv = bus->drivers; drv != NULL; drv = drv->next) {
        int rc;

        if (drv->match == NULL || !drv->match(dev, drv))
            continue;
        dev->driver = drv;
        rc = drv->probe != NULL ? drv->probe(dev, drv) : 0;
        if (rc == 0) {
            dev->bound = true;
        } else {
            dev->driver = NULL;
            dev->failed = true;
        }
        break;
    }
    kd_mutex_unlock(bus->lock);
    return true;
}

static inline bool kd_bus_register_driver(struct kd_bus *bus,
                                          struct kd_driver *drv)
{
    struct kd_device *dev;

    if (bus == NULL || drv == NULL || !bus->initialized ||
        bus->lock == NULL)
        return false;
    kd_mutex_lock(bus->lock);
    if (drv->bus != NULL) {
        kd_mutex_unlock(bus->lock);
        return false;
    }
    drv->bus = bus;
    drv->next = bus->drivers;
    bus->drivers = drv;

    for (dev = bus->devices; dev != NULL; dev = dev->next) {
        int rc;

        if (dev->bound || dev->failed)
            continue;
        if (drv->match == NULL || !drv->match(dev, drv))
            continue;
        dev->driver = drv;
        rc = drv->probe != NULL ? drv->probe(dev, drv) : 0;
        if (rc == 0) {
            dev->bound = true;
        } else {
            dev->driver = NULL;
            dev->failed = true;
        }
    }
    kd_mutex_unlock(bus->lock);
    return true;
}

static inline bool kd_bus_unregister_device(struct kd_bus *bus,
                                            struct kd_device *dev)
{
    struct kd_device **link;
    struct kd_device *cur;

    if (bus == NULL || dev == NULL || !bus->initialized ||
        bus->lock == NULL)
        return false;
    kd_mutex_lock(bus->lock);
    link = &bus->devices;
    for (cur = bus->devices; cur != NULL; cur = cur->next) {
        if (cur == dev)
            break;
        link = &cur->next;
    }
    if (cur == NULL) {
        kd_mutex_unlock(bus->lock);
        return false;
    }
    if (dev->bound && dev->driver != NULL && dev->driver->remove != NULL)
        dev->driver->remove(dev, dev->driver);
    *link = dev->next;
    dev->bus = NULL;
    dev->driver = NULL;
    dev->bound = false;
    dev->failed = false;
    dev->next = NULL;
    kd_mutex_unlock(bus->lock);
    return true;
}

static inline bool kd_bus_unregister_driver(struct kd_bus *bus,
                                            struct kd_driver *drv)
{
    struct kd_driver **link;
    struct kd_driver *cur;
    struct kd_device *dev;

    if (bus == NULL || drv == NULL || !bus->initialized ||
        bus->lock == NULL)
        return false;
    kd_mutex_lock(bus->lock);
    link = &bus->drivers;
    for (cur = bus->drivers; cur != NULL; cur = cur->next) {
        if (cur == drv)
            break;
        link = &cur->next;
    }
    if (cur == NULL) {
        kd_mutex_unlock(bus->lock);
        return false;
    }
    for (dev = bus->devices; dev != NULL; dev = dev->next) {
        if (dev->driver != drv)
            continue;
        if (dev->bound && drv->remove != NULL)
            drv->remove(dev, drv);
        dev->driver = NULL;
        dev->bound = false;
        dev->failed = false;
    }
    *link = drv->next;
    drv->bus = NULL;
    drv->next = NULL;
    kd_mutex_unlock(bus->lock);
    return true;
}

static inline int kd_netdev_register(struct kd_host *host,
                                     struct kd_netdev *dev)
{
    if (dev == NULL)
        return -KD_EINVAL;
    if (!kd_host_valid(host) || host->ops->netdev_register == NULL)
        return -KD_ENOTSUP;
    if (!host->ops->netdev_register(host->ctx, dev))
        return -KD_EIO;
    dev->host = host;
    dev->registered = true;
    return KD_OK;
}

static inline void kd_netdev_unregister(struct kd_netdev *dev)
{
    struct kd_host *host;

    if (dev == NULL || !dev->registered)
        return;
    host = dev->host;
    if (kd_host_valid(host) && host->ops->netdev_unregister != NULL)
        host->ops->netdev_unregister(host->ctx, dev);
    dev->registered = false;
}

static inline int kd_netdev_tx(struct kd_netdev *dev,
                               const struct kd_net_segment *segments,
                               size_t segment_count, size_t total_len)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->tx == NULL ||
        (segment_count != 0U && segments == NULL))
        return -KD_EINVAL;
    return dev->ops->tx(dev->ctx, segments, segment_count, total_len);
}

static inline int kd_netdev_poll_rx(struct kd_netdev *dev, uint8_t *frame,
                                    size_t maxlen)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->poll_rx == NULL ||
        frame == NULL || maxlen == 0U)
        return 0;
    return dev->ops->poll_rx(dev->ctx, frame, maxlen);
}

static inline void kd_netdev_poll_done(struct kd_netdev *dev)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->poll_done == NULL)
        return;
    dev->ops->poll_done(dev->ctx);
}

static inline void kd_netdev_tx_batch_begin(struct kd_netdev *dev)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->tx_batch_begin == NULL)
        return;
    dev->ops->tx_batch_begin(dev->ctx);
}

static inline void kd_netdev_tx_batch_end(struct kd_netdev *dev)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->tx_batch_end == NULL)
        return;
    dev->ops->tx_batch_end(dev->ctx);
}

static inline int kd_blkdev_register(struct kd_host *host,
                                     struct kd_blkdev *dev)
{
    if (dev == NULL)
        return -KD_EINVAL;
    if (!kd_host_valid(host) || host->ops->blkdev_register == NULL)
        return -KD_ENOTSUP;
    if (!host->ops->blkdev_register(host->ctx, dev))
        return -KD_EIO;
    dev->host = host;
    dev->registered = true;
    return KD_OK;
}

static inline void kd_blkdev_unregister(struct kd_blkdev *dev)
{
    struct kd_host *host;

    if (dev == NULL || !dev->registered)
        return;
    host = dev->host;
    if (kd_host_valid(host) && host->ops->blkdev_unregister != NULL)
        host->ops->blkdev_unregister(host->ctx, dev);
    dev->registered = false;
}

static inline int kd_blkdev_read(struct kd_blkdev *dev, uint64_t sector,
                                 void *buf, uint32_t count)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->read == NULL ||
        (count != 0U && buf == NULL))
        return -KD_EINVAL;
    return dev->ops->read(dev->ctx, sector, buf, count);
}

static inline int kd_blkdev_write(struct kd_blkdev *dev, uint64_t sector,
                                  const void *buf, uint32_t count)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->write == NULL ||
        (count != 0U && buf == NULL))
        return -KD_EINVAL;
    return dev->ops->write(dev->ctx, sector, buf, count);
}

static inline int kd_blkdev_flush(struct kd_blkdev *dev)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->flush == NULL)
        return -KD_ENOTSUP;
    return dev->ops->flush(dev->ctx);
}

static inline uint64_t kd_blkdev_sector_count(struct kd_blkdev *dev)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->sector_count == NULL)
        return 0U;
    return dev->ops->sector_count(dev->ctx);
}

static inline uint32_t kd_blkdev_sector_size(struct kd_blkdev *dev)
{
    if (dev == NULL || dev->ops == NULL || dev->ops->sector_size == NULL)
        return 0U;
    return dev->ops->sector_size(dev->ctx);
}

#ifdef __cplusplus
}
#endif

#endif /* KD_H */
