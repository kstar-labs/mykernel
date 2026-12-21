/*
 * lwIP raw-API socket backend for ks.
 *
 * Socket fds are ordinary kproc file descriptors, so dup/dup2, fork and close
 * use the same reference counting as other files.  TCP/UDP/RAW pcbs are driven
 * by the klwip network worker; blocking socket calls wait for state changes and
 * check interval timers/signals on the way.
 */
#include "klwip_socket.h"

#include "klwip_port.h"
#include "klwip.h"
#include "virtio_net.h"

#include "ks.h"
#include "kproc.h"
#include "kt.h"
#include "user_process.h"

#ifndef EOPNOTSUPP
#define EOPNOTSUPP 95
#endif
#ifndef EDESTADDRREQ
#define EDESTADDRREQ 89
#endif
#ifndef EMSGSIZE
#define EMSGSIZE 90
#endif
#ifndef EPROTONOSUPPORT
#define EPROTONOSUPPORT 93
#endif
#ifndef ENOTSOCK
#define ENOTSOCK 88
#endif
#ifndef ENETDOWN
#define ENETDOWN 100
#endif

#define MYKERNEL_SOCKET_POOL        24U
#define MYKERNEL_SOCKET_RXQ         160U
#define MYKERNEL_SOCKET_ACCEPTQ     8U
#define MYKERNEL_SOCKET_AF_INET     2
#define MYKERNEL_SOCKET_SOCK_STREAM 1
#define MYKERNEL_SOCKET_SOCK_DGRAM  2
#define MYKERNEL_SOCKET_SOCK_RAW    3
#define MYKERNEL_SOCKET_SOCK_NONBLOCK 0x800
#define MYKERNEL_SOCKET_SOCK_CLOEXEC  0x80000
#define MYKERNEL_SOCKET_SOL_SOCKET  1
#define MYKERNEL_SOCKET_SO_REUSEADDR 2
#define MYKERNEL_SOCKET_SO_ERROR    4
#define MYKERNEL_SOCKET_SO_BROADCAST 6
#define MYKERNEL_SOCKET_SO_SNDBUF   7
#define MYKERNEL_SOCKET_SO_RCVBUF   8
#define MYKERNEL_SOCKET_SO_KEEPALIVE 9
#define MYKERNEL_SOCKET_IPPROTO_IP  0
#define MYKERNEL_SOCKET_IPPROTO_ICMP 1
#define MYKERNEL_SOCKET_IPPROTO_TCP 6
#define MYKERNEL_SOCKET_IPPROTO_UDP 17
#define MYKERNEL_SOCKET_IP_TTL      2
#define MYKERNEL_SOCKET_IP_MULTICAST_TTL 33
#define MYKERNEL_SOCKET_MSG_PEEK 0x02
#define MYKERNEL_SOCKET_MSG_DONTWAIT 0x40
#define MYKERNEL_SOCKET_SHUT_RD     0
#define MYKERNEL_SOCKET_SHUT_WR     1
#define MYKERNEL_SOCKET_SHUT_RDWR   2
#define MYKERNEL_SOCKET_TCP_NODELAY 1

struct mykernel_sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t sin_zero[8];
};

enum mykernel_socket_kind {
    MYKERNEL_SK_RAW = 0,
    MYKERNEL_SK_UDP,
    MYKERNEL_SK_TCP,
};

struct mykernel_socket {
    struct kproc_file file;
    bool used;
    bool nonblock;
    bool connected;
    bool connecting;
    bool listening;
    bool eof;
    bool bound;
    int kind;
    int error;
    struct raw_pcb *raw;
    struct udp_pcb *udp;
    struct tcp_pcb *tcp;
    ip_addr_t remote;
    uint16_t remote_port;
    struct pbuf *rx[MYKERNEL_SOCKET_RXQ];
    ip_addr_t rx_src[MYKERNEL_SOCKET_RXQ];
    uint16_t rx_src_port[MYKERNEL_SOCKET_RXQ];
    uint32_t rx_head;
    uint32_t rx_count;
    uint32_t rx_offset;
    struct mykernel_socket *acceptq[MYKERNEL_SOCKET_ACCEPTQ];
    uint32_t accept_head;
    uint32_t accept_count;
};

static struct mykernel_socket g_sockets[MYKERNEL_SOCKET_POOL];
static bool g_socket_net_ops_ready;
static const struct kproc_file_ops g_socket_file_ops;

static int socket_err(err_t err);
static struct mykernel_socket *socket_alloc(void);
static void socket_release_locked(struct mykernel_socket *socket);
static int socket_tcp_read(struct mykernel_socket *socket, void *buf,
                           uint64_t len, int flags);
static int socket_dgram_read(struct mykernel_socket *socket, void *buf,
                             uint64_t len, int flags, void *addr,
                             uint32_t *addrlen);
static int socket_tcp_write(struct mykernel_socket *socket, const void *buf,
                            uint64_t len, int flags);
static int socket_udp_send(struct mykernel_socket *socket, const void *buf,
                           uint64_t len, int flags, const void *addr,
                           uint32_t addrlen);
static int socket_raw_send(struct mykernel_socket *socket, const void *buf,
                           uint64_t len, int flags, const void *addr,
                           uint32_t addrlen);

static struct mykernel_socket *socket_from_fd(int fd)
{
    struct kproc_process *process = kproc_process_current();
    struct kproc_file *file;

    if (process == NULL || fd < 0)
        return NULL;
    file = kproc_process_fd_get(process, fd);
    if (file == NULL || file->ops != &g_socket_file_ops ||
        file->data == NULL)
        return NULL;
    return (struct mykernel_socket *)file->data;
}

static struct ip_pcb *socket_ip_pcb(struct mykernel_socket *socket)
{
    if (socket->raw != NULL)
        return (struct ip_pcb *)socket->raw;
    if (socket->udp != NULL)
        return (struct ip_pcb *)socket->udp;
    if (socket->tcp != NULL)
        return (struct ip_pcb *)socket->tcp;
    return NULL;
}

