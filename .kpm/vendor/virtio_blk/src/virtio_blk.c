/*
 * Legacy VirtIO-Block driver.
 *
 * The driver depends only on kd and kvirtio. It finds a virtio-block device
 * through the kvirtio bus, owns one synchronous request queue, and publishes a
 * kd_blkdev class device. The host block adapter owns filesystems and tests.
 */
#include "virtio_blk.h"

#include "kd.h"
#include "kvirtio.h"

#define VIRTIO_BLK_F_FLUSH          (1U << 9)

#define VIRTIO_BLK_T_IN             0U
#define VIRTIO_BLK_T_OUT            1U
#define VIRTIO_BLK_T_FLUSH          4U

#define VIRTIO_BLK_QUEUE_SIZE       256U
#define VIRTIO_BLK_MAX_SECTORS      128U
#define VIRTIO_BLK_SECTOR_SIZE      512U
#define VIRTIO_BLK_PAGE_SIZE        4096U
#define VIRTIO_BLK_MAX_MAPS         24U
#define VIRTIO_BLK_WAIT_TRIES       1000U
#define VIRTIO_BLK_WAIT_NS          (10ULL * KD_NS_PER_MS)

struct virtio_blk_req {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

_Static_assert(sizeof(struct virtio_blk_req) == 16U,
               "virtio-blk request header must be 16 bytes");

struct virtio_blk_map {
    uint64_t dma;
    uint32_t len;
    enum kd_dma_dir dir;
};

struct virtio_blk_state {
    struct kd_host *host;
    struct kd_device *kd_dev;
    struct kvirtio_device *vdev;
    struct kd_irq *irq;
    struct kd_mutex *lock;
    struct kd_event *irq_event;
    struct kd_blkdev blkdev;
    struct kvirtio_queue queue;
    void *queue_mem;
    uint64_t queue_dma;
    uint64_t sector_count;
    bool flush_supported;
    bool irq_requested;
    bool ready;
    bool in_use;
};

static struct virtio_blk_state g_blk;

static void vblk_irq_handler(void *arg)
{
    struct virtio_blk_state *state = arg;

    if (state == NULL)
        return;
    kd_irq_ack(state->irq);
    kvirtio_device_ack_interrupt(state->vdev);
    kd_event_signal(state->irq_event);
}

static void vblk_unmap_all(struct virtio_blk_state *state,
                           struct virtio_blk_map *maps, uint32_t count)
{
    while (count != 0U) {
        count--;
        kd_dma_unmap(state->host, maps[count].dma, maps[count].len,
                     maps[count].dir);
    }
}

static bool vblk_map_add(struct virtio_blk_state *state,
                         struct virtio_blk_map *maps, uint32_t *count,
                         void *va, uint32_t len, enum kd_dma_dir dir,
                         uint64_t *dma)
{
    if (*count >= VIRTIO_BLK_MAX_MAPS)
        return false;
    if (!kd_dma_map(state->host, va, len, dir, &maps[*count].dma))
        return false;
    maps[*count].len = len;
    maps[*count].dir = dir;
    *dma = maps[*count].dma;
    (*count)++;
    return true;
}

static bool vblk_wait_used(struct virtio_blk_state *state,
                           struct kvirtio_used_elem *used)
{
    for (uint32_t tries = 0U; tries < VIRTIO_BLK_WAIT_TRIES; tries++) {
        if (kvirtio_queue_pop_used(&state->queue, used))
            return true;
        (void)kd_event_wait_timeout(state->irq_event, VIRTIO_BLK_WAIT_NS);
    }
    kd_log(state->host, "virtio-blk: request timeout\n");
    state->ready = false;
    return false;
}

static int vblk_submit(struct virtio_blk_state *state, uint32_t type,
                       uint64_t sector, void *data, uint32_t bytes)
{
    struct virtio_blk_req request;
    uint8_t status = 0xFFU;
    struct virtio_blk_map maps[VIRTIO_BLK_MAX_MAPS];
    struct kvirtio_used_elem used;
    uint32_t map_count = 0U;
    uint64_t dma;
    int head;
    int prev;
    int id;
    uint32_t offset;
    int rc;
    enum kd_dma_dir data_dir =
        (type == VIRTIO_BLK_T_IN) ? KD_DMA_FROM_DEVICE : KD_DMA_TO_DEVICE;

    if (!state->ready)
        return -KD_ENODEV;
    if (bytes != 0U && data == NULL)
        return -KD_EINVAL;
    if ((bytes % VIRTIO_BLK_SECTOR_SIZE) != 0U)
        return -KD_EINVAL;
    if (bytes > VIRTIO_BLK_MAX_SECTORS * VIRTIO_BLK_SECTOR_SIZE)
        return -KD_EINVAL;

    request.type = type;
    request.reserved = 0U;
    request.sector = sector;

    head = kvirtio_queue_alloc_desc(&state->queue);
    if (head < 0)
        return -KD_EIO;
    if (!vblk_map_add(state, maps, &map_count, &request,
                      (uint32_t)sizeof(request), KD_DMA_TO_DEVICE, &dma)) {
        kvirtio_queue_free_desc(&state->queue, (uint16_t)head);
        return -KD_EIO;
    }
    state->queue.desc[head].addr = dma;
    state->queue.desc[head].len = (uint32_t)sizeof(request);
    state->queue.desc[head].flags = 0U;
    state->queue.desc[head].next = 0U;
    prev = head;

    offset = 0U;
    while (offset < bytes) {
        uintptr_t va = (uintptr_t)data + offset;
        uint32_t segment = bytes - offset;
        uint32_t page_left =
            VIRTIO_BLK_PAGE_SIZE -
            (uint32_t)(va & (VIRTIO_BLK_PAGE_SIZE - 1U));

        if (segment > page_left)
            segment = page_left;
        if (!vblk_map_add(state, maps, &map_count,
                          (void *)(uintptr_t)va, segment, data_dir, &dma)) {
            kvirtio_queue_free_chain(&state->queue, (uint16_t)head);
            vblk_unmap_all(state, maps, map_count);
            return -KD_EIO;
        }
        id = kvirtio_queue_alloc_desc(&state->queue);
        if (id < 0) {
            kvirtio_queue_free_chain(&state->queue, (uint16_t)head);
            vblk_unmap_all(state, maps, map_count);
            return -KD_EIO;
        }
        state->queue.desc[prev].next = (uint16_t)id;
        state->queue.desc[prev].flags |= KVIRTIO_DESC_F_NEXT;
        state->queue.desc[id].addr = dma;
        state->queue.desc[id].len = segment;
        state->queue.desc[id].flags =
            (type == VIRTIO_BLK_T_IN) ? KVIRTIO_DESC_F_WRITE : 0U;
        state->queue.desc[id].next = 0U;
        prev = id;
        offset += segment;
    }

    if (!vblk_map_add(state, maps, &map_count, &status, 1U,
                      KD_DMA_FROM_DEVICE, &dma)) {
        kvirtio_queue_free_chain(&state->queue, (uint16_t)head);
        vblk_unmap_all(state, maps, map_count);
        return -KD_EIO;
    }
    id = kvirtio_queue_alloc_desc(&state->queue);
    if (id < 0) {
        kvirtio_queue_free_chain(&state->queue, (uint16_t)head);
        vblk_unmap_all(state, maps, map_count);
        return -KD_EIO;
    }
    state->queue.desc[prev].next = (uint16_t)id;
    state->queue.desc[prev].flags |= KVIRTIO_DESC_F_NEXT;
    state->queue.desc[id].addr = dma;
    state->queue.desc[id].len = 1U;
    state->queue.desc[id].flags = KVIRTIO_DESC_F_WRITE;
    state->queue.desc[id].next = 0U;

    if (!kvirtio_queue_push(&state->queue, (uint16_t)head)) {
        kvirtio_queue_free_chain(&state->queue, (uint16_t)head);
        vblk_unmap_all(state, maps, map_count);
        return -KD_EIO;
    }
    kvirtio_queue_notify(&state->queue);

    for (;;) {
        if (!vblk_wait_used(state, &used))
            return -KD_EIO;
        if (used.id == (uint32_t)head)
            break;
        if (used.id < VIRTIO_BLK_QUEUE_SIZE)
            kvirtio_queue_free_chain(&state->queue, (uint16_t)used.id);
    }

    rc = (status == 0U) ? 0 : -KD_EIO;
    kvirtio_queue_free_chain(&state->queue, (uint16_t)head);
    vblk_unmap_all(state, maps, map_count);
    return rc;
}

static int vblk_read(void *ctx, uint64_t sector, void *buf, uint32_t count)
{
    struct virtio_blk_state *state = ctx;
    uint8_t *out = (uint8_t *)buf;
    int rc = 0;

    if (state == NULL || !state->ready || state->lock == NULL)
        return -KD_ENODEV;
    if (count == 0U)
        return 0;
    if (buf == NULL)
        return -KD_EINVAL;
    if (sector > state->sector_count ||
        count > state->sector_count - sector)
        return -KD_EINVAL;

    kd_mutex_lock(state->lock);
    while (count != 0U) {
        uint32_t chunk = count > VIRTIO_BLK_MAX_SECTORS
                             ? VIRTIO_BLK_MAX_SECTORS
                             : count;
        uint32_t bytes = chunk * VIRTIO_BLK_SECTOR_SIZE;

        rc = vblk_submit(state, VIRTIO_BLK_T_IN, sector, out, bytes);
        if (rc != 0)
            break;
        sector += chunk;
        out += bytes;
        count -= chunk;
    }
    kd_mutex_unlock(state->lock);
    return rc;
}

static int vblk_write(void *ctx, uint64_t sector, const void *buf,
                      uint32_t count)
{
    struct virtio_blk_state *state = ctx;
    const uint8_t *in = (const uint8_t *)buf;
    int rc = 0;

    if (state == NULL || !state->ready || state->lock == NULL)
        return -KD_ENODEV;
    if (count == 0U)
        return 0;
    if (buf == NULL)
        return -KD_EINVAL;
    if (sector > state->sector_count ||
        count > state->sector_count - sector)
        return -KD_EINVAL;

    kd_mutex_lock(state->lock);
    while (count != 0U) {
        uint32_t chunk = count > VIRTIO_BLK_MAX_SECTORS
                             ? VIRTIO_BLK_MAX_SECTORS
                             : count;
        uint32_t bytes = chunk * VIRTIO_BLK_SECTOR_SIZE;

        rc = vblk_submit(state, VIRTIO_BLK_T_OUT, sector, (void *)in,
                         bytes);
        if (rc != 0)
            break;
        sector += chunk;
        in += bytes;
        count -= chunk;
    }
    kd_mutex_unlock(state->lock);
    return rc;
}

static int vblk_flush(void *ctx)
{
    struct virtio_blk_state *state = ctx;
    int rc;

    if (state == NULL || !state->ready || state->lock == NULL)
        return -KD_ENODEV;
    if (!state->flush_supported)
        return -KD_ENOTSUP;
    kd_mutex_lock(state->lock);
    rc = vblk_submit(state, VIRTIO_BLK_T_FLUSH, 0U, NULL, 0U);
    kd_mutex_unlock(state->lock);
    return rc;
}

static uint64_t vblk_sector_count(void *ctx)
{
    struct virtio_blk_state *state = ctx;

    return state != NULL ? state->sector_count : 0U;
}

static uint32_t vblk_sector_size(void *ctx)
{
    (void)ctx;
    return VIRTIO_BLK_SECTOR_SIZE;
}

static const struct kd_blkdev_ops g_vblk_ops = {
    .read = vblk_read,
    .write = vblk_write,
    .flush = vblk_flush,
    .sector_count = vblk_sector_count,
    .sector_size = vblk_sector_size,
};

static void vblk_cleanup(struct virtio_blk_state *state)
{
    struct kd_host *host;

    if (state == NULL)
        return;
    host = state->host;
    if (state->blkdev.registered)
        kd_blkdev_unregister(&state->blkdev);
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
    if (state->lock != NULL) {
        kd_mutex_destroy(state->lock);
        state->lock = NULL;
    }
    if (state->queue_mem != NULL) {
        kd_dma_free(host, state->queue_mem, state->queue_dma,
                    KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_BLK_QUEUE_SIZE));
        state->queue_mem = NULL;
    }
    state->ready = false;
    state->in_use = false;
}

