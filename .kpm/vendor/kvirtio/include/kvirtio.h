/* SPDX-License-Identifier: MIT */
#ifndef KVIRTIO_H
#define KVIRTIO_H

#include "ktypes.h"
#include "kd.h"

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

/*
 * Legacy virtio bus.
 *
 * The bus scans PCI (x86_64) or host-provided virtio-mmio slots (AArch64),
 * creates kd devices with transport ops and registers them on an internal kd
 * bus. Drivers register a kd_driver and bind through the normal kd device
 * model. The host supplies only the platform IRQ factory and, on AArch64,
 * the mapped virtio-mmio slot enumerator.
 */
struct kvirtio_host_ops {
    void *ctx;
    bool (*mmio_probe)(void *ctx, uint32_t index, uintptr_t *va,
                       uint32_t *irq);
    struct kd_irq *(*irq_create)(void *ctx, uint32_t device_id,
                                 uint32_t irq);
};

/* Return the kvirtio_device associated with a virtio bus kd_device. */
struct kvirtio_device *kvirtio_device_from_kd(struct kd_device *dev);

/* Initialize the singleton virtio bus used by the driver packages. */
bool kvirtio_bus_init(struct kd_host *host,
                      const struct kvirtio_host_ops *host_ops);

/* Register a virtio driver before or after bus probing. */
bool kvirtio_bus_register_driver(struct kd_driver *driver);

/* Enumerate legacy virtio devices and register them on the kd bus. */
bool kvirtio_bus_probe(void);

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

/* -------------------------------------------------------------------------
 * Legacy virtio bus
 * ---------------------------------------------------------------------- */

struct kvirtio_bus_device {
    struct kd_device kd;
    struct kvirtio_device dev;
    struct kvirtio_transport_ops ops;
    struct kd_irq *irq;
    uint32_t device_id;
#if defined(__x86_64__)
    uint16_t io_base;
    uint32_t irq_gsi;
#else
    uintptr_t mmio_base;
    uint32_t irq_spi;
#endif
};

static struct kd_bus g_kvirtio_bus;
static struct kd_host *g_kvirtio_host;
static const struct kvirtio_host_ops *g_kvirtio_host_ops;
static bool g_kvirtio_bus_ready;
static bool g_kvirtio_bus_probed;

#if defined(__x86_64__)

#define KVIRTIO_PCI_CONFIG_ADDRESS 0xCF8U
#define KVIRTIO_PCI_CONFIG_DATA    0xCFCU
#define KVIRTIO_PCI_VENDOR         0x1AF4U
#define KVIRTIO_PCI_DEVICE_BASE    0x1000U
#define KVIRTIO_PCI_DEVICE_LAST    0x103FU