static void socket_drain_locked(struct mykernel_socket *socket)
{
    while (socket->rx_count > 0U) {
        struct pbuf *p = socket->rx[socket->rx_head];

        socket->rx[socket->rx_head] = NULL;
        socket->rx_head = (socket->rx_head + 1U) % MYKERNEL_SOCKET_RXQ;
        socket->rx_count--;
        if (p != NULL)
            pbuf_free(p);
    }
    socket->rx_offset = 0U;
}

static void socket_release_locked(struct mykernel_socket *socket)
{
    if (socket == NULL)
        return;

    if (socket->kind == MYKERNEL_SK_TCP) {
        while (socket->accept_count > 0U) {
            struct mykernel_socket *child =
                socket->acceptq[socket->accept_head];

            socket->acceptq[socket->accept_head] = NULL;
            socket->accept_head =
                (socket->accept_head + 1U) % MYKERNEL_SOCKET_ACCEPTQ;
            socket->accept_count--;
            if (child != NULL) {
                socket_release_locked(child);
                child->used = false;
            }
        }
        if (socket->tcp != NULL) {
            struct tcp_pcb *pcb = socket->tcp;
            bool listening = socket->listening;

            socket->tcp = NULL;
            tcp_arg(pcb, NULL);
            if (listening) {
                tcp_accept(pcb, NULL);
            } else {
                tcp_recv(pcb, NULL);
                tcp_err(pcb, NULL);
                tcp_sent(pcb, NULL);
            }
            mykernel_virtio_net_batch_begin();
            if (tcp_close(pcb) != ERR_OK)
                tcp_abort(pcb);
            mykernel_virtio_net_batch_end();
        }
    } else if (socket->kind == MYKERNEL_SK_UDP) {
        if (socket->udp != NULL) {
            struct udp_pcb *pcb = socket->udp;

            socket->udp = NULL;
            udp_recv(pcb, NULL, NULL);
            udp_remove(pcb);
        }
    } else {
        if (socket->raw != NULL) {
            struct raw_pcb *pcb = socket->raw;

            socket->raw = NULL;
            raw_recv(pcb, NULL, NULL);
            raw_remove(pcb);
        }
    }

    socket_drain_locked(socket);
    socket->connected = false;
    socket->connecting = false;
    socket->listening = false;
    socket->eof = true;
}

static void socket_file_release(struct kproc_file *file)
{
    struct mykernel_socket *socket = file != NULL
                                         ? (struct mykernel_socket *)file->data
                                         : NULL;

    if (socket == NULL || !socket->used)
        return;
    mykernel_klwip_lock();
    socket_release_locked(socket);
    socket->used = false;
    mykernel_klwip_unlock();
}

static const struct kproc_file_ops g_socket_file_ops = {
    .release = socket_file_release,
    .data = NULL,
};

static struct mykernel_socket *socket_alloc(void)
{
    for (uint32_t i = 0U; i < MYKERNEL_SOCKET_POOL; i++) {
        struct mykernel_socket *socket = &g_sockets[i];

        if (socket->used)
            continue;
        klwip_memset(socket, 0, sizeof(*socket));
        socket->used = true;
        return socket;
    }
    return NULL;
}

static void socket_abort(struct mykernel_socket *socket)
{
    if (socket == NULL)
        return;
    mykernel_klwip_lock();
    socket_release_locked(socket);
    socket->used = false;
    mykernel_klwip_unlock();
}

static u8_t socket_raw_recv(void *arg, struct raw_pcb *pcb, struct pbuf *p,
                           const ip_addr_t *addr)
{
    struct mykernel_socket *socket = (struct mykernel_socket *)arg;
    struct pbuf *copy;
    uint32_t tail;

    (void)pcb;
    if (socket == NULL || !socket->used || p == NULL ||
        socket->rx_count >= MYKERNEL_SOCKET_RXQ)
        return 0U;

    copy = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
    if (copy == NULL)
        return 0U;

    tail = (socket->rx_head + socket->rx_count) % MYKERNEL_SOCKET_RXQ;
    socket->rx[tail] = copy;
    if (addr != NULL)
        socket->rx_src[tail] = *addr;
    else
        klwip_memset(&socket->rx_src[tail], 0, sizeof(socket->rx_src[tail]));
    socket->rx_src_port[tail] = 0U;
    socket->rx_count++;
    /* Returning 0 lets icmp_input also process an echo request. */
    return 0U;
}

static void socket_udp_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                            const ip_addr_t *addr, u16_t port)
{
    struct mykernel_socket *socket = (struct mykernel_socket *)arg;
    uint32_t tail;

    (void)pcb;
    if (socket == NULL || !socket->used || p == NULL)
        return;
    if (socket->rx_count >= MYKERNEL_SOCKET_RXQ) {
        pbuf_free(p);
        return;
    }
    tail = (socket->rx_head + socket->rx_count) % MYKERNEL_SOCKET_RXQ;
    socket->rx[tail] = p;
    if (addr != NULL)
        socket->rx_src[tail] = *addr;
    else
        klwip_memset(&socket->rx_src[tail], 0, sizeof(socket->rx_src[tail]));
    socket->rx_src_port[tail] = port;
    socket->rx_count++;
}

static err_t socket_tcp_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p,
                             err_t err)
{
    struct mykernel_socket *socket = (struct mykernel_socket *)arg;
    uint32_t tail;

    (void)pcb;
    if (socket == NULL || !socket->used)
        return ERR_ARG;
    if (err != ERR_OK) {
        socket->error = socket_err(err);
        socket->eof = true;
        if (p != NULL)
            pbuf_free(p);
        return ERR_OK;
    }
    if (p == NULL) {
        socket->eof = true;
        return ERR_OK;
    }
    if (socket->rx_count >= MYKERNEL_SOCKET_RXQ)
        return ERR_MEM;
    tail = (socket->rx_head + socket->rx_count) % MYKERNEL_SOCKET_RXQ;
    socket->rx[tail] = p;
    socket->rx_count++;
    return ERR_OK;
}

