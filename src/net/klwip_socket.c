/*
 * lwIP raw-API host-net backend for ks.
 *
 * The current milestone is BusyBox ping: AF_INET/SOCK_RAW/ICMP sockets backed
 * by lwIP raw pcbs. Socket fds are ordinary kproc file descriptors, so
 * dup/dup2, fork and close use the same reference counting as other files.
 */
#include "klwip_socket.h"

#include "klwip_port.h"
#include "klwip.h"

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

#define MYKERNEL_SOCKET_POOL        16U
#define MYKERNEL_SOCKET_RXQ         8U
#define MYKERNEL_SOCKET_AF_INET     2
#define MYKERNEL_SOCKET_SOCK_RAW    3
#define MYKERNEL_SOCKET_SOCK_NONBLOCK 0x800
#define MYKERNEL_SOCKET_SOCK_CLOEXEC  0x80000
#define MYKERNEL_SOCKET_SOL_SOCKET  1
#define MYKERNEL_SOCKET_SO_REUSEADDR 2
#define MYKERNEL_SOCKET_SO_BROADCAST 6
#define MYKERNEL_SOCKET_SO_RCVBUF   8
#define MYKERNEL_SOCKET_IPPROTO_IP  0
#define MYKERNEL_SOCKET_IPPROTO_ICMP 1
#define MYKERNEL_SOCKET_IP_TTL      2
#define MYKERNEL_SOCKET_IP_MULTICAST_TTL 33
#define MYKERNEL_SOCKET_MSG_DONTWAIT 0x40

struct mykernel_sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t sin_zero[8];
};

struct mykernel_socket {
    struct kproc_file file;
    bool used;
    bool nonblock;
    bool connected;
    int type;
    struct raw_pcb *raw;
    ip_addr_t remote;
    struct pbuf *rx[MYKERNEL_SOCKET_RXQ];
    ip_addr_t rx_src[MYKERNEL_SOCKET_RXQ];
    uint32_t rx_head;
    uint32_t rx_count;
};

static struct mykernel_socket g_sockets[MYKERNEL_SOCKET_POOL];
static bool g_socket_net_ops_ready;
static const struct kproc_file_ops g_socket_file_ops;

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
}

static void socket_release_raw(struct mykernel_socket *socket)
{
    if (socket->raw != NULL) {
        raw_remove(socket->raw);
        socket->raw = NULL;
    }
    socket_drain_locked(socket);
}

static void socket_file_release(struct kproc_file *file)
{
    struct mykernel_socket *socket = file != NULL
                                         ? (struct mykernel_socket *)file->data
                                         : NULL;

    if (socket == NULL || !socket->used)
        return;
    mykernel_klwip_lock();
    socket_release_raw(socket);
    mykernel_klwip_unlock();
    socket->used = false;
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
    socket_release_raw(socket);
    mykernel_klwip_unlock();
    socket->used = false;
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
    socket->rx_count++;
    /* Returning 0 lets icmp_input also process an echo request. */
    return 0U;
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

static int socket_parse_addr(const void *addr, uint32_t len, uint32_t *ip)
{
    struct mykernel_sockaddr_in in;

    if (addr == NULL || len < sizeof(in))
        return -EINVAL;
    klwip_memcpy(&in, addr, sizeof(in));
    if (in.sin_family != MYKERNEL_SOCKET_AF_INET)
        return -EAFNOSUPPORT;
    *ip = in.sin_addr;
    return 0;
}

static void socket_write_addr(void *addr, uint32_t *addrlen, uint32_t ip)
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
    out.sin_addr = ip;
    if (capacity != 0U)
        klwip_memcpy(addr, &out, capacity);
    *addrlen = (uint32_t)sizeof(out);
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
    if (base_type != MYKERNEL_SOCKET_SOCK_RAW ||
        protocol != MYKERNEL_SOCKET_IPPROTO_ICMP)
        return -EPROTONOSUPPORT;

    socket = socket_alloc();
    if (socket == NULL)
        return -ENFILE;
    socket->type = base_type;
    socket->nonblock = (flags & MYKERNEL_SOCKET_SOCK_NONBLOCK) != 0;
    mykernel_klwip_lock();
    socket->raw = raw_new((u8_t)protocol);
    if (socket->raw != NULL)
        raw_recv(socket->raw, socket_raw_recv, socket);
    mykernel_klwip_unlock();
    if (socket->raw == NULL) {
        socket->used = false;
        return -ENOMEM;
    }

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
    err_t err;
    int rc;

    if (socket == NULL)
        return -ENOTSOCK;
    rc = socket_parse_addr(addr, len, &ip);
    if (rc < 0)
        return rc;
    ip_addr_set_ip4_u32(&local, ip);
    mykernel_klwip_lock();
    err = raw_bind(socket->raw, &local);
    mykernel_klwip_unlock();
    return socket_err(err);
}

static int socket_op_connect(int fd, const void *addr, uint32_t len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    ip_addr_t remote;
    uint32_t ip;
    err_t err;
    int rc;

    if (socket == NULL)
        return -ENOTSOCK;
    rc = socket_parse_addr(addr, len, &ip);
    if (rc < 0)
        return rc;
    ip_addr_set_ip4_u32(&remote, ip);
    mykernel_klwip_lock();
    err = raw_connect(socket->raw, &remote);
    if (err == ERR_OK) {
        socket->remote = remote;
        socket->connected = true;
    }
    mykernel_klwip_unlock();
    return socket_err(err);
}

