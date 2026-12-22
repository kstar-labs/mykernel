/*
 * kt integration for mykernel.
 *
 * BSP: bind kt CPU state, install IDT, bring up LAPIC, initialize time and the
 * boot task, start the local timer, then start APs through kb.  Each AP binds
 * its own kt CPU state and becomes the kt idle task for that CPU.
 *
 * A high-priority controller task creates one pinned worker task per CPU,
 * waits for all workers to finish, reports the observed CPU mask and powers off.
 * Workers do not print directly, so concurrent serial output cannot interleave.
 */
#include "kt_demo.h"

#include "klwext4_port.h"
#include "net/klwip_port.h"
#include "virtio/kv_platform.h"

#include "cpu.h"
#include "idt.h"
#include "kb.h"
#include "kt.h"
#include "kt_ports.h"
#include "memory.h"
#include "smp.h"
#include "user_mode.h"
#include "user_process.h"

static volatile uint64_t g_worker_cpus;

static void worker_entry(void *arg)
{
    uint32_t cpu;

    (void)arg;
    cpu = kt_port_this_cpu()->cpu_index;
    __atomic_fetch_or(&g_worker_cpus, 1ULL << cpu, __ATOMIC_RELEASE);
    kt_task_sleep_ticks(1U);
    kt_task_exit(0);
}

static void controller_entry(void *arg)
{
    struct kt_task **workers;
    int status;

    (void)arg;
    workers = mykernel_kmalloc(sizeof(*workers) * KB_CONFIG_CPU_COUNT);
    if (workers == NULL) {
        kb_debug_puts("kt: controller kmalloc failed\n");
        kb_system_poweroff();
    }
    for (uint32_t cpu = 0U; cpu < KB_CONFIG_CPU_COUNT; cpu++) {
        struct kt_task_attr attr;

        attr.cpu = cpu;
        attr.pinned = true;
        attr.policy = KT_TASK_SCHED_NORMAL;
        attr.rt_priority = 0U;
        workers[cpu] = kt_task_create_kthread(worker_entry,
                                               (void *)(uintptr_t)cpu,
                                               &attr, "worker");
        if (workers[cpu] == NULL) {
            kb_debug_puts("kt: worker task creation failed\n");
            kb_system_poweroff();
        }
    }
    for (uint32_t cpu = 0U; cpu < KB_CONFIG_CPU_COUNT; cpu++)
        kt_sched_enqueue(workers[cpu]);

    for (uint32_t cpu = 0U; cpu < KB_CONFIG_CPU_COUNT; cpu++) {
        if (!kt_task_join(workers[cpu], &status) || status != 0) {
            kb_debug_puts("kt: worker join failed, cpu=");
            kb_debug_hex64(cpu);
            kb_debug_puts("\n");
            kb_system_poweroff();
        }
    }
    kb_debug_puts("kt: workers joined, cpu mask=");
    kb_debug_hex64(__atomic_load_n(&g_worker_cpus, __ATOMIC_ACQUIRE));
    kb_debug_puts("\n");
    if (!mykernel_kfree(workers)) {
        kb_debug_puts("kt: controller kfree failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("kt: kt demo complete\n");
    if (!mykernel_virtio_init()) {
        kb_debug_puts("virtio: bus init failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("klwext4: stage 1 start\n");
    if (!mykernel_klwext4_init()) {
        kb_debug_puts("klwext4: stage 1 init failed\n");
        kb_system_poweroff();
    }
    if (!mykernel_klwext4_selftest()) {
        kb_debug_puts("klwext4: stage 1 selftest failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("klwext4: stage 1 PASS\n");
    kb_debug_puts("klwip: selftest start\n");
    if (!mykernel_klwip_init()) {
        kb_debug_puts("klwip: init failed\n");
        kb_system_poweroff();
    }
    if (!mykernel_klwip_selftest()) {
        kb_debug_puts("klwip: selftest failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("klwip: selftest PASS\n");
    if (!mykernel_klwip_start()) {
        kb_debug_puts("klwip: worker start failed\n");
        kb_system_poweroff();
    }
    kb_debug_puts("klwip: worker started\n");
    kb_debug_puts("kt: entering embedded user ELF\n");
    {
        int status = user_process_run_init();

        if (mykernel_klwext4_sync() != 0)
            kb_debug_puts("klwext4: shutdown sync failed\n");
        kb_debug_puts("ks: user exit status=");
        kb_debug_hex64((uint64_t)(uint32_t)status);
        kb_debug_puts("\n");
        kb_system_poweroff();
    }
}

KT_NORETURN void mykernel_idle_loop(void)
{
    for (;;) {
        if (kt_sched_balance_idle()) {
            kt_sched_schedule();
            continue;
        }
        mykernel_arch_idle_wait();
    }
}

static void mykernel_ap_entry(uint32_t cpu, void *arg)
{
    struct kt_task *idle;
    uintptr_t stack_low;
    uintptr_t stack_high;

    (void)arg;
    if (cpu == 0U || cpu >= KB_CONFIG_CPU_COUNT) {
        kb_debug_puts("kt: invalid AP index\n");
        kb_system_poweroff();
    }

    mykernel_kt_bind_cpu(cpu);
    mykernel_idt_load();
    mykernel_arch_irq_cpu_init(cpu);

    smp_ap_stack_bounds(cpu, &stack_low, &stack_high);
    idle = kt_task_init_ap_idle(cpu, stack_low, stack_high);
    if (idle == NULL) {
        kb_debug_puts("kt: AP idle init failed\n");
        kb_system_poweroff();
    }
    kt_sched_init(idle);
    kt_timer_start();
    kt_sched_cpu_set_online(cpu, true);
    smp_ap_ready(cpu);
    mykernel_idle_loop();
}

void mykernel_kt_start(const struct kb_boot_info *boot)
{
    struct kt_task_attr attr;
    struct kt_task *controller;

    mykernel_kt_bind_cpu(0U);
    mykernel_idt_init();
    user_mode_init();
    mykernel_arch_irq_init();
    kt_time_init_bsp();
    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_sched_cpu_set_online(0U, true);
    kt_timer_start();

    kb_debug_puts("kt: time source=");
    kb_debug_puts(kt_time_source());
    kb_debug_puts(" highres=");
    kb_debug_hex64((uint64_t)kt_time_highres_available());
    kb_debug_puts(" oneshot=");
    kb_debug_hex64((uint64_t)kt_timer_oneshot_enabled());
    kb_debug_puts("\n");

    smp_start_secondaries(boot, mykernel_ap_entry);
    kb_debug_puts("kt: AP schedulers online\n");

    attr.cpu = 0U;
    attr.pinned = true;
    attr.policy = KT_TASK_SCHED_FIFO;
    attr.rt_priority = 80U;
    controller = kt_task_create_kthread(controller_entry, NULL, &attr,
                                        "controller");
    if (controller == NULL) {
        kb_debug_puts("kt: controller creation failed\n");
        kb_system_poweroff();
    }
    kt_sched_enqueue(controller);
    kb_debug_puts("kt: controller enqueued\n");
    kt_sched_schedule();
    mykernel_idle_loop();
}
