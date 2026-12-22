#ifndef MYKERNEL_KLWIP_PORT_H
#define MYKERNEL_KLWIP_PORT_H

#include "ktypes.h"

/*
 * klwip kernel integration:
 *   - host ops for time and assertion
 *   - lwIP stack initialization with loopback and, when present, VirtIO-Net
 *   - ks host-net socket backend used by the user syscall layer
 *   - loopback-only protocol smoke test
 */
bool mykernel_klwip_init(void);
bool mykernel_klwip_selftest(void);

/* Serialize every lwIP entry point (host syscalls and future poll workers). */
void mykernel_klwip_lock(void);
void mykernel_klwip_unlock(void);

/* Poll the NIC RX queue and then lwIP timers/loopback. Lock must be held. */
void mykernel_klwip_poll(void);

/* Coalesce driver TX notifications across a batch of lwIP operations. */
void mykernel_klwip_tx_batch_begin(void);
void mykernel_klwip_tx_batch_end(void);

/* Create the dedicated network poll/receive worker. */
bool mykernel_klwip_start(void);

#endif /* MYKERNEL_KLWIP_PORT_H */
