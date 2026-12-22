/* SPDX-License-Identifier: MIT */
#ifndef KVIRTIO_H
#define KVIRTIO_H

#include "ktypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KVIRTIO_VERSION_MAJOR 0
#define KVIRTIO_VERSION_MINOR 1
#define KVIRTIO_VERSION_PATCH 0
#define KVIRTIO_VERSION_STRING "0.1.0"

/* Common virtio device IDs. Device-specific drivers define their own types. */
#define KVIRTIO_DEVICE_ID_NET   1U
#define KVIRTIO_DEVICE_ID_BLOCK 2U

/* Driver-visible virtio status bits. */
#define KVIRTIO_STATUS_ACK             (1U << 0)
#define KVIRTIO_STATUS_DRIVER          (1U << 1)
#define KVIRTIO_STATUS_DRIVER_OK       (1U << 2)
#define KVIRTIO_STATUS_FEATURES_OK     (1U << 3)
#define KVIRTIO_STATUS_NEEDS_RESET     (1U << 6)
#define KVIRTIO_STATUS_FAILED          (1U << 7)

/* Generic virtio feature bits. */
#define KVIRTIO_F_ANY_LAYOUT  (1ULL << 27)
#define KVIRTIO_F_VERSION_1   (1ULL << 32)

/* Split virtqueue descriptor flags. */
#define KVIRTIO_DESC_F_NEXT     1U
#define KVIRTIO_DESC_F_WRITE    2U
#define KVIRTIO_DESC_F_INDIRECT 4U

/*
 * Legacy transports use 4096-byte guest pages. The queue's avail and used
 * rings are separated by this alignment, matching the descriptor layout used
 * by both virtio-pci and virtio-mmio legacy devices.
 */
#define KVIRTIO_QUEUE_ALIGN 4096U

/*
 * Compile-time size of the memory needed for a split virtqueue with `size`
 * entries. The memory itself must be aligned to KVIRTIO_QUEUE_ALIGN.
 */
#define KVIRTIO_QUEUE_MEMORY_SIZE(size) \
    (((((size_t)(size) * 16U + 4U + (size_t)(size) * 2U) + \
       (size_t)(KVIRTIO_QUEUE_ALIGN - 1U)) & \
      ~(size_t)(KVIRTIO_QUEUE_ALIGN - 1U)) + \
      4U + (size_t)(size) * 8U)

/*
 * Host transport callbacks. The library does not perform port I/O, MMIO,
 * PCI discovery, IRQ routing, allocation, locking or blocking. The host owns
 * all of those and keeps cfg/ops valid while the device is in use.
 *
 * get_features/set_features use 64-bit feature words so the same contract can
 * eventually serve modern virtio transports. Legacy hosts simply return and
 * accept the low 32 bits.
 *
 * setup_queue receives the physical address of the contiguous queue memory.
 * The host writes its transport-specific queue address registers (legacy PFN
 * or modern descriptor/avail/used addresses) and returns false on failure.
 *
 * read_config* access device-specific configuration at a byte offset from the
 * start of the device configuration region. Optional callbacks may be NULL;
 * wider reads fall back to narrower callbacks when possible.
 */
struct kvirtio_transport_ops {
    void *ctx;
    uint64_t (*get_features)(void *ctx);
    void (*set_features)(void *ctx, uint64_t features);
    uint8_t (*get_status)(void *ctx);
    void (*set_status)(void *ctx, uint8_t status);
    bool (*setup_queue)(void *ctx, uint16_t queue, uint16_t size,
                        uint64_t pa, uint32_t align);
    void (*notify)(void *ctx, uint16_t queue);
    void (*ack_interrupt)(void *ctx);
    uint8_t (*read_config8)(void *ctx, uint32_t offset);
    uint16_t (*read_config16)(void *ctx, uint32_t offset);
    uint32_t (*read_config32)(void *ctx, uint32_t offset);
    uint64_t (*read_config64)(void *ctx, uint32_t offset);
};

struct kvirtio_device {
    const struct kvirtio_transport_ops *ops;
    uint32_t device_id;
    uint64_t device_features;
    uint64_t driver_features;
    uint8_t status;
};

