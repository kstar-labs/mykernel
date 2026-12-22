/*
 * klwip host port for mykernel.
 *
 * lwIP is initialized with loopback and a ks host-net socket backend. A
 * virtio-net kd_netdev registered by the driver package is attached as an
 * lwIP Ethernet netif when present. The network worker, lock and wake event
 * use kd; the driver only publishes tx/poll_rx class operations.
 */
#include "klwip_port.h"

#include "kb.h"
#include "kd.h"
#include "kd_class.h"
#include "kd_host.h"

#include "klwip.h"
#include "klwip_socket.h"

#define MYKERNEL_KLWIP_MAX_SEGMENTS 16U

static struct klwip_ops g_klwip_ops;
static struct kd_host *g_klwip_host;
static struct kd_mutex *g_klwip_lock;
static struct kd_event *g_klwip_fallback_event;
static struct kd_worker *g_klwip_worker;
static struct kd_netdev *g_klwip_netdev;
static struct kd_event *g_klwip_wake_event;
static struct netif g_klwip_netif;
static struct klwip_netif_ops g_klwip_netif_ops;
static bool g_klwip_netif_ready;
static bool g_klwip_ready;
static bool g_klwip_worker_started;

static uint32_t mykernel_klwip_now_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(kd_now_ns(g_klwip_host) / KD_NS_PER_MS);
}

static void mykernel_klwip_assert_failed(void *ctx, const char *message)
{
    (void)ctx;
    kb_debug_puts("klwip: assertion failed: ");
    if (message != NULL)
        kb_debug_puts(message);
    kb_debug_puts("\n");
    kb_system_poweroff();
}

static void mykernel_klwip_log_netdev(const struct kd_netdev *dev)
{
    static const char hex[] = "0123456789abcdef";
    char text[18];
    uint32_t pos = 0U;

    for (uint32_t i = 0U; i < 6U; i++) {
        if (i != 0U)
            text[pos++] = ':';
        text[pos++] = hex[dev->mac[i] >> 4];
        text[pos++] = hex[dev->mac[i] & 0x0FU];
    }
    text[pos] = '\0';
    kb_debug_puts("virtio-net: mac=");
    kb_debug_puts(text);
    kb_debug_puts(" ip=10.0.2.15/24\n");
}

static int mykernel_klwip_send(void *ctx, const uint8_t *frame, size_t len)
{
    struct kd_netdev *dev = ctx;
    struct kd_net_segment segment;

    if (dev == NULL)
        return -1;
    segment.data = frame;
    segment.len = len;
    return kd_netdev_tx(dev, &segment, 1U, len) == KD_OK ? 0 : -1;
}

static int mykernel_klwip_recv(void *ctx, uint8_t *frame, size_t maxlen)
{
    return kd_netdev_poll_rx((struct kd_netdev *)ctx, frame, maxlen);
}

static err_t mykernel_klwip_linkoutput(struct netif *netif, struct pbuf *p)
{
    struct kd_net_segment segments[MYKERNEL_KLWIP_MAX_SEGMENTS];
    struct kd_netdev *dev = g_klwip_netdev;
    size_t segment_count = 0U;
    size_t total = 0U;
    int rc;

    if (netif == NULL || p == NULL || dev == NULL)
        return ERR_IF;
    if (p->tot_len > KLWIP_NETIF_FRAME_MAX)
        return ERR_BUF;

    for (struct pbuf *q = p; q != NULL; q = q->next) {
        if (q->len == 0U)
            continue;
        if (segment_count >= MYKERNEL_KLWIP_MAX_SEGMENTS)
            goto fallback;
        segments[segment_count].data = q->payload;
        segments[segment_count].len = q->len;
        segment_count++;
        total += q->len;
        if (q->tot_len == q->len)
            break;
    }
    rc = kd_netdev_tx(dev, segments, segment_count, total);
    if (rc != KD_OK)
        return ERR_IF;
    goto sent;

fallback:
    {
        uint8_t frame[KLWIP_NETIF_FRAME_MAX + 1U];
        struct kd_net_segment segment;

        if (p->tot_len > KLWIP_NETIF_FRAME_MAX)
            return ERR_BUF;
        if (pbuf_copy_partial(p, frame, p->tot_len, 0U) != p->tot_len)
            return ERR_BUF;
        segment.data = frame;
        segment.len = p->tot_len;
        if (kd_netdev_tx(dev, &segment, 1U, p->tot_len) != KD_OK)
            return ERR_IF;
    }

sent:
    MIB2_STATS_NETIF_ADD(netif, ifoutoctets, p->tot_len);
    MIB2_STATS_NETIF_INC(netif, ifoutucastpkts);
    return ERR_OK;
}

