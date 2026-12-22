/* SPDX-License-Identifier: MIT */
#ifndef KD_H
#define KD_H

#include "ktypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KD_VERSION_MAJOR 0
#define KD_VERSION_MINOR 1
#define KD_VERSION_PATCH 0
#define KD_VERSION_STRING "0.1.0"

#define KD_NS_PER_US  1000ULL
#define KD_NS_PER_MS  1000000ULL
#define KD_NS_PER_SEC 1000000000ULL
#define KD_WAIT_FOREVER UINT64_MAX

enum kd_dma_dir {
    KD_DMA_TO_DEVICE = 0,
    KD_DMA_FROM_DEVICE = 1,
    KD_DMA_BIDIRECTIONAL = 2,
};

struct kd_host;
struct kd_worker_attr;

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

    bool (*dma_map)(void *ctx, void *va, size_t len, enum kd_dma_dir dir,
                    uint64_t *dma);
    void (*dma_unmap)(void *ctx, uint64_t dma, size_t len,
                      enum kd_dma_dir dir);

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

#ifdef __cplusplus
}
#endif

#endif /* KD_H */
