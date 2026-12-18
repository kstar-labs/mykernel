#ifndef MYKERNEL_SMP_H
#define MYKERNEL_SMP_H

#include "kb.h"

/* Bring up application processors listed in kb boot info. */
void smp_start_secondaries(const struct kb_boot_info *boot);

#endif /* MYKERNEL_SMP_H */
