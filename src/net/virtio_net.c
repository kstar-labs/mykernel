/*
 * Legacy VirtIO-Net driver for mykernel.
 *
 * Device discovery, legacy PCI/MMIO register access and IRQ routing are in
 * src/virtio/virtio_transport.c. Status/feature negotiation and the split
 * virtqueues come from the kvirtio library. This file keeps the network
 * device semantics: lwIP netif, RX/TX buffers, the worker wakeup and the
 * skb/pbuf TX fast path.
 */
#include "virtio_net.h"

#include "kb.h"

#include "kd_host.h"
#include "klwip.h"
#include "virtio/virtio_transport.h"

#define VIRTIO_NET_F_MAC           (1U << 5)

#define VIRTIO_NET_Q_RX            0U
#define VIRTIO_NET_Q_TX            1U
#define VIRTIO_NET_QUEUE_SIZE      256U
#define VIRTIO_NET_HDR_LEN         10U
#define VIRTIO_NET_FRAME_MAX       1514U
#define VIRTIO_NET_FRAME_MIN       60U
#define VIRTIO_NET_BUF_SIZE        (VIRTIO_NET_HDR_LEN + VIRTIO_NET_FRAME_MAX)

struct virtio_net_buffer {
    uint8_t data[VIRTIO_NET_BUF_SIZE];
    uint64_t dma;
} __attribute__((aligned(16)));

static uint8_t g_rx_queue_mem[KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_NET_QUEUE_SIZE)]
    __attribute__((aligned(KVIRTIO_QUEUE_ALIGN)));
static uint8_t g_tx_queue_mem[KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_NET_QUEUE_SIZE)]
    __attribute__((aligned(KVIRTIO_QUEUE_ALIGN)));
static struct kvirtio_queue g_rx_queue;
static struct kvirtio_queue g_tx_queue;
static struct virtio_net_buffer g_rx_buffers[VIRTIO_NET_QUEUE_SIZE];
static struct virtio_net_buffer g_tx_buffers[VIRTIO_NET_QUEUE_SIZE];
static struct netif g_virtio_netif;
static struct klwip_netif_ops g_virtio_netif_ops;
static struct kvirtio_device g_device;
static struct mykernel_virtio_transport g_transport;
static struct kd_host *g_host;
static struct kd_irq *g_irq;
static struct kd_event *g_irq_event;
static uint64_t g_rx_queue_dma;
static uint64_t g_tx_queue_dma;
static uint32_t g_rx_refill_pending;
static uint32_t g_tx_batch_depth;
static bool g_tx_notify_pending;
static uint8_t g_mac[6];
static bool g_virtio_net_ready;

static void virtio_net_rx_notify_pending(void)
{
    if (g_rx_refill_pending == 0U)
        return;
    g_rx_refill_pending = 0U;
    kvirtio_queue_notify(&g_rx_queue);
}

static int virtio_net_rx_refill(bool notify_batch)
{
    int added = 0;

    for (;;) {
        int id = kvirtio_queue_alloc_desc(&g_rx_queue);
        struct virtio_net_buffer *buffer;

        if (id < 0)
            break;
        buffer = &g_rx_buffers[id];
        g_rx_queue.desc[id].addr = buffer->dma;
        g_rx_queue.desc[id].len = (uint32_t)sizeof(buffer->data);
        g_rx_queue.desc[id].flags = KVIRTIO_DESC_F_WRITE;
        g_rx_queue.desc[id].next = 0U;
        if (!kvirtio_queue_push(&g_rx_queue, (uint16_t)id))
            break;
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
        kvirtio_queue_notify(&g_tx_queue);
    }
}

static void virtio_net_reclaim_tx(void)
{
    struct kvirtio_used_elem used;

    while (kvirtio_queue_pop_used(&g_tx_queue, &used)) {
        if (used.id < VIRTIO_NET_QUEUE_SIZE)
            kvirtio_queue_free_desc(&g_tx_queue, (uint16_t)used.id);
    }
}

static int virtio_net_tx_alloc(void)
{
    virtio_net_reclaim_tx();
    return kvirtio_queue_alloc_desc(&g_tx_queue);
}

static void virtio_net_tx_commit(int id, size_t padded_len)
{
    struct virtio_net_buffer *buffer = &g_tx_buffers[id];

    g_tx_queue.desc[id].addr = buffer->dma;
    g_tx_queue.desc[id].len = (uint32_t)(VIRTIO_NET_HDR_LEN + padded_len);
    g_tx_queue.desc[id].flags = 0U;
    g_tx_queue.desc[id].next = 0U;
    if (!kvirtio_queue_push(&g_tx_queue, (uint16_t)id))
        return;
    if (g_tx_batch_depth == 0U)
        kvirtio_queue_notify(&g_tx_queue);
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
        struct kvirtio_used_elem used;
        uint32_t id;
        uint32_t frame_len;

        if (!kvirtio_queue_pop_used(&g_rx_queue, &used))
            return 0;
        id = used.id;
        if (id >= VIRTIO_NET_QUEUE_SIZE) {
            (void)virtio_net_rx_refill(true);
            continue;
        }
        if (used.len < VIRTIO_NET_HDR_LEN) {
            kvirtio_queue_free_desc(&g_rx_queue, (uint16_t)id);
            (void)virtio_net_rx_refill(true);
            continue;
        }
        frame_len = used.len - VIRTIO_NET_HDR_LEN;
        if (frame_len > sizeof(g_rx_buffers[id].data) - VIRTIO_NET_HDR_LEN)
            frame_len = (uint32_t)sizeof(g_rx_buffers[id].data) -
                        VIRTIO_NET_HDR_LEN;
        if (frame_len > maxlen)
            frame_len = (uint32_t)maxlen;
        klwip_memcpy(frame, g_rx_buffers[id].data + VIRTIO_NET_HDR_LEN,
                     frame_len);
        kvirtio_queue_free_desc(&g_rx_queue, (uint16_t)id);
        (void)virtio_net_rx_refill(true);
        return (int)frame_len;
    }
}

