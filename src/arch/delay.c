#if defined(__x86_64__)
/* PIT channel-2 busy-wait delay used by early startup and LAPIC calibration. */
#include "delay.h"

#define PIT_CMD_PORT 0x43U
#define PIT_CH2_PORT 0x42U
#define PIT_INPUT_HZ 1193182ULL
#define PIT_CMD_CH2_MODE0 0xB0U
#define PIT_PORT61 0x61U
#define PIT_PORT61_OUT 0x20U
#define PIT_CHUNK_US 50000U
#define PIT_MAX_COUNT 0xFFFFU

static inline uint8_t mykernel_inb(uint16_t port)
{
    uint8_t value;

    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void mykernel_outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static void pit_wait_count(uint32_t count)
{
    uint8_t port61 = mykernel_inb(PIT_PORT61);

    mykernel_outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U));
    mykernel_outb(PIT_CMD_PORT, PIT_CMD_CH2_MODE0);
    mykernel_outb(PIT_CH2_PORT, (uint8_t)count);
    mykernel_outb(PIT_CH2_PORT, (uint8_t)(count >> 8));
    mykernel_outb(PIT_PORT61, (uint8_t)((port61 & ~0x02U) | 0x01U));

    while ((mykernel_inb(PIT_PORT61) & PIT_PORT61_OUT) == 0U)
        __asm__ volatile("pause");

    mykernel_outb(PIT_PORT61, (uint8_t)(port61 & ~0x03U));
}

void mykernel_delay_us(uint32_t us)
{
    while (us != 0U) {
        uint32_t chunk = us > PIT_CHUNK_US ? PIT_CHUNK_US : us;
        uint64_t ticks = ((uint64_t)chunk * PIT_INPUT_HZ + 999999ULL) /
                         1000000ULL;
        uint32_t count = (uint32_t)ticks;

        if (count == 0U)
            count = 1U;
        if (count > PIT_MAX_COUNT)
            count = PIT_MAX_COUNT;
        pit_wait_count(count);
        us -= chunk;
    }
}

void mykernel_delay_ms(uint32_t ms)
{
    while (ms-- > 0U)
        mykernel_delay_us(1000U);
}

#endif /* __x86_64__ */
