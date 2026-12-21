/*
 * klwip host port for mykernel.
 *
 * lwIP is initialized with its built-in loopback interface, the ks host-net
 * backend is registered, and a legacy VirtIO-Net device is probed when the
 * target provides one.  Device interrupts wake a dedicated kernel worker that
 * serializes RX, TX completion and lwIP timer processing.
 */
#include "klwip_port.h"

#include "kb.h"
#include "kt.h"

#include "klwip.h"
#include "klwip_socket.h"
#include "virtio_net.h"

static struct klwip_ops g_klwip_ops;
static kt_mutex_t g_klwip_lock;
static kt_wait_queue_t g_klwip_irq_wq;
static bool g_klwip_ready;
static bool g_klwip_lock_ready;
static bool g_klwip_irq_wq_ready;
static bool g_klwip_irq_pending;
static bool g_klwip_worker_started;

static uint32_t mykernel_klwip_now_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(kt_time_now_ns() / 1000000ULL);
}

static bool mykernel_klwip_irq_pending_cb(void *arg)
{
    (void)arg;
    return g_klwip_irq_pending;
}

static void mykernel_klwip_irq_set_cb(void *arg)
{
    (void)arg;
    g_klwip_irq_pending = true;
}

static void mykernel_klwip_irq_clear_cb(void *arg)
{
    (void)arg;
    g_klwip_irq_pending = false;
}

static void mykernel_klwip_worker_entry(void *arg)
{
    (void)arg;

    for (;;) {
        (void)kt_wait_queue_wait(&g_klwip_irq_wq,
                                 mykernel_klwip_irq_pending_cb, NULL, 10U);
        kt_wait_queue_update(&g_klwip_irq_wq,
                             mykernel_klwip_irq_clear_cb, NULL);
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
    kt_mutex_lock(&g_klwip_lock);
}

void mykernel_klwip_unlock(void)
{
    kt_mutex_unlock(&g_klwip_lock);
}

bool mykernel_klwip_init(void)
{
    if (g_klwip_ready)
        return true;
    if (!g_klwip_lock_ready) {
        kt_mutex_init(&g_klwip_lock);
        g_klwip_lock_ready = true;
    }
    if (!g_klwip_irq_wq_ready) {
        kt_wait_queue_init(&g_klwip_irq_wq);
        g_klwip_irq_wq_ready = true;
    }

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
    if (!mykernel_virtio_net_init())
        kb_debug_puts("klwip: no NIC, loopback only\n");
    return true;
}

void mykernel_klwip_poll(void)
{
    (void)mykernel_virtio_net_poll_rx();
    klwip_poll();
}

void mykernel_klwip_irq(void)
{
    if (!g_klwip_irq_wq_ready)
        return;
    kt_wait_queue_signal_all(&g_klwip_irq_wq,
                             mykernel_klwip_irq_set_cb, NULL);
}

bool mykernel_klwip_start(void)
{
    struct kt_task_attr attr;
    struct kt_task *task;

    if (g_klwip_worker_started)
        return true;
    if (!g_klwip_irq_wq_ready)
        return false;

    attr.cpu = KB_CONFIG_CPU_COUNT > 1U ? 1U : 0U;
    attr.pinned = true;
    attr.policy = KT_TASK_SCHED_NORMAL;
    attr.rt_priority = 0U;
    task = kt_task_create_kthread(mykernel_klwip_worker_entry, NULL,
                                  &attr, "klwip");
    if (task == NULL)
        return false;
    kt_sched_enqueue(task);
    g_klwip_worker_started = true;
    return true;
}
