#ifndef MYKERNEL_KS_SHIM_H
#define MYKERNEL_KS_SHIM_H

#include "idt.h"

#if defined(__aarch64__)
#ifndef ARCH_X86_64
#define ARCH_X86_64 0
#endif
#ifndef ARCH_AARCH64
#define ARCH_AARCH64 1
#endif
#ifndef ARCH_RISCV64
#define ARCH_RISCV64 0
#endif
#else
#ifndef ARCH_X86_64
#define ARCH_X86_64 1
#endif
#ifndef ARCH_AARCH64
#define ARCH_AARCH64 0
#endif
#ifndef ARCH_RISCV64
#define ARCH_RISCV64 0
#endif
#endif

#ifndef KS_HOST_SHIM
#define KS_HOST_SHIM 1
#endif
typedef struct trap_frame trap_frame_t;

#endif /* MYKERNEL_KS_SHIM_H */
