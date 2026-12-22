/*
 * Legacy VirtIO-Block driver for mykernel.
 *
 * The device transport is shared with virtio-net, and status/feature/queue
 * management comes from kvirtio. The IRQ, wait, mutex, DMA and timeout policy
 * comes from the kd driver runtime; this file owns only the virtio-blk request
 * protocol and sector I/O.
 */
#include "block/virtio_blk.h"

#include "virtio/virtio_transport.h"

#include "kd_host.h"

#include "kb.h"
#include "ks.h"

#define VIRTIO_BLK_F_FLUSH          (1U << 9)

#define VIRTIO_BLK_T_IN             0U
#define VIRTIO_BLK_T_OUT            1U
#define VIRTIO_BLK_T_FLUSH          4U

#define VIRTIO_BLK_QUEUE_SIZE       256U
#define VIRTIO_BLK_MAX_SECTORS      128U
#define VIRTIO_BLK_SECTOR_SIZE      512U
#define VIRTIO_BLK_PAGE_SIZE        4096U
#define VIRTIO_BLK_TEST_SECTORS     8U
#define VIRTIO_BLK_TEST_PREFIX      512U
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

static struct kd_host *g_host;
static struct kd_mutex *g_lock;
static struct kd_event *g_irq_event;
static struct kd_irq *g_irq;
static struct mykernel_virtio_transport g_transport;
static struct kvirtio_device g_device;
static struct kvirtio_queue g_queue;
static uint8_t g_queue_mem[KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_BLK_QUEUE_SIZE)]
    __attribute__((aligned(KVIRTIO_QUEUE_ALIGN)));
static uint64_t g_queue_dma;
static uint64_t g_sector_count;
static bool g_flush_supported;
static bool g_ready;

static uint8_t g_test_write[VIRTIO_BLK_TEST_SECTORS * VIRTIO_BLK_SECTOR_SIZE +
                            VIRTIO_BLK_TEST_PREFIX]
    __attribute__((aligned(VIRTIO_BLK_PAGE_SIZE)));
static uint8_t g_test_read[VIRTIO_BLK_TEST_SECTORS * VIRTIO_BLK_SECTOR_SIZE +
                           VIRTIO_BLK_TEST_PREFIX]
    __attribute__((aligned(VIRTIO_BLK_PAGE_SIZE)));

static void virtio_blk_fail(const char *what)
{
    kb_debug_puts("virtio-blk: ");
    kb_debug_puts(what);
    kb_debug_puts("\n");
}

static void virtio_blk_irq_handler(void *arg)
{
    (void)arg;
    kd_irq_ack(g_irq);
    kvirtio_device_ack_interrupt(&g_device);
    kd_event_signal(g_irq_event);
}

static bool virtio_blk_wait_used(struct kvirtio_used_elem *used)
{
    for (uint32_t tries = 0U; tries < VIRTIO_BLK_WAIT_TRIES; tries++) {
        if (kvirtio_queue_pop_used(&g_queue, used))
            return true;
        (void)kd_event_wait_timeout(g_irq_event, VIRTIO_BLK_WAIT_NS);
    }
    virtio_blk_fail("request timeout");
    g_ready = false;
    return false;
}

static void virtio_blk_discard_chain(uint16_t head)
{
    kvirtio_queue_free_chain(&g_queue, head);
}

static void virtio_blk_unmap_all(struct virtio_blk_map *maps, uint32_t count)
{
    while (count != 0U) {
        count--;
        kd_dma_unmap(g_host, maps[count].dma, maps[count].len,
                     maps[count].dir);
    }
}

static bool virtio_blk_map_add(struct virtio_blk_map *maps, uint32_t *count,
                               void *va, uint32_t len, enum kd_dma_dir dir,
                               uint64_t *dma)
{
    if (*count >= VIRTIO_BLK_MAX_MAPS)
        return false;
    if (!kd_dma_map(g_host, va, len, dir, &maps[*count].dma))
        return false;
    maps[*count].len = len;
    maps[*count].dir = dir;
    *dma = maps[*count].dma;
    (*count)++;
    return true;
}

