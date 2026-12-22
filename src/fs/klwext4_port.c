/*
 * klwext4 host port for mykernel: allocator ops, RAM block device ops, the
 * global filesystem lock, and boot-time RAM filesystem creation/mount.
 */
#include "klwext4_port.h"

#include "kb.h"
#include "kd.h"
#include "kd_class.h"
#include "km.h"
#include "kt.h"
#include "memory.h"

#include "klwext4.h"

#include "vfs.h"

#define KLWEXT4_RAM_DISK_MIB   16U
#define KLWEXT4_SECTOR_SIZE    512U
#define KLWEXT4_MOUNT_POINT    "/mnt/"
#define KLWEXT4_DEVICE_NAME    "ram0"
#define KLWEXT4_VIRTIO_NAME    "vda"
#define KLWEXT4_SUPER_SECTOR   2U
#define KLWEXT4_EXT4_MAGIC_OFF 0x38U
#define KLWEXT4_EXT4_BLOCKS_LO 0x04U
#define KLWEXT4_EXT4_LOG_BLOCK 0x18U
#define KLWEXT4_TEST_SECTORS   8U
#define KLWEXT4_TEST_PREFIX    512U

#define KLWEXT4_ALLOC_MAGIC    0x4B4C574558543421ULL

struct klwext4_alloc_header {
    uint64_t size;
    uint64_t magic;
};

struct mykernel_klwext4_state {
    kt_mutex_t lock;
    bool lock_ready;
    bool ready;
    bool disk_allocated;
    bool device_registered;
    bool mounted;
    bool use_virtio;

    struct kd_blkdev *virtio_disk;
    uint64_t disk_pa;
    size_t disk_pages;
    uint64_t disk_size;
    uint8_t *disk;

    struct ext4_fs fs;
    struct klwext4_block_ops block_ops;
};

static struct mykernel_klwext4_state g_klwext4;

static uint8_t g_test_write[KLWEXT4_TEST_SECTORS * KLWEXT4_SECTOR_SIZE +
                            KLWEXT4_TEST_PREFIX]
    __attribute__((aligned(4096)));
static uint8_t g_test_read[KLWEXT4_TEST_SECTORS * KLWEXT4_SECTOR_SIZE +
                           KLWEXT4_TEST_PREFIX]
    __attribute__((aligned(4096)));

static void memset_bytes(void *dst, uint8_t value, size_t n)
{
    uint8_t *p = (uint8_t *)dst;

    while (n >= 64U) {
        __builtin_memset(p, value, 64U);
        p += 64U;
        n -= 64U;
    }
    while (n >= 8U) {
        __builtin_memset(p, value, 8U);
        p += 8U;
        n -= 8U;
    }
    while (n-- > 0U)
        *p++ = value;
}

static void copy_bytes(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    while (n >= 64U) {
        __builtin_memcpy(d, s, 64U);
        d += 64U;
        s += 64U;
        n -= 64U;
    }
    while (n >= 8U) {
        __builtin_memcpy(d, s, 8U);
        d += 8U;
        s += 8U;
        n -= 8U;
    }
    while (n-- > 0U)
        *d++ = *s++;
}

static void *mykernel_klwext4_malloc(void *ctx, size_t size)
{
    struct klwext4_alloc_header *header;

    (void)ctx;
    if (size > SIZE_MAX - sizeof(*header))
        return NULL;
    header = mykernel_kmalloc(sizeof(*header) + size);
    if (header == NULL)
        return NULL;
    header->size = (uint64_t)size;
    header->magic = KLWEXT4_ALLOC_MAGIC;
    return header + 1;
}

static void *mykernel_klwext4_calloc(void *ctx, size_t nmemb, size_t size)
{
    void *ptr;
    size_t total;

    if (nmemb != 0U && size > SIZE_MAX / nmemb)
        return NULL;
    total = nmemb * size;
    ptr = mykernel_klwext4_malloc(ctx, total);
    if (ptr != NULL)
        memset_bytes(ptr, 0U, total);
    return ptr;
}

static void mykernel_klwext4_free(void *ctx, void *ptr)
{
    struct klwext4_alloc_header *header;

    (void)ctx;
    if (ptr == NULL)
        return;
    header = (struct klwext4_alloc_header *)ptr - 1;
    (void)mykernel_kfree(header);
}

static void *mykernel_klwext4_realloc(void *ctx, void *ptr, size_t size)
{
    struct klwext4_alloc_header *old_header;
    void *new_ptr;
    size_t old_size;

    if (ptr == NULL)
        return mykernel_klwext4_malloc(ctx, size);
    if (size == 0U) {
        mykernel_klwext4_free(ctx, ptr);
        return NULL;
    }

    old_header = (struct klwext4_alloc_header *)ptr - 1;
    old_size = (size_t)old_header->size;
    if (size <= old_size)
        return ptr;

    new_ptr = mykernel_klwext4_malloc(ctx, size);
    if (new_ptr == NULL)
        return NULL;
    copy_bytes(new_ptr, ptr, old_size);
    mykernel_klwext4_free(ctx, ptr);
    return new_ptr;
}