static err_t socket_tcp_sent(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)arg;
    (void)pcb;
    (void)len;
    return ERR_OK;
}

static void socket_tcp_err(void *arg, err_t err)
{
    struct mykernel_socket *socket = (struct mykernel_socket *)arg;

    if (socket == NULL)
        return;
    socket->tcp = NULL;
    socket->connecting = false;
    socket->connected = false;
    socket->eof = true;
    if (err != ERR_OK)
        socket->error = socket_err(err);
}

static err_t socket_tcp_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    struct mykernel_socket *socket = (struct mykernel_socket *)arg;

    if (socket == NULL)
        return ERR_OK;
    socket->connecting = false;
    if (err == ERR_OK) {
        socket->connected = true;
        socket->eof = false;
        socket->remote = pcb->remote_ip;
        socket->remote_port = pcb->remote_port;
    } else {
        socket->error = socket_err(err);
        socket->eof = true;
    }
    return ERR_OK;
}

static err_t socket_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    struct mykernel_socket *listener = (struct mykernel_socket *)arg;
    struct mykernel_socket *child;
    uint32_t tail;

    if (listener == NULL || newpcb == NULL || err != ERR_OK)
        return ERR_VAL;
    if (listener->accept_count >= MYKERNEL_SOCKET_ACCEPTQ) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    child = socket_alloc();
    if (child == NULL) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    child->kind = MYKERNEL_SK_TCP;
    child->tcp = newpcb;
    child->connected = true;
    child->remote = newpcb->remote_ip;
    child->remote_port = newpcb->remote_port;
    tcp_arg(newpcb, child);
    tcp_recv(newpcb, socket_tcp_recv);
    tcp_err(newpcb, socket_tcp_err);
    tcp_sent(newpcb, socket_tcp_sent);
    tail = (listener->accept_head + listener->accept_count) %
           MYKERNEL_SOCKET_ACCEPTQ;
    listener->acceptq[tail] = child;
    listener->accept_count++;
    return ERR_OK;
}

static int socket_err(err_t err)
{
    switch (err) {
    case ERR_OK:
        return 0;
    case ERR_MEM:
        return -ENOMEM;
    case ERR_BUF:
        return -ENOBUFS;
    case ERR_TIMEOUT:
        return -ETIMEDOUT;
    case ERR_RTE:
        return -ENETUNREACH;
    case ERR_INPROGRESS:
        return -EINPROGRESS;
    case ERR_VAL:
    case ERR_ARG:
        return -EINVAL;
    case ERR_WOULDBLOCK:
        return -EAGAIN;
    case ERR_USE:
        return -EADDRINUSE;
    case ERR_ALREADY:
        return -EALREADY;
    case ERR_ISCONN:
        return -EISCONN;
    case ERR_CONN:
        return -ENOTCONN;
    case ERR_IF:
        return -ENETDOWN;
    case ERR_ABRT:
        return -ECONNABORTED;
    case ERR_RST:
        return -ECONNRESET;
    case ERR_CLSD:
        return -ENOTCONN;
    default:
        return -EIO;
    }
}

static int socket_parse_addr(const void *addr, uint32_t len, uint32_t *ip,
                             uint16_t *port)
{
    struct mykernel_sockaddr_in in;

    if (addr == NULL || len < sizeof(in))
        return -EINVAL;
    klwip_memcpy(&in, addr, sizeof(in));
    if (in.sin_family != MYKERNEL_SOCKET_AF_INET)
        return -EAFNOSUPPORT;
    *ip = in.sin_addr;
    *port = lwip_ntohs(in.sin_port);
    return 0;
}

static void socket_write_addr(void *addr, uint32_t *addrlen, uint32_t ip,
                              uint32_t port)
{
    struct mykernel_sockaddr_in out;
    uint32_t capacity;

    if (addr == NULL || addrlen == NULL)
        return;
    capacity = *addrlen;
    if (capacity > sizeof(out))
        capacity = (uint32_t)sizeof(out);
    klwip_memset(&out, 0, sizeof(out));
    out.sin_family = MYKERNEL_SOCKET_AF_INET;
    out.sin_port = lwip_htons((uint16_t)port);
    out.sin_addr = ip;
    if (capacity != 0U)
        klwip_memcpy(addr, &out, capacity);
    *addrlen = (uint32_t)sizeof(out);
}

static int socket_wait_tick(struct mykernel_socket *socket, int flags)
{
    (void)user_process_itimer_check_current();
    if (kproc_process_signal_pending_effective())
        return -EINTR;
    if (socket->nonblock || (flags & MYKERNEL_SOCKET_MSG_DONTWAIT) != 0)
        return -EAGAIN;
    kt_task_sleep_ticks(1U);
    return 0;
}

static int socket_tcp_read(struct mykernel_socket *socket, void *buf,
                           uint64_t len, int flags)
{
    if (buf == NULL && len != 0U)
        return -EFAULT;
    if (len == 0U)
        return 0;

    for (;;) {
        struct pbuf *p;
        uint32_t offset;
        uint32_t copy;
        int32_t error;
        bool eof;
        int rc;

        mykernel_klwip_lock();
        if (socket->rx_count > 0U) {
            p = socket->rx[socket->rx_head];
            offset = socket->rx_offset;
            copy = p->tot_len - offset;
            if (copy > len)
                copy = (uint32_t)len;
            (void)pbuf_copy_partial(p, buf, (u16_t)copy, (u16_t)offset);
            socket->rx_offset = offset + copy;
            if (socket->rx_offset >= p->tot_len) {
                socket->rx[socket->rx_head] = NULL;
                socket->rx_head =
                    (socket->rx_head + 1U) % MYKERNEL_SOCKET_RXQ;
                socket->rx_count--;
                socket->rx_offset = 0U;
                pbuf_free(p);
            }
            if (socket->tcp != NULL)
                tcp_recved(socket->tcp, (u16_t)copy);
            mykernel_klwip_unlock();
            return (int)copy;
        }
        error = socket->error;
        eof = socket->eof;
        mykernel_klwip_unlock();

        if (error != 0)
            return error;
        if (eof)
            return 0;
        rc = socket_wait_tick(socket, flags);
        if (rc < 0)
            return rc;
    }
}

