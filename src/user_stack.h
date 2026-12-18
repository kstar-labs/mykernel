#ifndef MYKERNEL_USER_STACK_H
#define MYKERNEL_USER_STACK_H

#include "ktypes.h"

bool user_stack_build(const char *const argv[], const char *const envp[],
                      uint64_t entry, uint64_t phdr, uint16_t phnum,
                      uint64_t *out_rsp);

#endif /* MYKERNEL_USER_STACK_H */
