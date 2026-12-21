/* Minimal host operations for the first ks Linux syscall path. */
#include "ks_port.h"

#include "ks_shim.h"
#include "ks.h"
#include "ks_host_ops.h"
#include "ramfs.h"
#include "vfs.h"

#include "delay.h"
#include "memory.h"
#include "km.h"
#include "kb.h"
#include "kt.h"
#include "user_layout.h"
#include "user_vm.h"

void ks_host_task_current_cpu_times(uint64_t *utime_ns, uint64_t *stime_ns)
{
    if (utime_ns != NULL)
        *utime_ns = 0U;
    if (stime_ns != NULL)
        *stime_ns = 0U;
}

uint64_t ks_host_system_monotonic_ns(void)
{
    return kt_time_now_ns();
}

uint64_t ks_host_system_uptime_ms(void)
{
    return kt_time_now_ns() / 1000000ULL;
}

void ks_host_system_delay_ms(uint32_t ms)
{
    mykernel_delay_ms(ms);
}

uint32_t ks_host_system_current_cpu(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();

    return cpu != NULL ? cpu->cpu_index : 0U;
}

uint32_t ks_host_system_cpu_count(void)
{
    return KB_CONFIG_CPU_COUNT;
}

int ks_host_system_reboot(void)
{
    kb_system_poweroff();
    return 0;
}

int ks_host_system_shutdown(void)
{
    kb_system_poweroff();
    return 0;
}

int ks_host_log_write(const char *buf, uint64_t len)
{
    if (buf == NULL)
        return -1;
    for (uint64_t i = 0U; i < len; i++)
        kb_debug_putc(buf[i]);
    return (int)len;
}

int ks_host_memory_copy_from_user(void *kdst, const void *usrc, uint64_t len)
{
    return user_vm_copy_from_user(kdst, usrc, (size_t)len) ? 0 : -1;
}

int ks_host_memory_copy_to_user(void *udst, const void *ksrc, uint64_t len)
{
    return user_vm_copy_to_user(udst, ksrc, (size_t)len) ? 0 : -1;
}

int ks_host_memory_copy_string_from_user(const char *usrc, char *kdst,
                                      int maxlen)
{
    return user_vm_copy_string_from_user(usrc, kdst, maxlen);
}

int ks_host_memory_copy_string_to_user(const char *ksrc, char *udst,
                                    int maxlen)
{
    return user_vm_copy_string_to_user(ksrc, udst, maxlen);
}

bool ks_host_memory_user_range_accessible(const void *uptr, uint64_t len)
{
    return user_vm_range_accessible(uptr, (size_t)len);
}

uint64_t ks_host_memory_page_size(void)
{
    return KM_PAGE_SIZE;
}

uint64_t ks_host_memory_sigret_page(void)
{
    return USER_SIGRET_PAGE;
}

void *ks_host_memory_alloc(uint64_t size)
{
    if (size == 0U)
        return NULL;
    return mykernel_kmalloc((size_t)size);
}

void ks_host_memory_free(void *ptr)
{
    if (ptr != NULL)
        (void)mykernel_kfree(ptr);
}

uint64_t ks_host_memory_total_pages(void)
{
    return mykernel_total_pages();
}

uint64_t ks_host_memory_free_pages(void)
{
    return mykernel_free_page_count();
}

void ks_port_init(void)
{
    vfs_init();
    ramfs_init();
    ks_host_ops_register();
    kb_debug_puts("ks: host ops registered\n");
}
