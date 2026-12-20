#ifndef MYKERNEL_SYSCALL_H
#define MYKERNEL_SYSCALL_H

#include "idt.h"

/* Configure the user syscall entry for the current architecture. */
void mykernel_syscall_init(void);
void mykernel_syscall_dispatch(struct trap_frame *frame);

#if defined(__x86_64__)
/* x86_64 SYSCALL entry scratch state. */
extern uint64_t g_syscall_kernel_rsp;
extern uint64_t g_syscall_user_rsp;
#endif

#endif /* MYKERNEL_SYSCALL_H */
