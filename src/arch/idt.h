#ifndef MYKERNEL_IDT_H
#define MYKERNEL_IDT_H

#include "ktypes.h"

#if defined(__aarch64__)

#ifndef NUM_REGS
#define NUM_REGS 31
#endif

/*
 * AArch64 trap frame shared with ks/kproc. Layout matches the exception
 * entry assembly and avatar-next's AArch64 sigframe ABI:
 *   x0..x30, SP_EL0, ELR_EL1, SPSR_EL1, TPIDR_EL0, padding,
 *   q0..q31, FPCR, FPSR.
 */
struct trap_frame {
    uint64_t r[NUM_REGS];
    uint64_t usp;
    uint64_t elr;
    uint64_t spsr;
    uint64_t tpidr_el0;
    uint64_t fp_pad;
    __uint128_t q[32];
    uint64_t fpcr;
    uint64_t fpsr;
};

_Static_assert(sizeof(struct trap_frame) == 816U,
               "AArch64 trap frame size mismatch");
_Static_assert(offsetof(struct trap_frame, usp) == 248U,
               "AArch64 trap frame usp offset mismatch");
_Static_assert(offsetof(struct trap_frame, elr) == 256U,
               "AArch64 trap frame elr offset mismatch");
_Static_assert(offsetof(struct trap_frame, spsr) == 264U,
               "AArch64 trap frame spsr offset mismatch");
_Static_assert(offsetof(struct trap_frame, q) == 288U,
               "AArch64 trap frame q offset mismatch");

#else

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

#endif

void mykernel_idt_init(void);
void mykernel_idt_load(void);
void mykernel_idt_user_gate(uint32_t vector);
bool mykernel_in_irq_context(void);

#endif /* MYKERNEL_IDT_H */
