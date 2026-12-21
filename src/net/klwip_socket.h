#ifndef MYKERNEL_KLWIP_SOCKET_H
#define MYKERNEL_KLWIP_SOCKET_H

#include "ktypes.h"

/* Register the ks host-net ops backed by the lwIP raw API. */
bool mykernel_klwip_socket_init(void);

/* File-operation hooks used by VFS for socket fds. */
bool mykernel_socket_is_socket(int fd);
int64_t mykernel_socket_read(int fd, void *buf, uint64_t len);
int64_t mykernel_socket_write(int fd, const void *buf, uint64_t len);
int64_t mykernel_socket_fcntl(int fd, int cmd, uint64_t arg);
bool mykernel_socket_poll(int fd, uint16_t events, uint16_t *revents);

#endif /* MYKERNEL_KLWIP_SOCKET_H */
