/* Enable SSE/SSE2 state for user programs (BSP; per-CPU CR0/CR4). */
#include "cpu.h"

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
    uint32_t low = (uint32_t)base;
    uint32_t high = (uint32_t)(base >> 32);

    __asm__ volatile("wrmsr" : : "a"(low), "d"(high), "c"(0xC0000100U)
                     : "memory");
}
