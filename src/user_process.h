#ifndef MYKERNEL_USER_PROCESS_H
#define MYKERNEL_USER_PROCESS_H

#include "ktypes.h"

uint32_t user_process_current_pid(void);
uint32_t user_process_current_tid(void);
uint32_t user_process_current_ppid(void);
uint32_t user_process_process_count(void);
int user_process_fork(uint64_t flags, uint64_t child_stack, void *frame);
int user_process_wait_child(int pid, int options, int *exit_code,
                            uint64_t *utime_ns, uint64_t *stime_ns);
void user_process_exit(int status);

#endif /* MYKERNEL_USER_PROCESS_H */
