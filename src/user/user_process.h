#ifndef MYKERNEL_USER_PROCESS_H
#define MYKERNEL_USER_PROCESS_H

#include "ktypes.h"

struct kt_task;

/* Initialize the kproc process table and user-process subsystem. */
void user_process_init(void);

/* Create the initial user task and block until it exits. */
int user_process_run_init(void);

/* Hook called by the kt port before the architecture context switch. */
void user_process_context_switch(struct kt_task *prev, struct kt_task *next);

/* Resolve and exec a user image through the host filesystem. */
int ks_host_task_exec_current(int dirfd, const char *path, uint64_t flags,
                              char *const argv[], char *const envp[],
                              void *frame);

/*
 * ITIMER_REAL support for the Linux setitimer/getitimer syscalls. The value
 * pointers are user addresses and are copied with the normal user-copy helpers.
 */
int user_process_itimer_syscall(int which, const void *new_value,
                                void *old_value, bool get);

/*
 * If the current user process's ITIMER_REAL has expired, queue SIGALRM and
 * advance (or disarm) the timer. Used by blocking network syscalls as a
 * user-context timer checkpoint.
 */
bool user_process_itimer_check_current(void);

#endif /* MYKERNEL_USER_PROCESS_H */
