/*
 * Legacy VirtIO-Net driver for mykernel.
 *
 * Two transports are supported:
 *   - x86_64 q35: legacy virtio-pci I/O BAR
 *   - AArch64 virt: legacy virtio-mmio
 *
 * The driver uses split virtqueues, negotiates VIRTIO_F_ANY_LAYOUT, and lets
 * the klwip netif helper drive the lwIP Ethernet interface.  Legacy INTx/SPI
 * interrupts wake the klwip network worker, which also polls RX/TX and lwIP
 * timers.
 */
#include "virtio_net.h"

#include "irq.h"
#include "kb.h"
#include "km.h"

#include "klwip.h"
#include "klwip_port.h"
#if defined(__x86_64__)
#include "ioapic.h"
#else
#include "gic.h"
#endif

#define VIRTIO_DEVICE_ID_NET       1U
#define VIRTIO_NET_F_MAC           (1U << 5)
#define VIRTIO_F_ANY_LAYOUT        (1U << 27)

#define VIRTIO_STATUS_ACK          (1U << 0)
#define VIRTIO_STATUS_DRIVER       (1U << 1)
#define VIRTIO_STATUS_DRIVER_OK    (1U << 2)
#define VIRTIO_STATUS_FAILED       (1U << 7)

#define VIRTIO_NET_Q_RX            0U
#define VIRTIO_NET_Q_TX            1U
#define VIRTIO_NET_QUEUE_SIZE      256U
#define VIRTIO_NET_HDR_LEN         10U
#define VIRTIO_NET_FRAME_MAX       1514U
#define VIRTIO_NET_FRAME_MIN       60U
#define VIRTIO_NET_BUF_SIZE        (VIRTIO_NET_HDR_LEN + VIRTIO_NET_FRAME_MAX)
#define VIRTIO_QUEUE_ALIGN         4096U

#define VRING_DESC_F_NEXT          1U
#define VRING_DESC_F_WRITE         2U

#if defined(__x86_64__)
#define PCI_CONFIG_ADDRESS         0xCF8U
#define PCI_CONFIG_DATA            0xCFCU
#define PCI_VENDOR_VIRTIO          0x1AF4U
#define PCI_DEVICE_VIRTIO_NET      0x1000U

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

static uint16_t g_virtio_io;
static uint32_t g_virtio_irq_gsi;
#elif defined(__aarch64__)
#define VIRTIO_MMIO_MAGIC          0x74726976U
#define VIRTIO_MMIO_BASE           0x0A000000ULL
#define VIRTIO_MMIO_STRIDE         0x200ULL
#define VIRTIO_MMIO_SLOTS          32U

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

static uintptr_t g_virtio_mmio;
static uint32_t g_virtio_irq_spi;
#else
#error "virtio_net: unsupported architecture"
#endif

struct virtq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct virtq_avail {
    uint16_t flags;
    volatile uint16_t idx;
    uint16_t ring[VIRTIO_NET_QUEUE_SIZE];
};

struct virtq_used_elem {
    uint32_t id;
    uint32_t len;
};

struct virtq_used {
    volatile uint16_t flags;
    volatile uint16_t idx;
    struct virtq_used_elem ring[VIRTIO_NET_QUEUE_SIZE];
};

#define VIRTIO_USED_OFFSET \
    ((sizeof(struct virtq_desc) * VIRTIO_NET_QUEUE_SIZE + \
      sizeof(struct virtq_avail) + VIRTIO_QUEUE_ALIGN - 1U) & \
     ~(VIRTIO_QUEUE_ALIGN - 1U))

struct virtio_queue {
    struct virtq_desc desc[VIRTIO_NET_QUEUE_SIZE];
    struct virtq_avail avail;
    uint8_t pad[VIRTIO_USED_OFFSET - sizeof(struct virtq_desc) *
                    VIRTIO_NET_QUEUE_SIZE - sizeof(struct virtq_avail)];
    struct virtq_used used;
} __attribute__((aligned(VIRTIO_QUEUE_ALIGN)));

_Static_assert(__builtin_offsetof(struct virtio_queue, used) ==
                   VIRTIO_USED_OFFSET,
               "virtio used ring must start on a 4 KiB boundary");

struct virtio_net_buffer {
    uint8_t data[VIRTIO_NET_BUF_SIZE];
} __attribute__((aligned(16)));

