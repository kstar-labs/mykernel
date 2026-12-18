/*
 * mykernel 的最小多核启动示例。
 *
 * 只做三件事：使能 BSP 的 xAPIC、通过 kb_cpu_start() 逐个启动 AP、等待每个
 * AP 在 C 入口报到。AP 报到后进入 cli; hlt，BSP 负责最后的关机。这里还没有
 * 调度器、IPI 或每 CPU 运行时；这些留给后续 kt/ks 阶段。
 */
#include "smp.h"

#include "kb.h"

#define SMP_AP_STACK_SIZE 16384U
#define SMP_APIC_BASE_MSR 0x1BU
#define SMP_APIC_BASE     0xFEE00000ULL

#define SMP_LAPIC_ID       0x020U
#define SMP_LAPIC_TPR      0x080U
#define SMP_LAPIC_EOI      0x0B0U
#define SMP_LAPIC_SVR      0x0F0U
#define SMP_LAPIC_ESR      0x280U
#define SMP_LAPIC_ICR_LOW  0x300U
#define SMP_LAPIC_ICR_HIGH 0x310U
#define SMP_LAPIC_LVT_TIMER 0x320U
#define SMP_LAPIC_LVT_LINT0 0x350U
#define SMP_LAPIC_LVT_LINT1 0x360U
#define SMP_LAPIC_LVT_ERROR 0x370U

#define SMP_LTV_MASKED     (1U << 16)
#define SMP_SVR_ENABLE     (1U << 8)
#define SMP_SPURIOUS_VECTOR 0xFFU

static uint8_t g_ap_stacks[KB_CONFIG_CPU_COUNT][SMP_AP_STACK_SIZE]
    __attribute__((aligned(16)));
static volatile uint32_t g_ap_ready[KB_CONFIG_CPU_COUNT];

static inline uint64_t smp_rdmsr(uint32_t msr)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static inline void smp_wrmsr(uint32_t msr, uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

static inline uint32_t smp_lapic_read(uint32_t offset)
{
    return *(volatile uint32_t *)(uintptr_t)(SMP_APIC_BASE + offset);
}

static inline void smp_lapic_write(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)(SMP_APIC_BASE + offset) = value;
}

static void smp_lapic_init_bsp(void)
{
    uint64_t apic_base = smp_rdmsr(SMP_APIC_BASE_MSR);

    if ((apic_base & (1ULL << 10)) != 0U) {
        kb_debug_puts("smp: x2APIC is not supported\n");
        kb_system_poweroff();
    }
    if ((apic_base & (1ULL << 11)) == 0U) {
        apic_base |= 1ULL << 11;
        smp_wrmsr(SMP_APIC_BASE_MSR, apic_base);
    }
    if ((apic_base & ~0xFFFULL) != SMP_APIC_BASE) {
        kb_debug_puts("smp: unexpected LAPIC base\n");
        kb_system_poweroff();
    }

    smp_lapic_write(SMP_LAPIC_LVT_TIMER, SMP_LTV_MASKED);
    smp_lapic_write(SMP_LAPIC_LVT_LINT0, SMP_LTV_MASKED);
    smp_lapic_write(SMP_LAPIC_LVT_LINT1, SMP_LTV_MASKED);
    smp_lapic_write(SMP_LAPIC_LVT_ERROR, SMP_LTV_MASKED);
    smp_lapic_write(SMP_LAPIC_TPR, 0U);
    smp_lapic_write(SMP_LAPIC_ESR, 0U);
    smp_lapic_write(SMP_LAPIC_SVR, SMP_SVR_ENABLE | SMP_SPURIOUS_VECTOR);
}

static void smp_ap_entry(uint32_t cpu_id, void *arg)
{
    (void)arg;

    if (cpu_id < KB_CONFIG_CPU_COUNT)
        __atomic_store_n(&g_ap_ready[cpu_id], 1U, __ATOMIC_RELEASE);

    for (;;)
        __asm__ volatile("cli; hlt");
}

void smp_start_secondaries(const struct kb_boot_info *boot)
{
    if (boot == NULL || boot->cpus == NULL) {
        kb_debug_puts("smp: missing CPU table\n");
        kb_system_poweroff();
    }
    if (boot->cpu_count != KB_CONFIG_CPU_COUNT) {
        kb_debug_puts("smp: boot CPU count mismatch\n");
        kb_system_poweroff();
    }

    smp_lapic_init_bsp();
    kb_debug_puts("smp: BSP LAPIC enabled, cpu_count=");
    kb_debug_hex64(boot->cpu_count);
    kb_debug_puts("\n");

    for (uint32_t cpu = 1U; cpu < KB_CONFIG_CPU_COUNT; cpu++) {
        uintptr_t stack_top = (uintptr_t)&g_ap_stacks[cpu][SMP_AP_STACK_SIZE];
        enum kb_status status;

        __atomic_store_n(&g_ap_ready[cpu], 0U, __ATOMIC_RELAXED);
        status = kb_cpu_start(cpu, stack_top, smp_ap_entry, NULL);
        if (status != KB_OK) {
            kb_debug_puts("smp: kb_cpu_start failed, cpu=");
            kb_debug_hex64(cpu);
            kb_debug_puts(" status=");
            kb_debug_hex64((uint64_t)status);
            kb_debug_puts("\n");
            kb_system_poweroff();
        }
        while (__atomic_load_n(&g_ap_ready[cpu], __ATOMIC_ACQUIRE) == 0U)
            __asm__ volatile("pause");
        kb_debug_puts("smp: cpu online=");
        kb_debug_hex64(cpu);
        kb_debug_puts("\n");
    }

    kb_debug_puts("smp: all CPUs online\n");
}
