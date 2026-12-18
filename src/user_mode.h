#ifndef MYKERNEL_USER_MODE_H
#define MYKERNEL_USER_MODE_H

#include "ktypes.h"

/* Enter the prepared user image in the prepared user page table. */
void mykernel_enter_user(uint64_t entry, uint64_t user_rsp) __attribute__((noreturn));

#endif /* MYKERNEL_USER_MODE_H */
