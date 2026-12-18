#ifndef MYKERNEL_KS_SHIM_H
#define MYKERNEL_KS_SHIM_H

#include "idt.h"

#ifndef ARCH_X86_64
#define ARCH_X86_64 1
#endif
#ifndef KS_HOST_SHIM
#define KS_HOST_SHIM 1
#endif
typedef struct trap_frame trap_frame_t;

#endif /* MYKERNEL_KS_SHIM_H */
