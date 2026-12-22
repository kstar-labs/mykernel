/*
 * Stage 1 in-kernel smoke test and a small sequential throughput probe for the
 * RAM-backed klwext4 filesystem mounted by klwext4_port.c.
 */
#include "klwext4_port.h"

#include "kb.h"
#include "kt.h"

#include "klwext4.h"

#define TEST_PATH_DIR       "/mnt/stage1"
#define TEST_PATH_FILE      "/mnt/stage1/file.bin"
#define TEST_PATH_RENAMED   "/mnt/stage1/file2.bin"
#define TEST_PATH_PERF      "/mnt/stage1_perf.bin"
#define TEST_IO_SIZE        4096U
#define TEST_PERF_CHUNKS    1024U

static uint8_t g_test_buf[TEST_IO_SIZE];

static bool names_equal(const struct ext4_direntry *de, const char *name,
                        size_t len)
{
    if (de == NULL || de->name_length != len)
        return false;
    for (size_t i = 0U; i < len; i++) {
        if (de->name[i] != (uint8_t)name[i])
            return false;
    }
    return true;
}

static void fill_pattern(uint8_t *buf, size_t len, uint8_t tag)
{
    for (size_t i = 0U; i < len; i++)
        buf[i] = (uint8_t)((i * 31U + tag) & 0xffU);
}

static bool buffer_has_pattern(const uint8_t *buf, size_t len, uint8_t tag)
{
    for (size_t i = 0U; i < len; i++) {
        uint8_t expected = (uint8_t)((i * 31U + tag) & 0xffU);

        if (buf[i] != expected)
            return false;
    }
    return true;
}

static void print_u64(uint64_t value)
{
    char digits[21];
    size_t n = 0U;

    if (value == 0U) {
        kb_debug_putc('0');
        return;
    }
    while (value != 0U) {
        digits[n++] = (char)('0' + (value % 10U));
        value /= 10U;
    }
    while (n > 0U)
        kb_debug_putc(digits[--n]);
}

static uint64_t mib_per_second(uint64_t bytes, uint64_t ns)
{
    if (ns == 0U)
        return 0U;
    return (bytes * 1000000000ULL / ns) / (1024ULL * 1024ULL);
}

static bool fail_test(const char *what, int rc)
{
    kb_debug_puts("klwext4: selftest failed: ");
    kb_debug_puts(what);
    kb_debug_puts(" rc=0x");
    kb_debug_hex64((uint64_t)(uint32_t)rc);
    kb_debug_puts("\n");
    return false;
}