static const struct klwext4_ops g_klwext4_ops = {
    .ctx = NULL,
    .malloc = mykernel_klwext4_malloc,
    .calloc = mykernel_klwext4_calloc,
    .realloc = mykernel_klwext4_realloc,
    .free = mykernel_klwext4_free,
};

static int ram_read(void *ctx, uint64_t block, void *buf, uint32_t count)
{
    struct mykernel_klwext4_state *state = ctx;
    uint64_t offset;
    uint64_t length;

    if (state == NULL || buf == NULL)
        return EIO;
    if (count == 0U)
        return EOK;
    if (block >= state->disk_size / KLWEXT4_SECTOR_SIZE)
        return EIO;
    if (count > (state->disk_size / KLWEXT4_SECTOR_SIZE) - block)
        return EIO;

    offset = block * KLWEXT4_SECTOR_SIZE;
    length = (uint64_t)count * KLWEXT4_SECTOR_SIZE;
    copy_bytes(buf, state->disk + offset, (size_t)length);
    return EOK;
}

static int ram_write(void *ctx, uint64_t block, const void *buf, uint32_t count)
{
    struct mykernel_klwext4_state *state = ctx;
    uint64_t offset;
    uint64_t length;

    if (state == NULL || buf == NULL)
        return EIO;
    if (count == 0U)
        return EOK;
    if (block >= state->disk_size / KLWEXT4_SECTOR_SIZE)
        return EIO;
    if (count > (state->disk_size / KLWEXT4_SECTOR_SIZE) - block)
        return EIO;

    offset = block * KLWEXT4_SECTOR_SIZE;
    length = (uint64_t)count * KLWEXT4_SECTOR_SIZE;
    copy_bytes(state->disk + offset, buf, (size_t)length);
    return EOK;
}

static int virtio_disk_read(void *ctx, uint64_t block, void *buf,
                            uint32_t count)
{
    struct mykernel_klwext4_state *state = ctx;

    if (state == NULL || state->virtio_disk == NULL)
        return EIO;
    return kd_blkdev_read(state->virtio_disk, block, buf, count);
}

