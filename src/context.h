#ifndef MYKERNEL_CONTEXT_H
#define MYKERNEL_CONTEXT_H

#include "ktypes.h"

struct mykernel_jmp_buf {
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t rsp;
    uint64_t rip;
};

int mykernel_setjmp(struct mykernel_jmp_buf *buf);
void mykernel_longjmp(struct mykernel_jmp_buf *buf, int value)
    __attribute__((noreturn));

#endif /* MYKERNEL_CONTEXT_H */
