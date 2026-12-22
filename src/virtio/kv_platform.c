/*
 * mykernel platform adapter for the kvirtio legacy bus.
 *
 * The kvirtio package owns virtio PCI/MMIO discovery and queue transport. This
 * file supplies only the two platform pieces it cannot know: the platform IRQ
 * object factory and, on AArch64, the mapped virtio-mmio slot enumerator.
 */
#include "virtio/kv_platform.h"

#include "kd.h"
#include "kvirtio.h"

#include "kd_host.h"

#include "irq.h"
#include "km.h"

#include "virtio_blk.h"
#include "virtio_net.h"

#if defined(__x86_64__)
#include "ioapic.h"
#else
#include "gic.h"
#endif

#define MYKERNEL_KV_IRQ_SLOTS 4U
#define MYKERNEL_KV_MMIO_BASE 0x0A000000ULL
#define MYKERNEL_KV_MMIO_STRIDE 0x200ULL
#define MYKERNEL_KV_MMIO_SLOTS 32U

struct mykernel_kv_irq {
    struct kd_irq irq;
    uint32_t vector;
    uint32_t hwirq;
    bool used;
};

static struct mykernel_kv_irq g_irqs[MYKERNEL_KV_IRQ_SLOTS];

static bool mykernel_kv_irq_request(void *ctx, void (*handler)(void *),
                                    void *arg)
{
    struct mykernel_kv_irq *slot = ctx;

    if (slot == NULL || handler == NULL)
        return false;
#if defined(__x86_64__)
    mykernel_irq_register(slot->vector, handler, arg);
    mykernel_ioapic_route(slot->hwirq, slot->vector);
#else
    if (slot->hwirq >= 960U)
        return false;
    mykernel_gic_enable_spi(slot->hwirq, true);
    mykernel_irq_register(32U + slot->hwirq, handler, arg);
#endif
    return true;
}

static void mykernel_kv_irq_ack(void *ctx)
{
    (void)ctx;
}

static void mykernel_kv_irq_free(void *ctx)
{
    struct mykernel_kv_irq *slot = ctx;

    if (slot == NULL)
        return;
#if defined(__x86_64__)
    mykernel_irq_register(slot->vector, NULL, NULL);
#else
    mykernel_irq_register(32U + slot->hwirq, NULL, NULL);
#endif
    slot->used = false;
}

static const struct kd_irq_ops g_mykernel_kv_irq_ops = {
    .request = mykernel_kv_irq_request,
    .ack = mykernel_kv_irq_ack,
    .free = mykernel_kv_irq_free,
};

static bool mykernel_kv_vector_in_use(uint32_t vector)
{
    for (uint32_t i = 0U; i < MYKERNEL_KV_IRQ_SLOTS; i++) {
        if (g_irqs[i].used && g_irqs[i].vector == vector)
            return true;
    }
    return false;
}

static struct kd_irq *mykernel_kv_irq_create(void *ctx, uint32_t device_id,
                                             uint32_t hwirq)
{
    uint32_t vector;
    struct mykernel_kv_irq *slot = NULL;

    (void)ctx;
#if defined(__x86_64__)
    if (device_id == KVIRTIO_DEVICE_ID_NET)
        vector = MYKERNEL_IRQ_NET_VECTOR;
    else if (device_id == KVIRTIO_DEVICE_ID_BLOCK)
        vector = MYKERNEL_IRQ_BLOCK_VECTOR;
    else
        return NULL;
#else
    (void)device_id;
    if (hwirq >= 960U)
        return NULL;
    vector = 32U + hwirq;
#endif
    if (mykernel_kv_vector_in_use(vector))
        return NULL;
    for (uint32_t i = 0U; i < MYKERNEL_KV_IRQ_SLOTS; i++) {
        if (!g_irqs[i].used) {
            slot = &g_irqs[i];
            break;
        }
    }
    if (slot == NULL)
        return NULL;
    slot->used = true;
    slot->vector = vector;
    slot->hwirq = hwirq;
    slot->irq.ops = &g_mykernel_kv_irq_ops;
    slot->irq.ctx = slot;
    return &slot->irq;
}

#if defined(__x86_64__)
static bool mykernel_kv_mmio_probe(void *ctx, uint32_t index,
                                   uintptr_t *va, uint32_t *irq)
{
    (void)ctx;
    (void)index;
    (void)va;
    (void)irq;
    return false;
}
#else
static bool mykernel_kv_mmio_probe(void *ctx, uint32_t index,
                                   uintptr_t *va, uint32_t *irq)
{
    uint64_t pa;

    (void)ctx;
    if (index >= MYKERNEL_KV_MMIO_SLOTS)
        return false;
    pa = MYKERNEL_KV_MMIO_BASE + (uint64_t)index * MYKERNEL_KV_MMIO_STRIDE;
    *va = (uintptr_t)km_host_phys_to_virt(pa);
    *irq = 16U + index;
    return true;
}
#endif

static const struct kvirtio_host_ops g_host_ops = {
    .ctx = NULL,
    .mmio_probe = mykernel_kv_mmio_probe,
    .irq_create = mykernel_kv_irq_create,
};

static bool g_virtio_ready;

bool mykernel_virtio_init(void)
{
    if (g_virtio_ready)
        return true;
    if (!kvirtio_bus_init(mykernel_kd_host(), &g_host_ops))
        return false;
    if (!virtio_net_init())
        return false;
    if (!virtio_blk_init())
        return false;
    if (!kvirtio_bus_probe())
        return false;
    g_virtio_ready = true;
    return true;
}
