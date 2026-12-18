/* kt host services. Logging and latency observation are compiled out. */
#include "backtrace.h"
#include "kb.h"
#include "kt.h"

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    kb_debug_puts("\nkt panic\n");
    mykernel_backtrace((uint64_t)(uintptr_t)__builtin_frame_address(0),
                       (uint64_t)(uintptr_t)__builtin_return_address(0));
    kb_system_poweroff();
}