static struct virtio_queue g_rx_queue;
static struct virtio_queue g_tx_queue;
static struct virtio_net_buffer g_rx_buffers[VIRTIO_NET_QUEUE_SIZE];
static struct virtio_net_buffer g_tx_buffers[VIRTIO_NET_QUEUE_SIZE];
static struct netif g_virtio_netif;
static struct klwip_netif_ops g_virtio_netif_ops;
static uint16_t g_rx_free_head = VIRTIO_NET_QUEUE_SIZE;
static uint16_t g_tx_free_head = VIRTIO_NET_QUEUE_SIZE;
static uint16_t g_rx_last_used;
static uint16_t g_tx_last_used;
static uint32_t g_rx_refill_pending;
static uint32_t g_tx_batch_depth;
static bool g_tx_notify_pending;
static uint8_t g_mac[6];
static bool g_virtio_net_ready;

static void virtio_mb(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#if defined(__aarch64__)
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
#endif

static bool virtio_transport_probe(void)
{
#if defined(__x86_64__)
    for (uint8_t dev = 0U; dev < 32U; dev++) {
        for (uint8_t fn = 0U; fn < 8U; fn++) {
            uint32_t id = pci_read32(dev, fn, 0x00U);
            uint32_t bar0;

            if ((id & 0xFFFFU) != PCI_VENDOR_VIRTIO ||
                (id >> 16) != PCI_DEVICE_VIRTIO_NET)
                continue;
            pci_write32(dev, fn, 0x04U,
                        pci_read32(dev, fn, 0x04U) | 0x00000005U);
            bar0 = pci_read32(dev, fn, 0x10U);
            if ((bar0 & 1U) == 0U)
                return false;
            {
                uint8_t pin = (uint8_t)((pci_read32(dev, fn, 0x3CU) >> 8) & 0xFFU);

                if (pin < 1U || pin > 4U)
                    return false;
                if (dev < 24U)
                    g_virtio_irq_gsi = 20U +
                                       (((uint32_t)dev + pin - 1U) & 3U);
                else
                    g_virtio_irq_gsi = 16U + pin - 1U;
            }
            g_virtio_io = (uint16_t)(bar0 & ~3U);
            return g_virtio_io != 0U;
        }
    }
    return false;
#else
    for (uint32_t i = 0U; i < VIRTIO_MMIO_SLOTS; i++) {
        uintptr_t base = (uintptr_t)km_host_phys_to_virt(
            VIRTIO_MMIO_BASE + (uint64_t)i * VIRTIO_MMIO_STRIDE);
        uint32_t magic = mmio_read32(base);
        uint32_t version;
        uint32_t device;

        if (magic != VIRTIO_MMIO_MAGIC)
            continue;
        version = mmio_read32(base + VIRTIO_MMIO_VERSION);
        device = mmio_read32(base + VIRTIO_MMIO_DEVICE_ID);
        if (device != VIRTIO_DEVICE_ID_NET)
            continue;
        if (version != 1U) {
            kb_debug_puts("virtio-net: unsupported mmio version\n");
            return false;
        }
        g_virtio_irq_spi = 16U + i;
        g_virtio_mmio = base;
        return true;
    }
    return false;
#endif
}

static void virtio_set_status(uint8_t status)
{
#if defined(__x86_64__)
    io_outb((uint16_t)(g_virtio_io + 18U), status);
#else
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_STATUS, status);
#endif
}

static uint32_t virtio_read_features(void)
{
#if defined(__x86_64__)
    return io_inl((uint16_t)(g_virtio_io + 0U));
#else
    return mmio_read32(g_virtio_mmio + VIRTIO_MMIO_DEVICE_FEATURES);
#endif
}

static void virtio_write_features(uint32_t features)
{
#if defined(__x86_64__)
    io_outl((uint16_t)(g_virtio_io + 4U), features);
#else
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_GUEST_FEATURES, features);
#endif
}

static void virtio_set_guest_page_size(void)
{
#if defined(__aarch64__)
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_GUEST_PAGE_SIZE,
                 VIRTIO_QUEUE_ALIGN);
#endif
}

static void virtio_queue_select(uint16_t queue)
{
#if defined(__x86_64__)
    io_outw((uint16_t)(g_virtio_io + 14U), queue);
#else
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_QUEUE_SEL, queue);
#endif
}

static uint32_t virtio_queue_max(void)
{
#if defined(__x86_64__)
    return io_inw((uint16_t)(g_virtio_io + 12U));
#else
    return mmio_read32(g_virtio_mmio + VIRTIO_MMIO_QUEUE_NUM_MAX);
#endif
}

