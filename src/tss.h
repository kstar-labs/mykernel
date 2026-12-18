#ifndef MYKERNEL_TSS_H
#define MYKERNEL_TSS_H

#include "ktypes.h"

/* Install the BSP TSS descriptor in the boot GDT and load TR. */
void tss_init(void);
void tss_set_rsp0(uintptr_t rsp0);
uintptr_t tss_get_rsp0(void);

#endif /* MYKERNEL_TSS_H */
