#if defined(__aarch64__)

/* AArch64 exception/syscall/timer dispatch for mykernel. */
#include "idt.h"

#include "backtrace.h"
#include "cpu.h"
#include "kb.h"
#include "kt.h"
#include "ks_shim.h"
#include "ks.h"
#include "syscall.h"

extern char mykernel_aarch64_vectors[];

#define EC_SVC64 0x15U

static volatile uint32_t g_irq_depth[KB_CONFIG_CPU_COUNT];

static void enable_user_fp(void)
{
    uint64_t cpacr;

    __asm__ volatile("mrs %0, cpacr_el1" : "=r"(cpacr));
    cpacr |= (3ULL << 20);
    __asm__ volatile("msr cpacr_el1, %0" : : "r"(cpacr) : "memory");
    __asm__ volatile("isb" ::: "memory");
}

static void load_vectors(void)
{
    __asm__ volatile("msr vbar_el1, %0\n"
                     "isb\n"
                     :
                     : "r"((uint64_t)(uintptr_t)&mykernel_aarch64_vectors[0])
                     : "memory");
}

void mykernel_idt_init(void)
{
    enable_user_fp();
    load_vectors();
}

void mykernel_idt_load(void)
{
    enable_user_fp();
    load_vectors();
}

void mykernel_idt_user_gate(uint32_t vector)
{
    (void)vector;
}

void mykernel_syscall_init(void)
{
    /* AArch64 syscalls enter via the EL0 sync vector, not a dedicated gate. */
    kb_debug_puts("syscall: AArch64 EL0 vector ready\n");
}

static uint32_t irq_cpu_index(void)
{
    struct kt_cpu *cpu = (struct kt_cpu *)mykernel_arch_get_percpu();

    if (cpu == NULL || cpu->cpu_index >= KB_CONFIG_CPU_COUNT)
        return 0U;
    return cpu->cpu_index;
}

bool mykernel_in_irq_context(void)
{
    return g_irq_depth[irq_cpu_index()] != 0U;
}

static void fatal_report(const char *what, struct trap_frame *frame)
{
    uint64_t esr;
    uint64_t far;

    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el1" : "=r"(far));
    kb_debug_puts("\nAArch64 fatal: ");
    kb_debug_puts(what);
    kb_debug_puts("\n  ESR_EL1=");
    kb_debug_hex64(esr);
    kb_debug_puts(" ELR=");
    kb_debug_hex64(frame != NULL ? frame->elr : 0U);
    kb_debug_puts(" SPSR=");
    kb_debug_hex64(frame != NULL ? frame->spsr : 0U);
    kb_debug_puts(" FAR=");
    kb_debug_hex64(far);
    kb_debug_puts("\n");
    if (frame != NULL) {
        kb_debug_puts("  x29=");
        kb_debug_hex64(frame->r[29]);
        kb_debug_puts(" x30=");
        kb_debug_hex64(frame->r[30]);
        kb_debug_puts("\n");
        mykernel_backtrace(frame->r[29], frame->r[30]);
    }
    kb_system_poweroff();
}

void mykernel_aarch64_handle_el1_sync(struct trap_frame *frame)
{
    fatal_report("EL1 synchronous exception", frame);
}

void mykernel_aarch64_handle_unhandled(struct trap_frame *frame)
{
    fatal_report("unhandled exception", frame);
}

static void irq_common(struct trap_frame *frame, bool from_user)
{
    uint32_t cpu = irq_cpu_index();

    g_irq_depth[cpu]++;
    kt_port_timer_handle_interrupt();
    g_irq_depth[cpu]--;

    if (from_user)
        signal_deliver_from_trap((void *)frame);
    if (kt_preemptible() && kt_sched_need_resched())
        kt_sched_schedule();
}

void mykernel_aarch64_handle_el1_irq(struct trap_frame *frame)
{
    irq_common(frame, false);
}

void mykernel_aarch64_handle_el0_irq(struct trap_frame *frame)
{
    irq_common(frame, true);
}

void mykernel_syscall_dispatch(struct trap_frame *frame)
{
    ks_handler((trap_frame_t *)frame);
    if (kt_preemptible() && kt_sched_need_resched())
        kt_sched_schedule();
}

void mykernel_aarch64_handle_el0_sync(struct trap_frame *frame)
{
    uint64_t esr;

    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    if (((esr >> 26) & 0x3fU) == EC_SVC64) {
        mykernel_syscall_dispatch(frame);
        return;
    }
    fatal_report("EL0 synchronous exception", frame);
}

#endif /* __aarch64__ */