static int socket_dgram_read(struct mykernel_socket *socket, void *buf,
                             uint64_t len, int flags, void *addr,
                             uint32_t *addrlen)
{
    bool peek = (flags & MYKERNEL_SOCKET_MSG_PEEK) != 0;

    if (buf == NULL && len != 0U)
        return -EFAULT;

    for (;;) {
        struct pbuf *p;
        ip_addr_t src;
        uint16_t src_port;
        uint32_t copy;
        int error;
        int rc;

        mykernel_klwip_lock();
        if (socket->rx_count > 0U) {
            p = socket->rx[socket->rx_head];
            src = socket->rx_src[socket->rx_head];
            src_port = socket->rx_src_port[socket->rx_head];
            if (!peek) {
                socket->rx[socket->rx_head] = NULL;
                socket->rx_head =
                    (socket->rx_head + 1U) % MYKERNEL_SOCKET_RXQ;
                socket->rx_count--;
            }
            copy = p->tot_len < len ? p->tot_len : (uint32_t)len;
            if (copy != 0U)
                (void)pbuf_copy_partial(p, buf, (u16_t)copy, 0U);
            if (!peek)
                pbuf_free(p);
            mykernel_klwip_unlock();
            socket_write_addr(addr, addrlen, ip_addr_get_ip4_u32(&src),
                              src_port);
            return (int)copy;
        }
        error = socket->error;
        mykernel_klwip_unlock();
        if (error != 0)
            return error;

        rc = socket_wait_tick(socket, flags);
        if (rc < 0)
            return rc;
    }
}

static int socket_tcp_connect(struct mykernel_socket *socket, uint32_t ip,
                              uint16_t port)
{
    ip_addr_t remote;
    err_t err;

    if (socket->connected)
        return -EISCONN;
    if (socket->listening)
        return -EINVAL;
    if (socket->tcp == NULL)
        return socket->error != 0 ? socket->error : -ENOTCONN;

    ip_addr_set_ip4_u32(&remote, ip);
    mykernel_klwip_lock();
    if (socket->connecting) {
        mykernel_klwip_unlock();
    } else {
        mykernel_virtio_net_batch_begin();
        err = tcp_connect(socket->tcp, &remote, port,
                          socket_tcp_connected);
        mykernel_virtio_net_batch_end();
        if (err == ERR_OK) {
            socket->remote = remote;
            socket->remote_port = port;
            socket->connecting = true;
        }
        mykernel_klwip_unlock();
        if (err != ERR_OK)
            return socket_err(err);
    }
    if (socket->nonblock)
        return -EINPROGRESS;

    for (;;) {
        int error;
        bool connected;
        int rc;

        mykernel_klwip_lock();
        connected = socket->connected;
        error = socket->error;
        mykernel_klwip_unlock();
        if (connected)
            return 0;
        if (error != 0)
            return error;
        rc = socket_wait_tick(socket, 0);
        if (rc < 0)
            return rc;
    }
}

static int socket_tcp_write(struct mykernel_socket *socket, const void *buf,
                            uint64_t len, int flags)
{
    uint64_t done = 0U;

    if (buf == NULL && len != 0U)
        return -EFAULT;
    if (len == 0U)
        return 0;

    while (done < len) {
        struct tcp_pcb *pcb;
        uint16_t space;
        uint32_t chunk;
        err_t err;
        int rc;

        mykernel_klwip_lock();
        if (socket->error != 0) {
            rc = socket->error;
            mykernel_klwip_unlock();
            return done != 0U ? (int)done : rc;
        }
        if (!socket->connected) {
            bool connecting = socket->connecting;

            mykernel_klwip_unlock();
            if (connecting) {
                rc = socket_wait_tick(socket, flags);
                if (rc < 0)
                    return done != 0U ? (int)done : rc;
                continue;
            }
            return done != 0U ? (int)done : -ENOTCONN;
        }
        pcb = socket->tcp;
        if (pcb == NULL) {
            mykernel_klwip_unlock();
            return done != 0U ? (int)done : -ENOTCONN;
        }
        space = tcp_sndbuf(pcb);
        if (space == 0U) {
            mykernel_klwip_unlock();
            if (socket->nonblock ||
                (flags & MYKERNEL_SOCKET_MSG_DONTWAIT) != 0)
                return done != 0U ? (int)done : -EAGAIN;
            rc = socket_wait_tick(socket, flags);
            if (rc < 0)
                return done != 0U ? (int)done : rc;
            continue;
        }
        chunk = (uint32_t)space;
        if (chunk > len - done)
            chunk = (uint32_t)(len - done);
        if (chunk > 0xFFFFU)
            chunk = 0xFFFFU;
        err = tcp_write(pcb, (const u8_t *)buf + done, (u16_t)chunk,
                        TCP_WRITE_FLAG_COPY);
        if (err == ERR_OK) {
            mykernel_virtio_net_batch_begin();
            (void)tcp_output(pcb);
            mykernel_virtio_net_batch_end();
            done += chunk;
            mykernel_klwip_unlock();
            continue;
        }
        mykernel_klwip_unlock();
        if (err == ERR_MEM) {
            if (socket->nonblock ||
                (flags & MYKERNEL_SOCKET_MSG_DONTWAIT) != 0)
                return done != 0U ? (int)done : -EAGAIN;
            rc = socket_wait_tick(socket, flags);
            if (rc < 0)
                return done != 0U ? (int)done : rc;
            continue;
        }
        return done != 0U ? (int)done : socket_err(err);
    }
    return (int)done;
}

