/* Minimal host operations for the first ks Linux syscall path. */
#include "ks_port.h"

#include "ks_shim.h"
#include "ks.h"
#include "ks_host_ops.h"
#include "ramfs.h"

#include "delay.h"
#include "memory.h"
#include "km.h"
#include "kb.h"
#include "kt.h"
#include "user_layout.h"
#include "user_vm.h"

void ks_host_task_current_cpu_times(uint64_t *utime_ns, uint64_t *stime_ns)
{
    if (utime_ns != NULL)
        *utime_ns = 0U;
    if (stime_ns != NULL)
        *stime_ns = 0U;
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

int ks_host_memory_copy_from_user(void *kdst, const void *usrc, uint64_t len)
{
    return user_vm_copy_from_user(kdst, usrc, (size_t)len) ? 0 : -1;
}

int ks_host_memory_copy_to_user(void *udst, const void *ksrc, uint64_t len)
{
    return user_vm_copy_to_user(udst, ksrc, (size_t)len) ? 0 : -1;
}

int ks_host_memory_copy_string_from_user(const char *usrc, char *kdst,
                                      int maxlen)
{
    return user_vm_copy_string_from_user(usrc, kdst, maxlen);
}

int ks_host_memory_copy_string_to_user(const char *ksrc, char *udst,
                                    int maxlen)
{
    return user_vm_copy_string_to_user(ksrc, udst, maxlen);
}

bool ks_host_memory_user_range_accessible(const void *uptr, uint64_t len)
{
    return user_vm_range_accessible(uptr, (size_t)len);
}

uint64_t ks_host_memory_page_size(void)
{
    return KM_PAGE_SIZE;
}

uint64_t ks_host_memory_sigret_page(void)
{
    return USER_SIGRET_PAGE;
}

void *ks_host_memory_alloc(uint64_t size)
{
    if (size == 0U)
        return NULL;
    return mykernel_kmalloc((size_t)size);
}

void ks_host_memory_free(void *ptr)
{
    if (ptr != NULL)
        (void)mykernel_kfree(ptr);
}

uint64_t ks_host_memory_total_pages(void)
{
    return mykernel_total_pages();
}

uint64_t ks_host_memory_free_pages(void)
{
    return mykernel_free_page_count();
}


static const struct ks_host_file_ops g_file_ops = {
    .openat = ramfs_openat,
    .close = ramfs_close,
    .read = ramfs_read,
    .write = ramfs_write,
    .lseek = ramfs_lseek,
    .fstat = ramfs_fstat,
    .newfstatat = ramfs_newfstatat,
    .getcwd = ramfs_getcwd,
    .chdir = ramfs_chdir,
    .faccessat = ramfs_faccessat,
    .fcntl = ramfs_fcntl,
    .dup = ramfs_dup,
    .dup3 = ramfs_dup3,
    .poll = ramfs_poll,
    .ioctl = ramfs_ioctl,
    .getdents64 = ramfs_getdents64,
    .pipe2 = ramfs_pipe2,
    .eventfd2 = ramfs_eventfd2,
    .epoll_create1 = ramfs_epoll_create1,
    .epoll_ctl = ramfs_epoll_ctl,
    .epoll_pwait = ramfs_epoll_pwait,
    .unlinkat = ramfs_unlinkat,
    .mkdirat = ramfs_mkdirat,
    .mount = ramfs_mount,
    .umount2 = ramfs_umount2,
    .renameat2 = ramfs_renameat2,
    .ftruncate = ramfs_ftruncate,
    .fsync = ramfs_fsync,
    .fdatasync = ramfs_fdatasync,
    .readlinkat = ramfs_readlinkat,
    .mknodat = ramfs_mknodat,
    .chmodat = ramfs_chmodat,
    .fchmod = ramfs_fchmod,
    .chownat = ramfs_chownat,
    .fchown = ramfs_fchown,
    .utimensat = ramfs_utimensat,
    .statfs = ramfs_statfs,
    .fstatfs = ramfs_fstatfs,
    .linkat = ramfs_linkat,
    .symlinkat = ramfs_symlinkat,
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
    ramfs_init();
    ks_host_ops_register();
    ks_set_file_ops(&g_file_ops);
    ks_set_system_ops(&g_system_ops);
    ks_set_log_ops(&g_log_ops);
    kb_debug_puts("ks: minimal host ops registered\n");
}
