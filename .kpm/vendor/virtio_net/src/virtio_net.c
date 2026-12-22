/*
 * Legacy VirtIO-Net driver.
 *
 * The driver depends only on kd and kvirtio. It finds a virtio-net device
 * through the kvirtio bus, owns the virtqueue and DMA buffers, and publishes a
 * kd_netdev class device. lwIP, the network worker and all socket policy stay
 * outside the driver in the host class backend.
 */
#include "virtio_net.h"

#include "kd.h"
#include "kvirtio.h"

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
};

struct virtio_net_state {
    struct kd_host *host;
    struct kd_device *kd_dev;
    struct kvirtio_device *vdev;
    struct kd_irq *irq;
    struct kd_event *irq_event;
    struct kd_netdev netdev;

    struct kvirtio_queue rx_queue;
    struct kvirtio_queue tx_queue;
    void *rx_queue_mem;
    void *tx_queue_mem;
    uint64_t rx_queue_dma;
    uint64_t tx_queue_dma;

    struct virtio_net_buffer *rx_buffers;
    struct virtio_net_buffer *tx_buffers;
    uint64_t rx_buffers_dma;
    uint64_t tx_buffers_dma;

    uint32_t rx_refill_pending;
    uint32_t tx_batch_depth;
    bool tx_notify_pending;
    bool irq_requested;
    bool ready;
    bool in_use;
};

static struct virtio_net_state g_vnet;

static void vnet_memset(void *dst, uint8_t value, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    size_t i;

    for (i = 0U; i < n; i++)
        p[i] = value;
}

static void vnet_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;

    for (i = 0U; i < n; i++)
        d[i] = s[i];
}

static uint64_t vnet_buffer_dma(uint64_t base, uint32_t id)
{
    return base + (uint64_t)id * (uint64_t)sizeof(struct virtio_net_buffer);
}

static void vnet_rx_notify_pending(struct virtio_net_state *state)
{
    if (state->rx_refill_pending == 0U)
        return;
    state->rx_refill_pending = 0U;
    kvirtio_queue_notify(&state->rx_queue);
}

static int vnet_rx_refill(struct virtio_net_state *state, bool notify_batch)
{
    int added = 0;

    for (;;) {
        int id = kvirtio_queue_alloc_desc(&state->rx_queue);

        if (id < 0)
            break;
        state->rx_queue.desc[id].addr =
            vnet_buffer_dma(state->rx_buffers_dma, (uint32_t)id);
        state->rx_queue.desc[id].len =
            (uint32_t)sizeof(state->rx_buffers[id].data);
        state->rx_queue.desc[id].flags = KVIRTIO_DESC_F_WRITE;
        state->rx_queue.desc[id].next = 0U;
        if (!kvirtio_queue_push(&state->rx_queue, (uint16_t)id))
            break;
        added++;
    }
    if (added != 0) {
        state->rx_refill_pending += (uint32_t)added;
        if (notify_batch && state->rx_refill_pending >= 32U)
            vnet_rx_notify_pending(state);
    }
    return added;
}

static void vnet_reclaim_tx(struct virtio_net_state *state)
{
    struct kvirtio_used_elem used;

    while (kvirtio_queue_pop_used(&state->tx_queue, &used)) {
        if (used.id < VIRTIO_NET_QUEUE_SIZE)
            kvirtio_queue_free_desc(&state->tx_queue, (uint16_t)used.id);
    }
}

static int vnet_tx_alloc(struct virtio_net_state *state)
{
    vnet_reclaim_tx(state);
    return kvirtio_queue_alloc_desc(&state->tx_queue);
}

static int vnet_tx_commit(struct virtio_net_state *state, int id,
                          size_t padded_len)
{
    state->tx_queue.desc[id].addr =
        vnet_buffer_dma(state->tx_buffers_dma, (uint32_t)id);
    state->tx_queue.desc[id].len = (uint32_t)(VIRTIO_NET_HDR_LEN + padded_len);
    state->tx_queue.desc[id].flags = 0U;
    state->tx_queue.desc[id].next = 0U;
    if (!kvirtio_queue_push(&state->tx_queue, (uint16_t)id)) {
        kvirtio_queue_free_desc(&state->tx_queue, (uint16_t)id);
        return -KD_EIO;
    }
    if (state->tx_batch_depth == 0U)
        kvirtio_queue_notify(&state->tx_queue);
    else
        state->tx_notify_pending = true;
    return 0;
}