static bool vblk_match(const struct kd_device *dev,
                       const struct kd_driver *drv)
{
    struct kvirtio_device *vdev;
    (void)drv;

    vdev = kvirtio_device_from_kd((struct kd_device *)dev);
    return vdev != NULL && vdev->device_id == KVIRTIO_DEVICE_ID_BLOCK;
}

static int vblk_probe(struct kd_device *dev, const struct kd_driver *drv)
{
    struct virtio_blk_state *state = &g_blk;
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
    state->sector_count = 0U;
    state->flush_supported = false;
    if (!kvirtio_device_begin(vdev, vdev->ops, vdev->device_id)) {
        vblk_cleanup(state);
        return -KD_EIO;
    }

    device_features = kvirtio_device_features(vdev);
    wanted_features = 0U;
    if ((device_features & KVIRTIO_F_ANY_LAYOUT) != 0U)
        wanted_features |= KVIRTIO_F_ANY_LAYOUT;
    if ((device_features & VIRTIO_BLK_F_FLUSH) != 0U) {
        wanted_features |= VIRTIO_BLK_F_FLUSH;
        state->flush_supported = true;
    }
    if (!kvirtio_device_negotiate(vdev, wanted_features)) {
        vblk_cleanup(state);
        return -KD_EIO;
    }
    state->sector_count = kvirtio_config_read64(vdev, 0U);
    if (state->sector_count == 0U) {
        vblk_cleanup(state);
        return -KD_ENODEV;
    }

    host = state->host;
    state->lock = kd_mutex_create(host);
    state->irq_event = kd_event_create(host);
    if (state->lock == NULL || state->irq_event == NULL) {
        vblk_cleanup(state);
        return -KD_ENOMEM;
    }
    if (!kd_dma_alloc(host, KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_BLK_QUEUE_SIZE),
                      KVIRTIO_QUEUE_ALIGN, &state->queue_mem,
                      &state->queue_dma)) {
        vblk_cleanup(state);
        return -KD_ENOMEM;
    }
    if (!kvirtio_queue_init(&state->queue, vdev, 0U, state->queue_mem,
                            VIRTIO_BLK_QUEUE_SIZE) ||
        !kvirtio_queue_setup(&state->queue, state->queue_dma)) {
        vblk_cleanup(state);
        return -KD_EIO;
    }
    if (!kd_irq_request(state->irq, vblk_irq_handler, state)) {
        vblk_cleanup(state);
        return -KD_EIO;
    }
    state->irq_requested = true;
    if (!kvirtio_device_ready(vdev)) {
        vblk_cleanup(state);
        return -KD_EIO;
    }

    state->blkdev.ops = &g_vblk_ops;
    state->blkdev.ctx = state;
    state->blkdev.name[0] = 'v';
    state->blkdev.name[1] = 'd';
    state->blkdev.name[2] = 'a';
    state->blkdev.name[3] = '\0';
    if (kd_blkdev_register(host, &state->blkdev) != KD_OK) {
        vblk_cleanup(state);
        return -KD_EIO;
    }
    state->ready = true;
    kd_log(host, "virtio-blk: capacity=");
    kd_log_hex64(host, state->sector_count);
    kd_log(host, " sectors flush=");
    kd_log(host, state->flush_supported ? "yes\n" : "no\n");
    return 0;
}

static void vblk_remove(struct kd_device *dev, const struct kd_driver *drv)
{
    (void)dev;
    (void)drv;
    vblk_cleanup(&g_blk);
}

static struct kd_driver g_vblk_driver = {
    .name = "virtio-blk",
    .match = vblk_match,
    .probe = vblk_probe,
    .remove = vblk_remove,
};

static bool g_vblk_registered;

bool virtio_blk_init(void)
{
    if (g_vblk_registered)
        return true;
    if (!kvirtio_bus_register_driver(&g_vblk_driver))
        return false;
    g_vblk_registered = true;
    return true;
}