static void virtio_queue_set_size(uint16_t size)
{
#if defined(__x86_64__)
    io_outw((uint16_t)(g_virtio_io + 12U), size);
#else
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_QUEUE_NUM, size);
#endif
}

static void virtio_queue_set_align(void)
{
#if defined(__aarch64__)
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_QUEUE_ALIGN, VIRTIO_QUEUE_ALIGN);
#endif
}

static void virtio_queue_set_pfn(uint32_t pfn)
{
#if defined(__x86_64__)
    io_outl((uint16_t)(g_virtio_io + 8U), pfn);
#else
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_QUEUE_PFN, pfn);
#endif
}

static void virtio_queue_notify(uint16_t queue)
{
#if defined(__x86_64__)
    io_outw((uint16_t)(g_virtio_io + 16U), queue);
#else
    mmio_write32(g_virtio_mmio + VIRTIO_MMIO_QUEUE_NOTIFY, queue);
#endif
}

static void virtio_read_mac(uint8_t mac[6])
{
#if defined(__x86_64__)
    for (uint32_t i = 0U; i < 6U; i++)
        mac[i] = io_inb((uint16_t)(g_virtio_io + 20U + i));
#else
    for (uint32_t i = 0U; i < 6U; i++)
        mac[i] = mmio_read8(g_virtio_mmio + VIRTIO_MMIO_CONFIG + i);
#endif
}

static void virtqueue_init(struct virtio_queue *queue, uint16_t *free_head)
{
    klwip_memset(queue, 0, sizeof(*queue));
    for (uint32_t i = 0U; i < VIRTIO_NET_QUEUE_SIZE; i++) {
        queue->desc[i].flags = (i + 1U < VIRTIO_NET_QUEUE_SIZE)
                                   ? VRING_DESC_F_NEXT
                                   : 0U;
        queue->desc[i].next = (uint16_t)(i + 1U);
    }
    *free_head = 0U;
}

static int virtqueue_alloc_desc(struct virtio_queue *queue, uint16_t *free_head)
{
    uint16_t id = *free_head;

    if (id >= VIRTIO_NET_QUEUE_SIZE)
        return -1;
    if ((queue->desc[id].flags & VRING_DESC_F_NEXT) != 0U)
        *free_head = queue->desc[id].next;
    else
        *free_head = VIRTIO_NET_QUEUE_SIZE;
    queue->desc[id].addr = 0U;
    queue->desc[id].len = 0U;
    queue->desc[id].flags = 0U;
    queue->desc[id].next = 0U;
    return (int)id;
}

static void virtqueue_free_desc(struct virtio_queue *queue, uint16_t *free_head,
                                uint16_t id)
{
    if (id >= VIRTIO_NET_QUEUE_SIZE)
        return;
    queue->desc[id].addr = 0U;
    queue->desc[id].len = 0U;
    queue->desc[id].next = *free_head;
    queue->desc[id].flags = (*free_head < VIRTIO_NET_QUEUE_SIZE)
                                ? VRING_DESC_F_NEXT
                                : 0U;
    *free_head = id;
}

static void virtqueue_push(struct virtio_queue *queue, uint16_t id)
{
    uint16_t idx = queue->avail.idx;

    queue->avail.ring[idx % VIRTIO_NET_QUEUE_SIZE] = id;
    virtio_mb();
    queue->avail.idx = (uint16_t)(idx + 1U);
    virtio_mb();
}

static bool virtqueue_pop_used(struct virtio_queue *queue, uint16_t *last_used,
                               uint16_t *id, uint32_t *len)
{
    struct virtq_used_elem elem;

    virtio_mb();
    if (queue->used.idx == *last_used)
        return false;
    elem = queue->used.ring[*last_used % VIRTIO_NET_QUEUE_SIZE];
    *last_used = (uint16_t)(*last_used + 1U);
    *id = (uint16_t)elem.id;
    *len = elem.len;
    return true;
}

static bool virtio_queue_setup(uint16_t queue_index, struct virtio_queue *queue)
{
    uint64_t pa;

    virtio_queue_select(queue_index);
    if (virtio_queue_max() < VIRTIO_NET_QUEUE_SIZE)
        return false;
    virtio_queue_set_size(VIRTIO_NET_QUEUE_SIZE);
    virtio_queue_set_align();
    pa = km_host_virt_to_phys(queue);
    if ((pa & (VIRTIO_QUEUE_ALIGN - 1U)) != 0U)
        return false;
    virtio_queue_set_pfn((uint32_t)(pa >> 12U));
    return true;
}