static int vnet_tx(void *ctx, const struct kd_net_segment *segments,
                   size_t segment_count, size_t total_len)
{
    struct virtio_net_state *state = ctx;
    struct virtio_net_buffer *buffer;
    size_t padded_len;
    size_t offset;
    int id;

    if (state == NULL || !state->ready)
        return -KD_ENODEV;
    if (total_len > VIRTIO_NET_FRAME_MAX)
        return -KD_EINVAL;
    id = vnet_tx_alloc(state);
    if (id < 0)
        return -KD_EIO;
    buffer = &state->tx_buffers[id];
    padded_len = total_len < VIRTIO_NET_FRAME_MIN
                     ? VIRTIO_NET_FRAME_MIN
                     : total_len;
    vnet_memset(buffer->data, 0, VIRTIO_NET_HDR_LEN + padded_len);
    offset = VIRTIO_NET_HDR_LEN;
    for (size_t i = 0U; i < segment_count; i++) {
        if (segments[i].len == 0U)
            continue;
        if (segments[i].data == NULL ||
            segments[i].len > sizeof(buffer->data) - offset) {
            kvirtio_queue_free_desc(&state->tx_queue, (uint16_t)id);
            return -KD_EINVAL;
        }
        vnet_memcpy(buffer->data + offset, segments[i].data,
                    segments[i].len);
        offset += segments[i].len;
    }
    return vnet_tx_commit(state, id, padded_len);
}

static int vnet_poll_rx(void *ctx, uint8_t *frame, size_t maxlen)
{
    struct virtio_net_state *state = ctx;

    if (state == NULL || !state->ready || frame == NULL || maxlen == 0U)
        return 0;

    for (;;) {
        struct kvirtio_used_elem used;
        uint32_t id;
        uint32_t frame_len;

        if (!kvirtio_queue_pop_used(&state->rx_queue, &used))
            return 0;
        id = used.id;
        if (id >= VIRTIO_NET_QUEUE_SIZE) {
            (void)vnet_rx_refill(state, true);
            continue;
        }
        if (used.len < VIRTIO_NET_HDR_LEN) {
            kvirtio_queue_free_desc(&state->rx_queue, (uint16_t)id);
            (void)vnet_rx_refill(state, true);
            continue;
        }
        frame_len = used.len - VIRTIO_NET_HDR_LEN;
        if (frame_len > sizeof(state->rx_buffers[id].data) -
                            VIRTIO_NET_HDR_LEN)
            frame_len = (uint32_t)sizeof(state->rx_buffers[id].data) -
                        VIRTIO_NET_HDR_LEN;
        if (frame_len > maxlen)
            frame_len = (uint32_t)maxlen;
        vnet_memcpy(frame, state->rx_buffers[id].data + VIRTIO_NET_HDR_LEN,
                    frame_len);
        kvirtio_queue_free_desc(&state->rx_queue, (uint16_t)id);
        (void)vnet_rx_refill(state, true);
        return (int)frame_len;
    }
}

static void vnet_poll_done(void *ctx)
{
    struct virtio_net_state *state = ctx;

    if (state == NULL || !state->ready)
        return;
    vnet_reclaim_tx(state);
    vnet_rx_notify_pending(state);
}

static void vnet_tx_batch_begin(void *ctx)
{
    struct virtio_net_state *state = ctx;

    if (state != NULL)
        state->tx_batch_depth++;
}

static void vnet_tx_batch_end(void *ctx)
{
    struct virtio_net_state *state = ctx;

    if (state == NULL || state->tx_batch_depth == 0U)
        return;
    state->tx_batch_depth--;
    if (state->tx_batch_depth == 0U && state->tx_notify_pending) {
        state->tx_notify_pending = false;
        kvirtio_queue_notify(&state->tx_queue);
    }
}