static int virtio_blk_submit(uint32_t type, uint64_t sector, void *data,
                             uint32_t bytes)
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

    if (!g_ready)
        return -ENODEV;
    if (bytes != 0U && data == NULL)
        return -EINVAL;
    if ((bytes % VIRTIO_BLK_SECTOR_SIZE) != 0U)
        return -EINVAL;
    if (bytes > VIRTIO_BLK_MAX_SECTORS * VIRTIO_BLK_SECTOR_SIZE)
        return -EINVAL;

    request.type = type;
    request.reserved = 0U;
    request.sector = sector;

    head = kvirtio_queue_alloc_desc(&g_queue);
    if (head < 0)
        return -EIO;
    if (!virtio_blk_map_add(maps, &map_count, &request,
                            (uint32_t)sizeof(request), KD_DMA_TO_DEVICE,
                            &dma)) {
        kvirtio_queue_free_desc(&g_queue, (uint16_t)head);
        return -EIO;
    }
    g_queue.desc[head].addr = dma;
    g_queue.desc[head].len = (uint32_t)sizeof(request);
    g_queue.desc[head].flags = 0U;
    g_queue.desc[head].next = 0U;
    prev = head;

    offset = 0U;
    while (offset < bytes) {
        uintptr_t va = (uintptr_t)data + offset;
        uint32_t segment = bytes - offset;
        uint32_t page_left =
            VIRTIO_BLK_PAGE_SIZE - (uint32_t)(va & (VIRTIO_BLK_PAGE_SIZE - 1U));

        if (segment > page_left)
            segment = page_left;
        if (!virtio_blk_map_add(maps, &map_count, (void *)(uintptr_t)va,
                                segment, data_dir, &dma)) {
            virtio_blk_discard_chain((uint16_t)head);
            virtio_blk_unmap_all(maps, map_count);
            return -EIO;
        }
        id = kvirtio_queue_alloc_desc(&g_queue);
        if (id < 0) {
            virtio_blk_discard_chain((uint16_t)head);
            virtio_blk_unmap_all(maps, map_count);
            return -EIO;
        }
        g_queue.desc[prev].next = (uint16_t)id;
        g_queue.desc[prev].flags |= KVIRTIO_DESC_F_NEXT;
        g_queue.desc[id].addr = dma;
        g_queue.desc[id].len = segment;
        g_queue.desc[id].flags =
            (type == VIRTIO_BLK_T_IN) ? KVIRTIO_DESC_F_WRITE : 0U;
        g_queue.desc[id].next = 0U;
        prev = id;
        offset += segment;
    }

    if (!virtio_blk_map_add(maps, &map_count, &status, 1U,
                            KD_DMA_FROM_DEVICE, &dma)) {
        virtio_blk_discard_chain((uint16_t)head);
        virtio_blk_unmap_all(maps, map_count);
        return -EIO;
    }
    id = kvirtio_queue_alloc_desc(&g_queue);
    if (id < 0) {
        virtio_blk_discard_chain((uint16_t)head);
        virtio_blk_unmap_all(maps, map_count);
        return -EIO;
    }
    g_queue.desc[prev].next = (uint16_t)id;
    g_queue.desc[prev].flags |= KVIRTIO_DESC_F_NEXT;
    g_queue.desc[id].addr = dma;
    g_queue.desc[id].len = 1U;
    g_queue.desc[id].flags = KVIRTIO_DESC_F_WRITE;
    g_queue.desc[id].next = 0U;

    if (!kvirtio_queue_push(&g_queue, (uint16_t)head)) {
        virtio_blk_discard_chain((uint16_t)head);
        virtio_blk_unmap_all(maps, map_count);
        return -EIO;
    }
    kvirtio_queue_notify(&g_queue);

    for (;;) {
        if (!virtio_blk_wait_used(&used))
            return -EIO;
        if (used.id == (uint32_t)head)
            break;
        if (used.id < VIRTIO_BLK_QUEUE_SIZE)
            kvirtio_queue_free_chain(&g_queue, (uint16_t)used.id);
    }

    rc = (status == 0U) ? 0 : -EIO;
    virtio_blk_discard_chain((uint16_t)head);
    virtio_blk_unmap_all(maps, map_count);
    return rc;
}