static inline uint8_t kvirtio_io_inb(uint16_t port)
{
    uint8_t value;

    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void kvirtio_io_outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint16_t kvirtio_io_inw(uint16_t port)
{
    uint16_t value;

    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void kvirtio_io_outw(uint16_t port, uint16_t value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t kvirtio_io_inl(uint16_t port)
{
    uint32_t value;

    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void kvirtio_io_outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static uint32_t kvirtio_pci_read32(uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t address = 0x80000000U | ((uint32_t)dev << 11) |
                       ((uint32_t)fn << 8) | (off & 0xFCU);

    kvirtio_io_outl(KVIRTIO_PCI_CONFIG_ADDRESS, address);
    return kvirtio_io_inl(KVIRTIO_PCI_CONFIG_DATA);
}

static void kvirtio_pci_write32(uint8_t dev, uint8_t fn, uint8_t off,
                                uint32_t value)
{
    uint32_t address = 0x80000000U | ((uint32_t)dev << 11) |
                       ((uint32_t)fn << 8) | (off & 0xFCU);

    kvirtio_io_outl(KVIRTIO_PCI_CONFIG_ADDRESS, address);
    kvirtio_io_outl(KVIRTIO_PCI_CONFIG_DATA, value);
}

#else

#define KVIRTIO_MMIO_MAGIC         0x74726976U
#define KVIRTIO_MMIO_SLOTS         32U
#define KVIRTIO_MMIO_MAGIC_VALUE   0x000U
#define KVIRTIO_MMIO_VERSION       0x004U
#define KVIRTIO_MMIO_DEVICE_ID     0x008U
#define KVIRTIO_MMIO_DEVICE_FEATURES 0x010U
#define KVIRTIO_MMIO_GUEST_FEATURES 0x020U
#define KVIRTIO_MMIO_GUEST_PAGE_SIZE 0x028U
#define KVIRTIO_MMIO_QUEUE_SEL     0x030U
#define KVIRTIO_MMIO_QUEUE_NUM_MAX 0x034U
#define KVIRTIO_MMIO_QUEUE_NUM     0x038U
#define KVIRTIO_MMIO_QUEUE_ALIGN   0x03CU
#define KVIRTIO_MMIO_QUEUE_PFN     0x040U
#define KVIRTIO_MMIO_QUEUE_NOTIFY  0x050U
#define KVIRTIO_MMIO_INTERRUPT_STATUS 0x060U
#define KVIRTIO_MMIO_INTERRUPT_ACK 0x064U
#define KVIRTIO_MMIO_STATUS        0x070U
#define KVIRTIO_MMIO_CONFIG        0x100U

static uint32_t kvirtio_mmio_read32(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static void kvirtio_mmio_write32(uintptr_t address, uint32_t value)
{
    *(volatile uint32_t *)address = value;
}

static uint8_t kvirtio_mmio_read8(uintptr_t address)
{
    return *(volatile uint8_t *)address;
}

static uint16_t kvirtio_mmio_read16(uintptr_t address)
{
    return *(volatile uint16_t *)address;
}

static uint64_t kvirtio_mmio_read64(uintptr_t address)
{
    return *(volatile uint64_t *)address;
}

#endif

static const char *kvirtio_device_name(uint32_t device_id)
{
    if (device_id == KVIRTIO_DEVICE_ID_NET)
        return "virtio-net";
    if (device_id == KVIRTIO_DEVICE_ID_BLOCK)
        return "virtio-block";
    return "virtio";
}

static uint64_t kvirtio_legacy_get_features(void *ctx)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    return (uint64_t)kvirtio_io_inl((uint16_t)(dev->io_base + 0U));
#else
    return (uint64_t)kvirtio_mmio_read32(dev->mmio_base +
                                         KVIRTIO_MMIO_DEVICE_FEATURES);
#endif
}

static void kvirtio_legacy_set_features(void *ctx, uint64_t features)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    kvirtio_io_outl((uint16_t)(dev->io_base + 4U), (uint32_t)features);
#else
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_GUEST_FEATURES,
                         (uint32_t)features);
#endif
}

static uint8_t kvirtio_legacy_get_status(void *ctx)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    return kvirtio_io_inb((uint16_t)(dev->io_base + 18U));
#else
    return (uint8_t)kvirtio_mmio_read32(dev->mmio_base +
                                        KVIRTIO_MMIO_STATUS);
#endif
}

static void kvirtio_legacy_set_status(void *ctx, uint8_t status)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    kvirtio_io_outb((uint16_t)(dev->io_base + 18U), status);
#else
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_STATUS, status);
#endif
}

static bool kvirtio_legacy_setup_queue(void *ctx, uint16_t queue,
                                       uint16_t size, uint64_t pa,
                                       uint32_t align)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    (void)align;
    kvirtio_io_outw((uint16_t)(dev->io_base + 14U), queue);
    if ((uint32_t)kvirtio_io_inw((uint16_t)(dev->io_base + 12U)) != size)
        return false;
    kvirtio_io_outl((uint16_t)(dev->io_base + 8U),
                    (uint32_t)(pa >> 12U));
    return true;
#else
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_GUEST_PAGE_SIZE,
                         align);
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_QUEUE_SEL, queue);
    if (kvirtio_mmio_read32(dev->mmio_base +
                            KVIRTIO_MMIO_QUEUE_NUM_MAX) < size)
        return false;
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_QUEUE_NUM, size);
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_QUEUE_ALIGN, align);
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_QUEUE_PFN,
                         (uint32_t)(pa >> 12U));
    return true;
#endif
}

static void kvirtio_legacy_notify(void *ctx, uint16_t queue)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    kvirtio_io_outw((uint16_t)(dev->io_base + 16U), queue);
#else
    kvirtio_mmio_write32(dev->mmio_base + KVIRTIO_MMIO_QUEUE_NOTIFY,
                         queue);
#endif
}

static void kvirtio_legacy_ack_interrupt(void *ctx)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    (void)kvirtio_io_inb((uint16_t)(dev->io_base + 19U));
#else
    {
        uint32_t status = kvirtio_mmio_read32(dev->mmio_base +
                                              KVIRTIO_MMIO_INTERRUPT_STATUS);

        if (status != 0U)
            kvirtio_mmio_write32(dev->mmio_base +
                                 KVIRTIO_MMIO_INTERRUPT_ACK,
                                 status);
    }
