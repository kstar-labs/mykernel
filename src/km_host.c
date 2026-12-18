/*
 * mykernel 的 km 宿主 port。
 *
 * kb 当前建立 0..1 GiB 恒等映射，因此物理地址和虚拟地址相同。
 * km_host_log/km_host_panic 的基础实现只需满足链接契约；演示日志由
 * memory_init 直接通过 kb_debug 输出。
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

void *km_host_phys_to_virt(uint64_t pa)
{
    return (void *)(uintptr_t)pa;
}

uint64_t km_host_virt_to_phys(const void *va)
{
    return (uint64_t)(uintptr_t)va;
}