struct kvirtio_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct kvirtio_used_elem {
    uint32_t id;
    uint32_t len;
};

/*
 * A split virtqueue. The descriptor table, available ring and used ring live
 * in the host-provided contiguous memory. The library initializes the free
 * list and all indices; the host fills descriptors and submits descriptor
 * chain heads with kvirtio_queue_push().
 */
struct kvirtio_queue {
    struct kvirtio_device *dev;
    uint16_t qsel;
    uint16_t size;
    uint16_t free_head;
    uint16_t last_used;
    struct kvirtio_desc *desc;
    volatile uint16_t *avail_idx;
    uint16_t *avail_ring;
    volatile uint16_t *used_idx;
    struct kvirtio_used_elem *used_ring;
    void *memory;
};

/*
 * Device status and feature negotiation.
 *
 * begin() resets the device, sets ACK then DRIVER, reads and caches the device
 * feature word. The host must call begin() before queue_setup() and ready().
 *
 * negotiate() intersects the requested feature set with the cached device
 * features. It does not allow a driver to request an unsupported bit. When
 * VIRTIO_F_VERSION_1 is negotiated it also sets and verifies FEATURES_OK.
 */
bool kvirtio_device_begin(struct kvirtio_device *dev,
                          const struct kvirtio_transport_ops *ops,
                          uint32_t device_id);
uint64_t kvirtio_device_features(const struct kvirtio_device *dev);
uint64_t kvirtio_device_driver_features(const struct kvirtio_device *dev);
uint8_t kvirtio_device_status(const struct kvirtio_device *dev);
bool kvirtio_device_negotiate(struct kvirtio_device *dev, uint64_t wanted);
bool kvirtio_device_ready(struct kvirtio_device *dev);
void kvirtio_device_fail(struct kvirtio_device *dev);
void kvirtio_device_reset(struct kvirtio_device *dev);
static inline bool kvirtio_transport_valid(const struct kvirtio_device *dev)
{
    return dev != NULL && dev->ops != NULL;
}

static inline void kvirtio_device_ack_interrupt(struct kvirtio_device *dev)
{
    if (!kvirtio_transport_valid(dev) || dev->ops->ack_interrupt == NULL)
        return;
    dev->ops->ack_interrupt(dev->ops->ctx);
}

/* Read device-specific configuration. Returns 0 when unavailable. */
uint8_t kvirtio_config_read8(const struct kvirtio_device *dev, uint32_t offset);
uint16_t kvirtio_config_read16(const struct kvirtio_device *dev, uint32_t offset);
uint32_t kvirtio_config_read32(const struct kvirtio_device *dev, uint32_t offset);
uint64_t kvirtio_config_read64(const struct kvirtio_device *dev, uint32_t offset);

/* Size in bytes of the queue memory required for `size` descriptors. */
size_t kvirtio_queue_memory_size(uint16_t size);

/*
 * Initialize a queue over host-provided memory. `memory` must be aligned to
 * KVIRTIO_QUEUE_ALIGN, `size` must be a nonzero power of two, and the host
 * must have allocated at least KVIRTIO_QUEUE_MEMORY_SIZE(size) bytes.
 */
bool kvirtio_queue_init(struct kvirtio_queue *queue,
                        struct kvirtio_device *dev, uint16_t qsel,
                        void *memory, uint16_t size);

/* Program a queue address in the transport. `pa` must be KM-aligned. */
bool kvirtio_queue_setup(struct kvirtio_queue *queue, uint64_t pa);

