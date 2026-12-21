#ifndef MYKERNEL_KLWIP_PORT_H
#define MYKERNEL_KLWIP_PORT_H

#include "ktypes.h"

/*
 * klwip kernel integration (stage 1):
 *   - host ops for time and assertion
 *   - lwIP stack initialization with the built-in loopback netif
 *   - loopback-only smoke test
 *
 * There is no Ethernet NIC port or ks socket host-net backend yet.
 */
bool mykernel_klwip_init(void);
bool mykernel_klwip_selftest(void);

#endif /* MYKERNEL_KLWIP_PORT_H */
