#if defined(__aarch64__)

/* Architecture delay using the ARM generic counter. */
#include "delay.h"

static uint64_t read_cntfrq(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value));
    return value;
}

static uint64_t read_cntpct(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

void mykernel_delay_us(uint32_t us)
{
    uint64_t hz;
    uint64_t delta;
    uint64_t target;

    if (us == 0U)
        return;
    hz = read_cntfrq();
    if (hz == 0U)
        return;
    delta = ((uint64_t)us * hz + 999999ULL) / 1000000ULL;
    if (delta == 0U)
        delta = 1U;
    target = read_cntpct() + delta;
    while (read_cntpct() < target)
        __asm__ volatile("yield" ::: "memory");
}

void mykernel_delay_ms(uint32_t ms)
{
    while (ms-- > 0U)
        mykernel_delay_us(1000U);
}

#endif /* __aarch64__ */
