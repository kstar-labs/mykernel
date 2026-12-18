#ifndef MYKERNEL_IDT_H
#define MYKERNEL_IDT_H

#include "ktypes.h"

struct trap_frame {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rbp;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rbx;
    uint64_t rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

void mykernel_idt_init(void);
void mykernel_idt_load(void);
void mykernel_idt_user_gate(uint32_t vector);
bool mykernel_in_irq_context(void);

#endif /* MYKERNEL_IDT_H */
