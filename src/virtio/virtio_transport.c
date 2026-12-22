/*
 * Legacy virtio transport for mykernel.
 *
 * x86_64 q35 uses the legacy virtio-pci I/O BAR (PCI INTx routed through the
 * IOAPIC). AArch64 virt uses legacy virtio-mmio v1 with a GIC SPI. The
 * split-virtqueue and status/feature logic is provided by kvirtio.
 */
#include "virtio/virtio_transport.h"

#include "irq.h"
#include "kb.h"
#include "km.h"

#if defined(__x86_64__)
#include "ioapic.h"
#else
#include "gic.h"
#endif

#if defined(__x86_64__)

#define PCI_CONFIG_ADDRESS     0xCF8U
#define PCI_CONFIG_DATA        0xCFCU
#define PCI_VENDOR_VIRTIO      0x1AF4U
#define PCI_DEVICE_VIRTIO_BASE 0x1000U

static inline uint8_t io_inb(uint16_t port)
{
    uint8_t value;

    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void io_outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint16_t io_inw(uint16_t port)
{
    uint16_t value;

    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void io_outw(uint16_t port, uint16_t value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t io_inl(uint16_t port)
{
    uint32_t value;

    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void io_outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static uint32_t pci_read32(uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t address = 0x80000000U | ((uint32_t)dev << 11) |
                       ((uint32_t)fn << 8) | (off & 0xFCU);

    io_outl(PCI_CONFIG_ADDRESS, address);
    return io_inl(PCI_CONFIG_DATA);
}

static void pci_write32(uint8_t dev, uint8_t fn, uint8_t off, uint32_t value)
{
    uint32_t address = 0x80000000U | ((uint32_t)dev << 11) |
                       ((uint32_t)fn << 8) | (off & 0xFCU);

    io_outl(PCI_CONFIG_ADDRESS, address);
    io_outl(PCI_CONFIG_DATA, value);
}
#else
#define VIRTIO_MMIO_MAGIC          0x74726976U
#define VIRTIO_MMIO_BASE           0x0A000000ULL
#define VIRTIO_MMIO_STRIDE         0x200ULL
#define VIRTIO_MMIO_SLOTS          32U

#define VIRTIO_MMIO_MAGIC_VALUE    0x000U
#define VIRTIO_MMIO_VERSION        0x004U
#define VIRTIO_MMIO_DEVICE_ID      0x008U
#define VIRTIO_MMIO_DEVICE_FEATURES 0x010U
#define VIRTIO_MMIO_GUEST_FEATURES 0x020U
#define VIRTIO_MMIO_GUEST_PAGE_SIZE 0x028U
#define VIRTIO_MMIO_QUEUE_SEL      0x030U
#define VIRTIO_MMIO_QUEUE_NUM_MAX  0x034U
#define VIRTIO_MMIO_QUEUE_NUM      0x038U
#define VIRTIO_MMIO_QUEUE_ALIGN    0x03CU
#define VIRTIO_MMIO_QUEUE_PFN      0x040U
#define VIRTIO_MMIO_QUEUE_NOTIFY   0x050U
#define VIRTIO_MMIO_INTERRUPT_STATUS 0x060U
#define VIRTIO_MMIO_INTERRUPT_ACK  0x064U
#define VIRTIO_MMIO_STATUS         0x070U
#define VIRTIO_MMIO_CONFIG         0x100U

static uint32_t mmio_read32(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static void mmio_write32(uintptr_t address, uint32_t value)
{
    *(volatile uint32_t *)address = value;
}

static uint8_t mmio_read8(uintptr_t address)
{
    return *(volatile uint8_t *)address;
}

static uint16_t mmio_read16(uintptr_t address)
{
    return *(volatile uint16_t *)address;
}

static uint64_t mmio_read64(uintptr_t address)
{
    return *(volatile uint64_t *)address;
}
#endif

static void transport_init_ops(struct mykernel_virtio_transport *transport);

static uint64_t transport_get_features(void *ctx)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    return (uint64_t)io_inl((uint16_t)(transport->io_base + 0U));
#else
    return (uint64_t)mmio_read32(transport->mmio_base +
                                 VIRTIO_MMIO_DEVICE_FEATURES);
#endif
}

static void transport_set_features(void *ctx, uint64_t features)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    io_outl((uint16_t)(transport->io_base + 4U), (uint32_t)features);
#else
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_GUEST_FEATURES,
                 (uint32_t)features);
#endif
}

static uint8_t transport_get_status(void *ctx)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    return io_inb((uint16_t)(transport->io_base + 18U));
#else
    return (uint8_t)mmio_read32(transport->mmio_base + VIRTIO_MMIO_STATUS);
#endif
}

static void transport_set_status(void *ctx, uint8_t status)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    io_outb((uint16_t)(transport->io_base + 18U), status);
#else
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_STATUS, status);
#endif
}

