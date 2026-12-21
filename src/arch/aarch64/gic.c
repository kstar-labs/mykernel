/* QEMU virt AArch64 GICv3 distributor, redistributor and CPU interface. */
#if defined(__aarch64__)

#include "gic.h"

#include "kb.h"

#define GICD_PHYS_BASE 0x08000000ULL
#define GICR_PHYS_BASE 0x080A0000ULL
#define GICR_STRIDE    0x00020000ULL
#define GICR_SGI_OFFSET 0x00010000ULL

#define GICD_CTLR   0x000U
#define GICD_IGROUPR 0x080U
#define GICD_ISENABLER 0x100U
#define GICD_IPRIORITYR 0x400U
#define GICD_ICFGR 0xC00U
#define GICD_IROUTER 0x6000U
#define GICD_CTLR_ENABLE_G1NS (1U << 0)
#define GICD_CTLR_ENABLE_G1A  (1U << 1)
#define GICD_CTLR_ARE_S       (1U << 4)
#define GICD_CTLR_ARE_NS      (1U << 5)
#define GICD_CTLR_RWP         (1U << 31)

#define GICR_WAKER         0x0014U
#define GICR_SGI_IGROUPR0  0x0080U
#define GICR_SGI_ISENABLER0 0x0100U
#define GICR_SGI_IPRIORITYR 0x0400U
#define GICR_SGI_ICFGR1    0x0C04U
#define GICR_SGI_IGRPMODR0 0x0D00U

#define GICR_WAKER_PROCESSOR_SLEEP (1U << 1)
#define GICR_WAKER_CHILDREN_ASLEEP (1U << 2)

#define MY_RESCHED_SGI 15U
#define MY_TIMER_PPI   30U

extern char __kb_vma_offset[];

static uintptr_t mmio(uint64_t pa)
{
    return (uintptr_t)(pa + (uint64_t)(uintptr_t)__kb_vma_offset);
}

