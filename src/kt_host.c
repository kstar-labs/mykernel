/* kt host services. Logging and latency observation are compiled out. */
#include "kb.h"
#include "kt.h"

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    kb_debug_puts("\nkt panic\n");
    kb_system_poweroff();
}