static bool mykernel_klwip_attach_netdev(void)
{
    struct kd_netdev *dev = mykernel_kd_netdev_get();
    struct netif *netif;
    ip4_addr_t ip;
    ip4_addr_t mask;
    ip4_addr_t gw;

    if (dev == NULL || g_klwip_netif_ready)
        return dev != NULL;
    if (dev->ops == NULL || dev->ops->tx == NULL ||
        dev->ops->poll_rx == NULL)
        return false;

    g_klwip_netdev = dev;
    g_klwip_netif_ops.ctx = dev;
    g_klwip_netif_ops.name[0] = dev->name[0];
    g_klwip_netif_ops.name[1] = dev->name[1];
    for (uint32_t i = 0U; i < 6U; i++)
        g_klwip_netif_ops.mac[i] = dev->mac[i];
    g_klwip_netif_ops.mtu = dev->mtu != 0U ? dev->mtu : 1500U;
    g_klwip_netif_ops.send = mykernel_klwip_send;
    g_klwip_netif_ops.recv = mykernel_klwip_recv;
    g_klwip_netif_ops.rx_pending = NULL;

    IP4_ADDR(&ip, 10, 0, 2, 15);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gw, 10, 0, 2, 2);
    netif = klwip_netif_add(&g_klwip_netif, &ip, &mask, &gw,
                            &g_klwip_netif_ops);
    if (netif == NULL) {
        g_klwip_netdev = NULL;
        return false;
    }
    netif->linkoutput = mykernel_klwip_linkoutput;
    netif_set_default(netif);
    netif_set_up(netif);
    g_klwip_netif_ready = true;
    mykernel_klwip_log_netdev(dev);
    return true;
}

static void mykernel_klwip_worker_entry(void *arg)
{
    (void)arg;

    for (;;) {
        (void)kd_event_wait_timeout(g_klwip_wake_event,
                                    10ULL * KD_NS_PER_MS);
        mykernel_klwip_lock();
        mykernel_klwip_poll();
        mykernel_klwip_unlock();
    }
}

void mykernel_klwip_lock(void)
{
    kd_mutex_lock(g_klwip_lock);
}

void mykernel_klwip_unlock(void)
{
    kd_mutex_unlock(g_klwip_lock);
}

void mykernel_klwip_tx_batch_begin(void)
{
    kd_netdev_tx_batch_begin(g_klwip_netdev);
}

void mykernel_klwip_tx_batch_end(void)
{
    kd_netdev_tx_batch_end(g_klwip_netdev);
}

bool mykernel_klwip_init(void)
{
    if (g_klwip_ready)
        return true;
    g_klwip_host = mykernel_kd_host();
    if (g_klwip_lock == NULL)
        g_klwip_lock = kd_mutex_create(g_klwip_host);
    if (g_klwip_fallback_event == NULL)
        g_klwip_fallback_event = kd_event_create(g_klwip_host);
    if (g_klwip_lock == NULL || g_klwip_fallback_event == NULL)
        return false;

    g_klwip_ops.ctx = NULL;
    g_klwip_ops.now_ms = mykernel_klwip_now_ms;
    g_klwip_ops.rand = NULL;
    g_klwip_ops.assert_failed = mykernel_klwip_assert_failed;
    if (klwip_set_ops(&g_klwip_ops) != 0)
        return false;

    klwip_init();
    g_klwip_ready = true;
    kb_debug_puts("klwip: loopback stack ready\n");
    if (!mykernel_klwip_socket_init())
        return false;
    if (!mykernel_klwip_attach_netdev())
        kb_debug_puts("klwip: no NIC, loopback only\n");
    return true;
}

void mykernel_klwip_poll(void)
{
    if (g_klwip_netif_ready && g_klwip_netdev != NULL) {
        (void)klwip_netif_poll_rx(&g_klwip_netif);
        kd_netdev_poll_done(g_klwip_netdev);
    }
    klwip_poll();
}

bool mykernel_klwip_start(void)
{
    struct kd_worker_attr attr;

    if (g_klwip_worker_started)
        return true;
    if (g_klwip_netif_ready && g_klwip_netdev != NULL &&
        g_klwip_netdev->irq_event != NULL)
        g_klwip_wake_event = g_klwip_netdev->irq_event;
    else
        g_klwip_wake_event = g_klwip_fallback_event;
    if (g_klwip_wake_event == NULL)
        return false;

    attr.name = "klwip";
    attr.cpu = KB_CONFIG_CPU_COUNT > 1U ? 1U : 0U;
    attr.pinned = true;
    attr.priority = 0;
    g_klwip_worker = kd_worker_create(g_klwip_host, &attr,
                                      mykernel_klwip_worker_entry, NULL);
    if (g_klwip_worker == NULL)
        return false;
    g_klwip_worker_started = true;
    return true;
}