static int socket_udp_send(struct mykernel_socket *socket, const void *buf,
                           uint64_t len, int flags, const void *addr,
                           uint32_t addrlen)
{
    struct pbuf *p;
    ip_addr_t remote;
    uint16_t port;
    uint32_t ip;
    int rc;

    (void)flags;
    if (socket->udp == NULL)
        return -ENOTCONN;
    if (buf == NULL && len != 0U)
        return -EFAULT;
    if (len > 0xFFFFU)
        return -EMSGSIZE;
    if (addr != NULL && addrlen != 0U) {
        rc = socket_parse_addr(addr, addrlen, &ip, &port);
        if (rc < 0)
            return rc;
        ip_addr_set_ip4_u32(&remote, ip);
    } else if (socket->connected) {
        remote = socket->udp->remote_ip;
        port = socket->udp->remote_port;
    } else {
        return -EDESTADDRREQ;
    }

    mykernel_klwip_lock();
    if (!socket->bound) {
        err_t err = udp_bind(socket->udp, IP_ADDR_ANY, 0U);

        if (err != ERR_OK) {
            mykernel_klwip_unlock();
            return socket_err(err);
        }
        socket->bound = true;
    }
    p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM);
    if (p == NULL) {
        mykernel_klwip_unlock();
        return -ENOMEM;
    }
    if (len != 0U)
        klwip_memcpy(p->payload, buf, (size_t)len);
    mykernel_virtio_net_batch_begin();
    rc = socket_err(udp_sendto(socket->udp, p, &remote, port));
    mykernel_virtio_net_batch_end();
    pbuf_free(p);
    mykernel_klwip_unlock();
    return rc == 0 ? (int)len : rc;
}

static int socket_raw_send(struct mykernel_socket *socket, const void *buf,
                           uint64_t len, int flags, const void *addr,
                           uint32_t addrlen)
{
    struct pbuf *p;
    ip_addr_t remote;
    uint16_t port;
    uint32_t ip;
    int rc;

    (void)flags;
    if (socket->raw == NULL)
        return -ENOTCONN;
    if (buf == NULL && len != 0U)
        return -EFAULT;
    if (len > 0xFFFFU)
        return -EMSGSIZE;
    if (addr != NULL && addrlen != 0U) {
        rc = socket_parse_addr(addr, addrlen, &ip, &port);
        if (rc < 0)
            return rc;
        (void)port;
        ip_addr_set_ip4_u32(&remote, ip);
    } else if (socket->connected) {
        remote = socket->remote;
    } else {
        return -EDESTADDRREQ;
    }

    mykernel_klwip_lock();
    p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM);
    if (p == NULL) {
        mykernel_klwip_unlock();
        return -ENOMEM;
    }
    if (len != 0U)
        klwip_memcpy(p->payload, buf, (size_t)len);
    mykernel_virtio_net_batch_begin();
    rc = socket_err(raw_sendto(socket->raw, p, &remote));
    mykernel_virtio_net_batch_end();
    pbuf_free(p);
    mykernel_klwip_unlock();
    return rc == 0 ? (int)len : rc;
}

static int socket_op_socket(int domain, int type, int protocol)
{
    struct mykernel_socket *socket;
    struct kproc_process *process;
    int flags = type & (MYKERNEL_SOCKET_SOCK_NONBLOCK |
                        MYKERNEL_SOCKET_SOCK_CLOEXEC);
    int base_type = type & ~(MYKERNEL_SOCKET_SOCK_NONBLOCK |
                             MYKERNEL_SOCKET_SOCK_CLOEXEC);
    int fd;

    if (domain != MYKERNEL_SOCKET_AF_INET)
        return -EAFNOSUPPORT;
    if (base_type == MYKERNEL_SOCKET_SOCK_RAW) {
        if (protocol != MYKERNEL_SOCKET_IPPROTO_ICMP)
            return -EPROTONOSUPPORT;
    } else if (base_type == MYKERNEL_SOCKET_SOCK_DGRAM) {
        if (protocol != 0 && protocol != MYKERNEL_SOCKET_IPPROTO_UDP)
            return -EPROTONOSUPPORT;
    } else if (base_type == MYKERNEL_SOCKET_SOCK_STREAM) {
        if (protocol != 0 && protocol != MYKERNEL_SOCKET_IPPROTO_TCP)
            return -EPROTONOSUPPORT;
    } else {
        return -EPROTONOSUPPORT;
    }

    mykernel_klwip_lock();
    socket = socket_alloc();
    if (socket == NULL) {
        mykernel_klwip_unlock();
        return -ENFILE;
    }
    socket->nonblock = (flags & MYKERNEL_SOCKET_SOCK_NONBLOCK) != 0;
    if (base_type == MYKERNEL_SOCKET_SOCK_RAW) {
        socket->kind = MYKERNEL_SK_RAW;
        socket->raw = raw_new((u8_t)protocol);
        if (socket->raw != NULL)
            raw_recv(socket->raw, socket_raw_recv, socket);
    } else if (base_type == MYKERNEL_SOCKET_SOCK_DGRAM) {
        socket->kind = MYKERNEL_SK_UDP;
        socket->udp = udp_new();
        if (socket->udp != NULL)
            udp_recv(socket->udp, socket_udp_recv, socket);
    } else {
        socket->kind = MYKERNEL_SK_TCP;
        socket->tcp = tcp_new();
        if (socket->tcp != NULL) {
            tcp_arg(socket->tcp, socket);
            tcp_recv(socket->tcp, socket_tcp_recv);
            tcp_err(socket->tcp, socket_tcp_err);
            tcp_sent(socket->tcp, socket_tcp_sent);
        }
    }
    if ((base_type == MYKERNEL_SOCKET_SOCK_RAW && socket->raw == NULL) ||
        (base_type == MYKERNEL_SOCKET_SOCK_DGRAM && socket->udp == NULL) ||
        (base_type == MYKERNEL_SOCKET_SOCK_STREAM && socket->tcp == NULL)) {
        socket->used = false;
        mykernel_klwip_unlock();
        return -ENOMEM;
    }
    mykernel_klwip_unlock();

    process = kproc_process_current();
    if (process == NULL) {
        socket_abort(socket);
        return -ESRCH;
    }
    kproc_file_init(&socket->file, &g_socket_file_ops, socket);
    fd = kproc_process_fd_install(process, &socket->file,
                                  (flags & MYKERNEL_SOCKET_SOCK_CLOEXEC) != 0);
    if (fd < 0) {
        kproc_file_release(&socket->file);
        return fd;
    }
    return fd;
}