bool mykernel_klwext4_selftest(void)
{
    struct ext4_file file;
    struct ext4_dir dir;
    struct ext4_mount_stats stats;
    size_t count;
    uint64_t bytes;
    uint64_t t0;
    uint64_t t1;
    uint64_t write_ns;
    uint64_t read_ns;
    int rc;

    mykernel_klwext4_lock();

    rc = ext4_dir_mk(TEST_PATH_DIR);
    if (rc != EOK) {
        fail_test("ext4_dir_mk", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    fill_pattern(g_test_buf, sizeof(g_test_buf), 0x41U);
    rc = ext4_fopen(&file, TEST_PATH_FILE, "wb");
    if (rc != EOK) {
        fail_test("ext4_fopen(wb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_fwrite(&file, g_test_buf, sizeof(g_test_buf), &count);
    if (rc != EOK || count != sizeof(g_test_buf)) {
        (void)ext4_fclose(&file);
        fail_test("ext4_fwrite", rc != EOK ? rc : EIO);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_fclose(&file);
    if (rc != EOK) {
        fail_test("ext4_fclose(wb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    fill_pattern(g_test_buf, sizeof(g_test_buf), 0x00U);
    rc = ext4_fopen(&file, TEST_PATH_FILE, "rb");
    if (rc != EOK) {
        fail_test("ext4_fopen(rb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_fread(&file, g_test_buf, sizeof(g_test_buf), &count);
    if (rc != EOK || count != sizeof(g_test_buf)) {
        (void)ext4_fclose(&file);
        fail_test("ext4_fread", rc != EOK ? rc : EIO);
        mykernel_klwext4_unlock();
        return false;
    }
    if (!buffer_has_pattern(g_test_buf, sizeof(g_test_buf), 0x41U)) {
        (void)ext4_fclose(&file);
        fail_test("ext4_fread data", EIO);
        mykernel_klwext4_unlock();
        return false;
    }
    if (ext4_fsize(&file) != sizeof(g_test_buf)) {
        (void)ext4_fclose(&file);
        fail_test("ext4_fsize", EIO);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_fclose(&file);
    if (rc != EOK) {
        fail_test("ext4_fclose(rb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    rc = ext4_frename(TEST_PATH_FILE, TEST_PATH_RENAMED);
    if (rc != EOK) {
        fail_test("ext4_frename", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    rc = ext4_dir_open(&dir, TEST_PATH_DIR);
    if (rc != EOK) {
        fail_test("ext4_dir_open", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    count = 0U;
    for (;;) {
        const struct ext4_direntry *de = ext4_dir_entry_next(&dir);

        if (de == NULL)
            break;
        if (names_equal(de, "file2.bin", 9U))
            count++;
    }
    rc = ext4_dir_close(&dir);
    if (rc != EOK) {
        fail_test("ext4_dir_close", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    if (count != 1U) {
        fail_test("directory scan", EIO);
        mykernel_klwext4_unlock();
        return false;
    }

    rc = ext4_fremove(TEST_PATH_RENAMED);
    if (rc != EOK) {
        fail_test("ext4_fremove", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_dir_rm(TEST_PATH_DIR);
    if (rc != EOK) {
        fail_test("ext4_dir_rm", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    bytes = (uint64_t)TEST_PERF_CHUNKS * TEST_IO_SIZE;
    fill_pattern(g_test_buf, sizeof(g_test_buf), 0x5aU);
    rc = ext4_fopen(&file, TEST_PATH_PERF, "wb");
    if (rc != EOK) {
        fail_test("perf ext4_fopen(wb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    t0 = kt_time_now_ns();
    for (uint32_t i = 0U; i < TEST_PERF_CHUNKS; i++) {
        rc = ext4_fwrite(&file, g_test_buf, sizeof(g_test_buf), &count);
        if (rc != EOK || count != sizeof(g_test_buf)) {
            (void)ext4_fclose(&file);
            fail_test("perf ext4_fwrite", rc != EOK ? rc : EIO);
            mykernel_klwext4_unlock();
            return false;
        }
    }
    t1 = kt_time_now_ns();
    write_ns = t1 - t0;
    rc = ext4_fclose(&file);
    if (rc != EOK) {
        fail_test("perf ext4_fclose(wb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_cache_flush("/mnt/");
    if (rc != EOK) {
        fail_test("perf ext4_cache_flush", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = mykernel_klwext4_flush_device();
    if (rc != EOK) {
        fail_test("virtio-blk flush", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    rc = ext4_fopen(&file, TEST_PATH_PERF, "rb");
    if (rc != EOK) {
        fail_test("perf ext4_fopen(rb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    fill_pattern(g_test_buf, sizeof(g_test_buf), 0x00U);
    t0 = kt_time_now_ns();
    for (uint32_t i = 0U; i < TEST_PERF_CHUNKS; i++) {
        rc = ext4_fread(&file, g_test_buf, sizeof(g_test_buf), &count);
        if (rc != EOK || count != sizeof(g_test_buf)) {
            (void)ext4_fclose(&file);
            fail_test("perf ext4_fread", rc != EOK ? rc : EIO);
            mykernel_klwext4_unlock();
            return false;
        }
        if (!buffer_has_pattern(g_test_buf, sizeof(g_test_buf), 0x5aU)) {
            (void)ext4_fclose(&file);
            fail_test("perf ext4_fread data", EIO);
            mykernel_klwext4_unlock();
            return false;
        }
    }
    t1 = kt_time_now_ns();
    read_ns = t1 - t0;
    rc = ext4_fclose(&file);
    if (rc != EOK) {
        fail_test("perf ext4_fclose(rb)", rc);
        mykernel_klwext4_unlock();
        return false;
    }

    rc = ext4_fremove(TEST_PATH_PERF);
    if (rc != EOK) {
        fail_test("ext4_fremove(perf)", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    rc = ext4_mount_point_stats("/mnt/", &stats);
    if (rc != EOK) {
        fail_test("ext4_mount_point_stats", rc);
        mykernel_klwext4_unlock();
        return false;
    }
    (void)stats;

    mykernel_klwext4_unlock();

    kb_debug_puts("klwext4: selftest PASS\n");
    kb_debug_puts("klwext4: perf seq_write bytes=");
    print_u64(bytes);
    kb_debug_puts(" ns=");
    print_u64(write_ns);
    kb_debug_puts(" MiB/s=");
    print_u64(mib_per_second(bytes, write_ns));
    kb_debug_puts("\n");
    kb_debug_puts("klwext4: perf seq_read bytes=");
    print_u64(bytes);
    kb_debug_puts(" ns=");
    print_u64(read_ns);
    kb_debug_puts(" MiB/s=");
    print_u64(mib_per_second(bytes, read_ns));
    kb_debug_puts("\n");
    return true;
}
