/* Polled COM1 input for the interactive busybox shell. */
#include "serial.h"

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