static uint32_t mmio_read32(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static void mmio_write32(uintptr_t address, uint32_t value)
{
    *(volatile uint32_t *)address = value;
}

static void dsb_sy(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static void dsb_ish(void)
{
    __asm__ volatile("dsb ish" ::: "memory");
}

static void isb(void)
{
    __asm__ volatile("isb" ::: "memory");
}

static uint64_t read_icc_sre_el1(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, icc_sre_el1" : "=r"(value));
    return value;
}

static void write_icc_sre_el1(uint64_t value)
{
    __asm__ volatile("msr icc_sre_el1, %0" : : "r"(value) : "memory");
}

static void gic_cpuif_enable_sre(void)
{
    uint64_t sre = read_icc_sre_el1();

    sre |= 0x7ULL;
    write_icc_sre_el1(sre);
    isb();
}

static void gic_cpuif_enable(void)
{
    uint64_t value;

    value = 0ULL;
    __asm__ volatile("msr icc_ctlr_el1, %0" : : "r"(value) : "memory");
    value = 0xFFULL;
    __asm__ volatile("msr icc_pmr_el1, %0" : : "r"(value) : "memory");
    value = 1ULL;
    __asm__ volatile("msr icc_igrpen1_el1, %0" : : "r"(value) : "memory");
    isb();
}

static void gicr_wake(uintptr_t gicr)
{
    uint32_t waker = mmio_read32(gicr + GICR_WAKER);

    waker &= ~GICR_WAKER_PROCESSOR_SLEEP;
    mmio_write32(gicr + GICR_WAKER, waker);
    dsb_sy();

    for (uint32_t spin = 0U; spin < 1000000U; spin++) {
        if ((mmio_read32(gicr + GICR_WAKER) &
             GICR_WAKER_CHILDREN_ASLEEP) == 0U)
            return;
        __asm__ volatile("yield" ::: "memory");
    }
    kb_debug_puts("gicv3: redistributor wake timeout\n");
    kb_system_poweroff();
}

static void gicr_config_sgi_frame(uintptr_t gicr)
{
    uintptr_t sgi = gicr + GICR_SGI_OFFSET;
    uint32_t cfg;

    mmio_write32(sgi + GICR_SGI_IGROUPR0, 0xFFFFFFFFU);
    mmio_write32(sgi + GICR_SGI_IGRPMODR0, 0xFFFFFFFFU);

    for (uint32_t off = 0U; off < 32U; off += 4U)
        mmio_write32(sgi + GICR_SGI_IPRIORITYR + off, 0x80808080U);

    cfg = mmio_read32(sgi + GICR_SGI_ICFGR1);
    cfg &= ~(3U << 28);
    mmio_write32(sgi + GICR_SGI_ICFGR1, cfg);

    mmio_write32(sgi + GICR_SGI_ISENABLER0,
                 (1U << MY_RESCHED_SGI) | (1U << MY_TIMER_PPI));
    dsb_sy();
}

void mykernel_gic_init(void)
{
    mmio_write32(mmio(GICD_PHYS_BASE) + GICD_CTLR,
                 GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ENABLE_G1A |
                     GICD_CTLR_ARE_S | GICD_CTLR_ARE_NS);
    dsb_sy();

    for (uint32_t spin = 0U; spin < 1000000U; spin++) {
        if ((mmio_read32(mmio(GICD_PHYS_BASE) + GICD_CTLR) &
             GICD_CTLR_RWP) == 0U)
            return;
        __asm__ volatile("yield" ::: "memory");
    }
    kb_debug_puts("gicv3: distributor RWP timeout\n");
    kb_system_poweroff();
}

void mykernel_gic_cpu_init(uint32_t cpu_index)
{
    uintptr_t gicr = mmio(GICR_PHYS_BASE) +
                     (uintptr_t)cpu_index * (uintptr_t)GICR_STRIDE;

    gic_cpuif_enable_sre();
    gicr_wake(gicr);
    gicr_config_sgi_frame(gicr);
    gic_cpuif_enable();
}

uint32_t mykernel_gic_ack(void)
{
    uint64_t iar;

    __asm__ volatile("mrs %0, icc_iar1_el1" : "=r"(iar));
    return (uint32_t)iar;
}

void mykernel_gic_eoi(uint32_t iar)
{
    uint64_t value = (uint64_t)iar;

    __asm__ volatile("msr icc_eoir1_el1, %0" : : "r"(value) : "memory");
}

void mykernel_gic_enable_spi(uint32_t spi, bool edge)
{
    uintptr_t gicd = mmio(GICD_PHYS_BASE);
    uint32_t intid = 32U + spi;
    uint32_t index;
    uint32_t bit;
    uint32_t cfg;
    volatile uint64_t *router;

    if (spi >= 960U)
        return;
    index = intid / 32U;
    bit = intid % 32U;

    mmio_write32(gicd + GICD_IGROUPR + index * 4U,
                 mmio_read32(gicd + GICD_IGROUPR + index * 4U) |
                     (1U << bit));
    *(volatile uint8_t *)(gicd + GICD_IPRIORITYR + intid) = 0x80U;
    cfg = mmio_read32(gicd + GICD_ICFGR + (intid / 16U) * 4U);
    cfg &= ~(3U << ((intid % 16U) * 2U));
    if (edge)
        cfg |= 2U << ((intid % 16U) * 2U);
    mmio_write32(gicd + GICD_ICFGR + (intid / 16U) * 4U, cfg);
    router = (volatile uint64_t *)(gicd + GICD_IROUTER + (uintptr_t)intid * 8U);
    *router = 0ULL;
    dsb_sy();
    mmio_write32(gicd + GICD_ISENABLER + index * 4U,
                 mmio_read32(gicd + GICD_ISENABLER + index * 4U) |
                     (1U << bit));
    dsb_sy();
}

void mykernel_gic_send_sgi(uint32_t cpu_index)
{
    uint64_t sgi;

    if (cpu_index >= 16U)
        return;
    sgi = ((uint64_t)MY_RESCHED_SGI << 24) | (1ULL << cpu_index);
    __asm__ volatile("msr icc_sgi1r_el1, %0" : : "r"(sgi) : "memory");
    dsb_ish();
    isb();
}

#endif /* __aarch64__ */
