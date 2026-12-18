#ifndef MYKERNEL_SYSCALL_H
#define MYKERNEL_SYSCALL_H

#include "idt.h"

/* Configure SYSCALL MSRs for the single BSP user test path. */
void mykernel_syscall_init(void);
void mykernel_syscall_dispatch(struct trap_frame *frame);

/* Filled by the ring3 entry path and consumed by syscall entry. */
extern uint64_t g_syscall_kernel_rsp;
extern uint64_t g_syscall_user_rsp;

#endif /* MYKERNEL_SYSCALL_H */
