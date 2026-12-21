/*
 * klwip host port for mykernel.
 *
 * Stage 1 only brings up lwIP with its built-in loopback interface. The host
 * still has no Ethernet driver and no ks host-net backend.
 */
#include "klwip_port.h"

#include "kb.h"
#include "kt.h"

#include "klwip.h"

static struct klwip_ops g_klwip_ops;
static bool g_klwip_ready;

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

bool mykernel_klwip_init(void)
{
    if (g_klwip_ready)
        return true;

    g_klwip_ops.ctx = NULL;
    g_klwip_ops.now_ms = mykernel_klwip_now_ms;
    g_klwip_ops.rand = NULL;
    g_klwip_ops.assert_failed = mykernel_klwip_assert_failed;
    if (klwip_set_ops(&g_klwip_ops) != 0)
        return false;

    klwip_init();
    g_klwip_ready = true;
    kb_debug_puts("klwip: loopback stack ready\n");
    return true;
}
