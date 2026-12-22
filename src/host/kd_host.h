#ifndef MYKERNEL_KD_HOST_H
#define MYKERNEL_KD_HOST_H

#include "kd.h"

/* Return the singleton kd host backed by km, kt and mykernel DMA mapping. */
struct kd_host *mykernel_kd_host(void);

#endif /* MYKERNEL_KD_HOST_H */
