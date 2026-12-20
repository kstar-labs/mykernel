#if defined(__x86_64__)
/* kt port layer: per-CPU GS binding, task context switch and IPIs. */
#include "kt_ports.h"

#include "idt.h"
#include "kb.h"
#include "kt.h"
#include "lapic.h"
#include "smp.h"
#include "user_process.h"

#define IA32_GS_BASE 0xC0000101U

extern void kt_task_entry_trampoline(void);
extern void mykernel_context_switch(struct kt_task *prev, struct kt_task *next);

static inline void write_gs_base(uintptr_t base)
{
    uint32_t low = (uint32_t)base;
    uint32_t high = (uint32_t)(base >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(IA32_GS_BASE)
                     : "memory");
}

void mykernel_kt_bind_cpu(uint32_t cpu_index)
{
    struct kt_cpu *cpu = kt_sched_cpu_bind(cpu_index);

    write_gs_base((uintptr_t)cpu);
}

struct kt_cpu *kt_port_this_cpu(void)
{
    struct kt_cpu *cpu;

    __asm__ volatile("movq %%gs:0, %0" : "=r"(cpu) : : "memory");
    return cpu;
}

bool kt_port_in_irq_context(void)
{
    return mykernel_in_irq_context();
}

void kt_port_task_init_context(struct kt_task *task)
{
    uint64_t *sp;

    if (task == NULL || task->stack_low == 0U || task->stack_high == 0U)
        kt_host_panic("port_task_init_context: invalid task stack");
    if ((task->stack_high & 0xFULL) != 0U)
        kt_host_panic("port_task_init_context: stack_high not aligned");
    if (task->stack_high - task->stack_low < 7U * sizeof(uint64_t))
        kt_host_panic("port_task_init_context: stack too small");

    sp = (uint64_t *)task->stack_high;
    *--sp = (uint64_t)(uintptr_t)kt_task_entry_trampoline;
    *--sp = 0U; /* rbp */
    *--sp = 0U; /* rbx */
    *--sp = (uint64_t)(uintptr_t)task; /* r12 */
    *--sp = 0U; /* r13 */
    *--sp = 0U; /* r14 */
    *--sp = 0U; /* r15 */
    task->sp = (uint64_t)(uintptr_t)sp;
}

void kt_port_context_switch(struct kt_task *prev, struct kt_task *next)
{
    user_process_context_switch(prev, next);
    mykernel_context_switch(prev, next);
}

void kt_port_send_resched_ipi(uint32_t cpu_index)
{
    if (cpu_index >= KT_CONFIG_SMP_CPUS || cpu_index >= KT_MAX_CPUS)
        kt_host_panic("port_send_resched_ipi: invalid cpu %u", cpu_index);
    mykernel_lapic_send_ipi(smp_apic_id(cpu_index), 0xF1U);
}

void kt_port_boot_stack_bounds(uintptr_t *stack_low, uintptr_t *stack_high)
{
    if (stack_low == NULL || stack_high == NULL)
        kt_host_panic("port_boot_stack_bounds: null output");
    *stack_low = (uintptr_t)kb_x86_64_boot_stack_bottom;
    *stack_high = (uintptr_t)kb_x86_64_boot_stack_top;
}

KT_STATIC_ASSERT(offsetof(struct kt_task, sp) == 0,
                 "kt_task.sp must be first for context switch");

#endif /* __x86_64__ */
