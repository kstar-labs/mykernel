#ifndef MYKERNEL_USER_LOADER_H
#define MYKERNEL_USER_LOADER_H

#include "ktypes.h"

void user_loader_init(void);
uint64_t user_loader_entry(void);
uint64_t user_loader_rsp(void);

#endif /* MYKERNEL_USER_LOADER_H */