#endif
}

static uint8_t kvirtio_legacy_read_config8(void *ctx, uint32_t offset)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    return kvirtio_io_inb((uint16_t)(dev->io_base + 20U + offset));
#else
    return kvirtio_mmio_read8(dev->mmio_base + KVIRTIO_MMIO_CONFIG +
                              offset);
#endif
}

static uint16_t kvirtio_legacy_read_config16(void *ctx, uint32_t offset)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    return kvirtio_io_inw((uint16_t)(dev->io_base + 20U + offset));
#else
    return kvirtio_mmio_read16(dev->mmio_base + KVIRTIO_MMIO_CONFIG +
                               offset);
#endif
}

static uint32_t kvirtio_legacy_read_config32(void *ctx, uint32_t offset)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    return kvirtio_io_inl((uint16_t)(dev->io_base + 20U + offset));
#else
    return kvirtio_mmio_read32(dev->mmio_base + KVIRTIO_MMIO_CONFIG +
                               offset);
#endif
}

static uint64_t kvirtio_legacy_read_config64(void *ctx, uint32_t offset)
{
    struct kvirtio_bus_device *dev = (struct kvirtio_bus_device *)ctx;

#if defined(__x86_64__)
    uint64_t low = kvirtio_io_inl((uint16_t)(dev->io_base + 20U + offset));
    uint64_t high = kvirtio_io_inl((uint16_t)(dev->io_base + 24U + offset));

    return low | (high << 32);
#else
    return kvirtio_mmio_read64(dev->mmio_base + KVIRTIO_MMIO_CONFIG +
                               offset);
#endif
}

static void kvirtio_legacy_init_ops(struct kvirtio_bus_device *dev)
{
    dev->ops.ctx = dev;
    dev->ops.get_features = kvirtio_legacy_get_features;
    dev->ops.set_features = kvirtio_legacy_set_features;
    dev->ops.get_status = kvirtio_legacy_get_status;
    dev->ops.set_status = kvirtio_legacy_set_status;
    dev->ops.setup_queue = kvirtio_legacy_setup_queue;
    dev->ops.notify = kvirtio_legacy_notify;
    dev->ops.ack_interrupt = kvirtio_legacy_ack_interrupt;
    dev->ops.read_config8 = kvirtio_legacy_read_config8;
    dev->ops.read_config16 = kvirtio_legacy_read_config16;
    dev->ops.read_config32 = kvirtio_legacy_read_config32;
    dev->ops.read_config64 = kvirtio_legacy_read_config64;
}

struct kvirtio_device *kvirtio_device_from_kd(struct kd_device *dev)
{
    if (dev == NULL || dev->bus != &g_kvirtio_bus)
        return NULL;
    return (struct kvirtio_device *)dev->bus_data;
}

bool kvirtio_bus_init(struct kd_host *host,
                      const struct kvirtio_host_ops *host_ops)
{
    if (host == NULL || host_ops == NULL ||
        host_ops->irq_create == NULL)
        return false;
    if (g_kvirtio_bus_ready)
        return true;
    if (!kd_bus_init(&g_kvirtio_bus, host, "virtio"))
        return false;
    g_kvirtio_host = host;
    g_kvirtio_host_ops = host_ops;
    g_kvirtio_bus_probed = false;
    g_kvirtio_bus_ready = true;
    return true;
}

bool kvirtio_bus_register_driver(struct kd_driver *driver)
{
    if (!g_kvirtio_bus_ready || driver == NULL)
        return false;
    return kd_bus_register_driver(&g_kvirtio_bus, driver);
}

static bool kvirtio_bus_register_device(struct kvirtio_bus_device *dev)
{
    if (!kd_bus_register_device(&g_kvirtio_bus, &dev->kd)) {
        kd_log(g_kvirtio_host, "kvirtio: device register failed\n");
        return false;
    }
    return true;
}

