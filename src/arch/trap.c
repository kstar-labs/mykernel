#if defined(__x86_64__)
/* Minimal IDT and trap dispatch for mykernel's kt port. */
#include "idt.h"

#include "backtrace.h"
#include "kb.h"
#include "irq.h"
#include "kt.h"
#include "lapic.h"
#include "ioapic.h"

#define KERNEL_CODE_SELECTOR 0x10U
#define IDT_INTERRUPT_GATE 0x8EU
#define TRAP_VECTOR_TIMER 0x20U
#define TRAP_VECTOR_RESCHED 0xF1U
#define TRAP_VECTOR_SPURIOUS 0xFFU
#define TRAP_VECTOR_USER_TEST 0x80U

struct idt_gate {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} KT_PACKED;

struct idtr {
    uint16_t limit;
    uint64_t base;
} KT_PACKED;

KT_STATIC_ASSERT(sizeof(struct idt_gate) == 16, "IDT gate must be 16 bytes");
KT_STATIC_ASSERT(sizeof(struct idtr) == 10, "IDTR must be 10 bytes");
KT_STATIC_ASSERT(offsetof(struct trap_frame, vector) == 120,
                 "trap frame vector offset mismatch");
KT_STATIC_ASSERT(offsetof(struct trap_frame, error_code) == 128,
                 "trap frame error_code offset mismatch");
KT_STATIC_ASSERT(offsetof(struct trap_frame, rip) == 136,
                 "trap frame rip offset mismatch");
KT_STATIC_ASSERT(sizeof(struct trap_frame) == 176,
                 "trap frame size mismatch");

static struct idt_gate g_idt[256] __attribute__((aligned(16)));
static struct idtr g_idtr;
static volatile uint32_t g_irq_depth[KB_CONFIG_CPU_COUNT];

extern const uintptr_t isr_stub_table[256];
extern void signal_deliver_from_trap(void *frame_ptr);

static void idt_set_gate(uint32_t vector, uintptr_t handler)
{
    struct idt_gate *gate = &g_idt[vector];

    gate->offset_low = (uint16_t)(handler & 0xFFFFU);
    gate->selector = KERNEL_CODE_SELECTOR;
    gate->ist = 0U;
    gate->type_attr = IDT_INTERRUPT_GATE;
    gate->offset_mid = (uint16_t)((handler >> 16) & 0xFFFFU);
    gate->offset_high = (uint32_t)(handler >> 32);
    gate->zero = 0U;
}

void mykernel_idt_load(void)
{
    __asm__ volatile("lidt %0" : : "m"(g_idtr) : "memory");
}

void mykernel_idt_user_gate(uint32_t vector)
{
    if (vector >= 256U) {
        kb_debug_puts("idt: invalid user gate vector\n");
        kb_system_poweroff();
    }
    g_idt[vector].type_attr = (uint8_t)(IDT_INTERRUPT_GATE | 0x60U);
}

void mykernel_idt_init(void)
{
    for (uint32_t vector = 0U; vector < 256U; vector++)
        idt_set_gate(vector, isr_stub_table[vector]);
    g_idtr.limit = (uint16_t)(sizeof(g_idt) - 1U);
    g_idtr.base = (uint64_t)(uintptr_t)&g_idt[0];
    __asm__ volatile("mfence" : : : "memory");
    mykernel_idt_load();

    /* We do not use the legacy 8259 PIC. */
    __asm__ volatile("outb %0, $0x21" : : "a"((uint8_t)0xFF));
    __asm__ volatile("outb %0, $0xA1" : : "a"((uint8_t)0xFF));
}

static uint32_t trap_cpu_index(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();

    if (cpu == NULL || cpu->cpu_index >= KB_CONFIG_CPU_COUNT)
        return 0U;
    return cpu->cpu_index;
}

bool mykernel_in_irq_context(void)
{
    return g_irq_depth[trap_cpu_index()] != 0U;
}

void trap_dispatch(struct trap_frame *frame)
{
    uint32_t cpu = trap_cpu_index();
    uint32_t vector = (uint32_t)frame->vector;

    g_irq_depth[cpu]++;
    if (vector == TRAP_VECTOR_TIMER) {
        kt_port_timer_handle_interrupt();
    } else if (vector == MYKERNEL_IRQ_NET_VECTOR ||
               vector == MYKERNEL_IRQ_BLOCK_VECTOR) {
        (void)mykernel_irq_dispatch(vector);
        mykernel_lapic_eoi();
    } else if (vector == TRAP_VECTOR_RESCHED) {
        kt_sched_request_resched();
        mykernel_lapic_eoi();
    } else if (vector == TRAP_VECTOR_SPURIOUS) {
        /* Spurious APIC interrupts must not be acknowledged. */
    } else if (vector == TRAP_VECTOR_USER_TEST) {
        kb_debug_puts("\nuser: ring3 trap 0x80 cs=");
        kb_debug_hex64(frame->cs);
        kb_debug_puts(" rip=");
        kb_debug_hex64(frame->rip);
        kb_debug_puts(" rsp=");
        kb_debug_hex64(frame->rsp);
        kb_debug_puts(" ss=");
        kb_debug_hex64(frame->ss);
        kb_debug_puts(" rax=");
        kb_debug_hex64(frame->rax);
        kb_debug_puts("\n");
        if ((frame->cs & 3U) != 3U)
            kb_debug_puts("user: trap did not come from CPL3\n");
        kb_system_poweroff();
    } else {
        kb_debug_puts("\nTRAP fatal vector=");
        kb_debug_hex64(vector);
        kb_debug_puts(" error=");
        kb_debug_hex64(frame->error_code);
        kb_debug_puts(" rip=");
        kb_debug_hex64(frame->rip);
        kb_debug_puts("\n");
        mykernel_backtrace(frame->rbp, frame->rip);
        kb_system_poweroff();
    }
    g_irq_depth[cpu]--;
}

static bool trap_current_is_user_process(void)
{
    struct kt_task *task = kt_sched_current();

    return task != NULL && task->ext != NULL &&
           task->ext->domain == KT_TASK_DOMAIN_UTHREAD;
}

void trap_return_check(struct trap_frame *frame)
{
    bool from_user = frame != NULL && (frame->cs & 3U) == 3U;

    if (from_user)
        signal_deliver_from_trap(frame);
    if (!kt_preemptible())
        return;

    /*
     * A user process interrupted while running in the kernel (syscall or
     * trap handler) is not preempted here. Timer events still set
     * need_resched, but the switch happens at the syscall return boundary or
     * the next user-mode return. Kernel threads remain preemptible.
     */
    if (!from_user && trap_current_is_user_process())
        return;
    if (!kt_sched_need_resched())
        return;
    kt_sched_schedule();
}

#endif /* __x86_64__ */
