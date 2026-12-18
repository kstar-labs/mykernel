/* Minimal ring3 entry used while building the busybox user-mode path. */
#include "user_mode.h"

#include "idt.h"
#include "kb.h"
#include "kt.h"
#include "syscall.h"
#include "tss.h"
#include "user_space.h"

#define USER_CS  0x23U
#define USER_SS  0x2BU
#define USER_RIP 0x400000ULL
#define USER_RSP 0x400800ULL

void mykernel_enter_ring3_test(void)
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
    user_space_prepare_ring3_test();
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
        "pushq $0x400800\n\t"
        "pushq $0x2\n\t"
        "pushq $0x23\n\t"
        "pushq $0x400000\n\t"
        "iretq\n\t"
        :
        :
        : "rax", "memory");
    __builtin_unreachable();
}