static const struct kd_netdev_ops g_vnet_ops = {
    .tx = vnet_tx,
    .poll_rx = vnet_poll_rx,
    .poll_done = vnet_poll_done,
    .tx_batch_begin = vnet_tx_batch_begin,
    .tx_batch_end = vnet_tx_batch_end,
};

static void vnet_irq_handler(void *arg)
{
    struct virtio_net_state *state = arg;

    if (state == NULL)
        return;
    kd_irq_ack(state->irq);
    kvirtio_device_ack_interrupt(state->vdev);
    kd_event_signal(state->irq_event);
}

static void vnet_cleanup(struct virtio_net_state *state)
{
    struct kd_host *host;

    if (state == NULL)
        return;
    host = state->host;
    if (state->netdev.registered)
        kd_netdev_unregister(&state->netdev);
    if (state->irq_requested && state->irq != NULL) {
        kd_irq_free(state->irq);
        state->irq_requested = false;
    }
    if (state->vdev != NULL) {
        kvirtio_device_reset(state->vdev);
        state->vdev = NULL;
    }
    if (state->irq_event != NULL) {
        kd_event_destroy(state->irq_event);
        state->irq_event = NULL;
    }
    if (state->rx_queue_mem != NULL) {
        kd_dma_free(host, state->rx_queue_mem, state->rx_queue_dma,
                    KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_NET_QUEUE_SIZE));
        state->rx_queue_mem = NULL;
    }
    if (state->tx_queue_mem != NULL) {
        kd_dma_free(host, state->tx_queue_mem, state->tx_queue_dma,
                    KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_NET_QUEUE_SIZE));
        state->tx_queue_mem = NULL;
    }
    if (state->rx_buffers != NULL) {
        kd_dma_free(host, state->rx_buffers, state->rx_buffers_dma,
                    sizeof(*state->rx_buffers) * VIRTIO_NET_QUEUE_SIZE);
        state->rx_buffers = NULL;
    }
    if (state->tx_buffers != NULL) {
        kd_dma_free(host, state->tx_buffers, state->tx_buffers_dma,
                    sizeof(*state->tx_buffers) * VIRTIO_NET_QUEUE_SIZE);
        state->tx_buffers = NULL;
    }
    state->netdev.irq_event = NULL;
    state->ready = false;
    state->in_use = false;
}

static bool vnet_match(const struct kd_device *dev,
                       const struct kd_driver *drv)
{
    struct kvirtio_device *vdev;
    (void)drv;

    vdev = kvirtio_device_from_kd((struct kd_device *)dev);
    return vdev != NULL && vdev->device_id == KVIRTIO_DEVICE_ID_NET;
}

