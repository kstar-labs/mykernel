#ifndef MYKERNEL_USER_SPACE_H
#define MYKERNEL_USER_SPACE_H

#include "ktypes.h"

/* Build and verify the per-process user page-table root. */
void user_space_init(void);
uint64_t user_space_root_pa(void);
void user_space_prepare_ring3_test(void);

#endif /* MYKERNEL_USER_SPACE_H */
