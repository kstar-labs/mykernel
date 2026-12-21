/*
 * klwext4 host port for mykernel: allocator ops, RAM block device ops, the
 * global filesystem lock, and boot-time RAM filesystem creation/mount.
 */
#include "klwext4_port.h"

#include "kb.h"
#include "km.h"
#include "kt.h"
#include "memory.h"

#include "klwext4.h"

#include "vfs.h"

#define KLWEXT4_RAM_DISK_MIB   16U
#define KLWEXT4_SECTOR_SIZE    512U
#define KLWEXT4_MOUNT_POINT    "/mnt/"
#define KLWEXT4_DEVICE_NAME    "ram0"

#define KLWEXT4_ALLOC_MAGIC    0x4B4C574558543421ULL

struct klwext4_alloc_header {
    uint64_t size;
    uint64_t magic;
};

struct mykernel_klwext4_state {
    kt_spinlock_t lock;
    bool lock_ready;
    bool ready;
    bool disk_allocated;
    bool device_registered;
    bool mounted;

    uint64_t disk_pa;
    size_t disk_pages;
    uint64_t disk_size;
    uint8_t *disk;

    struct ext4_fs fs;
    struct klwext4_block_ops block_ops;
};

static struct mykernel_klwext4_state g_klwext4;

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

void mykernel_klwext4_lock(void)
{
    kt_spin_lock(&g_klwext4.lock);
}

void mykernel_klwext4_unlock(void)
{
    kt_spin_unlock(&g_klwext4.lock);
}

static void init_failure(const char *what, int rc)
{
    kb_debug_puts("klwext4: init failed: ");
    kb_debug_puts(what);
    kb_debug_puts(" rc=0x");
    kb_debug_hex64((uint64_t)(uint32_t)rc);
    kb_debug_puts("\n");
}

static void init_cleanup_locked(void)
{
    (void)vfs_umount_ext4(KLWEXT4_MOUNT_POINT);
    if (g_klwext4.mounted) {
        (void)ext4_umount(KLWEXT4_MOUNT_POINT);
        g_klwext4.mounted = false;
    }
    if (g_klwext4.device_registered) {
        (void)klwext4_blockdev_unregister(KLWEXT4_DEVICE_NAME);
        g_klwext4.device_registered = false;
    }
    if (g_klwext4.disk_allocated) {
        (void)mykernel_free_pages(g_klwext4.disk_pa,
                                  g_klwext4.disk_pages);
        g_klwext4.disk_allocated = false;
        g_klwext4.disk = NULL;
        g_klwext4.disk_pa = 0U;
    }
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
        kt_spinlock_init(&g_klwext4.lock);
        g_klwext4.lock_ready = true;
    }

    mykernel_klwext4_lock();

    rc = klwext4_set_ops(&g_klwext4_ops);
    if (rc != EOK) {
        init_failure("klwext4_set_ops", rc);
        mykernel_klwext4_unlock();
        return false;
    }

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
    kb_debug_puts("klwext4: ram0 ");
    kb_debug_hex64(disk_size / (1024ULL * 1024ULL));
    kb_debug_puts(" MiB mounted at ");
    kb_debug_puts(KLWEXT4_MOUNT_POINT);
    kb_debug_puts("\n");
    kb_debug_puts("klwext4: vfs /mnt ready\n");
    return true;
}