static bool transport_setup_queue(void *ctx, uint16_t queue, uint16_t size,
                                  uint64_t pa, uint32_t align)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    (void)align;
    io_outw((uint16_t)(transport->io_base + 14U), queue);
    /*
     * Legacy virtio-pci exposes the device-defined queue size as a read-only
     * register. The driver must have sized its memory for exactly this value;
     * silently accepting a mismatch corrupts the used ring layout.
     */
    if ((uint32_t)io_inw((uint16_t)(transport->io_base + 12U)) != size)
        return false;
    io_outl((uint16_t)(transport->io_base + 8U), (uint32_t)(pa >> 12U));
    return true;
#else
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_GUEST_PAGE_SIZE, align);
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_QUEUE_SEL, queue);
    if (mmio_read32(transport->mmio_base + VIRTIO_MMIO_QUEUE_NUM_MAX) < size)
        return false;
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_QUEUE_NUM, size);
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_QUEUE_ALIGN, align);
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_QUEUE_PFN,
                 (uint32_t)(pa >> 12U));
    return true;
#endif
}

static void transport_notify(void *ctx, uint16_t queue)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    io_outw((uint16_t)(transport->io_base + 16U), queue);
#else
    mmio_write32(transport->mmio_base + VIRTIO_MMIO_QUEUE_NOTIFY, queue);
#endif
}

static void transport_ack_interrupt(void *ctx)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    /* Reading the legacy ISR acknowledges and deasserts PCI INTx. */
    (void)io_inb((uint16_t)(transport->io_base + 19U));
#else
    {
        uint32_t status = mmio_read32(transport->mmio_base +
                                      VIRTIO_MMIO_INTERRUPT_STATUS);

        if (status != 0U)
            mmio_write32(transport->mmio_base +
                             VIRTIO_MMIO_INTERRUPT_ACK,
                         status);
    }
#endif
}

static uint8_t transport_read_config8(void *ctx, uint32_t offset)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    return io_inb((uint16_t)(transport->io_base + 20U + offset));
#else
    return mmio_read8(transport->mmio_base + VIRTIO_MMIO_CONFIG + offset);
#endif
}

static uint16_t transport_read_config16(void *ctx, uint32_t offset)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    return io_inw((uint16_t)(transport->io_base + 20U + offset));
#else
    return mmio_read16(transport->mmio_base + VIRTIO_MMIO_CONFIG + offset);
#endif
}

static uint32_t transport_read_config32(void *ctx, uint32_t offset)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    return io_inl((uint16_t)(transport->io_base + 20U + offset));
#else
    return mmio_read32(transport->mmio_base + VIRTIO_MMIO_CONFIG + offset);
#endif
}

static uint64_t transport_read_config64(void *ctx, uint32_t offset)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    uint64_t low = io_inl((uint16_t)(transport->io_base + 20U + offset));
    uint64_t high = io_inl((uint16_t)(transport->io_base + 24U + offset));

    return low | (high << 32);
#else
    return mmio_read64(transport->mmio_base + VIRTIO_MMIO_CONFIG + offset);
#endif
}

static bool transport_irq_request(void *ctx, void (*handler)(void *),
                                  void *arg)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

    return mykernel_virtio_transport_register_irq(
        transport, transport->irq_vector, handler, arg);
}

static void transport_irq_ack(void *ctx)
{
    (void)ctx;
}

static void transport_irq_free(void *ctx)
{
    struct mykernel_virtio_transport *transport =
        (struct mykernel_virtio_transport *)ctx;

#if defined(__x86_64__)
    if (transport->irq_vector != 0U)
        mykernel_irq_register(transport->irq_vector, NULL, NULL);
#else
    (void)transport;
#endif
}

static const struct kd_irq_ops g_transport_irq_ops = {
    .request = transport_irq_request,
    .ack = transport_irq_ack,
    .free = transport_irq_free,
};

