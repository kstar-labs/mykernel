#ifndef MYKERNEL_SMP_H
#define MYKERNEL_SMP_H

#include "kb.h"

/* Start all APs from kb boot info and wait for their kt-ready notification. */
void smp_start_secondaries(const struct kb_boot_info *boot,
                           kb_cpu_entry_fn entry);
void smp_ap_ready(uint32_t cpu);
void smp_ap_stack_bounds(uint32_t cpu, uintptr_t *stack_low,
                         uintptr_t *stack_high);
uint32_t smp_apic_id(uint32_t cpu);

#endif /* MYKERNEL_SMP_H */
