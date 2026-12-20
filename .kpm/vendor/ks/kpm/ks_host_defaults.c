/*
 * Optional ks host ops provided as weak defaults by the ks package.
 *
 * A consumer can override any of these by defining a strong function with the
 * same fixed contract name. Required ops intentionally have no default here so
 * missing implementations fail at link time.
 */
#include "ks_host_ops.h"
#include "kproc.h"

#define KS_WEAK __attribute__((weak))

KS_WEAK void * ks_host_memory_brk(void *addr)
{
    return kproc_process_brk_current(addr);
}

KS_WEAK void * ks_host_memory_sbrk(int64_t increment)
{
    return kproc_process_sbrk_current(increment);
}

KS_WEAK uint64_t ks_host_memory_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t offset)
{
    return kproc_process_mmap_current(addr, len, prot, flags, fd, offset);
}

KS_WEAK uint64_t ks_host_memory_munmap(uint64_t addr, uint64_t len)
{
    return kproc_process_munmap_current(addr, len);
}

KS_WEAK uint64_t ks_host_memory_mprotect(uint64_t addr, uint64_t len, int prot)
{
    return kproc_process_mprotect_current(addr, len, prot);
}

KS_WEAK uint64_t ks_host_memory_mremap(uint64_t old_addr, uint64_t old_size, uint64_t new_size, int flags, uint64_t new_addr)
{
    return kproc_process_mremap_current(old_addr, old_size, new_size, flags, new_addr);
}

KS_WEAK uint32_t ks_host_task_current_pid(void)
{
    return kproc_process_current_pid();
}

KS_WEAK uint32_t ks_host_task_current_tid(void)
{
    return kproc_process_current_tid();
}

KS_WEAK uint32_t ks_host_task_current_ppid(void)
{
    return kproc_process_current_ppid();
}

KS_WEAK uint32_t ks_host_task_current_uid(void)
{
    return kproc_process_current_uid();
}

KS_WEAK uint32_t ks_host_task_current_euid(void)
{
    return kproc_process_current_euid();
}

KS_WEAK uint32_t ks_host_task_current_gid(void)
{
    return kproc_process_current_gid();
}

KS_WEAK uint32_t ks_host_task_current_egid(void)
{
    return kproc_process_current_egid();
}

KS_WEAK int ks_host_task_set_current_ids(uint32_t uid, uint32_t euid, uint32_t gid, uint32_t egid)
{
    return kproc_process_set_current_ids(uid, euid, gid, egid);
}

KS_WEAK int ks_host_task_setpgid(int pid, int pgid)
{
    return kproc_process_setpgid(pid, pgid);
}

KS_WEAK int ks_host_task_getpgid(int pid, uint32_t *pgid)
{
    return kproc_process_getpgid(pid, pgid);
}

KS_WEAK int ks_host_task_getsid(int pid, uint32_t *sid)
{
    return kproc_process_getsid(pid, sid);
}

KS_WEAK int ks_host_task_setsid(uint32_t *sid)
{
    return kproc_process_setsid(sid);
}

KS_WEAK int ks_host_task_getgroups(uint32_t *groups, uint32_t capacity, uint32_t *count)
{
    return kproc_process_getgroups(groups, capacity, count);
}

KS_WEAK int ks_host_task_setgroups(const uint32_t *groups, uint32_t count)
{
    return kproc_process_setgroups(groups, count);
}

KS_WEAK bool ks_host_task_current_is_user_process(void)
{
    return kproc_process_current_is_user_process();
}

KS_WEAK uint32_t ks_host_task_process_count(void)
{
    return kproc_process_count();
}

KS_WEAK uint64_t ks_host_task_current_fs_base(void)
{
    return kproc_process_current_fs_base();
}

KS_WEAK int ks_host_task_set_current_fs_base(uint64_t fs_base)
{
    return kproc_process_set_current_fs_base(fs_base);
}

KS_WEAK void ks_host_task_exit_current(int status)
{
    kproc_process_exit(status);
}

KS_WEAK void ks_host_task_exit_current_signal(int sig)
{
    kproc_process_exit_signal(sig);
}

KS_WEAK int ks_host_task_yield_current(void)
{
    return kproc_process_yield_current();
}

KS_WEAK int ks_host_task_sleep_until_ns(uint64_t deadline_ns)
{
    return kproc_process_sleep_until_ns(deadline_ns);
}

KS_WEAK int ks_host_task_clone_current(uint64_t flags, uint64_t child_stack, uint64_t parent_tidptr, uint64_t tls, uint64_t child_tidptr, void *frame)
{
    return kproc_process_clone_current(flags, child_stack, parent_tidptr, tls, child_tidptr, frame);
}

KS_WEAK int ks_host_task_wait_child(int pid, int options, int *exit_code, int *exit_signal, uint64_t *utime_ns, uint64_t *stime_ns)
{
    return kproc_process_wait_child(pid, options, exit_code, exit_signal, utime_ns, stime_ns);
}

KS_WEAK uint32_t ks_host_task_set_tid_address(uint64_t uaddr)
{
    return kproc_process_set_tid_address(uaddr);
}

KS_WEAK void ks_host_task_exit_group_current(int status)
{
    kproc_process_exit_group_current(status);
}

KS_WEAK struct ks_host_signal_state * ks_host_task_signal_state(void)
{
    return kproc_process_signal_state();
}

KS_WEAK int ks_host_task_send_signal(int pid, int tid, int sig)
{
    return kproc_process_send_signal(pid, tid, sig);
}

KS_WEAK int ks_host_task_futex_wait(uint64_t uaddr, uint32_t expected, uint64_t deadline_ns)
{
    return kproc_process_futex_wait(uaddr, expected, deadline_ns);
}

KS_WEAK int ks_host_task_futex_wake(uint64_t uaddr, int count)
{
    return kproc_process_futex_wake(uaddr, count);
}

KS_WEAK struct ks_host_task_policy * ks_host_task_task_policy(void)
{
    return kproc_process_task_policy();
}

KS_WEAK struct ks_host_task_policy * ks_host_task_task_policy_by_pid(int pid, uint32_t *uid, uint32_t *euid)
{
    return kproc_process_task_policy_by_pid(pid, uid, euid);
}

KS_WEAK uint64_t ks_host_task_signal_mask_get(void)
{
    return kproc_process_signal_mask_get();
}

KS_WEAK void ks_host_task_signal_mask_set(uint64_t mask)
{
    kproc_process_signal_mask_set(mask);
}

KS_WEAK uint64_t ks_host_task_signal_saved_mask_get(void)
{
    return kproc_process_signal_saved_mask_get();
}

KS_WEAK void ks_host_task_signal_saved_mask_set(uint64_t mask)
{
    kproc_process_signal_saved_mask_set(mask);
}

KS_WEAK void ks_host_system_syscall_latency(uint64_t duration_ns, uint32_t syscall_nr)
{
    (void)duration_ns; (void)syscall_nr;
}

KS_WEAK void ks_host_log_vprintf(uint32_t level, uint64_t module, const char *fmt, ks_va_list ap)
{
    (void)level; (void)module; (void)fmt; (void)ap;
}

KS_WEAK int ks_host_log_vformat(char *buf, int size, const char *fmt, ks_va_list ap)
{
    (void)fmt; (void)ap; if (buf != 0 && size > 0) buf[0] = 0; return -1;
}