#if defined(__x86_64__)
static void kvirtio_bus_probe_pci(void)
{
    for (uint8_t pci_dev = 0U; pci_dev < 32U; pci_dev++) {
        for (uint8_t fn = 0U; fn < 8U; fn++) {
            uint32_t id = kvirtio_pci_read32(pci_dev, fn, 0x00U);
            uint32_t vendor = id & 0xFFFFU;
            uint32_t pci_device = id >> 16;
            uint32_t bar0;
            uint32_t virtio_id;
            uint32_t pin;
            uint32_t gsi;
            uint16_t io_base;
            struct kd_irq *irq;
            struct kvirtio_bus_device *dev;

            if (vendor != KVIRTIO_PCI_VENDOR ||
                pci_device < KVIRTIO_PCI_DEVICE_BASE ||
                pci_device > KVIRTIO_PCI_DEVICE_LAST)
                continue;
            virtio_id = pci_device - KVIRTIO_PCI_DEVICE_BASE + 1U;
            kvirtio_pci_write32(
                pci_dev, fn, 0x04U,
                kvirtio_pci_read32(pci_dev, fn, 0x04U) | 0x00000005U);
            bar0 = kvirtio_pci_read32(pci_dev, fn, 0x10U);
            if ((bar0 & 1U) == 0U)
                continue;
            pin = (kvirtio_pci_read32(pci_dev, fn, 0x3CU) >> 8) & 0xFFU;
            if (pin < 1U || pin > 4U)
                continue;
            if (pci_dev < 24U)
                gsi = 20U + (((uint32_t)pci_dev + pin - 1U) & 3U);
            else
                gsi = 16U + pin - 1U;
            io_base = (uint16_t)(bar0 & ~3U);
            if (io_base == 0U)
                continue;
            irq = g_kvirtio_host_ops->irq_create(
                g_kvirtio_host_ops->ctx, virtio_id, gsi);
            if (irq == NULL)
                continue;
            dev = kd_alloc(g_kvirtio_host, sizeof(*dev));
            if (dev == NULL) {
                kd_log(g_kvirtio_host, "kvirtio: device alloc failed\n");
                continue;
            }
            dev->device_id = virtio_id;
            dev->io_base = io_base;
            dev->irq_gsi = gsi;
            dev->irq = irq;
            kvirtio_legacy_init_ops(dev);
            dev->dev.ops = &dev->ops;
            dev->dev.device_id = virtio_id;
            kd_device_init(&dev->kd, kvirtio_device_name(virtio_id),
                           virtio_id, irq, &dev->dev);
            if (!kvirtio_bus_register_device(dev))
                kd_free(g_kvirtio_host, dev);
        }
    }
}
#else
static void kvirtio_bus_probe_mmio(void)
{
    for (uint32_t i = 0U; i < KVIRTIO_MMIO_SLOTS; i++) {
        uintptr_t base;
        uint32_t spi;
        uint32_t magic;
        uint32_t version;
        uint32_t device_id;
        struct kd_irq *irq;
        struct kvirtio_bus_device *dev;

        if (!g_kvirtio_host_ops->mmio_probe(g_kvirtio_host_ops->ctx, i,
                                            &base, &spi))
            break;
        magic = kvirtio_mmio_read32(base + KVIRTIO_MMIO_MAGIC_VALUE);
        if (magic != KVIRTIO_MMIO_MAGIC)
            continue;
        version = kvirtio_mmio_read32(base + KVIRTIO_MMIO_VERSION);
        if (version != 1U) {
            kd_log(g_kvirtio_host, "kvirtio: unsupported mmio version\n");
            continue;
        }
        device_id = kvirtio_mmio_read32(base + KVIRTIO_MMIO_DEVICE_ID);
        if (device_id == 0U)
            continue;
        irq = g_kvirtio_host_ops->irq_create(
            g_kvirtio_host_ops->ctx, device_id, spi);
        if (irq == NULL)
            continue;
        dev = kd_alloc(g_kvirtio_host, sizeof(*dev));
        if (dev == NULL) {
            kd_log(g_kvirtio_host, "kvirtio: device alloc failed\n");
            continue;
        }
        dev->device_id = device_id;
        dev->mmio_base = base;
        dev->irq_spi = spi;
        dev->irq = irq;
        kvirtio_legacy_init_ops(dev);
        dev->dev.ops = &dev->ops;
        dev->dev.device_id = device_id;
        kd_device_init(&dev->kd, kvirtio_device_name(device_id),
                       device_id, irq, &dev->dev);
        if (!kvirtio_bus_register_device(dev))
            kd_free(g_kvirtio_host, dev);
    }
}
#endif

bool kvirtio_bus_probe(void)
{
    if (!g_kvirtio_bus_ready || g_kvirtio_host_ops == NULL)
        return false;
    if (g_kvirtio_bus_probed)
        return true;
#if defined(__x86_64__)
    kvirtio_bus_probe_pci();
#else
    if (g_kvirtio_host_ops->mmio_probe == NULL)
        return false;
    kvirtio_bus_probe_mmio();
#endif
    g_kvirtio_bus_probed = true;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* KVIRTIO_IMPLEMENTATION_DEFINED */
#endif /* KVIRTIO_IMPLEMENTATION */