static int socket_op_bind(int fd, const void *addr, uint32_t len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    ip_addr_t local;
    uint32_t ip;
    uint16_t port;
    int rc;
    err_t err;

    if (socket == NULL)
        return -ENOTSOCK;
    rc = socket_parse_addr(addr, len, &ip, &port);
    if (rc < 0)
        return rc;
    ip_addr_set_ip4_u32(&local, ip);

    mykernel_klwip_lock();
    if (socket->kind == MYKERNEL_SK_TCP) {
        if (socket->listening || socket->tcp == NULL) {
            mykernel_klwip_unlock();
            return -EINVAL;
        }
        err = tcp_bind(socket->tcp, &local, port);
    } else if (socket->kind == MYKERNEL_SK_UDP) {
        if (socket->udp == NULL) {
            mykernel_klwip_unlock();
            return -EINVAL;
        }
        err = udp_bind(socket->udp, &local, port);
    } else {
        if (socket->raw == NULL) {
            mykernel_klwip_unlock();
            return -EINVAL;
        }
        err = raw_bind(socket->raw, &local);
    }
    if (err == ERR_OK)
        socket->bound = true;
    mykernel_klwip_unlock();
    return socket_err(err);
}

static int socket_op_listen(int fd, int backlog)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    struct tcp_pcb *pcb;
    err_t err = ERR_OK;
    uint8_t bl;

    if (socket == NULL)
        return -ENOTSOCK;
    if (socket->kind != MYKERNEL_SK_TCP || socket->connected ||
        socket->connecting)
        return -EINVAL;

    mykernel_klwip_lock();
    if (socket->listening) {
        mykernel_klwip_unlock();
        return 0;
    }
    if (socket->tcp == NULL) {
        mykernel_klwip_unlock();
        return -EINVAL;
    }
    if (socket->tcp->local_port == 0U) {
        err = tcp_bind(socket->tcp, IP_ADDR_ANY, 0U);
        if (err != ERR_OK) {
            mykernel_klwip_unlock();
            return socket_err(err);
        }
    }
    bl = backlog > 0 ? (uint8_t)(backlog > 255 ? 255 : backlog) : 1U;
    pcb = tcp_listen_with_backlog_and_err(socket->tcp, bl, &err);
    if (pcb == NULL) {
        mykernel_klwip_unlock();
        return socket_err(err);
    }
    socket->tcp = pcb;
    socket->listening = true;
    socket->bound = true;
    tcp_arg(pcb, socket);
    tcp_accept(pcb, socket_accept_cb);
    mykernel_klwip_unlock();
    return 0;
}

static int socket_op_accept(int fd, void *addr, uint32_t *len, int flags)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -ENOTSOCK;
    if (socket->kind != MYKERNEL_SK_TCP || !socket->listening)
        return -EINVAL;

    for (;;) {
        struct mykernel_socket *child = NULL;
        struct kproc_process *process;
        int child_flags;
        int rc;
        int child_fd;

        mykernel_klwip_lock();
        if (socket->accept_count > 0U) {
            child = socket->acceptq[socket->accept_head];
            socket->acceptq[socket->accept_head] = NULL;
            socket->accept_head =
                (socket->accept_head + 1U) % MYKERNEL_SOCKET_ACCEPTQ;
            socket->accept_count--;
        }
        mykernel_klwip_unlock();
        if (child != NULL) {
            child_flags = flags & (MYKERNEL_SOCKET_SOCK_NONBLOCK |
                                   MYKERNEL_SOCKET_SOCK_CLOEXEC);
            child->nonblock =
                (child_flags & MYKERNEL_SOCKET_SOCK_NONBLOCK) != 0;
            socket_write_addr(addr, len,
                              ip_addr_get_ip4_u32(&child->remote),
                              child->remote_port);
            process = kproc_process_current();
            if (process == NULL) {
                socket_abort(child);
                return -ESRCH;
            }
            kproc_file_init(&child->file, &g_socket_file_ops, child);
            child_fd = kproc_process_fd_install(
                process, &child->file,
                (child_flags & MYKERNEL_SOCKET_SOCK_CLOEXEC) != 0);
            if (child_fd < 0) {
                kproc_file_release(&child->file);
                return child_fd;
            }
            return child_fd;
        }
        if ((flags & MYKERNEL_SOCKET_SOCK_NONBLOCK) != 0)
            return -EAGAIN;
        rc = socket_wait_tick(socket, flags);
        if (rc < 0)
            return rc;
    }
}

static int socket_op_connect(int fd, const void *addr, uint32_t len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    uint32_t ip;
    uint16_t port;
    int rc;
    err_t err;

    if (socket == NULL)
        return -ENOTSOCK;
    rc = socket_parse_addr(addr, len, &ip, &port);
    if (rc < 0)
        return rc;
    if (socket->kind == MYKERNEL_SK_TCP)
        return socket_tcp_connect(socket, ip, port);

    mykernel_klwip_lock();
    if (socket->kind == MYKERNEL_SK_UDP) {
        ip_addr_t remote;

        if (socket->udp == NULL) {
            mykernel_klwip_unlock();
            return -ENOTCONN;
        }
        if (!socket->bound) {
            err = udp_bind(socket->udp, IP_ADDR_ANY, 0U);
            if (err != ERR_OK) {
                mykernel_klwip_unlock();
                return socket_err(err);
            }
            socket->bound = true;
        }
        ip_addr_set_ip4_u32(&remote, ip);
        err = udp_connect(socket->udp, &remote, port);
        if (err == ERR_OK) {
            socket->remote = remote;
            socket->remote_port = port;
            socket->connected = true;
        }
    } else {
        ip_addr_t remote;

        ip_addr_set_ip4_u32(&remote, ip);
        err = raw_connect(socket->raw, &remote);
        if (err == ERR_OK) {
            socket->remote = remote;
            socket->remote_port = port;
            socket->connected = true;
        }
    }
    mykernel_klwip_unlock();
    return socket_err(err);
}

