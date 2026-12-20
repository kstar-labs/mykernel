/*
 * mykernel AP startup helper.
 *
 * kb provides the INIT/SIPI path; the kt integration owns the AP's C entry,
 * per-CPU runtime and idle loop.  This file only manages AP stacks, logical
 * CPU -> APIC ID mapping and the online handshake.
 */
#include "smp.h"

#include "kb.h"

#define SMP_AP_STACK_SIZE 16384U

static uint8_t g_ap_stacks[KB_CONFIG_CPU_COUNT][SMP_AP_STACK_SIZE]
    __attribute__((aligned(16)));
static volatile uint32_t g_ap_ready[KB_CONFIG_CPU_COUNT];
static uint64_t g_apic_ids[KB_CONFIG_CPU_COUNT];
static kb_cpu_entry_fn g_ap_entry;

static void smp_ap_trampoline(uint32_t cpu_id, void *arg)
{
    if (g_ap_entry != NULL)
        g_ap_entry(cpu_id, arg);
    for (;;) {
#if defined(__aarch64__)
        __asm__ volatile("wfe");
#else
        __asm__ volatile("cli; hlt");
#endif
    }
}

void smp_ap_ready(uint32_t cpu)
{
    if (cpu >= KB_CONFIG_CPU_COUNT) {
        kb_debug_puts("smp: invalid ready CPU\n");
        kb_system_poweroff();
    }
    __atomic_store_n(&g_ap_ready[cpu], 1U, __ATOMIC_RELEASE);
}

void smp_ap_stack_bounds(uint32_t cpu, uintptr_t *stack_low,
                         uintptr_t *stack_high)
{
    if (cpu >= KB_CONFIG_CPU_COUNT || stack_low == NULL ||
        stack_high == NULL) {
        kb_debug_puts("smp: invalid AP stack request\n");
        kb_system_poweroff();
    }
    *stack_low = (uintptr_t)&g_ap_stacks[cpu][0];
    *stack_high = (uintptr_t)&g_ap_stacks[cpu][SMP_AP_STACK_SIZE];
}

uint32_t smp_apic_id(uint32_t cpu)
{
    if (cpu >= KB_CONFIG_CPU_COUNT)
        return 0U;
    return (uint32_t)g_apic_ids[cpu];
}

void smp_start_secondaries(const struct kb_boot_info *boot,
                           kb_cpu_entry_fn entry)
{
    if (boot == NULL || boot->cpus == NULL || entry == NULL) {
        kb_debug_puts("smp: missing CPU table or entry\n");
        kb_system_poweroff();
    }
    if (boot->cpu_count != KB_CONFIG_CPU_COUNT) {
        kb_debug_puts("smp: boot CPU count mismatch\n");
        kb_system_poweroff();
    }

    for (uint32_t cpu = 0U; cpu < KB_CONFIG_CPU_COUNT; cpu++)
        g_apic_ids[cpu] = boot->cpus[cpu].hardware_id;
    g_ap_entry = entry;

    for (uint32_t cpu = 1U; cpu < KB_CONFIG_CPU_COUNT; cpu++) {
        uintptr_t stack_top = (uintptr_t)&g_ap_stacks[cpu][SMP_AP_STACK_SIZE];
        enum kb_status status;

        __atomic_store_n(&g_ap_ready[cpu], 0U, __ATOMIC_RELAXED);
        status = kb_cpu_start(cpu, stack_top, smp_ap_trampoline, NULL);
        if (status != KB_OK) {
            kb_debug_puts("smp: kb_cpu_start failed, cpu=");
            kb_debug_hex64(cpu);
            kb_debug_puts(" status=");
            kb_debug_hex64((uint64_t)status);
            kb_debug_puts("\n");
            kb_system_poweroff();
        }
        while (__atomic_load_n(&g_ap_ready[cpu], __ATOMIC_ACQUIRE) == 0U) {
#if defined(__aarch64__)
            __asm__ volatile("yield");
#else
            __asm__ volatile("pause");
#endif
        }
        kb_debug_puts("smp: cpu ready=");
        kb_debug_hex64(cpu);
        kb_debug_puts("\n");
    }
    kb_debug_puts("smp: all APs ready\n");
}
