#ifndef MYKERNEL_USER_MODE_H
#define MYKERNEL_USER_MODE_H

#include "ktypes.h"

/* Enter the tiny ring3 test program in the prepared user page table. */
void mykernel_enter_ring3_test(void) __attribute__((noreturn));

#endif /* MYKERNEL_USER_MODE_H */
