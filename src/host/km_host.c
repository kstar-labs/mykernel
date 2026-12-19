/*
 * mykernel 的 km 宿主 port。
 *
 * kb 的高地址模式同时保留低地址恒等映射和高地址直接映射；内核使用
 * KB_VMA_OFFSET 映射物理内存。地址转换统一通过 kb_boot.ld 导出的
 * __kb_vma_offset 完成，而不是假设 PA == VA。
 */
#include "kb.h"
#include "km.h"

void km_host_log(const char *fmt, ...)
{
    (void)fmt;
}

KM_NORETURN void km_host_panic(const char *fmt, ...)
{
    (void)fmt;
    kb_debug_puts("\nkm panic\n");
    kb_system_poweroff();
}

extern char __kb_vma_offset[];

void *km_host_phys_to_virt(uint64_t pa)
{
    return (void *)(uintptr_t)(pa + (uint64_t)(uintptr_t)__kb_vma_offset);
}

uint64_t km_host_virt_to_phys(const void *va)
{
    return (uint64_t)(uintptr_t)va - (uint64_t)(uintptr_t)__kb_vma_offset;
}