static void transport_init_ops(struct mykernel_virtio_transport *transport)
{
    transport->ops.ctx = transport;
    transport->ops.get_features = transport_get_features;
    transport->ops.set_features = transport_set_features;
    transport->ops.get_status = transport_get_status;
    transport->ops.set_status = transport_set_status;
    transport->ops.setup_queue = transport_setup_queue;
    transport->ops.notify = transport_notify;
    transport->ops.ack_interrupt = transport_ack_interrupt;
    transport->ops.read_config8 = transport_read_config8;
    transport->ops.read_config16 = transport_read_config16;
    transport->ops.read_config32 = transport_read_config32;
    transport->ops.read_config64 = transport_read_config64;
}

static bool transport_probe_platform(struct mykernel_virtio_transport *transport,
                                     uint32_t device_id)
{
#if defined(__x86_64__)
    uint32_t pci_device = PCI_DEVICE_VIRTIO_BASE + (device_id - 1U);

    for (uint8_t dev = 0U; dev < 32U; dev++) {
        for (uint8_t fn = 0U; fn < 8U; fn++) {
            uint32_t id = pci_read32(dev, fn, 0x00U);
            uint32_t bar0;

            if ((id & 0xFFFFU) != PCI_VENDOR_VIRTIO ||
                (id >> 16) != pci_device)
                continue;
            pci_write32(dev, fn, 0x04U,
                        pci_read32(dev, fn, 0x04U) | 0x00000005U);
            bar0 = pci_read32(dev, fn, 0x10U);
            if ((bar0 & 1U) == 0U)
                return false;
            {
                uint8_t pin =
                    (uint8_t)((pci_read32(dev, fn, 0x3CU) >> 8) & 0xFFU);

                if (pin < 1U || pin > 4U)
                    return false;
                if (dev < 24U)
                    transport->irq_gsi =
                        20U + (((uint32_t)dev + pin - 1U) & 3U);
                else
                    transport->irq_gsi = 16U + pin - 1U;
            }
            transport->io_base = (uint16_t)(bar0 & ~3U);
            return transport->io_base != 0U;
        }
    }
    return false;
#else
    for (uint32_t i = 0U; i < VIRTIO_MMIO_SLOTS; i++) {
        uintptr_t base = (uintptr_t)km_host_phys_to_virt(
            VIRTIO_MMIO_BASE + (uint64_t)i * VIRTIO_MMIO_STRIDE);
        uint32_t magic = mmio_read32(base + VIRTIO_MMIO_MAGIC_VALUE);
        uint32_t version;
        uint32_t device;

        if (magic != VIRTIO_MMIO_MAGIC)
            continue;
        version = mmio_read32(base + VIRTIO_MMIO_VERSION);
        device = mmio_read32(base + VIRTIO_MMIO_DEVICE_ID);
        if (device != device_id)
            continue;
        if (version != 1U) {
            kb_debug_puts("virtio: unsupported mmio version\n");
            return false;
        }
        transport->irq_spi = 16U + i;
        transport->mmio_base = base;
        return true;
    }
    return false;
#endif
}

bool mykernel_virtio_transport_probe(struct mykernel_virtio_transport *transport,
                                     uint32_t device_id)
{
    if (transport == NULL || device_id == 0U)
        return false;
    if (!transport_probe_platform(transport, device_id))
        return false;
    transport->irq_vector = 0U;
#if defined(__x86_64__)
    if (device_id == KVIRTIO_DEVICE_ID_NET)
        transport->irq_vector = MYKERNEL_IRQ_NET_VECTOR;
    else if (device_id == KVIRTIO_DEVICE_ID_BLOCK)
        transport->irq_vector = MYKERNEL_IRQ_BLOCK_VECTOR;
#endif
    transport->irq.ops = &g_transport_irq_ops;
    transport->irq.ctx = transport;
    transport_init_ops(transport);
    return true;
}

struct kd_irq *mykernel_virtio_transport_irq(
    struct mykernel_virtio_transport *transport)
{
    return transport != NULL ? &transport->irq : NULL;
}

bool mykernel_virtio_transport_register_irq(
    struct mykernel_virtio_transport *transport, uint32_t vector,
    void (*handler)(void *), void *arg)
{
    if (transport == NULL || handler == NULL)
        return false;
#if defined(__x86_64__)
    if (vector == 0U || vector > 0xFFU || transport->irq_gsi >= 24U)
        return false;
    mykernel_irq_register(vector, handler, arg);
    mykernel_ioapic_route(transport->irq_gsi, vector);
    return true;
#else
    (void)vector;
    if (transport->irq_spi >= 960U)
        return false;
    mykernel_gic_enable_spi(transport->irq_spi, true);
    mykernel_irq_register(32U + transport->irq_spi, handler, arg);
    return true;
#endif
}