static inline void kvirtio_memory_barrier(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

/* Allocate/free descriptors from the queue's LIFO free list. */
static inline int kvirtio_queue_alloc_desc(struct kvirtio_queue *queue)
{
    uint16_t id;

    if (queue == NULL || queue->desc == NULL ||
        queue->free_head >= queue->size)
        return -1;
    id = queue->free_head;
    if ((queue->desc[id].flags & KVIRTIO_DESC_F_NEXT) != 0U)
        queue->free_head = queue->desc[id].next;
    else
        queue->free_head = queue->size;
    queue->desc[id].addr = 0U;
    queue->desc[id].len = 0U;
    queue->desc[id].flags = 0U;
    queue->desc[id].next = 0U;
    return (int)id;
}

static inline void kvirtio_queue_free_desc(struct kvirtio_queue *queue,
                                           uint16_t id)
{
    if (queue == NULL || queue->desc == NULL || id >= queue->size)
        return;
    queue->desc[id].addr = 0U;
    queue->desc[id].len = 0U;
    queue->desc[id].next = queue->free_head;
    queue->desc[id].flags =
        (uint16_t)((queue->free_head < queue->size)
                       ? KVIRTIO_DESC_F_NEXT
                       : 0U);
    queue->free_head = id;
}

static inline void kvirtio_queue_free_chain(struct kvirtio_queue *queue,
                                            uint16_t head)
{
    uint16_t id;

    if (queue == NULL || queue->desc == NULL)
        return;
    id = head;
    while (id < queue->size) {
        bool has_next =
            (queue->desc[id].flags & KVIRTIO_DESC_F_NEXT) != 0U;
        uint16_t next = queue->desc[id].next;

        kvirtio_queue_free_desc(queue, id);
        if (!has_next)
            break;
        id = next;
    }
}

/* Publish a descriptor-chain head to the available ring. */
static inline bool kvirtio_queue_push(struct kvirtio_queue *queue,
                                      uint16_t head)
{
    uint16_t idx;

    if (queue == NULL || queue->avail_idx == NULL ||
        queue->avail_ring == NULL || head >= queue->size)
        return false;
    idx = *queue->avail_idx;
    queue->avail_ring[idx & (uint16_t)(queue->size - 1U)] = head;
    kvirtio_memory_barrier();
    *queue->avail_idx = (uint16_t)(idx + 1U);
    kvirtio_memory_barrier();
    return true;
}

/* Pop one completion from the used ring. Returns false when none is ready. */
static inline bool kvirtio_queue_pop_used(struct kvirtio_queue *queue,
                                          struct kvirtio_used_elem *elem)
{
    uint16_t idx;
    struct kvirtio_used_elem used;

    if (queue == NULL || elem == NULL || queue->used_idx == NULL ||
        queue->used_ring == NULL)
        return false;
    kvirtio_memory_barrier();
    idx = *queue->used_idx;
    if (idx == queue->last_used)
        return false;
    used = queue->used_ring[queue->last_used &
                            (uint16_t)(queue->size - 1U)];
    queue->last_used = (uint16_t)(queue->last_used + 1U);
    elem->id = used.id;
    elem->len = used.len;
    return true;
}

/* Notify the device that a queue has new available entries. */
static inline void kvirtio_queue_notify(struct kvirtio_queue *queue)
{
    if (queue == NULL || !kvirtio_transport_valid(queue->dev) ||
        queue->dev->ops->notify == NULL)
        return;
    queue->dev->ops->notify(queue->dev->ops->ctx, queue->qsel);
}

#ifdef __cplusplus
}
#endif

#endif /* KVIRTIO_H */

#ifdef KVIRTIO_IMPLEMENTATION
#ifndef KVIRTIO_IMPLEMENTATION_DEFINED
#define KVIRTIO_IMPLEMENTATION_DEFINED

