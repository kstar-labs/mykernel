/* Simple frame-pointer backtrace for fatal traps and kt panics. */
#include "backtrace.h"

#include "kb.h"

#define BACKTRACE_MAX_FRAMES 16U
#define BACKTRACE_MIN_ADDR   0x100000ULL
#define BACKTRACE_MAX_ADDR   (1ULL << 30)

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
        if ((fp & 7ULL) != 0U || fp < BACKTRACE_MIN_ADDR ||
            fp >= BACKTRACE_MAX_ADDR || fp > BACKTRACE_MAX_ADDR - 16U)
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