int mykernel_virtio_blk_read(uint64_t sector, void *buf, uint32_t count)
{
    uint8_t *out = (uint8_t *)buf;
    int rc = 0;

    if (!g_ready || g_lock == NULL)
        return -ENODEV;
    if (count == 0U)
        return 0;
    if (buf == NULL)
        return -EINVAL;
    if (sector > g_sector_count || count > g_sector_count - sector)
        return -EINVAL;

    kd_mutex_lock(g_lock);
    while (count != 0U) {
        uint32_t chunk = count > VIRTIO_BLK_MAX_SECTORS
                             ? VIRTIO_BLK_MAX_SECTORS
                             : count;
        uint32_t bytes = chunk * VIRTIO_BLK_SECTOR_SIZE;

        rc = virtio_blk_submit(VIRTIO_BLK_T_IN, sector, out, bytes);
        if (rc != 0)
            break;
        sector += chunk;
        out += bytes;
        count -= chunk;
    }
    kd_mutex_unlock(g_lock);
    return rc;
}

int mykernel_virtio_blk_write(uint64_t sector, const void *buf,
                              uint32_t count)
{
    const uint8_t *in = (const uint8_t *)buf;
    int rc = 0;

    if (!g_ready || g_lock == NULL)
        return -ENODEV;
    if (count == 0U)
        return 0;
    if (buf == NULL)
        return -EINVAL;
    if (sector > g_sector_count || count > g_sector_count - sector)
        return -EINVAL;

    kd_mutex_lock(g_lock);
    while (count != 0U) {
        uint32_t chunk = count > VIRTIO_BLK_MAX_SECTORS
                             ? VIRTIO_BLK_MAX_SECTORS
                             : count;
        uint32_t bytes = chunk * VIRTIO_BLK_SECTOR_SIZE;

        rc = virtio_blk_submit(VIRTIO_BLK_T_OUT, sector, (void *)in, bytes);
        if (rc != 0)
            break;
        sector += chunk;
        in += bytes;
        count -= chunk;
    }
    kd_mutex_unlock(g_lock);
    return rc;
}

int mykernel_virtio_blk_flush(void)
{
    int rc;

    if (!g_ready || g_lock == NULL)
        return -ENODEV;
    if (!g_flush_supported)
        return -ENOTSUP;
    kd_mutex_lock(g_lock);
    rc = virtio_blk_submit(VIRTIO_BLK_T_FLUSH, 0U, NULL, 0U);
    kd_mutex_unlock(g_lock);
    return rc;
}

bool mykernel_virtio_blk_selftest(uint64_t sector)
{
    uint8_t *write_buf = g_test_write + VIRTIO_BLK_TEST_PREFIX;
    uint8_t *read_buf = g_test_read + VIRTIO_BLK_TEST_PREFIX;
    uint32_t bytes = VIRTIO_BLK_TEST_SECTORS * VIRTIO_BLK_SECTOR_SIZE;

    if (!g_ready)
        return false;
    if (sector > g_sector_count ||
        VIRTIO_BLK_TEST_SECTORS > g_sector_count - sector) {
        virtio_blk_fail("selftest sector out of range");
        return false;
    }
    for (uint32_t i = 0U; i < bytes; i++)
        write_buf[i] = (uint8_t)(i * 37U + 0x5AU);

    kb_debug_puts("virtio-blk: raw selftest start\n");
    if (mykernel_virtio_blk_write(sector, write_buf,
                                  VIRTIO_BLK_TEST_SECTORS) != 0 ||
        mykernel_virtio_blk_flush() != 0 ||
        mykernel_virtio_blk_read(sector, read_buf,
                                 VIRTIO_BLK_TEST_SECTORS) != 0) {
        virtio_blk_fail("raw selftest I/O failed");
        return false;
    }
    for (uint32_t i = 0U; i < bytes; i++) {
        if (read_buf[i] != (uint8_t)(i * 37U + 0x5AU)) {
            virtio_blk_fail("raw selftest data mismatch");
            return false;
        }
    }
    kb_debug_puts("virtio-blk: raw selftest PASS\n");
    return true;
}