static void virtio_net_rx_notify_pending(void)
{
    if (g_rx_refill_pending == 0U)
        return;
    g_rx_refill_pending = 0U;
    virtio_queue_notify(VIRTIO_NET_Q_RX);
}

static int virtio_net_rx_refill(bool notify_batch)
{
    int added = 0;

    for (;;) {
        int id = virtqueue_alloc_desc(&g_rx_queue, &g_rx_free_head);
        struct virtio_net_buffer *buffer;

        if (id < 0)
            break;
        buffer = &g_rx_buffers[id];
        g_rx_queue.desc[id].addr = km_host_virt_to_phys(buffer->data);
        g_rx_queue.desc[id].len = (uint32_t)sizeof(buffer->data);
        g_rx_queue.desc[id].flags = VRING_DESC_F_WRITE;
        g_rx_queue.desc[id].next = 0U;
        virtqueue_push(&g_rx_queue, (uint16_t)id);
        added++;
    }
    if (added != 0) {
        g_rx_refill_pending += (uint32_t)added;
        if (notify_batch && g_rx_refill_pending >= 32U)
            virtio_net_rx_notify_pending();
    }
    return added;
}

void mykernel_virtio_net_batch_begin(void)
{
    g_tx_batch_depth++;
}

void mykernel_virtio_net_batch_end(void)
{
    if (g_tx_batch_depth == 0U)
        return;
    g_tx_batch_depth--;
    if (g_tx_batch_depth == 0U && g_tx_notify_pending) {
        g_tx_notify_pending = false;
        virtio_queue_notify(VIRTIO_NET_Q_TX);
    }
}

static void virtio_net_reclaim_tx(void)
{
    uint16_t id;
    uint32_t len;

    while (virtqueue_pop_used(&g_tx_queue, &g_tx_last_used, &id, &len)) {
        uint16_t frame_id = 0U;
        bool has_frame = false;

        (void)len;
        if (id < VIRTIO_NET_QUEUE_SIZE &&
            (g_tx_queue.desc[id].flags & VRING_DESC_F_NEXT) != 0U) {
            frame_id = g_tx_queue.desc[id].next;
            has_frame = frame_id < VIRTIO_NET_QUEUE_SIZE;
        }
        if (id < VIRTIO_NET_QUEUE_SIZE)
            virtqueue_free_desc(&g_tx_queue, &g_tx_free_head, id);
        if (has_frame)
            virtqueue_free_desc(&g_tx_queue, &g_tx_free_head, frame_id);
    }
}

static int virtio_net_tx_alloc(void)
{
    int id;

    virtio_net_reclaim_tx();
    id = virtqueue_alloc_desc(&g_tx_queue, &g_tx_free_head);
    return id;
}

static void virtio_net_tx_commit(int id, size_t padded_len)
{
    struct virtio_net_buffer *buffer = &g_tx_buffers[id];

    g_tx_queue.desc[id].addr = km_host_virt_to_phys(buffer->data);
    g_tx_queue.desc[id].len = (uint32_t)(VIRTIO_NET_HDR_LEN + padded_len);
    g_tx_queue.desc[id].flags = 0U;
    g_tx_queue.desc[id].next = 0U;
    virtqueue_push(&g_tx_queue, (uint16_t)id);
    if (g_tx_batch_depth == 0U)
        virtio_queue_notify(VIRTIO_NET_Q_TX);
    else
        g_tx_notify_pending = true;
}

static int virtio_net_send(void *ctx, const uint8_t *frame, size_t len)
{
    int id;
    size_t padded_len;
    struct virtio_net_buffer *buffer;

    (void)ctx;
    if (!g_virtio_net_ready || frame == NULL ||
        len > VIRTIO_NET_FRAME_MAX)
        return -1;
    id = virtio_net_tx_alloc();
    if (id < 0)
        return -1;
    buffer = &g_tx_buffers[id];
    padded_len = len < VIRTIO_NET_FRAME_MIN ? VIRTIO_NET_FRAME_MIN : len;
    klwip_memset(buffer->data, 0, VIRTIO_NET_HDR_LEN + padded_len);
    if (len != 0U)
        klwip_memcpy(buffer->data + VIRTIO_NET_HDR_LEN, frame, len);
    virtio_net_tx_commit(id, padded_len);
    return 0;
}

