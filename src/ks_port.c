/* Minimal host operations for the first ks Linux syscall path. */
#include "ks_port.h"

#include "ks_shim.h"
#include "ks.h"

#include "delay.h"
#include "km.h"
#include "kb.h"
#include "kt.h"
#include "user_memory.h"
#include "user_space.h"

#define IA32_FS_BASE 0xC0000100U

static uint64_t g_fs_base = 0x400800ULL;

static void port_wrmsr(uint32_t msr, uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

static uint32_t port_current_pid(void) { return 42U; }
static uint32_t port_current_tid(void) { return 42U; }
static uint32_t port_current_ppid(void) { return 1U; }
static uint32_t port_uid(void) { return 0U; }
static bool port_is_user_process(void) { return true; }
static uint32_t port_process_count(void) { return 1U; }
static uint64_t port_current_fs_base(void) { return g_fs_base; }
static int port_set_fs_base(uint64_t base)
{
    port_wrmsr(IA32_FS_BASE, base);
    g_fs_base = base;
    return 0;
}
static void port_cpu_times(uint64_t *utime_ns, uint64_t *stime_ns)
{
    if (utime_ns != NULL)
        *utime_ns = 0U;
    if (stime_ns != NULL)
        *stime_ns = 0U;
}

static void port_exit_current(int status)
{
    kb_debug_puts("ks: user exit status=");
    kb_debug_hex64((uint64_t)(uint32_t)status);
    kb_debug_puts("\n");
    kb_system_poweroff();
}

static int port_yield_current(void)
{
    return 0;
}

static uint64_t port_monotonic_ns(void)
{
    return kt_time_now_ns();
}

static uint64_t port_uptime_ms(void)
{
    return kt_time_now_ns() / 1000000ULL;
}

static void port_delay_ms(uint32_t ms)
{
    mykernel_delay_ms(ms);
}

static uint32_t port_current_cpu(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();

    return cpu != NULL ? cpu->cpu_index : 0U;
}

static uint32_t port_cpu_count(void)
{
    return KB_CONFIG_CPU_COUNT;
}

static int port_shutdown(void)
{
    kb_system_poweroff();
    return 0;
}

static int port_log_write(const char *buf, uint64_t len)
{
    if (buf == NULL)
        return -1;
    for (uint64_t i = 0U; i < len; i++)
        kb_debug_putc(buf[i]);
    return (int)len;
}

static int64_t port_file_getcwd(char *buf, uint64_t size)
{
    if (buf == NULL || size < 2U)
        return -ERANGE;
    buf[0] = '/';
    buf[1] = '\0';
    return 2;
}

static int64_t port_file_write(int fd, const void *kbuf, uint64_t len)
{
    const char *buf = (const char *)kbuf;

    if (fd != 1 && fd != 2)
        return -EBADF;
    if (buf == NULL)
        return -EFAULT;
    for (uint64_t i = 0U; i < len; i++)
        kb_debug_putc(buf[i]);
    return (int64_t)len;
}

static int port_copy_from_user(void *kdst, const void *usrc, uint64_t len)
{
    return user_space_copy_from_user(kdst, usrc, (size_t)len) ? 0 : -1;
}

static int port_copy_to_user(void *udst, const void *ksrc, uint64_t len)
{
    return user_space_copy_to_user(udst, ksrc, (size_t)len) ? 0 : -1;
}

static int port_copy_string_from_user(const char *usrc, char *kdst,
                                      int maxlen)
{
    return user_space_copy_string_from_user(usrc, kdst, maxlen);
}

static int port_copy_string_to_user(const char *ksrc, char *udst,
                                    int maxlen)
{
    return user_space_copy_string_to_user(ksrc, udst, maxlen);
}

static bool port_user_range_accessible(const void *uptr, uint64_t len)
{
    return user_space_range_accessible(uptr, (size_t)len);
}

static uint64_t port_page_size(void)
{
    return KM_PAGE_SIZE;
}

static const struct ks_host_memory_ops g_memory_ops = {
    .copy_from_user = port_copy_from_user,
    .copy_to_user = port_copy_to_user,
    .copy_string_from_user = port_copy_string_from_user,
    .copy_string_to_user = port_copy_string_to_user,
    .user_range_accessible = port_user_range_accessible,
    .page_size = port_page_size,
    .brk = user_memory_brk,
    .sbrk = user_memory_sbrk,
    .mmap = user_memory_mmap,
    .munmap = user_memory_munmap,
    .mprotect = user_memory_mprotect,
    .mremap = user_memory_mremap,
};

static const struct ks_host_file_ops g_file_ops = {
    .write = port_file_write,
    .getcwd = port_file_getcwd,
};

static const struct ks_host_task_ops g_task_ops = {
    .current_pid = port_current_pid,
    .current_tid = port_current_tid,
    .current_ppid = port_current_ppid,
    .current_uid = port_uid,
    .current_euid = port_uid,
    .current_gid = port_uid,
    .current_egid = port_uid,
    .current_is_user_process = port_is_user_process,
    .process_count = port_process_count,
    .current_fs_base = port_current_fs_base,
    .set_current_fs_base = port_set_fs_base,
    .current_cpu_times = port_cpu_times,
    .exit_current = port_exit_current,
    .yield_current = port_yield_current,
};

static const struct ks_host_system_ops g_system_ops = {
    .monotonic_ns = port_monotonic_ns,
    .uptime_ms = port_uptime_ms,
    .delay_ms = port_delay_ms,
    .current_cpu = port_current_cpu,
    .cpu_count = port_cpu_count,
    .reboot = port_shutdown,
    .shutdown = port_shutdown,
};

static const struct ks_host_log_ops g_log_ops = {
    .write = port_log_write,
};

void ks_port_init(void)
{
    ks_set_memory_ops(&g_memory_ops);
    ks_set_file_ops(&g_file_ops);
    ks_set_task_ops(&g_task_ops);
    ks_set_system_ops(&g_system_ops);
    ks_set_log_ops(&g_log_ops);
    kb_debug_puts("ks: minimal host ops registered\n");
}
