#if defined(__x86_64__)
/* Minimal xAPIC support for mykernel: SVR enable, IPIs and LAPIC timer. */
#include "lapic.h"

#include "delay.h"
#include "kb.h"

#define LAPIC_ID            0x020U
#define LAPIC_TPR           0x080U
#define LAPIC_EOI_REG       0x0B0U
#define LAPIC_SVR           0x0F0U
#define LAPIC_ESR           0x280U
#define LAPIC_ICR_LOW       0x300U
#define LAPIC_ICR_HIGH      0x310U
#define LAPIC_LVT_TIMER     0x320U
#define LAPIC_LVT_LINT0     0x350U
#define LAPIC_LVT_LINT1     0x360U
#define LAPIC_LVT_ERROR     0x370U
#define LAPIC_TIMER_ICR     0x380U
#define LAPIC_TIMER_CCR     0x390U
#define LAPIC_TIMER_DCR     0x3E0U

#define LAPIC_SVR_ENABLE    (1U << 8)
#define LAPIC_LVT_MASKED    (1U << 16)
#define LAPIC_ICR_BUSY      (1U << 12)
#define LAPIC_ICR_LEVEL     (1U << 14)
#define LAPIC_TIMER_PERIODIC (1U << 17)
#define LAPIC_TIMER_TSC_DEADLINE (1U << 18)
#define LAPIC_TIMER_DIV_16   0x03U

#define LAPIC_BASE_MSR      0x1BU
#define LAPIC_BASE_ADDR     0xFEE00000ULL
#define IA32_TSC_DEADLINE   0x6E0U
#define LAPIC_SPURIOUS_VECTOR 0xFFU

static uint32_t calibrated_ticks;

static inline uint64_t lapic_rdmsr(uint32_t msr)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static inline void lapic_wrmsr(uint32_t msr, uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

static inline uint32_t lapic_read(uint32_t offset)
{
    return *(volatile uint32_t *)(uintptr_t)(LAPIC_BASE_ADDR + offset);
}

static inline void lapic_write(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)(LAPIC_BASE_ADDR + offset) = value;
}

static void lapic_wait_icr_idle(void)
{
    while ((lapic_read(LAPIC_ICR_LOW) & LAPIC_ICR_BUSY) != 0U)
        __asm__ volatile("pause");
}

void mykernel_lapic_init(void)
{
    uint64_t apic_base = lapic_rdmsr(LAPIC_BASE_MSR);

    if ((apic_base & (1ULL << 10)) != 0U) {
        kb_debug_puts("lapic: x2APIC is not supported\n");
        kb_system_poweroff();
    }
    if ((apic_base & (1ULL << 11)) == 0U) {
        apic_base |= 1ULL << 11;
        lapic_wrmsr(LAPIC_BASE_MSR, apic_base);
    }
    if ((apic_base & ~0xFFFULL) != LAPIC_BASE_ADDR) {
        kb_debug_puts("lapic: unexpected LAPIC base\n");
        kb_system_poweroff();
    }

    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT0, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT1, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_LVT_ERROR, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_TPR, 0U);
    lapic_write(LAPIC_ESR, 0U);
    lapic_write(LAPIC_SVR, LAPIC_SVR_ENABLE | LAPIC_SPURIOUS_VECTOR);
}

uint32_t mykernel_lapic_id(void)
{
    return lapic_read(LAPIC_ID) >> 24;
}

void mykernel_lapic_eoi(void)
{
    lapic_write(LAPIC_EOI_REG, 0U);
}

void mykernel_lapic_send_ipi(uint32_t apic_id, uint8_t vector)
{
    lapic_wait_icr_idle();
    __asm__ volatile("mfence" : : : "memory");
    lapic_write(LAPIC_ICR_HIGH, (apic_id & 0xFFU) << 24);
    lapic_write(LAPIC_ICR_LOW, LAPIC_ICR_LEVEL | (uint32_t)vector);
    lapic_wait_icr_idle();
}

void mykernel_lapic_timer_calibrate(uint32_t hz)
{
    uint32_t elapsed;
    uint64_t ticks_per_interrupt;

    if (hz == 0U) {
        kb_debug_puts("lapic: zero timer hz\n");
        kb_system_poweroff();
    }
    lapic_write(LAPIC_TIMER_DCR, LAPIC_TIMER_DIV_16);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write(LAPIC_TIMER_ICR, 0xFFFFFFFFU);
    mykernel_delay_ms(10U);
    elapsed = 0xFFFFFFFFU - lapic_read(LAPIC_TIMER_CCR);
    lapic_write(LAPIC_TIMER_ICR, 0U);
    if (elapsed == 0U) {
        kb_debug_puts("lapic: timer calibration failed\n");
        kb_system_poweroff();
    }
    ticks_per_interrupt = ((uint64_t)elapsed * 100ULL) / (uint64_t)hz;
    if (ticks_per_interrupt == 0U)
        ticks_per_interrupt = 1U;
    if (ticks_per_interrupt > 0xFFFFFFFFULL)
        ticks_per_interrupt = 0xFFFFFFFFULL;
    calibrated_ticks = (uint32_t)ticks_per_interrupt;
}

void mykernel_lapic_timer_start_periodic(uint8_t vector, uint32_t hz)
{
    (void)hz;
    if (calibrated_ticks == 0U) {
        kb_debug_puts("lapic: timer is not calibrated\n");
        kb_system_poweroff();
    }
    lapic_write(LAPIC_TIMER_DCR, LAPIC_TIMER_DIV_16);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED | (uint32_t)vector);
    lapic_write(LAPIC_TIMER_ICR, 0U);
    lapic_write(LAPIC_TIMER_ICR, calibrated_ticks);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_TIMER_PERIODIC | (uint32_t)vector);
}

void mykernel_lapic_timer_start_oneshot(uint8_t vector)
{
    lapic_write(LAPIC_TIMER_DCR, LAPIC_TIMER_DIV_16);
    lapic_write(LAPIC_TIMER_ICR, 0U);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_LVT_MASKED | (uint32_t)vector);
    lapic_wrmsr(IA32_TSC_DEADLINE, 0U);
    lapic_write(LAPIC_LVT_TIMER,
                LAPIC_TIMER_TSC_DEADLINE | (uint32_t)vector);
}

void mykernel_lapic_timer_arm_tsc(uint64_t deadline_tsc)
{
    lapic_wrmsr(IA32_TSC_DEADLINE, deadline_tsc);
}

#endif /* __x86_64__ */