static err_t virtio_net_linkoutput(struct netif *netif, struct pbuf *p)
{
    int id;
    size_t padded_len;
    struct virtio_net_buffer *buffer;

    if (netif == NULL || p == NULL)
        return ERR_IF;
    if (!g_virtio_net_ready || p->tot_len > VIRTIO_NET_FRAME_MAX)
        return ERR_BUF;
    id = virtio_net_tx_alloc();
    if (id < 0)
        return ERR_IF;
    buffer = &g_tx_buffers[id];
    padded_len = p->tot_len < VIRTIO_NET_FRAME_MIN
                     ? VIRTIO_NET_FRAME_MIN
                     : p->tot_len;
    klwip_memset(buffer->data, 0, VIRTIO_NET_HDR_LEN + padded_len);
    (void)pbuf_copy_partial(p, buffer->data + VIRTIO_NET_HDR_LEN,
                            p->tot_len, 0U);
    virtio_net_tx_commit(id, padded_len);
    MIB2_STATS_NETIF_ADD(netif, ifoutoctets, p->tot_len);
    MIB2_STATS_NETIF_INC(netif, ifoutucastpkts);
    return ERR_OK;
}

static int virtio_net_recv(void *ctx, uint8_t *frame, size_t maxlen)
{
    (void)ctx;
    if (!g_virtio_net_ready || frame == NULL || maxlen == 0U)
        return 0;

    for (;;) {
        uint16_t id;
        uint32_t used_len;
        uint32_t frame_len;

        if (!virtqueue_pop_used(&g_rx_queue, &g_rx_last_used, &id,
                                &used_len))
            return 0;
        if (id >= VIRTIO_NET_QUEUE_SIZE) {
            (void)virtio_net_rx_refill(true);
            continue;
        }
        if (used_len < VIRTIO_NET_HDR_LEN) {
            virtqueue_free_desc(&g_rx_queue, &g_rx_free_head, id);
            (void)virtio_net_rx_refill(true);
            continue;
        }
        frame_len = used_len - VIRTIO_NET_HDR_LEN;
        if (frame_len > sizeof(g_rx_buffers[id].data) - VIRTIO_NET_HDR_LEN)
            frame_len = (uint32_t)sizeof(g_rx_buffers[id].data) -
                        VIRTIO_NET_HDR_LEN;
        if (frame_len > maxlen)
            frame_len = (uint32_t)maxlen;
        klwip_memcpy(frame, g_rx_buffers[id].data + VIRTIO_NET_HDR_LEN,
                     frame_len);
        virtqueue_free_desc(&g_rx_queue, &g_rx_free_head, id);
        (void)virtio_net_rx_refill(true);
        return (int)frame_len;
    }
}

static void virtio_net_irq_handler(void *arg)
{
    (void)arg;
#if defined(__x86_64__)
    /* Reading the legacy ISR acknowledges and deasserts the PCI INTx line. */
    (void)io_inb((uint16_t)(g_virtio_io + 19U));
#else
    {
        uint32_t status = mmio_read32(g_virtio_mmio +
                                      VIRTIO_MMIO_INTERRUPT_STATUS);

        if (status != 0U)
            mmio_write32(g_virtio_mmio + VIRTIO_MMIO_INTERRUPT_ACK,
                         status);
    }
#endif
    mykernel_klwip_irq();
}

static void virtio_net_log_mac(void)
{
    static const char hex[] = "0123456789abcdef";
    char text[18];
    uint32_t pos = 0U;

    for (uint32_t i = 0U; i < 6U; i++) {
        if (i != 0U)
            text[pos++] = ':';
        text[pos++] = hex[g_mac[i] >> 4];
        text[pos++] = hex[g_mac[i] & 0x0FU];
    }
    text[pos] = '\0';
    kb_debug_puts("virtio-net: mac=");
    kb_debug_puts(text);
    kb_debug_puts(" ip=10.0.2.15/24\n");
}

