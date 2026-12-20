/* Simple frame-pointer backtrace for fatal traps and kt panics. */
#include "backtrace.h"

#include "kb.h"

#define BACKTRACE_MAX_FRAMES 16U
#define BACKTRACE_MIN_ADDR   0x100000ULL
#if defined(__aarch64__)
#define BACKTRACE_MAX_ADDR   (1ULL << 32)
#else
#define BACKTRACE_MAX_ADDR   (1ULL << 30)
#endif

extern char __kb_vma_offset[];

static bool backtrace_addr_ok(uint64_t addr)
{
    uint64_t offset = (uint64_t)(uintptr_t)__kb_vma_offset;

    if ((addr & 7ULL) != 0U)
        return false;
    if (addr >= BACKTRACE_MIN_ADDR && addr < BACKTRACE_MAX_ADDR)
        return true;
    if (offset != 0U && addr >= offset + BACKTRACE_MIN_ADDR &&
        addr < offset + BACKTRACE_MAX_ADDR)
        return true;
    return false;
}

void mykernel_backtrace(uint64_t rbp, uint64_t rip)
{
    uint64_t fp = rbp;

    kb_debug_puts("backtrace: rip=");
    kb_debug_hex64(rip);
    kb_debug_puts("\n");
    for (uint32_t i = 0U; i < BACKTRACE_MAX_FRAMES; i++) {
        uint64_t next;
        uint64_t ret;

        if (fp == 0U)
            break;
        if (!backtrace_addr_ok(fp) || fp > ~(uint64_t)0 - 16U)
            break;
        next = *(volatile uint64_t *)(uintptr_t)fp;
        ret = *(volatile uint64_t *)(uintptr_t)(fp + 8U);
        if (ret != 0U) {
            kb_debug_puts("  frame ");
            kb_debug_hex64(i);
            kb_debug_puts(" rip=");
            kb_debug_hex64(ret);
            kb_debug_puts("\n");
        }
        if (next <= fp)
            break;
        fp = next;
    }
}
