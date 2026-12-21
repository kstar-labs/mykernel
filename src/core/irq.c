/* Minimal static IRQ handler table used by polled devices that gain IRQs. */
#include "irq.h"

#define MYKERNEL_IRQ_MAX 256U

struct mykernel_irq_entry {
    void (*handler)(void *);
    void *arg;
};

static struct mykernel_irq_entry g_irq_handlers[MYKERNEL_IRQ_MAX];

void mykernel_irq_register(uint32_t irq, void (*handler)(void *), void *arg)
{
    if (irq >= MYKERNEL_IRQ_MAX)
        return;
    __atomic_store_n(&g_irq_handlers[irq].handler, handler,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&g_irq_handlers[irq].arg, arg, __ATOMIC_RELEASE);
}

bool mykernel_irq_dispatch(uint32_t irq)
{
    void (*handler)(void *);
    void *arg;

    if (irq >= MYKERNEL_IRQ_MAX)
        return false;
    handler = __atomic_load_n(&g_irq_handlers[irq].handler,
                              __ATOMIC_ACQUIRE);
    if (handler == 0)
        return false;
    arg = __atomic_load_n(&g_irq_handlers[irq].arg, __ATOMIC_ACQUIRE);
    handler(arg);
    return true;
}
