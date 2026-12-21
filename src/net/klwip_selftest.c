/*
 * klwip protocol smoke test: send a UDP datagram to the built-in loopback
 * netif and verify that lwIP delivers it back to the registered callback.
 */
#include "klwip_port.h"

#include "klwip.h"

static bool g_udp_received;
static uint8_t g_udp_payload[64];
static uint32_t g_udp_payload_len;

static void udp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    (void)pcb;
    (void)addr;
    (void)port;
    if (p == NULL) {
        g_udp_received = true;
        return;
    }
    g_udp_payload_len = p->tot_len < sizeof(g_udp_payload)
                            ? p->tot_len
                            : (uint32_t)sizeof(g_udp_payload);
    (void)pbuf_copy_partial(p, g_udp_payload, (u16_t)g_udp_payload_len, 0U);
    g_udp_received = true;
    pbuf_free(p);
}

bool mykernel_klwip_selftest(void)
{
    static const uint8_t payload[] = "mykernel-klwip-loopback";
    const uint32_t payload_len = (uint32_t)(sizeof(payload) - 1U);
    const uint16_t port = 34567U;
    ip_addr_t any = IPADDR4_INIT(0);
    ip_addr_t loop = IPADDR4_INIT(0);
    struct udp_pcb *pcb;
    struct pbuf *p;
    err_t err;
    bool ok = false;

    g_udp_received = false;
    g_udp_payload_len = 0U;
    IP_ADDR4(&loop, 127, 0, 0, 1);

    pcb = udp_new();
    if (pcb == NULL)
        return false;
    if (udp_bind(pcb, &any, port) != ERR_OK)
        goto out;
    udp_recv(pcb, udp_recv_cb, NULL);

    p = pbuf_alloc(PBUF_TRANSPORT, payload_len, PBUF_RAM);
    if (p == NULL)
        goto out;
    klwip_memcpy(p->payload, payload, payload_len);
    err = udp_sendto(pcb, p, &loop, port);
    pbuf_free(p);
    if (err != ERR_OK)
        goto out;

    for (uint32_t i = 0U; i < 1000U && !g_udp_received; i++)
        klwip_poll();
    if (!g_udp_received)
        goto out;
    if (g_udp_payload_len != payload_len)
        goto out;
    if (klwip_memcmp(g_udp_payload, payload, payload_len) != 0)
        goto out;
    ok = true;

out:
    udp_remove(pcb);
    return ok;
}
