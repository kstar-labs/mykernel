#if defined(__x86_64__)
/* Minimal IOAPIC redirection-table setup for mykernel's x86_64 target. */
#include "ioapic.h"

#include "lapic.h"

#define IOAPIC_PHYS_BASE 0xFEC00000ULL
#define IOAPIC_REGSEL    0x00U
#define IOAPIC_REGWIN    0x10U

static void ioapic_write(uint32_t reg, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)IOAPIC_PHYS_BASE = reg;
    *(volatile uint32_t *)(uintptr_t)(IOAPIC_PHYS_BASE + IOAPIC_REGWIN) =
        value;
}

void mykernel_ioapic_route(uint32_t gsi, uint32_t vector)
{
    uint32_t low;
    uint32_t high;
    uint32_t entry;

    if (gsi >= 24U || vector == 0U || vector > 0xFFU)
        return;
    entry = 0x10U + gsi * 2U;
    low = vector | (1U << 15); /* level-triggered, active high, unmasked */
    high = (mykernel_lapic_id() & 0xFFU) << 24;

    ioapic_write(entry + 1U, high);
    ioapic_write(entry, low);
}

#endif /* __x86_64__ */
