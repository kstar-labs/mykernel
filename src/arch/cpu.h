#ifndef MYKERNEL_CPU_H
#define MYKERNEL_CPU_H

#include "ktypes.h"

void mykernel_cpu_enable_sse(void);
void mykernel_load_cr3(uint64_t root_pa);
void mykernel_set_fs_base(uint64_t base);

/* Architecture-neutral boot/CPU hooks implemented in arch/cpu.c. */
void mykernel_arch_early_init(void);
void mykernel_arch_irq_init(void);
void mykernel_arch_irq_cpu_init(uint32_t cpu);
void mykernel_arch_idle_wait(void);
uint64_t mykernel_kernel_address_space_root(void);
void mykernel_arch_set_percpu(void *base);
void *mykernel_arch_get_percpu(void);
void mykernel_arch_send_resched_ipi(uint32_t cpu);

#endif /* MYKERNEL_CPU_H */