static int vnet_probe(struct kd_device *dev, const struct kd_driver *drv)
{
    struct virtio_net_state *state = &g_vnet;
    struct kvirtio_device *vdev;
    struct kd_host *host;
    uint64_t device_features;
    uint64_t wanted_features;
    (void)drv;

    vdev = kvirtio_device_from_kd(dev);
    if (vdev == NULL || dev->irq == NULL)
        return -KD_ENODEV;
    if (state->in_use)
        return -KD_EBUSY;

    state->in_use = true;
    state->host = dev->host;
    state->kd_dev = dev;
    state->vdev = vdev;
    state->irq = dev->irq;
    state->rx_refill_pending = 0U;
    state->tx_batch_depth = 0U;
    state->tx_notify_pending = false;
    if (!kvirtio_device_begin(vdev, vdev->ops, vdev->device_id)) {
        vnet_cleanup(state);
        return -KD_EIO;
    }

    device_features = kvirtio_device_features(vdev);
    wanted_features = KVIRTIO_F_ANY_LAYOUT;
    if ((device_features & KVIRTIO_F_ANY_LAYOUT) == 0U) {
        kvirtio_device_fail(vdev);
        vnet_cleanup(state);
        return -KD_ENOTSUP;
    }
    if ((device_features & VIRTIO_NET_F_MAC) != 0U)
        wanted_features |= VIRTIO_NET_F_MAC;
    if (!kvirtio_device_negotiate(vdev, wanted_features)) {
        vnet_cleanup(state);
        return -KD_EIO;
    }

    if ((wanted_features & VIRTIO_NET_F_MAC) != 0U) {
        for (uint32_t i = 0U; i < 6U; i++)
            state->netdev.mac[i] = kvirtio_config_read8(vdev, i);
    } else {
        state->netdev.mac[0] = 0x52U;
        state->netdev.mac[1] = 0x54U;
        state->netdev.mac[2] = 0x00U;
        state->netdev.mac[3] = 0x12U;
        state->netdev.mac[4] = 0x34U;
        state->netdev.mac[5] = 0x56U;
    }

    host = state->host;
    state->irq_event = kd_event_create(host);
    if (state->irq_event == NULL) {
        vnet_cleanup(state);
        return -KD_ENOMEM;
    }
    if (!kd_dma_alloc(host, KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_NET_QUEUE_SIZE),
                      KVIRTIO_QUEUE_ALIGN, &state->rx_queue_mem,
                      &state->rx_queue_dma) ||
        !kd_dma_alloc(host, KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_NET_QUEUE_SIZE),
                      KVIRTIO_QUEUE_ALIGN, &state->tx_queue_mem,
                      &state->tx_queue_dma) ||
        !kd_dma_alloc(host,
                      sizeof(struct virtio_net_buffer) * VIRTIO_NET_QUEUE_SIZE,
                      16U, (void **)&state->rx_buffers,
                      &state->rx_buffers_dma) ||
        !kd_dma_alloc(host,
                      sizeof(struct virtio_net_buffer) * VIRTIO_NET_QUEUE_SIZE,
                      16U, (void **)&state->tx_buffers,
                      &state->tx_buffers_dma)) {
        vnet_cleanup(state);
        return -KD_ENOMEM;
    }

    if (!kvirtio_queue_init(&state->rx_queue, vdev, VIRTIO_NET_Q_RX,
                            state->rx_queue_mem, VIRTIO_NET_QUEUE_SIZE) ||
        !kvirtio_queue_init(&state->tx_queue, vdev, VIRTIO_NET_Q_TX,
                            state->tx_queue_mem, VIRTIO_NET_QUEUE_SIZE) ||
        !kvirtio_queue_setup(&state->rx_queue, state->rx_queue_dma) ||
        !kvirtio_queue_setup(&state->tx_queue, state->tx_queue_dma)) {
        vnet_cleanup(state);
        return -KD_EIO;
    }
    if (vnet_rx_refill(state, false) == 0) {
        vnet_cleanup(state);
        return -KD_EIO;
    }

    if (!kd_irq_request(state->irq, vnet_irq_handler, state)) {
        vnet_cleanup(state);
        return -KD_EIO;
    }
    state->irq_requested = true;
    if (!kvirtio_device_ready(vdev)) {
        vnet_cleanup(state);
        return -KD_EIO;
    }
    vnet_rx_notify_pending(state);

    state->netdev.ops = &g_vnet_ops;
    state->netdev.ctx = state;
    state->netdev.irq_event = state->irq_event;
    state->netdev.mtu = 1500U;
    state->netdev.name[0] = 'v';
    state->netdev.name[1] = 'n';
    if (kd_netdev_register(host, &state->netdev) != KD_OK) {
        vnet_cleanup(state);
        return -KD_EIO;
    }
    state->ready = true;
    kd_log(host, "virtio-net: ready\n");
    return 0;
}

static void vnet_remove(struct kd_device *dev, const struct kd_driver *drv)
{
    (void)dev;
    (void)drv;
    vnet_cleanup(&g_vnet);
}

static struct kd_driver g_vnet_driver = {
    .name = "virtio-net",
    .match = vnet_match,
    .probe = vnet_probe,
    .remove = vnet_remove,
};

static bool g_vnet_registered;

bool virtio_net_init(void)
{
    if (g_vnet_registered)
        return true;
    if (!kvirtio_bus_register_driver(&g_vnet_driver))
        return false;
    g_vnet_registered = true;
    return true;
}
