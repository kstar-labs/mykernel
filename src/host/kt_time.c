#if defined(__x86_64__)
/* x86_64 time port for kt: TSC reading and LAPIC timer programming. */
#include "kt.h"

#include "delay.h"
#include "kb.h"
#include "lapic.h"

#define X86_TSC_MIN_HZ 50000000ULL
#define X86_TSC_MAX_HZ 10000000000ULL
#define TIMER_VECTOR 0x20U

typedef struct {
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
} cpuid_result_t;

static uint64_t time_tsc_hz;
static const char *time_tsc_source = "none";

static cpuid_result_t time_cpuid(uint32_t leaf)
{
    cpuid_result_t out;

    __asm__ volatile("cpuid"
                     : "=a"(out.eax), "=b"(out.ebx), "=c"(out.ecx),
                       "=d"(out.edx)
                     : "a"(leaf));
    return out;
}

static uint64_t time_read_tsc(void)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("lfence; rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

static bool tsc_freq_from_cpuid(uint64_t *out_hz)
{
    cpuid_result_t max = time_cpuid(0U);

    if (max.eax >= 0x15U) {
        cpuid_result_t leaf = time_cpuid(0x15U);

        if (leaf.eax != 0U && leaf.ebx != 0U && leaf.ecx != 0U) {
            uint64_t hz = (uint64_t)leaf.ecx * (uint64_t)leaf.ebx /
                          (uint64_t)leaf.eax;

            if (hz >= X86_TSC_MIN_HZ && hz <= X86_TSC_MAX_HZ) {
                *out_hz = hz;
                return true;
            }
        }
    }
    if (max.eax >= 0x16U) {
        cpuid_result_t leaf = time_cpuid(0x16U);
        uint64_t mhz = (uint64_t)(leaf.eax & 0xFFFFU);

        if (mhz != 0U) {
            uint64_t hz = mhz * 1000000ULL;

            if (hz >= X86_TSC_MIN_HZ && hz <= X86_TSC_MAX_HZ) {
                *out_hz = hz;
                return true;
            }
        }
    }
    return false;
}

static bool tsc_freq_from_pit(uint64_t *out_hz)
{
    uint64_t start;
    uint64_t end;
    uint64_t hz;

    start = time_read_tsc();
    mykernel_delay_us(10000U);
    end = time_read_tsc();
    if (end <= start)
        return false;
    /* TSC ticks during a 10 ms PIT interval -> convert to Hz. */
    hz = (end - start) * 100ULL;
    if (hz < X86_TSC_MIN_HZ || hz > X86_TSC_MAX_HZ)
        return false;
    *out_hz = hz;
    return true;
}

void kt_port_time_init_bsp(void)
{
    uint64_t hz = 0U;
    const char *source = "none";

    if (time_tsc_hz != 0U)
        kt_host_panic("port_time_init_bsp: already initialized");
    if (tsc_freq_from_cpuid(&hz)) {
        source = "cpuid";
    } else if (tsc_freq_from_pit(&hz)) {
        source = "pit";
    } else {
        hz = 0U;
        source = "none";
    }
    time_tsc_hz = hz;
    time_tsc_source = source;
}

bool kt_port_time_highres_available(void)
{
    return time_tsc_hz != 0U;
}

uint64_t kt_port_time_now_counter(void)
{
    return time_read_tsc();
}

uint64_t kt_port_time_counter_frequency(void)
{
    return time_tsc_hz;
}

const char *kt_port_time_source(void)
{
    return time_tsc_source;
}

bool kt_port_time_oneshot_supported(void)
{
    cpuid_result_t leaf = time_cpuid(1U);

    return (leaf.ecx & (1U << 24)) != 0U;
}

void kt_port_timer_init_bsp(uint32_t tick_hz)
{
    if (!kt_port_time_highres_available() || !kt_port_time_oneshot_supported())
        mykernel_lapic_timer_calibrate(tick_hz);
}

void kt_port_timer_start_oneshot(void)
{
    mykernel_lapic_timer_start_oneshot(TIMER_VECTOR);
}

void kt_port_timer_start_periodic(uint32_t tick_hz)
{
    mykernel_lapic_timer_start_periodic(TIMER_VECTOR, tick_hz);
}

void kt_port_timer_arm_ns(uint64_t deadline_ns)
{
    uint64_t hz = time_tsc_hz;
    uint64_t deadline_tsc;

    if (hz == 0U)
        kt_host_panic("port_timer_arm_ns: highres timer is not initialized");
    deadline_tsc = (deadline_ns / KT_TIME_NS_PER_SEC) * hz +
                   ((deadline_ns % KT_TIME_NS_PER_SEC) * hz) /
                       KT_TIME_NS_PER_SEC;
    mykernel_lapic_timer_arm_tsc(deadline_tsc);
}

void kt_port_timer_handle_interrupt(void)
{
    kt_timer_interrupt();
    mykernel_lapic_eoi();
}

#endif /* __x86_64__ */
