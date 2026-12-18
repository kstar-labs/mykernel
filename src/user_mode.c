/* Minimal ring3 entry used while building the busybox user-mode path. */
#include "user_mode.h"

#include "idt.h"
#include "kb.h"
#include "kt.h"
#include "syscall.h"
#include "tss.h"
#include "user_space.h"

void mykernel_enter_user(uint64_t entry, uint64_t user_rsp)
{
    struct kt_cpu *cpu = kt_port_this_cpu();
    uint64_t root_pa = user_space_root_pa();

    if (cpu == NULL || cpu->current == NULL) {
        kb_debug_puts("user: no current task for ring3 entry\n");
        kb_system_poweroff();
    }
    if (root_pa == 0U) {
        kb_debug_puts("user: no user root for ring3 entry\n");
        kb_system_poweroff();
    }

    mykernel_idt_user_gate(0x80U);
    mykernel_syscall_init();
    g_syscall_kernel_rsp = cpu->current->stack_high;
    tss_set_rsp0((uintptr_t)cpu->current->stack_high);

    __asm__ volatile("cli" : : : "memory");
    __asm__ volatile("movq %0, %%cr3" : : "r"(root_pa) : "memory");
    __asm__ volatile(
        "movw $0x2b, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "pushq $0x2b\n\t"
        "pushq %0\n\t"
        "pushq $0x2\n\t"
        "pushq $0x23\n\t"
        "pushq %1\n\t"
        "iretq\n\t"
        :
        : "r"(user_rsp), "r"(entry)
        : "rax", "memory");
    __builtin_unreachable();
}
