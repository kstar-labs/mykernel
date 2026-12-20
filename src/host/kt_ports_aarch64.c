#if defined(__aarch64__)

/* AArch64 kt port layer: per-CPU TPIDR, context switch and GIC IPIs. */
#include "kt_ports.h"

#include "cpu.h"
#include "idt.h"
#include "kb.h"
#include "kt.h"
#include "user_process.h"

extern void kt_task_entry_trampoline(void);
extern void mykernel_context_switch(struct kt_task *prev, struct kt_task *next);
extern uint8_t kb_aarch64_boot_stacks[];

#define MYKERNEL_AARCH64_BOOT_STACK_SIZE 16384U

void mykernel_kt_bind_cpu(uint32_t cpu_index)
{
    struct kt_cpu *cpu = kt_sched_cpu_bind(cpu_index);

    mykernel_arch_set_percpu(cpu);
}

struct kt_cpu *kt_port_this_cpu(void)
{
    return (struct kt_cpu *)mykernel_arch_get_percpu();
}

bool kt_port_in_irq_context(void)
{
    return mykernel_in_irq_context();
}

void kt_port_task_init_context(struct kt_task *task)
{
    uint64_t *frame;

    if (task == NULL || task->stack_low == 0U || task->stack_high == 0U)
        kt_host_panic("port_task_init_context: invalid task stack");
    if ((task->stack_high & 0xFULL) != 0U)
        kt_host_panic("port_task_init_context: stack_high not aligned");
    if (task->stack_high - task->stack_low < 12U * sizeof(uint64_t))
        kt_host_panic("port_task_init_context: stack too small");

    frame = (uint64_t *)(uintptr_t)task->stack_high - 12U;
    for (uint32_t i = 0U; i < 12U; i++)
        frame[i] = 0U;
    frame[0] = (uint64_t)(uintptr_t)task;               /* x19 */
    frame[11] = (uint64_t)(uintptr_t)kt_task_entry_trampoline; /* x30 */
    task->sp = (uint64_t)(uintptr_t)frame;
}

void kt_port_context_switch(struct kt_task *prev, struct kt_task *next)
{
    user_process_context_switch(prev, next);
    mykernel_context_switch(prev, next);
}

void kt_port_send_resched_ipi(uint32_t cpu_index)
{
    if (cpu_index >= KB_CONFIG_CPU_COUNT)
        kt_host_panic("port_send_resched_ipi: invalid cpu %u", cpu_index);
    mykernel_arch_send_resched_ipi(cpu_index);
}

void kt_port_boot_stack_bounds(uintptr_t *stack_low, uintptr_t *stack_high)
{
    if (stack_low == NULL || stack_high == NULL)
        kt_host_panic("port_boot_stack_bounds: null output");
    *stack_low = (uintptr_t)&kb_aarch64_boot_stacks[0];
    *stack_high = *stack_low + MYKERNEL_AARCH64_BOOT_STACK_SIZE;
}

KT_STATIC_ASSERT(offsetof(struct kt_task, sp) == 0,
                 "kt_task.sp must be first for context switch");

#endif /* __aarch64__ */
