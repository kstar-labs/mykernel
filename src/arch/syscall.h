#ifndef MYKERNEL_SYSCALL_H
#define MYKERNEL_SYSCALL_H

#include "idt.h"

/* Configure the user syscall entry for the current architecture. */
void mykernel_syscall_init(void);
void mykernel_syscall_dispatch(struct trap_frame *frame);

/*
 * Syscall return boundary. Must run with local IRQs disabled; consumes
 * need_resched for the current task if it is preemptible.
 */
void mykernel_syscall_return_check(void);

#if defined(__x86_64__)
/* x86_64 SYSCALL entry scratch state. */
extern uint64_t g_syscall_kernel_rsp;
extern uint64_t g_syscall_user_rsp;
#endif

#endif /* MYKERNEL_SYSCALL_H */
