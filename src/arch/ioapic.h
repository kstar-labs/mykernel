#ifndef MYKERNEL_IOAPIC_H
#define MYKERNEL_IOAPIC_H

#include "ktypes.h"

/* Network PCI INTx vector on x86_64. */
#define MYKERNEL_IRQ_NET_VECTOR 0x31U

/* Route one GSI to a local APIC vector on the current CPU. */
void mykernel_ioapic_route(uint32_t gsi, uint32_t vector);

#endif /* MYKERNEL_IOAPIC_H */
