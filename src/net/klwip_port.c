/*
 * klwip host port for mykernel.
 *
 * lwIP is initialized with its built-in loopback interface, the ks host-net
 * backend is registered, and a legacy VirtIO-Net device is probed when the
 * target provides one. The network worker, its wake event and the lwIP lock use
 * the kd driver runtime; device interrupts signal the event.
 */
#include "klwip_port.h"

#include "kb.h"
#include "kd_host.h"

#include "klwip.h"
#include "klwip_socket.h"
#include "virtio_net.h"

static struct klwip_ops g_klwip_ops;
static struct kd_host *g_klwip_host;
static struct kd_mutex *g_klwip_lock;
static struct kd_event *g_klwip_irq_event;
static struct kd_worker *g_klwip_worker;
static bool g_klwip_ready;
static bool g_klwip_worker_started;

static uint32_t mykernel_klwip_now_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(kd_now_ns(g_klwip_host) / KD_NS_PER_MS);
}

static void mykernel_klwip_worker_entry(void *arg)
{
    (void)arg;

    for (;;) {
        (void)kd_event_wait_timeout(g_klwip_irq_event, 10ULL * KD_NS_PER_MS);
        mykernel_klwip_lock();
        mykernel_klwip_poll();
        mykernel_klwip_unlock();
    }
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

void mykernel_klwip_lock(void)
{
    kd_mutex_lock(g_klwip_lock);
}

void mykernel_klwip_unlock(void)
{
    kd_mutex_unlock(g_klwip_lock);
}

bool mykernel_klwip_init(void)
{
    if (g_klwip_ready)
        return true;
    g_klwip_host = mykernel_kd_host();
    if (g_klwip_lock == NULL)
        g_klwip_lock = kd_mutex_create(g_klwip_host);
    if (g_klwip_irq_event == NULL)
        g_klwip_irq_event = kd_event_create(g_klwip_host);
    if (g_klwip_lock == NULL || g_klwip_irq_event == NULL)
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
    if (!mykernel_virtio_net_init(g_klwip_irq_event))
        kb_debug_puts("klwip: no NIC, loopback only\n");
    return true;
}

void mykernel_klwip_poll(void)
{
    (void)mykernel_virtio_net_poll_rx();
    klwip_poll();
}

bool mykernel_klwip_start(void)
{
    struct kd_worker_attr attr;

    if (g_klwip_worker_started)
        return true;
    if (g_klwip_irq_event == NULL)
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
