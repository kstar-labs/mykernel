#ifndef MYKERNEL_AARCH64_GIC_H
#define MYKERNEL_AARCH64_GIC_H

#include "ktypes.h"

void mykernel_gic_init(void);
void mykernel_gic_cpu_init(uint32_t cpu_index);
uint32_t mykernel_gic_ack(void);
void mykernel_gic_eoi(uint32_t iar);
void mykernel_gic_send_sgi(uint32_t cpu_index);

#endif /* MYKERNEL_AARCH64_GIC_H */
