/*
 * Legacy VirtIO-Block driver for mykernel.
 *
 * The device transport is shared with virtio-net, and status/feature/queue
 * management comes from kvirtio. This file owns the virtio-blk request
 * protocol, descriptor chains, completion wait and sector I/O.
 */
#include "block/virtio_blk.h"

#include "virtio/virtio_transport.h"

#include "kb.h"
#include "km.h"
#include "kt.h"
#include "ks.h"

#if defined(__x86_64__)
#include "ioapic.h"
#endif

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

#define VIRTIO_BLK_WAIT_TRIES       1000U
#define VIRTIO_BLK_WAIT_TICKS       10U

#if defined(__x86_64__)
#define VIRTIO_BLK_IRQ_VECTOR MYKERNEL_IRQ_BLOCK_VECTOR
#else
#define VIRTIO_BLK_IRQ_VECTOR 0U
#endif

struct virtio_blk_req {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

_Static_assert(sizeof(struct virtio_blk_req) == 16U,
               "virtio-blk request header must be 16 bytes");

static struct mykernel_virtio_transport g_transport;
static struct kvirtio_device g_device;
static struct kvirtio_queue g_queue;
static uint8_t g_queue_mem[KVIRTIO_QUEUE_MEMORY_SIZE(VIRTIO_BLK_QUEUE_SIZE)]
    __attribute__((aligned(KVIRTIO_QUEUE_ALIGN)));
static uint64_t g_sector_count;
static bool g_flush_supported;
static bool g_ready;
static kt_mutex_t g_lock;
static bool g_lock_ready;
static kt_wait_queue_t g_irq_wq;
static bool g_irq_wq_ready;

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

static bool virtio_blk_used_ready(void *arg)
{
    (void)arg;
    return *g_queue.used_idx != g_queue.last_used;
}

static void virtio_blk_irq_handler(void *arg)
{
    (void)arg;
    kvirtio_device_ack_interrupt(&g_device);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    kt_wait_queue_signal_all(&g_irq_wq, NULL, NULL);
}

static bool virtio_blk_wait_used(struct kvirtio_used_elem *used)
{
    for (uint32_t tries = 0U; tries < VIRTIO_BLK_WAIT_TRIES; tries++) {
        if (kvirtio_queue_pop_used(&g_queue, used))
            return true;
        (void)kt_wait_queue_wait(&g_irq_wq, virtio_blk_used_ready, NULL,
                                 VIRTIO_BLK_WAIT_TICKS);
    }
    virtio_blk_fail("request timeout");
    g_ready = false;
    return false;
}

static void virtio_blk_discard_chain(uint16_t head)
{
    kvirtio_queue_free_chain(&g_queue, head);
}

static int virtio_blk_submit(uint32_t type, uint64_t sector, void *data,
                             uint32_t bytes)
{
    struct virtio_blk_req request;
    uint8_t status = 0xFFU;
    struct kvirtio_used_elem used;
    int head;
    int prev;
    int id;
    uint32_t offset;
    int rc;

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
    g_queue.desc[head].addr = km_host_virt_to_phys(&request);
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
        id = kvirtio_queue_alloc_desc(&g_queue);
        if (id < 0) {
            virtio_blk_discard_chain((uint16_t)head);
            return -EIO;
        }
        g_queue.desc[prev].next = (uint16_t)id;
        g_queue.desc[prev].flags |= KVIRTIO_DESC_F_NEXT;
        g_queue.desc[id].addr = km_host_virt_to_phys((void *)(uintptr_t)va);
        g_queue.desc[id].len = segment;
        g_queue.desc[id].flags =
            (type == VIRTIO_BLK_T_IN) ? KVIRTIO_DESC_F_WRITE : 0U;
        g_queue.desc[id].next = 0U;
        prev = id;
        offset += segment;
    }

    id = kvirtio_queue_alloc_desc(&g_queue);
    if (id < 0) {
        virtio_blk_discard_chain((uint16_t)head);
        return -EIO;
    }
    g_queue.desc[prev].next = (uint16_t)id;
    g_queue.desc[prev].flags |= KVIRTIO_DESC_F_NEXT;
    g_queue.desc[id].addr = km_host_virt_to_phys(&status);
    g_queue.desc[id].len = 1U;
    g_queue.desc[id].flags = KVIRTIO_DESC_F_WRITE;
    g_queue.desc[id].next = 0U;

    if (!kvirtio_queue_push(&g_queue, (uint16_t)head)) {
        virtio_blk_discard_chain((uint16_t)head);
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
    return rc;
}

int mykernel_virtio_blk_read(uint64_t sector, void *buf, uint32_t count)
{
    uint8_t *out = (uint8_t *)buf;
    int rc = 0;

    if (!g_ready || !g_lock_ready)
        return -ENODEV;
    if (count == 0U)
        return 0;
    if (buf == NULL)
        return -EINVAL;
    if (sector > g_sector_count || count > g_sector_count - sector)
        return -EINVAL;

    kt_mutex_lock(&g_lock);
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
    kt_mutex_unlock(&g_lock);
    return rc;
}

int mykernel_virtio_blk_write(uint64_t sector, const void *buf,
                              uint32_t count)
{
    const uint8_t *in = (const uint8_t *)buf;
    int rc = 0;

    if (!g_ready || !g_lock_ready)
        return -ENODEV;
    if (count == 0U)
        return 0;
    if (buf == NULL)
        return -EINVAL;
    if (sector > g_sector_count || count > g_sector_count - sector)
        return -EINVAL;

    kt_mutex_lock(&g_lock);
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
    kt_mutex_unlock(&g_lock);
    return rc;
}

int mykernel_virtio_blk_flush(void)
{
    int rc;

    if (!g_ready || !g_lock_ready)
        return -ENODEV;
    if (!g_flush_supported)
        return -ENOTSUP;
    kt_mutex_lock(&g_lock);
    rc = virtio_blk_submit(VIRTIO_BLK_T_FLUSH, 0U, NULL, 0U);
    kt_mutex_unlock(&g_lock);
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

bool mykernel_virtio_blk_init(void)
{
    uint64_t device_features;
    uint64_t wanted_features;

    if (g_ready)
        return true;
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
    if (!kvirtio_queue_setup(&g_queue,
                             km_host_virt_to_phys(g_queue_mem))) {
        virtio_blk_fail("queue setup failed");
        kvirtio_device_fail(&g_device);
        return false;
    }

    if (!g_lock_ready) {
        kt_mutex_init(&g_lock);
        g_lock_ready = true;
    }
    if (!g_irq_wq_ready) {
        kt_wait_queue_init(&g_irq_wq);
        g_irq_wq_ready = true;
    }
    if (!mykernel_virtio_transport_register_irq(
            &g_transport, VIRTIO_BLK_IRQ_VECTOR, virtio_blk_irq_handler,
            NULL)) {
        virtio_blk_fail("irq setup failed");
        kvirtio_device_fail(&g_device);
        return false;
    }
    if (!kvirtio_device_ready(&g_device)) {
        virtio_blk_fail("device ready failed");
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
