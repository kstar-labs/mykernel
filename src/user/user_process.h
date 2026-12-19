#ifndef MYKERNEL_USER_PROCESS_H
#define MYKERNEL_USER_PROCESS_H

#include "ktypes.h"

struct kt_task;
struct ks_host_task_policy;
struct ks_host_signal_state;

#define USER_CWD_MAX 128U

/* One-time per-CPU user-mode setup after the IDT/task subsystem is ready. */
void user_process_init(void);

/* Create the initial user task and block until it exits. */
int user_process_run_init(void);

/* Hook called by the kt port before the architecture context switch. */
void user_process_context_switch(struct kt_task *prev, struct kt_task *next);

/* Current-task queries used by the ks host port. */
bool user_process_current_is_user(void);
uint32_t user_process_current_pid(void);
uint32_t user_process_current_tid(void);
uint32_t user_process_current_ppid(void);
uint32_t user_process_current_uid(void);
uint32_t user_process_current_euid(void);
uint32_t user_process_current_gid(void);
uint32_t user_process_current_egid(void);
int user_process_set_current_ids(uint32_t uid, uint32_t euid,
                                 uint32_t gid, uint32_t egid);
int user_process_setpgid(int pid, int pgid);
int user_process_getpgid(int pid, uint32_t *pgid);
int user_process_getsid(int pid, uint32_t *sid);
int user_process_setsid(uint32_t *sid);
int user_process_getgroups(uint32_t *groups, uint32_t capacity,
                           uint32_t *count);
int user_process_setgroups(const uint32_t *groups, uint32_t count);
struct ks_host_task_policy *user_process_task_policy(void);
struct ks_host_task_policy *user_process_task_policy_by_pid(
    int pid, uint32_t *uid, uint32_t *euid);
struct ks_host_signal_state *user_process_signal_state(void);
bool user_process_signal_pending_effective(void);
int user_process_send_signal(int pid, int tid, int sig);
uint64_t user_process_signal_mask_get(void);
void user_process_signal_mask_set(uint64_t mask);
uint64_t user_process_signal_saved_mask_get(void);
void user_process_signal_saved_mask_set(uint64_t mask);
uint32_t user_process_process_count(void);
uint64_t user_process_current_fs_base(void);
int user_process_set_fs_base(uint64_t base);
const char *user_process_current_cwd(void);
int user_process_chdir(const char *path);
uint64_t user_process_brk_current(void);
void user_process_set_brk_current(uint64_t value);
uint64_t user_process_map_next(void);
void user_process_set_map_next(uint64_t value);
int user_process_futex_wait(uint64_t uaddr, uint32_t expected,
                            uint64_t deadline_ns);
int user_process_futex_wake(uint64_t uaddr, int count);

/* Process termination; invoked from the ks exit_current host op. */
void user_process_exit(int status);
void user_process_exit_signal(int sig);

/* ks host ops: fork a real kt user task and wait for one child. */
int user_process_clone_current(uint64_t flags, uint64_t child_stack,
                               uint64_t parent_tidptr, uint64_t tls,
                               uint64_t child_tidptr, void *frame);
int user_process_wait_child(int pid, int options, int *exit_code,
                            int *exit_signal, uint64_t *utime_ns,
                            uint64_t *stime_ns);
uint32_t user_process_set_tid_address(uint64_t uaddr);
void user_process_exit_group(int status);
int user_process_exec_current(int dirfd, const char *path, uint64_t flags,
                              char *const argv[], char *const envp[],
                              void *frame);

#endif /* MYKERNEL_USER_PROCESS_H */