static int virtio_disk_write(void *ctx, uint64_t block, const void *buf,
                             uint32_t count)
{
    struct mykernel_klwext4_state *state = ctx;

    if (state == NULL || state->virtio_disk == NULL)
        return EIO;
    return kd_blkdev_write(state->virtio_disk, block, buf, count);
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool virtio_ext4_sectors(uint64_t *fs_sectors)
{
    uint8_t sb[KLWEXT4_SECTOR_SIZE];
    uint64_t sector_count = kd_blkdev_sector_count(g_klwext4.virtio_disk);
    uint64_t fs_bytes;
    uint32_t blocks;
    uint32_t log_block_size;

    if (g_klwext4.virtio_disk == NULL ||
        kd_blkdev_read(g_klwext4.virtio_disk, KLWEXT4_SUPER_SECTOR, sb, 1U) !=
            0)
        return false;
    if ((uint16_t)sb[KLWEXT4_EXT4_MAGIC_OFF] != 0x53U ||
        (uint16_t)sb[KLWEXT4_EXT4_MAGIC_OFF + 1U] != 0xEFU)
        return false;
    blocks = read_le32(sb + KLWEXT4_EXT4_BLOCKS_LO);
    log_block_size = read_le32(sb + KLWEXT4_EXT4_LOG_BLOCK);
    if (blocks == 0U || log_block_size > 6U)
        return false;
    fs_bytes = (uint64_t)blocks * (1024ULL << log_block_size);
    if (fs_bytes == 0U || fs_bytes > sector_count * KLWEXT4_SECTOR_SIZE)
        return false;
    *fs_sectors = fs_bytes / KLWEXT4_SECTOR_SIZE;
    return true;
}

void mykernel_klwext4_lock(void)
{
    kt_mutex_lock(&g_klwext4.lock);
}

void mykernel_klwext4_unlock(void)
{
    kt_mutex_unlock(&g_klwext4.lock);
}

int mykernel_klwext4_flush_device(void)
{
    int rc;

    if (!g_klwext4.use_virtio || g_klwext4.virtio_disk == NULL)
        return 0;
    rc = kd_blkdev_flush(g_klwext4.virtio_disk);
    return rc == 0 ? 0 : EIO;
}

int mykernel_klwext4_sync(void)
{
    int rc = EOK;

    if (!g_klwext4.lock_ready || !g_klwext4.ready)
        return EOK;
    mykernel_klwext4_lock();
    rc = ext4_cache_flush(KLWEXT4_MOUNT_POINT);
    if (rc == EOK)
        rc = mykernel_klwext4_flush_device();
    mykernel_klwext4_unlock();
    return rc;
}

static void init_failure(const char *what, int rc)
{
    kb_debug_puts("klwext4: init failed: ");
    kb_debug_puts(what);
    kb_debug_puts(" rc=0x");
    kb_debug_hex64((uint64_t)(uint32_t)rc);
    kb_debug_puts("\n");
}

static bool virtio_raw_selftest(struct kd_blkdev *disk, uint64_t sector)
{
    uint8_t *write_buf = g_test_write + KLWEXT4_TEST_PREFIX;
    uint8_t *read_buf = g_test_read + KLWEXT4_TEST_PREFIX;
    uint32_t bytes = KLWEXT4_TEST_SECTORS * KLWEXT4_SECTOR_SIZE;

    if (disk == NULL)
        return false;
    for (uint32_t i = 0U; i < bytes; i++)
        write_buf[i] = (uint8_t)(i * 37U + 0x5AU);

    kb_debug_puts("virtio-blk: raw selftest start\n");
    if (kd_blkdev_write(disk, sector, write_buf, KLWEXT4_TEST_SECTORS) != 0 ||
        kd_blkdev_flush(disk) != 0 ||
        kd_blkdev_read(disk, sector, read_buf,
                       KLWEXT4_TEST_SECTORS) != 0) {
        kb_debug_puts("virtio-blk: raw selftest I/O failed\n");
        return false;
    }
    for (uint32_t i = 0U; i < bytes; i++) {
        if (read_buf[i] != (uint8_t)(i * 37U + 0x5AU)) {
            kb_debug_puts("virtio-blk: raw selftest data mismatch\n");
            return false;
        }
    }
    kb_debug_puts("virtio-blk: raw selftest PASS\n");
    return true;
}

static void init_cleanup_locked(void)
{
    (void)vfs_umount_ext4(KLWEXT4_MOUNT_POINT);
    if (g_klwext4.mounted) {
        (void)ext4_umount(KLWEXT4_MOUNT_POINT);
        g_klwext4.mounted = false;
    }
    if (g_klwext4.device_registered) {
        (void)klwext4_blockdev_unregister(
            g_klwext4.use_virtio ? KLWEXT4_VIRTIO_NAME : KLWEXT4_DEVICE_NAME);
        g_klwext4.device_registered = false;
    }
    if (g_klwext4.disk_allocated) {
        (void)mykernel_free_pages(g_klwext4.disk_pa,
                                  g_klwext4.disk_pages);
        g_klwext4.disk_allocated = false;
        g_klwext4.disk = NULL;
        g_klwext4.disk_pa = 0U;
    }
    g_klwext4.use_virtio = false;
    g_klwext4.disk_size = 0U;
}

bool mykernel_klwext4_init(void)
{
    struct ext4_mkfs_info info;
    uint64_t disk_size = (uint64_t)KLWEXT4_RAM_DISK_MIB * 1024ULL * 1024ULL;
    size_t pages;
    int rc;

    if (g_klwext4.ready)
        return true;

    if (!g_klwext4.lock_ready) {
        kt_mutex_init(&g_klwext4.lock);
        g_klwext4.lock_ready = true;
    }

    mykernel_klwext4_lock();

    rc = klwext4_set_ops(&g_klwext4_ops);
    if (rc != EOK) {
        init_failure("klwext4_set_ops", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    g_klwext4.virtio_disk = mykernel_kd_blkdev_get();
    if (g_klwext4.virtio_disk != NULL) {
        uint64_t vda_sectors = kd_blkdev_sector_count(g_klwext4.virtio_disk);
        uint64_t fs_sectors = 0U;
        bool have_fs = virtio_ext4_sectors(&fs_sectors);

        if (vda_sectors == 0U) {
            kb_debug_puts("klwext4: virtio-blk has zero capacity\n");
            g_klwext4.virtio_disk = NULL;
        } else if (have_fs && fs_sectors < vda_sectors) {
            if (!virtio_raw_selftest(g_klwext4.virtio_disk, fs_sectors))
                kb_debug_puts("klwext4: virtio-blk raw selftest failed\n");
        } else {
            kb_debug_puts("klwext4: no reserved raw test sector\n");
        }

        if (g_klwext4.virtio_disk == NULL)
            goto ram_fallback;
        g_klwext4.use_virtio = true;
        g_klwext4.disk_size = vda_sectors * KLWEXT4_SECTOR_SIZE;
        g_klwext4.block_ops.ctx = &g_klwext4;
        g_klwext4.block_ops.read = virtio_disk_read;
        g_klwext4.block_ops.write = virtio_disk_write;

        rc = klwext4_blockdev_register(KLWEXT4_VIRTIO_NAME,
                                       &g_klwext4.block_ops,
                                       KLWEXT4_SECTOR_SIZE, vda_sectors);
        if (rc == EOK) {
            g_klwext4.device_registered = true;
            rc = ext4_mount(KLWEXT4_VIRTIO_NAME, KLWEXT4_MOUNT_POINT, false);
            if (rc == EOK) {
                g_klwext4.mounted = true;
                rc = vfs_mount_ext4(KLWEXT4_MOUNT_POINT);
                if (rc >= 0) {
                    mykernel_klwext4_unlock();
                    g_klwext4.ready = true;
                    kb_debug_puts("klwext4: vda ");
                    kb_debug_hex64(vda_sectors * KLWEXT4_SECTOR_SIZE /
                                   (1024ULL * 1024ULL));
                    kb_debug_puts(" MiB mounted at ");
                    kb_debug_puts(KLWEXT4_MOUNT_POINT);
                    kb_debug_puts("\n");
                    kb_debug_puts("klwext4: vfs /mnt ready\n");
                    return true;
                }
                init_failure("vfs_mount_ext4", rc);
            } else {
                init_failure("virtio ext4_mount", rc);
            }
        } else {
            init_failure("virtio blockdev register", rc);
        }
        init_cleanup_locked();
        kb_debug_puts("klwext4: virtio-blk mount failed, using ram0\n");
    }

ram_fallback:
    pages = (size_t)(disk_size / KM_PAGE_SIZE);
    g_klwext4.disk_pa = mykernel_alloc_pages(pages);
    if (g_klwext4.disk_pa == 0U) {
        init_failure("mykernel_alloc_pages", ENOMEM);
        mykernel_klwext4_unlock();
        return false;
    }
    g_klwext4.disk_pages = pages;
    g_klwext4.disk_allocated = true;
    g_klwext4.disk = (uint8_t *)km_host_phys_to_virt(g_klwext4.disk_pa);
    g_klwext4.disk_size = disk_size;
    memset_bytes(g_klwext4.disk, 0U, (size_t)disk_size);

    g_klwext4.block_ops.ctx = &g_klwext4;
    g_klwext4.block_ops.read = ram_read;
    g_klwext4.block_ops.write = ram_write;

    rc = klwext4_blockdev_register(KLWEXT4_DEVICE_NAME,
                                   &g_klwext4.block_ops,
                                   KLWEXT4_SECTOR_SIZE,
                                   disk_size / KLWEXT4_SECTOR_SIZE);
    if (rc != EOK) {
        init_failure("klwext4_blockdev_register", rc);
        init_cleanup_locked();
        mykernel_klwext4_unlock();
        return false;
    }
    g_klwext4.device_registered = true;

    memset_bytes(&g_klwext4.fs, 0U, sizeof(g_klwext4.fs));
    memset_bytes(&info, 0U, sizeof(info));
    info.block_size = 4096U;
    info.journal = false;
    rc = ext4_mkfs(&g_klwext4.fs,
                   klwext4_blockdev_raw(KLWEXT4_DEVICE_NAME),
                   &info, F_SET_EXT4);
    if (rc != EOK) {
        init_failure("ext4_mkfs", rc);
        init_cleanup_locked();
        mykernel_klwext4_unlock();
        return false;
    }

    rc = ext4_mount(KLWEXT4_DEVICE_NAME, KLWEXT4_MOUNT_POINT, false);
    if (rc != EOK) {
        init_failure("ext4_mount", rc);
        init_cleanup_locked();
        mykernel_klwext4_unlock();
        return false;
    }
    g_klwext4.mounted = true;

    rc = vfs_mount_ext4(KLWEXT4_MOUNT_POINT);
    if (rc < 0) {
        init_failure("vfs_mount_ext4", rc);
        init_cleanup_locked();
        mykernel_klwext4_unlock();
        return false;
    }

    mykernel_klwext4_unlock();
    g_klwext4.ready = true;
    kb_debug_puts("klwext4: ");
    kb_debug_puts(g_klwext4.use_virtio ? KLWEXT4_VIRTIO_NAME
                                       : KLWEXT4_DEVICE_NAME);
    kb_debug_puts(" ");
    kb_debug_hex64(disk_size / (1024ULL * 1024ULL));
    kb_debug_puts(" MiB mounted at ");
    kb_debug_puts(KLWEXT4_MOUNT_POINT);
    kb_debug_puts("\n");
    kb_debug_puts("klwext4: vfs /mnt ready\n");
    return true;
}
