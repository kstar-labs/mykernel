/* Polled serial input for the interactive BusyBox shell. */
#include "serial.h"

#if defined(__aarch64__)
#include "ktypes.h"

#define PL011_PHYS_BASE 0x09000000ULL
#define PL011_DR        0x00U
#define PL011_FR        0x18U
#define PL011_FR_RXFE   (1U << 4)

extern char __kb_vma_offset[];

static volatile uint32_t *pl011_reg(uint32_t offset)
{
    uintptr_t base = (uintptr_t)(PL011_PHYS_BASE +
                                 (uint64_t)(uintptr_t)__kb_vma_offset);

    return (volatile uint32_t *)(base + offset);
}

bool mykernel_serial_has_data(void)
{
    return ((*pl011_reg(PL011_FR)) & PL011_FR_RXFE) == 0U;
}

uint8_t mykernel_serial_getc(void)
{
    while (!mykernel_serial_has_data())
        __asm__ volatile("yield" ::: "memory");
    {
        uint32_t value = *pl011_reg(PL011_DR) & 0xFFU;

        if (value == '\r')
            value = '\n';
        return (uint8_t)value;
    }
}

#else

#define COM1 0x3F8U
#define COM1_LSR 0x3FDU
#define LSR_DATA_READY 0x01U

static inline uint8_t serial_inb(uint16_t port)
{
    uint8_t value;

    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

bool mykernel_serial_has_data(void)
{
    return (serial_inb(COM1_LSR) & LSR_DATA_READY) != 0U;
}

uint8_t mykernel_serial_getc(void)
{
    uint8_t value;

    while (!mykernel_serial_has_data())
        __asm__ volatile("pause");
    value = serial_inb(COM1);
    if (value == '\r')
        value = '\n';
    return value;
}

#endif
