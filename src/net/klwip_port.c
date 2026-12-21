/*
 * klwip host port for mykernel.
 *
 * lwIP is initialized with its built-in loopback interface, the ks host-net
 * backend is registered, and a legacy VirtIO-Net device is probed when the
 * target provides one.
 */
#include "klwip_port.h"

#include "kb.h"
#include "kt.h"

#include "klwip.h"
#include "klwip_socket.h"
#include "virtio_net.h"

static struct klwip_ops g_klwip_ops;
static kt_mutex_t g_klwip_lock;
static bool g_klwip_ready;
static bool g_klwip_lock_ready;

static uint32_t mykernel_klwip_now_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(kt_time_now_ns() / 1000000ULL);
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
