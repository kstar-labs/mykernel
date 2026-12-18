#ifndef MYKERNEL_BACKTRACE_H
#define MYKERNEL_BACKTRACE_H

#include "ktypes.h"

/* Print a frame-pointer backtrace starting at the given RBP/RIP. */
void mykernel_backtrace(uint64_t rbp, uint64_t rip);

#endif /* MYKERNEL_BACKTRACE_H */