#ifdef __cplusplus
extern "C" {
#endif

static void kvirtio_zero_memory(void *ptr, size_t len)
{
    volatile uint8_t *out = (volatile uint8_t *)ptr;

    while (len != 0U) {
        *out = 0U;
        out++;
        len--;
    }
}

static bool kvirtio_is_power_of_two(uint16_t value)
{
    return value != 0U && (value & (uint16_t)(value - 1U)) == 0U;
}

bool kvirtio_device_begin(struct kvirtio_device *dev,
                          const struct kvirtio_transport_ops *ops,
                          uint32_t device_id)
{
    if (dev == NULL || ops == NULL || ops->get_features == NULL ||
        ops->set_features == NULL || ops->get_status == NULL ||
        ops->set_status == NULL)
        return false;

    dev->ops = ops;
    dev->device_id = device_id;
    dev->device_features = 0U;
    dev->driver_features = 0U;
    dev->status = 0U;

    ops->set_status(ops->ctx, 0U);
    ops->set_status(ops->ctx, KVIRTIO_STATUS_ACK);
    dev->status = KVIRTIO_STATUS_ACK | KVIRTIO_STATUS_DRIVER;
    ops->set_status(ops->ctx, dev->status);
    dev->device_features = ops->get_features(ops->ctx);
    return true;
}

uint64_t kvirtio_device_features(const struct kvirtio_device *dev)
{
    return dev != NULL ? dev->device_features : 0U;
}

uint64_t kvirtio_device_driver_features(const struct kvirtio_device *dev)
{
    return dev != NULL ? dev->driver_features : 0U;
}

uint8_t kvirtio_device_status(const struct kvirtio_device *dev)
{
    return dev != NULL ? dev->status : 0U;
}

bool kvirtio_device_negotiate(struct kvirtio_device *dev, uint64_t wanted)
{
    const struct kvirtio_transport_ops *ops;
    uint8_t features_ok_status;

    if (!kvirtio_transport_valid(dev))
        return false;
    ops = dev->ops;
    if ((wanted & ~dev->device_features) != 0U)
        return false;
    if (ops->set_features == NULL)
        return false;

    ops->set_features(ops->ctx, wanted);
    dev->driver_features = wanted;
    features_ok_status = KVIRTIO_STATUS_ACK | KVIRTIO_STATUS_DRIVER;

    if ((wanted & KVIRTIO_F_VERSION_1) != 0U) {
        features_ok_status |= KVIRTIO_STATUS_FEATURES_OK;
        dev->status = features_ok_status;
        ops->set_status(ops->ctx, features_ok_status);
        if ((ops->get_status(ops->ctx) & KVIRTIO_STATUS_FEATURES_OK) == 0U) {
            kvirtio_device_fail(dev);
            return false;
        }
        return true;
    }

    dev->status = features_ok_status;
    ops->set_status(ops->ctx, features_ok_status);
    return true;
}

bool kvirtio_device_ready(struct kvirtio_device *dev)
{
    if (!kvirtio_transport_valid(dev) || dev->ops->set_status == NULL)
        return false;
    dev->status |= KVIRTIO_STATUS_DRIVER_OK;
    dev->ops->set_status(dev->ops->ctx, dev->status);
    return true;
}

void kvirtio_device_fail(struct kvirtio_device *dev)
{
    if (!kvirtio_transport_valid(dev) || dev->ops->set_status == NULL)
        return;
    dev->status |= KVIRTIO_STATUS_FAILED;
    dev->ops->set_status(dev->ops->ctx, dev->status);
}

void kvirtio_device_reset(struct kvirtio_device *dev)
{
    if (!kvirtio_transport_valid(dev) || dev->ops->set_status == NULL)
        return;
    dev->ops->set_status(dev->ops->ctx, 0U);
    dev->device_features = 0U;
    dev->driver_features = 0U;
    dev->status = 0U;
}

uint8_t kvirtio_config_read8(const struct kvirtio_device *dev, uint32_t offset)
{
    if (!kvirtio_transport_valid(dev) || dev->ops->read_config8 == NULL)
        return 0U;
    return dev->ops->read_config8(dev->ops->ctx, offset);
}

uint16_t kvirtio_config_read16(const struct kvirtio_device *dev, uint32_t offset)
{
    uint16_t value;

    if (!kvirtio_transport_valid(dev))
        return 0U;
    if (dev->ops->read_config16 != NULL)
        return dev->ops->read_config16(dev->ops->ctx, offset);
    value = (uint16_t)kvirtio_config_read8(dev, offset);
    value |= (uint16_t)((uint16_t)kvirtio_config_read8(dev, offset + 1U) << 8);
    return value;
}

uint32_t kvirtio_config_read32(const struct kvirtio_device *dev, uint32_t offset)
{
    uint32_t value;

    if (!kvirtio_transport_valid(dev))
        return 0U;
    if (dev->ops->read_config32 != NULL)
        return dev->ops->read_config32(dev->ops->ctx, offset);
    value = (uint32_t)kvirtio_config_read16(dev, offset);
    value |= (uint32_t)kvirtio_config_read16(dev, offset + 2U) << 16;
    return value;
}

uint64_t kvirtio_config_read64(const struct kvirtio_device *dev, uint32_t offset)
{
    uint64_t value;

    if (!kvirtio_transport_valid(dev))
        return 0U;
    if (dev->ops->read_config64 != NULL)
        return dev->ops->read_config64(dev->ops->ctx, offset);
    value = (uint64_t)kvirtio_config_read32(dev, offset);
    value |= (uint64_t)kvirtio_config_read32(dev, offset + 4U) << 32;
    return value;
}

size_t kvirtio_queue_memory_size(uint16_t size)
{
    return KVIRTIO_QUEUE_MEMORY_SIZE(size);
}

bool kvirtio_queue_init(struct kvirtio_queue *queue,
                        struct kvirtio_device *dev, uint16_t qsel,
                        void *memory, uint16_t size)
{
    uint8_t *base;
    uint8_t *avail;
    uint8_t *used;
    size_t desc_bytes;
    size_t avail_bytes;
    size_t used_offset;

    if (queue == NULL || dev == NULL || memory == NULL ||
        !kvirtio_is_power_of_two(size))
        return false;
    if (((uintptr_t)memory & (uintptr_t)(KVIRTIO_QUEUE_ALIGN - 1U)) != 0U)
        return false;

    desc_bytes = (size_t)size * 16U;
    avail_bytes = 4U + (size_t)size * 2U;
    used_offset = (desc_bytes + avail_bytes +
                   (size_t)(KVIRTIO_QUEUE_ALIGN - 1U)) &
                  ~(size_t)(KVIRTIO_QUEUE_ALIGN - 1U);

    kvirtio_zero_memory(memory, KVIRTIO_QUEUE_MEMORY_SIZE(size));
    base = (uint8_t *)memory;
    avail = base + desc_bytes;
    used = base + used_offset;

    queue->dev = dev;
    queue->qsel = qsel;
    queue->size = size;
    queue->free_head = 0U;
    queue->last_used = 0U;
    queue->desc = (struct kvirtio_desc *)base;
    queue->avail_idx = (volatile uint16_t *)(void *)(avail + 2U);
    queue->avail_ring = (uint16_t *)(void *)(avail + 4U);
    queue->used_idx = (volatile uint16_t *)(void *)(used + 2U);
    queue->used_ring = (struct kvirtio_used_elem *)(void *)(used + 4U);
    queue->memory = memory;

    for (uint16_t i = 0U; i < size; i++) {
        queue->desc[i].addr = 0U;
        queue->desc[i].len = 0U;
        queue->desc[i].flags =
            (uint16_t)((i + 1U < size) ? KVIRTIO_DESC_F_NEXT : 0U);
        queue->desc[i].next = (uint16_t)(i + 1U);
    }
    *queue->avail_idx = 0U;
    *queue->used_idx = 0U;
    return true;
}

bool kvirtio_queue_setup(struct kvirtio_queue *queue, uint64_t pa)
{
    if (queue == NULL || !kvirtio_transport_valid(queue->dev) ||
        queue->dev->ops->setup_queue == NULL)
        return false;
    if (((uintptr_t)queue->memory &
         (uintptr_t)(KVIRTIO_QUEUE_ALIGN - 1U)) != 0U)
        return false;
    if ((pa & (uint64_t)(KVIRTIO_QUEUE_ALIGN - 1U)) != 0U)
        return false;
    return queue->dev->ops->setup_queue(queue->dev->ops->ctx, queue->qsel,
                                       queue->size, pa,
                                       KVIRTIO_QUEUE_ALIGN);
}

#ifdef __cplusplus
}
#endif

#endif /* KVIRTIO_IMPLEMENTATION_DEFINED */
#endif /* KVIRTIO_IMPLEMENTATION */
