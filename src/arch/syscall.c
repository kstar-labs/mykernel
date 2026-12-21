#if defined(__x86_64__)
/* Minimal x86_64 SYSCALL entry and dispatch for the user-mode test path. */
#include "syscall.h"

#include "kb.h"
#include "ks_shim.h"
#include "ks.h"
#include "kt.h"
#include "user_process.h"

#ifndef MYKERNEL_SYSCALL_TRACE
#define MYKERNEL_SYSCALL_TRACE 0
#endif

#define MSR_EFER           0xC0000080U
#define MSR_STAR           0xC0000081U
#define MSR_LSTAR          0xC0000082U
#define MSR_FMASK          0xC0000084U
#define EFER_SCE           (1ULL << 0)
#define EFER_NXE           (1ULL << 11)
#define SYSCALL_FMASK      0x600ULL /* clear IF and DF */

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

static bool syscall_cpu_has_nx(void)
{
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
    uint32_t max_extended;

    __asm__ volatile("cpuid"
                     : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                     : "a"(0x80000000U));
    max_extended = eax;
    if (max_extended < 0x80000001U)
        return false;
    __asm__ volatile("cpuid"
                     : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                     : "a"(0x80000001U));
    return (edx & (1U << 20)) != 0U;
}

void mykernel_syscall_init(void)
{
    uint64_t efer = syscall_rdmsr(MSR_EFER);
    uint64_t flags = EFER_SCE;

    if (syscall_cpu_has_nx())
        flags |= EFER_NXE;
    syscall_wrmsr(MSR_EFER, efer | flags);
    /* SYSCALL enters with kernel CS=0x10, SS=0x18.  Return uses iretq. */
    syscall_wrmsr(MSR_STAR, (uint64_t)0x10U << 32);
    syscall_wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)mykernel_syscall_entry);
    syscall_wrmsr(MSR_FMASK, SYSCALL_FMASK);
    kb_debug_puts("syscall: MSRs configured\n");
}

void mykernel_syscall_return_check(void)
{
    if (kt_preemptible() && kt_sched_need_resched())
        kt_sched_schedule();
}

void mykernel_syscall_dispatch(struct trap_frame *frame)
{
#if MYKERNEL_SYSCALL_TRACE
    uint64_t nr = frame->rax;
#endif

    /*
     * ks currently returns ENOSYS for the interval timers. Handle them here
     * because BusyBox ping uses alarm()/setitimer(ITIMER_REAL) to schedule its
     * next echo request.
     */
    if (frame->rax == 36U) {
        frame->rax = (uint64_t)(int64_t)user_process_itimer_syscall(
            (int)frame->rdi, NULL, (void *)(uintptr_t)frame->rsi, true);
        signal_deliver_from_trap(frame);
        return;
    }
    if (frame->rax == 38U) {
        frame->rax = (uint64_t)(int64_t)user_process_itimer_syscall(
            (int)frame->rdi, (const void *)(uintptr_t)frame->rsi,
            (void *)(uintptr_t)frame->rdx, false);
        signal_deliver_from_trap(frame);
        return;
    }

    ks_handler((trap_frame_t *)frame);
#if MYKERNEL_SYSCALL_TRACE
    kb_debug_puts("syscall: ks nr=");
    kb_debug_hex64(nr);
    kb_debug_puts(" ret=");
    kb_debug_hex64(frame->rax);
    kb_debug_puts("\n");
#endif
}

#endif /* __x86_64__ */
