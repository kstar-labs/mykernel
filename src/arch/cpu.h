#ifndef MYKERNEL_CPU_H
#define MYKERNEL_CPU_H

#include "ktypes.h"

void mykernel_cpu_enable_sse(void);
void mykernel_load_cr3(uint64_t root_pa);
void mykernel_set_fs_base(uint64_t base);

#endif /* MYKERNEL_CPU_H */
