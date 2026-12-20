#ifndef KS_HOST_OPS_H
#define KS_HOST_OPS_H

#include "ktypes.h"
#include "kproc.h"

/*
 * Fixed host symbol names for the ks host ops contract.
 *
 * Hosts implement required functions here. Optional functions have weak kproc
 * defaults in kpm/ks_host_defaults.c and may be overridden by defining a
 * strong function with the same name. The generated table and registration
 * function are produced by kpm from host_contract.toml.
 */

void ks_host_ops_register(void);

/* required: copy_from_user */
int ks_host_memory_copy_from_user(void *kdst, const void *usrc, uint64_t len);

/* required: copy_to_user */
int ks_host_memory_copy_to_user(void *udst, const void *ksrc, uint64_t len);

/* required: copy_string_from_user */
int ks_host_memory_copy_string_from_user(const char *usrc, char *kdst, int maxlen);

/* required: copy_string_to_user */
int ks_host_memory_copy_string_to_user(const char *ksrc, char *udst, int maxlen);

/* required: user_range_accessible */
bool ks_host_memory_user_range_accessible(const void *uptr, uint64_t len);

/* required: total_pages */
uint64_t ks_host_memory_total_pages(void);

/* required: free_pages */
uint64_t ks_host_memory_free_pages(void);

/* required: page_size */
uint64_t ks_host_memory_page_size(void);

/* required: sigret_page */
uint64_t ks_host_memory_sigret_page(void);

/* optional (weak kproc default): brk */
void *ks_host_memory_brk(void *addr);

/* optional (weak kproc default): sbrk */
void *ks_host_memory_sbrk(int64_t increment);

/* optional (weak kproc default): mmap */
uint64_t ks_host_memory_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t offset);

/* optional (weak kproc default): munmap */
uint64_t ks_host_memory_munmap(uint64_t addr, uint64_t len);

/* optional (weak kproc default): mprotect */
uint64_t ks_host_memory_mprotect(uint64_t addr, uint64_t len, int prot);

/* optional (weak kproc default): mremap */
uint64_t ks_host_memory_mremap(uint64_t old_addr, uint64_t old_size, uint64_t new_size, int flags, uint64_t new_addr);

/* required: alloc */
void *ks_host_memory_alloc(uint64_t size);

/* required: free */
void ks_host_memory_free(void *ptr);

/* optional (weak kproc default): current_pid */
uint32_t ks_host_task_current_pid(void);

/* optional (weak kproc default): current_tid */
uint32_t ks_host_task_current_tid(void);

/* optional (weak kproc default): current_ppid */
uint32_t ks_host_task_current_ppid(void);

/* optional (weak kproc default): current_uid */
uint32_t ks_host_task_current_uid(void);

/* optional (weak kproc default): current_euid */
uint32_t ks_host_task_current_euid(void);

/* optional (weak kproc default): current_gid */
uint32_t ks_host_task_current_gid(void);

/* optional (weak kproc default): current_egid */
uint32_t ks_host_task_current_egid(void);

/* optional (weak kproc default): set_current_ids */
int ks_host_task_set_current_ids(uint32_t uid, uint32_t euid, uint32_t gid, uint32_t egid);

/* optional (weak kproc default): setpgid */
int ks_host_task_setpgid(int pid, int pgid);

/* optional (weak kproc default): getpgid */
int ks_host_task_getpgid(int pid, uint32_t *pgid);

/* optional (weak kproc default): getsid */
int ks_host_task_getsid(int pid, uint32_t *sid);

/* optional (weak kproc default): setsid */
int ks_host_task_setsid(uint32_t *sid);

/* optional (weak kproc default): getgroups */
int ks_host_task_getgroups(uint32_t *groups, uint32_t capacity, uint32_t *count);

/* optional (weak kproc default): setgroups */
int ks_host_task_setgroups(const uint32_t *groups, uint32_t count);

/* optional (weak kproc default): current_is_user_process */
bool ks_host_task_current_is_user_process(void);

/* optional (weak kproc default): process_count */
uint32_t ks_host_task_process_count(void);

/* optional (weak kproc default): current_fs_base */
uint64_t ks_host_task_current_fs_base(void);

/* optional (weak kproc default): set_current_fs_base */
int ks_host_task_set_current_fs_base(uint64_t fs_base);

/* required: current_cpu_times */
void ks_host_task_current_cpu_times(uint64_t *utime_ns, uint64_t *stime_ns);

/* optional (weak kproc default): exit_current */
void ks_host_task_exit_current(int status);

/* optional (weak kproc default): exit_current_signal */
void ks_host_task_exit_current_signal(int sig);

/* optional (weak kproc default): yield_current */
int ks_host_task_yield_current(void);

/* optional (weak kproc default): sleep_until_ns */
int ks_host_task_sleep_until_ns(uint64_t deadline_ns);

/* optional (weak kproc default): clone_current */
int ks_host_task_clone_current(uint64_t flags, uint64_t child_stack, uint64_t parent_tidptr, uint64_t tls, uint64_t child_tidptr, void *frame);

/* optional (weak kproc default): wait_child */
int ks_host_task_wait_child(int pid, int options, int *exit_code, int *exit_signal, uint64_t *utime_ns, uint64_t *stime_ns);

/* optional (weak kproc default): set_tid_address */
uint32_t ks_host_task_set_tid_address(uint64_t uaddr);

/* optional (weak kproc default): exit_group_current */
void ks_host_task_exit_group_current(int status);

/* required: exec_current */
int ks_host_task_exec_current(int dirfd, const char *path, uint64_t flags, char *const argv[], char *const envp[], void *frame);

/* optional (weak kproc default): signal_state */
struct kproc_signal_state *ks_host_task_signal_state(void);

/* optional (weak kproc default): send_signal */
int ks_host_task_send_signal(int pid, int tid, int sig);

/* optional (weak kproc default): futex_wait */
int ks_host_task_futex_wait(uint64_t uaddr, uint32_t expected, uint64_t deadline_ns);

/* optional (weak kproc default): futex_wake */
int ks_host_task_futex_wake(uint64_t uaddr, int count);

/* optional (weak kproc default): task_policy */
struct kproc_task_policy *ks_host_task_task_policy(void);

/* optional (weak kproc default): task_policy_by_pid */
struct kproc_task_policy *ks_host_task_task_policy_by_pid(int pid, uint32_t *uid, uint32_t *euid);

/* optional (weak kproc default): signal_mask_get */
uint64_t ks_host_task_signal_mask_get(void);

/* optional (weak kproc default): signal_mask_set */
void ks_host_task_signal_mask_set(uint64_t mask);

/* optional (weak kproc default): signal_saved_mask_get */
uint64_t ks_host_task_signal_saved_mask_get(void);

/* optional (weak kproc default): signal_saved_mask_set */
void ks_host_task_signal_saved_mask_set(uint64_t mask);

#endif /* KS_HOST_OPS_H */