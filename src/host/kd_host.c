/*
 * mykernel host implementation of the kd driver-runtime contract.
 *
 * kd itself has no scheduler, lock, IRQ controller or DMA translation. This
 * file supplies those services using km, kt, the platform IRQ code and the
 * kernel direct map.
 */
#include "kd_host.h"

#include "kd_class.h"

#include "kb.h"
#include "km.h"
#include "kt.h"
#include "memory.h"

struct mykernel_kd_event {
    kt_wait_queue_t waiters;
    bool signaled;
};

static void *mykernel_kd_alloc(void *ctx, size_t size)
{
    (void)ctx;
    return mykernel_kmalloc(size);
}

static void mykernel_kd_free(void *ctx, void *ptr)
{
    (void)ctx;
    (void)mykernel_kfree(ptr);
}

static uint64_t mykernel_kd_now_ns(void *ctx)
{
    (void)ctx;
    return kt_time_now_ns();
}

static void mykernel_kd_log(void *ctx, const char *text)
{
    (void)ctx;
    if (text != NULL)
        kb_debug_puts(text);
}

static bool mykernel_kd_dma_map(void *ctx, void *va, size_t len,
                                enum kd_dma_dir dir, uint64_t *dma)
{
    (void)ctx;
    (void)len;
    (void)dir;
    if (va == NULL || dma == NULL)
        return false;
    *dma = km_host_virt_to_phys(va);
    return true;
}

static void mykernel_kd_dma_unmap(void *ctx, uint64_t dma, size_t len,
                                  enum kd_dma_dir dir)
{
    (void)ctx;
    (void)dma;
    (void)len;
    (void)dir;
}

static bool mykernel_kd_dma_alloc(void *ctx, size_t size, size_t align,
                                  void **cpu, uint64_t *dma)
{
    size_t pages;
    uint64_t pa;

    (void)ctx;
    if (size == 0U || align > KM_PAGE_SIZE || cpu == NULL || dma == NULL)
        return false;
    pages = (size + (size_t)KM_PAGE_SIZE - 1U) / (size_t)KM_PAGE_SIZE;
    pa = mykernel_alloc_pages(pages);
    if (pa == 0U)
        return false;
    *cpu = km_host_phys_to_virt(pa);
    *dma = pa;
    return true;
}

static void mykernel_kd_dma_free(void *ctx, void *cpu, uint64_t dma,
                                 size_t size)
{
    size_t pages;

    (void)ctx;
    (void)cpu;
    if (size == 0U)
        return;
    pages = (size + (size_t)KM_PAGE_SIZE - 1U) / (size_t)KM_PAGE_SIZE;
    (void)mykernel_free_pages(dma, pages);
}

static void mykernel_kd_event_set(void *arg)
{
    ((struct mykernel_kd_event *)arg)->signaled = true;
}

static bool mykernel_kd_event_take(void *arg)
{
    struct mykernel_kd_event *event = arg;

    if (!event->signaled)
        return false;
    event->signaled = false;
    return true;
}

static void *mykernel_kd_event_create(void *ctx)
{
    struct mykernel_kd_event *event;

    (void)ctx;
    event = mykernel_kmalloc(sizeof(*event));
    if (event == NULL)
        return NULL;
    kt_wait_queue_init(&event->waiters);
    event->signaled = false;
    return event;
}

static void mykernel_kd_event_destroy(void *ctx, void *handle)
{
    (void)ctx;
    (void)mykernel_kfree(handle);
}

static bool mykernel_kd_event_wait(void *ctx, void *handle,
                                   uint64_t timeout_ns)
{
    struct mykernel_kd_event *event = handle;
    uint32_t ticks;

    (void)ctx;
    if (event == NULL)
        return false;
    if (timeout_ns == KD_WAIT_FOREVER) {
        ticks = 0U;
    } else {
        uint64_t converted = (timeout_ns + KD_NS_PER_MS - 1U) / KD_NS_PER_MS;

        if (converted == 0U)
            converted = 1U;
        if (converted > 0x7FFFFFFFULL)
            converted = 0x7FFFFFFFULL;
        ticks = (uint32_t)converted;
    }
    return kt_wait_queue_wait(&event->waiters, mykernel_kd_event_take, event,
                              ticks);
}

static void mykernel_kd_event_signal(void *ctx, void *handle)
{
    struct mykernel_kd_event *event = handle;

    (void)ctx;
    if (event == NULL)
        return;
    kt_wait_queue_signal_all(&event->waiters, mykernel_kd_event_set, event);
}

static void *mykernel_kd_mutex_create(void *ctx)
{
    kt_mutex_t *mutex;

    (void)ctx;
    mutex = mykernel_kmalloc(sizeof(*mutex));
    if (mutex == NULL)
        return NULL;
    kt_mutex_init(mutex);
    return mutex;
}

static void mykernel_kd_mutex_destroy(void *ctx, void *handle)
{
    (void)ctx;
    (void)mykernel_kfree(handle);
}

static void mykernel_kd_mutex_lock(void *ctx, void *handle)
{
    (void)ctx;
    kt_mutex_lock((kt_mutex_t *)handle);
}

static void mykernel_kd_mutex_unlock(void *ctx, void *handle)
{
    (void)ctx;
    kt_mutex_unlock((kt_mutex_t *)handle);
}

static void *mykernel_kd_worker_create(void *ctx,
                                       const struct kd_worker_attr *attr,
                                       void (*entry)(void *), void *arg)
{
    struct kt_task_attr task_attr;
    struct kt_task *task;
    const char *name = "kd";

    (void)ctx;
    if (entry == NULL)
        return NULL;
    if (attr != NULL && attr->name != NULL)
        name = attr->name;
    task_attr.cpu = attr != NULL ? attr->cpu : 0U;
    task_attr.pinned = attr != NULL ? attr->pinned : false;
    task_attr.policy = KT_TASK_SCHED_NORMAL;
    task_attr.rt_priority = 0U;
    task = kt_task_create_kthread(entry, arg, &task_attr, name);
    if (task == NULL)
        return NULL;
    kt_sched_enqueue(task);
    return task;
}

static const struct kd_host_ops g_kd_host_ops = {
    .alloc = mykernel_kd_alloc,
    .free = mykernel_kd_free,
    .now_ns = mykernel_kd_now_ns,
    .log = mykernel_kd_log,
    .dma_map = mykernel_kd_dma_map,
    .dma_unmap = mykernel_kd_dma_unmap,
    .dma_alloc = mykernel_kd_dma_alloc,
    .dma_free = mykernel_kd_dma_free,
    .event_create = mykernel_kd_event_create,
    .event_destroy = mykernel_kd_event_destroy,
    .event_wait = mykernel_kd_event_wait,
    .event_signal = mykernel_kd_event_signal,
    .mutex_create = mykernel_kd_mutex_create,
    .mutex_destroy = mykernel_kd_mutex_destroy,
    .mutex_lock = mykernel_kd_mutex_lock,
    .mutex_unlock = mykernel_kd_mutex_unlock,
    .worker_create = mykernel_kd_worker_create,
    .worker_destroy = NULL,
    .netdev_register = mykernel_kd_netdev_register,
    .netdev_unregister = mykernel_kd_netdev_unregister,
    .blkdev_register = mykernel_kd_blkdev_register,
    .blkdev_unregister = mykernel_kd_blkdev_unregister,
};

static struct kd_host g_kd_host = {
    .ops = &g_kd_host_ops,
    .ctx = NULL,
};

struct kd_host *mykernel_kd_host(void)
{
    return &g_kd_host;
}
