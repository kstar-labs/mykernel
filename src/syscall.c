/* Minimal x86_64 SYSCALL entry and dispatch for the user-mode test path. */
#include "syscall.h"

#include "kb.h"

#define MSR_EFER           0xC0000080U
#define MSR_STAR           0xC0000081U
#define MSR_LSTAR          0xC0000082U
#define MSR_FMASK          0xC0000084U
#define EFER_SCE           (1ULL << 0)
#define SYSCALL_FMASK      0x600ULL /* clear IF and DF */

#define USER_SYSCALL_TEST  0x1234ULL
#define USER_SYSCALL_REPLY 0x5678ULL

extern void mykernel_syscall_entry(void);

uint64_t g_syscall_kernel_rsp;
uint64_t g_syscall_user_rsp;

static inline uint64_t syscall_rdmsr(uint32_t msr)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static inline void syscall_wrmsr(uint32_t msr, uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

void mykernel_syscall_init(void)
{
    uint64_t efer = syscall_rdmsr(MSR_EFER);

    syscall_wrmsr(MSR_EFER, efer | EFER_SCE);
    /* SYSCALL enters with kernel CS=0x10, SS=0x18.  Return uses iretq. */
    syscall_wrmsr(MSR_STAR, (uint64_t)0x10U << 32);
    syscall_wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)mykernel_syscall_entry);
    syscall_wrmsr(MSR_FMASK, SYSCALL_FMASK);
    kb_debug_puts("syscall: MSRs configured\n");
}

void mykernel_syscall_dispatch(struct trap_frame *frame)
{
    uint64_t nr = frame->rax;

    kb_debug_puts("syscall: nr=");
    kb_debug_hex64(nr);
    kb_debug_puts(" cs=");
    kb_debug_hex64(frame->cs);
    kb_debug_puts("\n");
    if (nr == USER_SYSCALL_TEST)
        frame->rax = USER_SYSCALL_REPLY;
    else
        frame->rax = (uint64_t)-1;
}
