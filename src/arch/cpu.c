/* Architecture-specific CPU/TLB/TLS hooks for x86_64 and AArch64. */
#include "cpu.h"

#if defined(__x86_64__)
#include "kb.h"
#include "km.h"
#include "lapic.h"
#include "smp.h"

#define IA32_GS_BASE 0xC0000101U
#define IA32_FS_BASE 0xC0000100U

static void mykernel_write_msr(uint32_t msr, uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

void mykernel_cpu_enable_sse(void)
{
    uint64_t cr0;
    uint64_t cr4;

    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((1ULL << 2) | (1ULL << 3)); /* clear EM and TS */
    cr0 |= (1ULL << 1);                  /* set MP */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");

    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);  /* OSFXSR | OSXMMEXCPT */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
}

void mykernel_load_cr3(uint64_t root_pa)
{
    __asm__ volatile("mov %0, %%cr3" : : "r"(root_pa) : "memory");
}

void mykernel_set_fs_base(uint64_t base)
{
    mykernel_write_msr(IA32_FS_BASE, base);
}

void mykernel_arch_early_init(void)
{
    mykernel_cpu_enable_sse();
}

void mykernel_arch_irq_init(void)
{
    mykernel_lapic_init();
}

void mykernel_arch_irq_cpu_init(uint32_t cpu)
{
    (void)cpu;
    mykernel_lapic_init();
}

void mykernel_arch_idle_wait(void)
{
    __asm__ volatile("sti; hlt" ::: "memory");
}

uint64_t mykernel_kernel_address_space_root(void)
{
    return km_host_virt_to_phys(kb_x86_64_boot_pml4);
}

void mykernel_arch_set_percpu(void *base)
{
    mykernel_write_msr(IA32_GS_BASE, (uint64_t)(uintptr_t)base);
}

void *mykernel_arch_get_percpu(void)
{
    void *cpu;

    __asm__ volatile("movq %%gs:0, %0" : "=r"(cpu) : : "memory");
    return cpu;
}

void mykernel_arch_send_resched_ipi(uint32_t cpu)
{
    mykernel_lapic_send_ipi(smp_apic_id(cpu), 0xF1U);
}

#elif defined(__aarch64__)

#include "gic.h"

static uint64_t g_kernel_ttbr0;

static void mykernel_capture_kernel_ttbr0(void)
{
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(g_kernel_ttbr0));
}

static void mykernel_enable_user_fp(void)
{
    uint64_t cpacr;

    __asm__ volatile("mrs %0, cpacr_el1" : "=r"(cpacr));
    cpacr |= (3ULL << 20); /* CPACR_EL1.FPEN = 0b11 */
    __asm__ volatile("msr cpacr_el1, %0" : : "r"(cpacr) : "memory");
    __asm__ volatile("isb" ::: "memory");
}

void mykernel_cpu_enable_sse(void)
{
}

void mykernel_load_cr3(uint64_t root_pa)
{
    __asm__ volatile("msr ttbr0_el1, %0\n"
                     "isb\n"
                     "tlbi vmalle1is\n"
                     "dsb ish\n"
                     "isb\n"
                     :
                     : "r"(root_pa)
                     : "memory");
}

void mykernel_set_fs_base(uint64_t base)
{
    __asm__ volatile("msr tpidr_el0, %0" : : "r"(base) : "memory");
}

void mykernel_arch_early_init(void)
{
    mykernel_enable_user_fp();
    mykernel_capture_kernel_ttbr0();
}

void mykernel_arch_irq_init(void)
{
    mykernel_gic_init();
    mykernel_gic_cpu_init(0U);
}

void mykernel_arch_irq_cpu_init(uint32_t cpu)
{
    mykernel_gic_cpu_init(cpu);
}

void mykernel_arch_idle_wait(void)
{
    __asm__ volatile("msr daifclr, #2\n"
                     "wfi\n"
                     :
                     :
                     : "memory");
}

uint64_t mykernel_kernel_address_space_root(void)
{
    return g_kernel_ttbr0;
}

void mykernel_arch_set_percpu(void *base)
{
    __asm__ volatile("msr tpidr_el1, %0\n"
                     "isb\n"
                     :
                     : "r"((uint64_t)(uintptr_t)base)
                     : "memory");
}

void *mykernel_arch_get_percpu(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, tpidr_el1" : "=r"(value));
    return (void *)(uintptr_t)value;
}

void mykernel_arch_send_resched_ipi(uint32_t cpu)
{
    mykernel_gic_send_sgi(cpu);
}

#else
#error "unsupported architecture"
#endif
