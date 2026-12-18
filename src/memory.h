#ifndef MYKERNEL_MEMORY_H
#define MYKERNEL_MEMORY_H

#include "kb.h"

/* Initialize the km physical page manager from boot memory information. */
void memory_init(const struct kb_boot_info *boot);

#endif /* MYKERNEL_MEMORY_H */