static void virtio_blk_cleanup_setup(void)
{
    if (g_irq_event != NULL) {
        kd_event_destroy(g_irq_event);
        g_irq_event = NULL;
    }
    if (g_lock != NULL) {
        kd_mutex_destroy(g_lock);
        g_lock = NULL;
    }
}

bool mykernel_virtio_blk_init(void)
{
    uint64_t device_features;
    uint64_t wanted_features;

    if (g_ready)
        return true;
    g_host = mykernel_kd_host();
    if (!mykernel_virtio_transport_probe(&g_transport,
                                         KVIRTIO_DEVICE_ID_BLOCK))
        return false;
    if (!kvirtio_device_begin(&g_device, &g_transport.ops,
                              KVIRTIO_DEVICE_ID_BLOCK)) {
        virtio_blk_fail("device init failed");
        return false;
    }

    device_features = kvirtio_device_features(&g_device);
    wanted_features = 0U;
    if ((device_features & KVIRTIO_F_ANY_LAYOUT) != 0U)
        wanted_features |= KVIRTIO_F_ANY_LAYOUT;
    if ((device_features & VIRTIO_BLK_F_FLUSH) != 0U) {
        wanted_features |= VIRTIO_BLK_F_FLUSH;
        g_flush_supported = true;
    }
    if (!kvirtio_device_negotiate(&g_device, wanted_features)) {
        virtio_blk_fail("feature negotiation failed");
        kvirtio_device_fail(&g_device);
        return false;
    }

    g_sector_count = kvirtio_config_read64(&g_device, 0U);
    if (g_sector_count == 0U) {
        virtio_blk_fail("device has zero capacity");
        kvirtio_device_fail(&g_device);
        return false;
    }

    if (!kvirtio_queue_init(&g_queue, &g_device, 0U, g_queue_mem,
                            VIRTIO_BLK_QUEUE_SIZE)) {
        virtio_blk_fail("queue init failed");
        kvirtio_device_fail(&g_device);
        return false;
    }
    if (!kd_dma_map(g_host, g_queue_mem, sizeof(g_queue_mem),
                    KD_DMA_BIDIRECTIONAL, &g_queue_dma)) {
        virtio_blk_fail("queue dma map failed");
        kvirtio_device_fail(&g_device);
        return false;
    }
    if (!kvirtio_queue_setup(&g_queue, g_queue_dma)) {
        virtio_blk_fail("queue setup failed");
        kvirtio_device_fail(&g_device);
        return false;
    }

    g_lock = kd_mutex_create(g_host);
    g_irq_event = kd_event_create(g_host);
    if (g_lock == NULL || g_irq_event == NULL) {
        virtio_blk_fail("kd object creation failed");
        virtio_blk_cleanup_setup();
        kvirtio_device_fail(&g_device);
        return false;
    }

    g_irq = mykernel_virtio_transport_irq(&g_transport);
    if (!kd_irq_request(g_irq, virtio_blk_irq_handler, NULL)) {
        virtio_blk_fail("irq setup failed");
        virtio_blk_cleanup_setup();
        kvirtio_device_fail(&g_device);
        return false;
    }
    if (!kvirtio_device_ready(&g_device)) {
        virtio_blk_fail("device ready failed");
        virtio_blk_cleanup_setup();
        return false;
    }

    g_ready = true;
    kb_debug_puts("virtio-blk: capacity=");
    kb_debug_hex64(g_sector_count);
    kb_debug_puts(" sectors flush=");
    kb_debug_puts(g_flush_supported ? "yes\n" : "no\n");
    return true;
}

bool mykernel_virtio_blk_ready(void)
{
    return g_ready;
}

uint64_t mykernel_virtio_blk_sector_count(void)
{
    return g_sector_count;
}

uint32_t mykernel_virtio_blk_sector_size(void)
{
    return VIRTIO_BLK_SECTOR_SIZE;
}