static void virtio_net_irq_handler(void *arg)
{
    (void)arg;
    kd_irq_ack(g_irq);
    kvirtio_device_ack_interrupt(&g_device);
    kd_event_signal(g_irq_event);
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

bool mykernel_virtio_net_init(struct kd_event *irq_event)
{
    uint64_t device_features;
    uint64_t wanted_features;
    struct netif *netif;
    ip4_addr_t ip;
    ip4_addr_t mask;
    ip4_addr_t gw;

    if (g_virtio_net_ready)
        return true;
    g_host = mykernel_kd_host();
    g_irq_event = irq_event;
    if (!mykernel_virtio_transport_probe(&g_transport,
                                         KVIRTIO_DEVICE_ID_NET)) {
        kb_debug_puts("virtio-net: no legacy virtio-net device\n");
        return false;
    }
    if (!kvirtio_device_begin(&g_device, &g_transport.ops,
                              KVIRTIO_DEVICE_ID_NET)) {
        kb_debug_puts("virtio-net: device init failed\n");
        return false;
    }

    device_features = kvirtio_device_features(&g_device);
    wanted_features = KVIRTIO_F_ANY_LAYOUT;
    if ((device_features & KVIRTIO_F_ANY_LAYOUT) == 0U) {
        kb_debug_puts("virtio-net: VIRTIO_F_ANY_LAYOUT missing\n");
        kvirtio_device_fail(&g_device);
        return false;
    }
    if ((device_features & VIRTIO_NET_F_MAC) != 0U)
        wanted_features |= VIRTIO_NET_F_MAC;
    if (!kvirtio_device_negotiate(&g_device, wanted_features)) {
        kb_debug_puts("virtio-net: feature negotiation failed\n");
        return false;
    }

    if ((wanted_features & VIRTIO_NET_F_MAC) != 0U) {
        for (uint32_t i = 0U; i < 6U; i++)
            g_mac[i] = kvirtio_config_read8(&g_device, i);
    } else {
        g_mac[0] = 0x52U;
        g_mac[1] = 0x54U;
        g_mac[2] = 0x00U;
        g_mac[3] = 0x12U;
        g_mac[4] = 0x34U;
        g_mac[5] = 0x56U;
    }

    if (!kvirtio_queue_init(&g_rx_queue, &g_device, VIRTIO_NET_Q_RX,
                            g_rx_queue_mem, VIRTIO_NET_QUEUE_SIZE) ||
        !kvirtio_queue_init(&g_tx_queue, &g_device, VIRTIO_NET_Q_TX,
                            g_tx_queue_mem, VIRTIO_NET_QUEUE_SIZE)) {
        kb_debug_puts("virtio-net: queue init failed\n");
        kvirtio_device_fail(&g_device);
        return false;
    }
    if (!kd_dma_map(g_host, g_rx_queue_mem, sizeof(g_rx_queue_mem),
                    KD_DMA_BIDIRECTIONAL, &g_rx_queue_dma) ||
        !kd_dma_map(g_host, g_tx_queue_mem, sizeof(g_tx_queue_mem),
                    KD_DMA_BIDIRECTIONAL, &g_tx_queue_dma)) {
        kb_debug_puts("virtio-net: queue dma map failed\n");
        kvirtio_device_fail(&g_device);
        return false;
    }
    for (uint32_t i = 0U; i < VIRTIO_NET_QUEUE_SIZE; i++) {
        if (!kd_dma_map(g_host, g_rx_buffers[i].data,
                        sizeof(g_rx_buffers[i].data), KD_DMA_FROM_DEVICE,
                        &g_rx_buffers[i].dma) ||
            !kd_dma_map(g_host, g_tx_buffers[i].data,
                        sizeof(g_tx_buffers[i].data), KD_DMA_TO_DEVICE,
                        &g_tx_buffers[i].dma)) {
            kb_debug_puts("virtio-net: buffer dma map failed\n");
            kvirtio_device_fail(&g_device);
            return false;
        }
    }
    if (!kvirtio_queue_setup(&g_rx_queue, g_rx_queue_dma) ||
        !kvirtio_queue_setup(&g_tx_queue, g_tx_queue_dma)) {
        kb_debug_puts("virtio-net: queue setup failed\n");
        kvirtio_device_fail(&g_device);
        return false;
    }
    if (virtio_net_rx_refill(false) == 0) {
        kb_debug_puts("virtio-net: rx buffer setup failed\n");
        kvirtio_device_fail(&g_device);
        return false;
    }

    /*
     * Arm the platform IRQ path before DRIVER_OK: the device may assert its
     * first interrupt immediately after the queues become active, and an
     * already-high level line must not be left waiting for a later edge.
     */
    g_irq = mykernel_virtio_transport_irq(&g_transport);
    if (!kd_irq_request(g_irq, virtio_net_irq_handler, NULL)) {
        kb_debug_puts("virtio-net: irq setup failed\n");
        kvirtio_device_fail(&g_device);
        return false;
    }

    if (!kvirtio_device_ready(&g_device)) {
        kb_debug_puts("virtio-net: device ready failed\n");
        return false;
    }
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
