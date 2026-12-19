/* User-mode per-CPU setup; entering ring3 is done by user_process.c. */
#include "user_mode.h"

#include "kt.h"
#include "syscall.h"

void user_mode_init(void)
{
    mykernel_idt_user_gate(0x80U);
    mykernel_syscall_init();
}