static int socket_op_sendto(int fd, const void *buf, uint64_t len, int flags,
                            const void *addr, uint32_t addrlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -ENOTSOCK;
    if (socket->kind == MYKERNEL_SK_TCP)
        return socket_tcp_write(socket, buf, len, flags);
    if (socket->kind == MYKERNEL_SK_UDP)
        return socket_udp_send(socket, buf, len, flags, addr, addrlen);
    return socket_raw_send(socket, buf, len, flags, addr, addrlen);
}

static int socket_op_recvfrom(int fd, void *buf, uint64_t len, int flags,
                              void *addr, uint32_t *addrlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    int rc;

    if (socket == NULL)
        return -ENOTSOCK;
    if (socket->kind == MYKERNEL_SK_TCP) {
        rc = socket_tcp_read(socket, buf, len, flags);
        if (rc >= 0)
            socket_write_addr(addr, addrlen,
                              ip_addr_get_ip4_u32(&socket->remote),
                              socket->remote_port);
        return rc;
    }
    return socket_dgram_read(socket, buf, len, flags, addr, addrlen);
}

static int socket_op_send_fds(int fd, const void *buf, uint64_t len,
                              int flags, const int *fds, uint32_t nfds)
{
    (void)fds;
    if (nfds != 0U)
        return -EOPNOTSUPP;
    return socket_op_sendto(fd, buf, len, flags, NULL, 0U);
}

static int socket_op_recv_fds(int fd, void *buf, uint64_t len, int flags,
                              void *addr, uint32_t *addrlen, int *fds,
                              uint32_t *nfds)
{
    (void)fds;
    if (nfds != NULL)
        *nfds = 0U;
    return socket_op_recvfrom(fd, buf, len, flags, addr, addrlen);
}

static int socket_op_setsockopt(int fd, int level, int optname,
                                const void *optval, uint32_t optlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    struct ip_pcb *ip_pcb;

    if (socket == NULL)
        return -ENOTSOCK;

    mykernel_klwip_lock();
    ip_pcb = socket_ip_pcb(socket);
    if (level == MYKERNEL_SOCKET_SOL_SOCKET) {
        if (ip_pcb != NULL) {
            if (optname == MYKERNEL_SOCKET_SO_REUSEADDR)
                ip_set_option(ip_pcb, SOF_REUSEADDR);
            else if (optname == MYKERNEL_SOCKET_SO_BROADCAST)
                ip_set_option(ip_pcb, SOF_BROADCAST);
            else if (optname == MYKERNEL_SOCKET_SO_KEEPALIVE)
                ip_set_option(ip_pcb, SOF_KEEPALIVE);
        }
    } else if (level == MYKERNEL_SOCKET_IPPROTO_IP &&
               optname == MYKERNEL_SOCKET_IP_TTL &&
               optval != NULL && optlen >= sizeof(int) && ip_pcb != NULL) {
        int ttl;

        klwip_memcpy(&ttl, optval, sizeof(ttl));
        if (ttl <= 0 || ttl > 255) {
            mykernel_klwip_unlock();
            return -EINVAL;
        }
        ip_pcb->ttl = (u8_t)ttl;
    } else if (level == MYKERNEL_SOCKET_IPPROTO_TCP &&
               optname == MYKERNEL_SOCKET_TCP_NODELAY) {
        /* No-op: lwIP sends small writes immediately enough for nc/wget. */
    }
    mykernel_klwip_unlock();
    return 0;
}

static int socket_op_getsockopt(int fd, int level, int optname,
                                void *optval, uint32_t *optlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    uint32_t input_len = optlen != NULL ? *optlen : 0U;

    (void)level;
    if (socket == NULL)
        return -ENOTSOCK;
    if (optlen != NULL)
        *optlen = 0U;
    if (optname == MYKERNEL_SOCKET_SO_ERROR && optval != NULL &&
        optlen != NULL && input_len >= sizeof(int)) {
        int value = socket->error < 0 ? -socket->error : 0;

        klwip_memcpy(optval, &value, sizeof(value));
        *optlen = (uint32_t)sizeof(value);
    }
    return 0;
}

static int socket_op_getsockname(int fd, void *addr, uint32_t *len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    uint32_t ip = 0U;
    uint16_t port = 0U;

    if (socket == NULL)
        return -ENOTSOCK;
    mykernel_klwip_lock();
    if (socket->kind == MYKERNEL_SK_TCP && socket->tcp != NULL) {
        ip = ip_addr_get_ip4_u32(&socket->tcp->local_ip);
        port = socket->tcp->local_port;
    } else if (socket->kind == MYKERNEL_SK_UDP && socket->udp != NULL) {
        ip = ip_addr_get_ip4_u32(&socket->udp->local_ip);
        port = socket->udp->local_port;
    } else if (socket->raw != NULL) {
        ip = ip_addr_get_ip4_u32(&socket->raw->local_ip);
    }
    mykernel_klwip_unlock();
    socket_write_addr(addr, len, ip, port);
    return 0;
}

