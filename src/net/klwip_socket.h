#ifndef MYKERNEL_KLWIP_SOCKET_H
#define MYKERNEL_KLWIP_SOCKET_H

#include "ktypes.h"

/* Register the ks host-net ops backed by the lwIP raw API. */
bool mykernel_klwip_socket_init(void);

#endif /* MYKERNEL_KLWIP_SOCKET_H */