static int socket_op_sendto(int fd, const void *buf, uint64_t len, int flags,
                            const void *addr, uint32_t addrlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    ip_addr_t remote;
    uint32_t ip;
    struct pbuf *p;
    err_t err;
    int rc;

    (void)flags;
    if (socket == NULL)
        return -ENOTSOCK;
    if (buf == NULL && len != 0U)
        return -EFAULT;
    if (len > 0xFFFFU)
        return -EMSGSIZE;
    if (addr != NULL && addrlen != 0U) {
        rc = socket_parse_addr(addr, addrlen, &ip);
        if (rc < 0)
            return rc;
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
    err = raw_sendto(socket->raw, p, &remote);
    pbuf_free(p);
    mykernel_klwip_unlock();
    return err == ERR_OK ? (int)len : socket_err(err);
}

static int socket_op_recvfrom(int fd, void *buf, uint64_t len, int flags,
                              void *addr, uint32_t *addrlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -ENOTSOCK;
    if (buf == NULL && len != 0U)
        return -EFAULT;

    for (;;) {
        struct pbuf *p = NULL;
        ip_addr_t src;
        uint64_t copy_len;
        uint32_t source_ip;

        mykernel_klwip_lock();
        if (socket->rx_count > 0U) {
            p = socket->rx[socket->rx_head];
            src = socket->rx_src[socket->rx_head];
            socket->rx[socket->rx_head] = NULL;
            socket->rx_head = (socket->rx_head + 1U) % MYKERNEL_SOCKET_RXQ;
            socket->rx_count--;
            copy_len = p->tot_len < len ? p->tot_len : len;
            (void)pbuf_copy_partial(p, buf, (u16_t)copy_len, 0U);
            pbuf_free(p);
            mykernel_klwip_unlock();
            source_ip = ip_addr_get_ip4_u32(&src);
            socket_write_addr(addr, addrlen, source_ip);
            return (int)copy_len;
        }
        mykernel_klwip_poll();
        mykernel_klwip_unlock();

        (void)user_process_itimer_check_current();
        if (kproc_process_signal_pending_effective())
            return -EINTR;
        if (socket->nonblock || (flags & MYKERNEL_SOCKET_MSG_DONTWAIT) != 0)
            return -EAGAIN;
        kt_task_sleep_ticks(1U);
    }
}

static int socket_op_setsockopt(int fd, int level, int optname,
                                const void *optval, uint32_t optlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -ENOTSOCK;
    if (level == MYKERNEL_SOCKET_SOL_SOCKET) {
        if (optname == MYKERNEL_SOCKET_SO_BROADCAST) {
            mykernel_klwip_lock();
            ip_set_option(socket->raw, SOF_BROADCAST);
            mykernel_klwip_unlock();
        }
        return 0;
    }
    if (level == MYKERNEL_SOCKET_IPPROTO_IP &&
        optname == MYKERNEL_SOCKET_IP_TTL &&
        optval != NULL && optlen >= sizeof(int)) {
        int ttl;

        klwip_memcpy(&ttl, optval, sizeof(ttl));
        if (ttl <= 0 || ttl > 255)
            return -EINVAL;
        mykernel_klwip_lock();
        socket->raw->ttl = (u8_t)ttl;
        mykernel_klwip_unlock();
    }
    return 0;
}

static int socket_op_getsockopt(int fd, int level, int optname,
                                void *optval, uint32_t *optlen)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    (void)level;
    (void)optname;
    (void)optval;
    if (socket == NULL)
        return -ENOTSOCK;
    if (optlen != NULL)
        *optlen = 0U;
    return 0;
}

static int socket_op_getsockname(int fd, void *addr, uint32_t *len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);
    uint32_t ip;

    if (socket == NULL)
        return -ENOTSOCK;
    ip = ip_addr_get_ip4_u32(&socket->raw->local_ip);
    socket_write_addr(addr, len, ip);
    return 0;
}

static int socket_op_getpeername(int fd, void *addr, uint32_t *len)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    if (socket == NULL)
        return -ENOTSOCK;
    if (!socket->connected)
        return -ENOTCONN;
    socket_write_addr(addr, len, ip_addr_get_ip4_u32(&socket->remote));
    return 0;
}

static int socket_op_shutdown(int fd, int how)
{
    struct mykernel_socket *socket = socket_from_fd(fd);

    (void)how;
    return socket == NULL ? -ENOTSOCK : 0;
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
    .listen = NULL,
    .accept = NULL,
    .connect = socket_op_connect,
    .sendto = socket_op_sendto,
    .recvfrom = socket_op_recvfrom,
    .shutdown = socket_op_shutdown,
    .getsockname = socket_op_getsockname,
    .getpeername = socket_op_getpeername,
    .setsockopt = socket_op_setsockopt,
    .getsockopt = socket_op_getsockopt,
    .send_fds = NULL,
    .recv_fds = NULL,
};

bool mykernel_klwip_socket_init(void)
{
    if (g_socket_net_ops_ready)
        return true;
    ks_set_net_ops(&g_klwip_net_ops);
    g_socket_net_ops_ready = true;
    return true;
}
