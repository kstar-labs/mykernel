#ifndef MYKERNEL_IRQ_H
#define MYKERNEL_IRQ_H

#include "ktypes.h"

/* Register a hardware IRQ handler by vector (x86_64) or INTID (AArch64). */
void mykernel_irq_register(uint32_t irq, void (*handler)(void *), void *arg);

/* Invoke the registered handler, if any. Safe from IRQ context. */
bool mykernel_irq_dispatch(uint32_t irq);

#endif /* MYKERNEL_IRQ_H */