bool mykernel_virtio_net_init(void)
{
    uint32_t device_features;
    uint32_t wanted_features;
    struct netif *netif;
    ip4_addr_t ip;
    ip4_addr_t mask;
    ip4_addr_t gw;

    if (g_virtio_net_ready)
        return true;
    if (!virtio_transport_probe()) {
        kb_debug_puts("virtio-net: no legacy virtio-net device\n");
        return false;
    }

    virtio_set_status(0U);
    virtio_set_status(VIRTIO_STATUS_ACK);
    virtio_set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);
    device_features = virtio_read_features();
    wanted_features = VIRTIO_F_ANY_LAYOUT;
    if ((device_features & VIRTIO_F_ANY_LAYOUT) == 0U) {
        kb_debug_puts("virtio-net: VIRTIO_F_ANY_LAYOUT missing\n");
        virtio_set_status(VIRTIO_STATUS_FAILED);
        return false;
    }
    if ((device_features & VIRTIO_NET_F_MAC) != 0U)
        wanted_features |= VIRTIO_NET_F_MAC;
    virtio_write_features(wanted_features);
    virtio_set_guest_page_size();

    if ((wanted_features & VIRTIO_NET_F_MAC) != 0U) {
        virtio_read_mac(g_mac);
    } else {
        g_mac[0] = 0x52U;
        g_mac[1] = 0x54U;
        g_mac[2] = 0x00U;
        g_mac[3] = 0x12U;
        g_mac[4] = 0x34U;
        g_mac[5] = 0x56U;
    }

    virtqueue_init(&g_rx_queue, &g_rx_free_head);
    virtqueue_init(&g_tx_queue, &g_tx_free_head);
    g_rx_last_used = 0U;
    g_tx_last_used = 0U;
    if (!virtio_queue_setup(VIRTIO_NET_Q_RX, &g_rx_queue) ||
        !virtio_queue_setup(VIRTIO_NET_Q_TX, &g_tx_queue)) {
        kb_debug_puts("virtio-net: queue setup failed\n");
        virtio_set_status(VIRTIO_STATUS_FAILED);
        return false;
    }
    if (virtio_net_rx_refill(false) == 0) {
        kb_debug_puts("virtio-net: rx buffer setup failed\n");
        virtio_set_status(VIRTIO_STATUS_FAILED);
        return false;
    }

    /*
     * Arm the platform IRQ path before DRIVER_OK: the device may assert its
     * first interrupt immediately after the queues become active, and an
     * already-high level line must not be left waiting for a later edge.
     */
#if defined(__x86_64__)
    mykernel_irq_register(MYKERNEL_IRQ_NET_VECTOR, virtio_net_irq_handler,
                          NULL);
    mykernel_ioapic_route(g_virtio_irq_gsi, MYKERNEL_IRQ_NET_VECTOR);
#else
    mykernel_gic_enable_spi(g_virtio_irq_spi, true);
    mykernel_irq_register(32U + g_virtio_irq_spi, virtio_net_irq_handler,
                          NULL);
#endif

    virtio_set_status(VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                      VIRTIO_STATUS_DRIVER_OK);
    virtio_net_rx_notify_pending();
    g_virtio_net_ready = true;

    g_virtio_netif_ops.ctx = NULL;
    g_virtio_netif_ops.name[0] = 'v';
    g_virtio_netif_ops.name[1] = 'n';
    klwip_memcpy(g_virtio_netif_ops.mac, g_mac, sizeof(g_mac));
    g_virtio_netif_ops.mtu = 1500U;
    g_virtio_netif_ops.send = virtio_net_send;
    g_virtio_netif_ops.recv = virtio_net_recv;
    g_virtio_netif_ops.rx_pending = NULL;

    IP4_ADDR(&ip, 10, 0, 2, 15);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gw, 10, 0, 2, 2);
    netif = klwip_netif_add(&g_virtio_netif, &ip, &mask, &gw,
                            &g_virtio_netif_ops);
    if (netif == NULL) {
        kb_debug_puts("virtio-net: netif registration failed\n");
        g_virtio_net_ready = false;
        return false;
    }
    /* Bypass the klwip helper's temporary frame buffer: copy pbufs straight
     * into the virtio TX buffer, removing one full-frame memcpy per packet. */
    netif->linkoutput = virtio_net_linkoutput;
    netif_set_default(netif);
    netif_set_up(netif);
    virtio_net_log_mac();
    return true;
}

uint32_t mykernel_virtio_net_poll_rx(void)
{
    uint32_t delivered;

    if (!g_virtio_net_ready)
        return 0U;
    virtio_net_reclaim_tx();
    delivered = klwip_netif_poll_rx(&g_virtio_netif);
    virtio_net_rx_notify_pending();
    return delivered;
}