static int socket_op_getpeername(int fd, void *addr, uint32_t *len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    uint32_t ip = 0U;
    uint16_t port = 0U;

    if (socket == NULL)
        return -ENOTSOCK;
    if (!socket->connected)
        return -ENOTCONN;
    mykernel_klwip_lock();
    if (socket->kind == MYKERNEL_SK_TCP && socket->tcp != NULL) {
        ip = ip_addr_get_ip4_u32(&socket->tcp->remote_ip);
        port = socket->tcp->remote_port;
    } else if (socket->kind == MYKERNEL_SK_UDP && socket->udp != NULL) {
        ip = ip_addr_get_ip4_u32(&socket->udp->remote_ip);
        port = socket->udp->remote_port;
    } else {
        ip = ip_addr_get_ip4_u32(&socket->remote);
        port = socket->remote_port;
    }
    mykernel_klwip_unlock();
    socket_write_addr(addr, len, ip, port);
    return 0;
}

static int socket_op_shutdown(int fd, int how)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    err_t err;

    if (socket == NULL)
        return -ENOTSOCK;
    if (socket->kind != MYKERNEL_SK_TCP)
        return 0;
    if (how != MYKERNEL_SOCKET_SHUT_RD &&
        how != MYKERNEL_SOCKET_SHUT_WR &&
        how != MYKERNEL_SOCKET_SHUT_RDWR)
        return -EINVAL;
    if (!socket->connected || socket->tcp == NULL)
        return -ENOTCONN;
    mykernel_klwip_lock();
    mykernel_virtio_net_batch_begin();
    err = tcp_shutdown(socket->tcp,
                       how == MYKERNEL_SOCKET_SHUT_RD ||
                           how == MYKERNEL_SOCKET_SHUT_RDWR,
                       how == MYKERNEL_SOCKET_SHUT_WR ||
                           how == MYKERNEL_SOCKET_SHUT_RDWR);
    mykernel_virtio_net_batch_end();
    if (how == MYKERNEL_SOCKET_SHUT_RD ||
        how == MYKERNEL_SOCKET_SHUT_RDWR)
        socket->eof = true;
    mykernel_klwip_unlock();
    return socket_err(err);
}

static int socket_op_socketpair(int domain, int type, int protocol, int fds[2])
{
    (void)domain;
    (void)type;
    (void)protocol;
    (void)fds;
    return -EOPNOTSUPP;
}

static const struct ks_host_net_ops g_klwip_net_ops = {
    .socket = socket_op_socket,
    .socketpair = socket_op_socketpair,
    .bind = socket_op_bind,
    .listen = socket_op_listen,
    .accept = socket_op_accept,
    .connect = socket_op_connect,
    .sendto = socket_op_sendto,
    .recvfrom = socket_op_recvfrom,
    .shutdown = socket_op_shutdown,
    .getsockname = socket_op_getsockname,
    .getpeername = socket_op_getpeername,
    .setsockopt = socket_op_setsockopt,
    .getsockopt = socket_op_getsockopt,
    .send_fds = socket_op_send_fds,
    .recv_fds = socket_op_recv_fds,
};

bool mykernel_klwip_socket_init(void)
{
    if (g_socket_net_ops_ready)
        return true;
    ks_set_net_ops(&g_klwip_net_ops);
    g_socket_net_ops_ready = true;
    return true;
}

bool mykernel_socket_is_socket(int fd)
{
    return socket_from_fd(fd) != NULL;
}

int64_t mykernel_socket_read(int fd, void *buf, uint64_t len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -EBADF;
    if (socket->kind == MYKERNEL_SK_TCP)
        return socket_tcp_read(socket, buf, len, 0);
    return socket_dgram_read(socket, buf, len, 0, NULL, NULL);
}

int64_t mykernel_socket_write(int fd, const void *buf, uint64_t len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -EBADF;
    if (socket->kind == MYKERNEL_SK_TCP)
        return socket_tcp_write(socket, buf, len, 0);
    if (socket->kind == MYKERNEL_SK_UDP)
        return socket_udp_send(socket, buf, len, 0, NULL, 0U);
    return socket_raw_send(socket, buf, len, 0, NULL, 0U);
}

int64_t mykernel_socket_fcntl(int fd, int cmd, uint64_t arg)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    struct kproc_process *process = kproc_process_current();

    if (socket == NULL || process == NULL)
        return -EBADF;
    switch (cmd) {
    case KS_F_DUPFD:
    case KS_F_DUPFD_CLOEXEC:
        return kproc_process_fd_dup_from(process, fd, (int)arg,
                                         cmd == KS_F_DUPFD_CLOEXEC);
    case KS_F_GETFD: {
        bool cloexec = false;

        if (kproc_process_fd_get_cloexec(process, fd, &cloexec) < 0)
            return -EBADF;
        return cloexec ? KS_FD_CLOEXEC : 0;
    }
    case KS_F_SETFD:
        return kproc_process_fd_set_cloexec(
                   process, fd, (arg & KS_FD_CLOEXEC) != 0) < 0
                   ? -EBADF : 0;
    case KS_F_GETFL:
        return KS_O_RDWR |
               (socket->nonblock ? KS_O_NONBLOCK : 0);
    case KS_F_SETFL:
        socket->nonblock = (arg & KS_O_NONBLOCK) != 0;
        return 0;
    default:
        return -EINVAL;
    }
}

bool mykernel_socket_poll(int fd, uint16_t events, uint16_t *revents)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    uint16_t ready = 0U;

    if (socket == NULL)
        return false;
    if (revents == NULL)
        return true;

    mykernel_klwip_lock();
    if (socket->error != 0)
        ready |= KS_POLLERR;
    if (socket->rx_count > 0U || socket->eof)
        ready |= KS_POLLIN;
    if (socket->listening && socket->accept_count > 0U)
        ready |= KS_POLLIN;
    if (socket->kind == MYKERNEL_SK_TCP) {
        if (socket->connected)
            ready |= KS_POLLOUT;
    } else {
        ready |= KS_POLLOUT;
    }
    if (socket->eof)
        ready |= KS_POLLHUP;
    mykernel_klwip_unlock();

    *revents = ready & (events | KS_POLLERR | KS_POLLHUP);
    return true;
}
