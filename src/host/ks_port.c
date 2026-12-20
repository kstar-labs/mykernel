/* Minimal host operations for the first ks Linux syscall path. */
#include "ks_port.h"

#include "ks_shim.h"
#include "ks.h"
#include "ramfs.h"

#include "delay.h"
#include "memory.h"
#include "km.h"
#include "kb.h"
#include "kt.h"
#include "user_memory.h"
#include "user_layout.h"
#include "user_vm.h"
#include "user_process.h"

static uint32_t port_current_pid(void) { return user_process_current_pid(); }
static uint32_t port_current_tid(void) { return user_process_current_tid(); }
static uint32_t port_current_ppid(void) { return user_process_current_ppid(); }
static uint32_t port_current_uid(void) { return user_process_current_uid(); }
static uint32_t port_current_euid(void) { return user_process_current_euid(); }
static uint32_t port_current_gid(void) { return user_process_current_gid(); }
static uint32_t port_current_egid(void) { return user_process_current_egid(); }
static bool port_is_user_process(void) { return user_process_current_is_user(); }
static uint32_t port_process_count(void) { return user_process_process_count(); }
static uint64_t port_current_fs_base(void) { return user_process_current_fs_base(); }
static int port_set_fs_base(uint64_t base) { return user_process_set_fs_base(base); }
static void port_cpu_times(uint64_t *utime_ns, uint64_t *stime_ns)
{
    if (utime_ns != NULL)
        *utime_ns = 0U;
    if (stime_ns != NULL)
        *stime_ns = 0U;
}

static void port_exit_current(int status)
{
    user_process_exit(status);
}

static int port_yield_current(void)
{
    kt_sched_yield();
    return 0;
}

static int port_sleep_until_ns(uint64_t deadline_ns)
{
    for (;;) {
        uint64_t flags;

        if (user_process_signal_pending_effective())
            return -EINTR;
        if (kt_time_now_ns() >= deadline_ns)
            return 0;
        flags = kt_port_irq_save();
        kt_port_irq_enable();
        kt_task_sleep_until_ns(deadline_ns);
        kt_port_irq_restore(flags);
        if (user_process_signal_pending_effective())
            return -EINTR;
        if (kt_time_now_ns() >= deadline_ns)
            return 0;
    }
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

static int port_copy_from_user(void *kdst, const void *usrc, uint64_t len)
{
    return user_vm_copy_from_user(kdst, usrc, (size_t)len) ? 0 : -1;
}

static int port_copy_to_user(void *udst, const void *ksrc, uint64_t len)
{
    return user_vm_copy_to_user(udst, ksrc, (size_t)len) ? 0 : -1;
}

static int port_copy_string_from_user(const char *usrc, char *kdst,
                                      int maxlen)
{
    return user_vm_copy_string_from_user(usrc, kdst, maxlen);
}

static int port_copy_string_to_user(const char *ksrc, char *udst,
                                    int maxlen)
{
    return user_vm_copy_string_to_user(ksrc, udst, maxlen);
}

static bool port_user_range_accessible(const void *uptr, uint64_t len)
{
    return user_vm_range_accessible(uptr, (size_t)len);
}

static uint64_t port_page_size(void)
{
    return KM_PAGE_SIZE;
}

static uint64_t port_sigret_page(void)
{
    return USER_SIGRET_PAGE;
}

static void *port_alloc(uint64_t size)
{
    if (size == 0U)
        return NULL;
    return mykernel_kmalloc((size_t)size);
}

static void port_free(void *ptr)
{
    if (ptr != NULL)
        (void)mykernel_kfree(ptr);
}

static uint64_t port_total_pages(void)
{
    return mykernel_total_pages();
}

static uint64_t port_free_pages(void)
{
    return mykernel_free_page_count();
}

static const struct ks_host_memory_ops g_memory_ops = {
    .copy_from_user = port_copy_from_user,
    .copy_to_user = port_copy_to_user,
    .copy_string_from_user = port_copy_string_from_user,
    .copy_string_to_user = port_copy_string_to_user,
    .user_range_accessible = port_user_range_accessible,
    .total_pages = port_total_pages,
    .free_pages = port_free_pages,
    .page_size = port_page_size,
    .sigret_page = port_sigret_page,
    .brk = user_memory_brk,
    .sbrk = user_memory_sbrk,
    .mmap = user_memory_mmap,
    .munmap = user_memory_munmap,
    .mprotect = user_memory_mprotect,
    .mremap = user_memory_mremap,
    .alloc = port_alloc,
    .free = port_free,
};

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

static const struct ks_host_task_ops g_task_ops = {
    .current_pid = port_current_pid,
    .current_tid = port_current_tid,
    .current_ppid = port_current_ppid,
    .current_uid = port_current_uid,
    .current_euid = port_current_euid,
    .current_gid = port_current_gid,
    .current_egid = port_current_egid,
    .set_current_ids = user_process_set_current_ids,
    .setpgid = user_process_setpgid,
    .getpgid = user_process_getpgid,
    .getsid = user_process_getsid,
    .setsid = user_process_setsid,
    .getgroups = user_process_getgroups,
    .setgroups = user_process_setgroups,
    .task_policy = user_process_task_policy,
    .task_policy_by_pid = user_process_task_policy_by_pid,
    .signal_state = user_process_signal_state,
    .send_signal = user_process_send_signal,
    .futex_wait = user_process_futex_wait,
    .futex_wake = user_process_futex_wake,
    .signal_mask_get = user_process_signal_mask_get,
    .signal_mask_set = user_process_signal_mask_set,
    .signal_saved_mask_get = user_process_signal_saved_mask_get,
    .signal_saved_mask_set = user_process_signal_saved_mask_set,
    .current_is_user_process = port_is_user_process,
    .process_count = port_process_count,
    .current_fs_base = port_current_fs_base,
    .set_current_fs_base = port_set_fs_base,
    .current_cpu_times = port_cpu_times,
    .exit_current = port_exit_current,
    .exit_current_signal = user_process_exit_signal,
    .yield_current = port_yield_current,
    .sleep_until_ns = port_sleep_until_ns,
    .clone_current = user_process_clone_current,
    .wait_child = user_process_wait_child,
    .set_tid_address = user_process_set_tid_address,
    .exit_group_current = user_process_exit_group,
    .exec_current = user_process_exec_current,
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
    ks_set_memory_ops(&g_memory_ops);
    ks_set_file_ops(&g_file_ops);
    ks_set_task_ops(&g_task_ops);
    ks_set_system_ops(&g_system_ops);
    ks_set_log_ops(&g_log_ops);
    kb_debug_puts("ks: minimal host ops registered\n");
}
