#if defined(__aarch64__)

/* AArch64 time/timer port for kt: ARM generic counter and EL1 physical timer. */
#include "kt.h"

#include "gic.h"
#include "irq.h"

#define AARCH64_TIMER_IRQ   30U
#define AARCH64_RESCHED_SGI 15U

static uint64_t counter_hz;
static uint32_t timer_tick_hz;
static bool timer_periodic;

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

static void write_cntp_ctl(uint64_t value)
{
    __asm__ volatile("msr cntp_ctl_el0, %0" : : "r"(value) : "memory");
}

static void write_cntp_cval(uint64_t value)
{
    __asm__ volatile("msr cntp_cval_el0, %0" : : "r"(value) : "memory");
}

static void write_cntp_tval(uint64_t value)
{
    __asm__ volatile("msr cntp_tval_el0, %0" : : "r"(value) : "memory");
}

static uint64_t ns_to_ticks(uint64_t ns)
{
    uint64_t seconds = ns / 1000000000ULL;
    uint64_t remainder = ns % 1000000000ULL;
    uint64_t ticks;
    uint64_t fraction;

    if (counter_hz == 0U)
        return 0U;
    if (seconds > UINT64_MAX / counter_hz)
        return UINT64_MAX;
    ticks = seconds * counter_hz;
    if (remainder != 0U && counter_hz > UINT64_MAX / remainder)
        return UINT64_MAX;
    fraction = (remainder * counter_hz) / 1000000000ULL;
    if (ticks > UINT64_MAX - fraction)
        return UINT64_MAX;
    return ticks + fraction;
}

static void timer_program_period(void)
{
    uint64_t interval;

    if (timer_tick_hz == 0U)
        timer_tick_hz = 1U;
    interval = counter_hz / timer_tick_hz;
    if (interval == 0U)
        interval = 1U;
    write_cntp_tval(interval);
    write_cntp_ctl(1U);
}

void kt_port_time_init_bsp(void)
{
    counter_hz = read_cntfrq();
    if (counter_hz == 0U)
        kt_host_panic("aarch64: CNTFRQ_EL0 is zero");
}

bool kt_port_time_highres_available(void)
{
    return counter_hz != 0U;
}

uint64_t kt_port_time_now_counter(void)
{
    return read_cntpct();
}

uint64_t kt_port_time_counter_frequency(void)
{
    return counter_hz;
}

const char *kt_port_time_source(void)
{
    return "cntpct";
}

bool kt_port_time_oneshot_supported(void)
{
    return true;
}

void kt_port_timer_init_bsp(uint32_t tick_hz)
{
    timer_tick_hz = tick_hz;
    if (timer_tick_hz == 0U)
        timer_tick_hz = 1U;
    timer_periodic = false;
    write_cntp_ctl(0U);
}

void kt_port_timer_start_oneshot(void)
{
    timer_periodic = false;
    write_cntp_ctl(0U);
}

void kt_port_timer_start_periodic(uint32_t tick_hz)
{
    timer_tick_hz = tick_hz;
    timer_periodic = true;
    timer_program_period();
}

void kt_port_timer_arm_ns(uint64_t deadline_ns)
{
    uint64_t deadline_ticks = ns_to_ticks(deadline_ns);
    uint64_t now = read_cntpct();

    if (deadline_ticks <= now)
        deadline_ticks = now + 1U;
    write_cntp_cval(deadline_ticks);
    write_cntp_ctl(1U);
}

void kt_port_timer_handle_interrupt(void)
{
    uint32_t iar = mykernel_gic_ack();
    uint32_t id = iar & 0xFFFFFFU;

    if (id >= 1020U)
        return;
    if (id == AARCH64_RESCHED_SGI)
        kt_sched_request_resched();
    else if (id == AARCH64_TIMER_IRQ) {
        kt_timer_interrupt();
        if (timer_periodic)
            timer_program_period();
    } else {
        (void)mykernel_irq_dispatch(id);
    }
    mykernel_gic_eoi(iar);
}

#endif /* __aarch64__ */
