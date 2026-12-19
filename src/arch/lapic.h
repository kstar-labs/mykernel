#ifndef MYKERNEL_LAPIC_H
#define MYKERNEL_LAPIC_H

#include "ktypes.h"

void mykernel_lapic_init(void);
uint32_t mykernel_lapic_id(void);
void mykernel_lapic_eoi(void);
void mykernel_lapic_send_ipi(uint32_t apic_id, uint8_t vector);

void mykernel_lapic_timer_calibrate(uint32_t hz);
void mykernel_lapic_timer_start_periodic(uint8_t vector, uint32_t hz);
void mykernel_lapic_timer_start_oneshot(uint8_t vector);
void mykernel_lapic_timer_arm_tsc(uint64_t deadline_tsc);

#endif /* MYKERNEL_LAPIC_H */
