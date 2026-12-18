/* kt task_ext-backed user process state and user-task context switching. */
#include "user_process.h"

#include "cpu.h"
#include "idt.h"
#include "kb.h"
#include "km.h"
#include "kt.h"
#include "syscall.h"
#include "tss.h"
#include "user_loader.h"
#include "user_space.h"

extern void mykernel_enter_user_frame(struct trap_frame *frame,
                                      uint64_t root_pa, uint64_t kstack_top)
    __attribute__((noreturn));

#define USER_MAX_PROCESSES 8U
#define USER_STACK_PAGE_SIZE 4096U

struct user_process {
    struct km_pgtable table;
    uint64_t fs_base;
    uint32_t pid;
    uint32_t ppid;
    bool used;
    bool exited;
    bool has_child;
    uint32_t child_pid;
    int child_slot;
    struct kt_task_handle child_handle;
};

struct user_ext {
    struct kt_task_ext base;
    struct user_process *process;
    struct trap_frame start_frame;
};

static struct user_process g_processes[USER_MAX_PROCESSES];
static struct user_ext g_exts[USER_MAX_PROCESSES];

static const struct kt_task_ext_ops g_user_ext_ops = {
    .name = "uthread-mykernel",
};

static struct user_process *user_process_of_task(const struct kt_task *task)
{
    struct user_ext *ext;

    if (task == NULL || task->ext == NULL ||
        task->ext->domain != KT_TASK_DOMAIN_UTHREAD)
        return NULL;
    ext = (struct user_ext *)task->ext;
    return ext->process;
}

static struct user_process *user_process_current(void)
{
    return user_process_of_task(kt_sched_current());
}

static struct user_ext *user_ext_of_task(const struct kt_task *task)
{
    if (task == NULL || task->ext == NULL ||
        task->ext->domain != KT_TASK_DOMAIN_UTHREAD)
        return NULL;
    return (struct user_ext *)task->ext;
}

static void user_process_make_start_frame(struct trap_frame *frame,
                                          uint64_t entry, uint64_t rsp)
{
    *frame = (struct trap_frame){ 0 };
    frame->rip = entry;
    frame->rsp = rsp;
    frame->cs = 0x23U;
    frame->ss = 0x2BU;
    frame->rflags = 0x202U;
}

static void user_task_entry(void *arg)
{
    struct user_process *process = (struct user_process *)arg;
    struct kt_task *task = kt_sched_current();
    struct user_ext *ext = user_ext_of_task(task);

    if (process == NULL || task == NULL || ext == NULL)
        kt_task_exit(-1);
    tss_set_rsp0((uintptr_t)task->stack_high);
    g_syscall_kernel_rsp = task->stack_high;
    mykernel_load_cr3(process->table.root_pa);
    mykernel_enter_user_frame(&ext->start_frame, process->table.root_pa,
                              task->stack_high);
}

void user_process_init(void)
{
    /* IDT/SYSCALL setup is per-CPU state; currently user tasks run on CPU0. */
    mykernel_idt_user_gate(0x80U);
    mykernel_syscall_init();
}

int user_process_run_init(void)
{
    struct user_process *process = &g_processes[0];
    struct user_ext *ext = &g_exts[0];
    struct kt_task_attr attr;
    struct kt_task *task;
    struct kt_task_handle handle;
    int status = -1;
    bool ok;

    user_space_get_table(&process->table);
    process->fs_base = 0U;
    process->pid = 0U;
    process->ppid = 1U;
    process->used = true;
    process->exited = false;
    process->has_child = false;
    process->child_pid = 0U;
    process->child_slot = -1;

    ext->base.domain = KT_TASK_DOMAIN_UTHREAD;
    ext->base.ops = &g_user_ext_ops;
    ext->base.flags = 0U;
    ext->process = process;
    user_process_make_start_frame(&ext->start_frame, user_loader_entry(),
                                  user_loader_rsp());

    attr = (struct kt_task_attr){ 0 };
    attr.cpu = 0U;
    attr.pinned = true;
    attr.policy = KT_TASK_SCHED_NORMAL;
    attr.rt_priority = 0U;

    task = kt_task_create_with_ext(user_task_entry, process, &attr, &ext->base,
                                   "user-init");
    if (task == NULL)
        return -1;
    process->pid = task->id;
    if (!kt_task_handle_from_task(task, &handle))
        return -1;
    if (!kt_task_handle_set_affinity(handle, 0U) ||
        !kt_task_handle_set_weight(handle, KT_SCHED_WEIGHT_DEFAULT))
        return -1;
    if (!kt_task_handle_enqueue(handle))
        return -1;

    ok = kt_task_handle_join(handle, &status);
    if (!ok)
        return -1;
    process->exited = true;
    process->used = false;
    return status;
}

void user_process_context_switch(struct kt_task *prev, struct kt_task *next)
{
    struct user_process *next_process = user_process_of_task(next);
    uint64_t next_root;
    uint64_t boot_root;

    (void)prev;
    if (next_process != NULL) {
        if (kt_port_this_cpu()->cpu_index != 0U)
            kt_host_panic("user: only CPU0 supports user tasks");
        next_root = next_process->table.root_pa;
        tss_set_rsp0((uintptr_t)next->stack_high);
        g_syscall_kernel_rsp = next->stack_high;
        user_space_set_table(&next_process->table);
        mykernel_set_fs_base(next_process->fs_base);
    } else {
        boot_root = km_host_virt_to_phys(kb_x86_64_boot_pml4);
        next_root = boot_root;
    }
    mykernel_load_cr3(next_root);
}

bool user_process_current_is_user(void)
{
    return user_process_current() != NULL;
}

uint32_t user_process_current_pid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->pid : 0U;
}

uint32_t user_process_current_tid(void)
{
    return user_process_current_pid();
}

uint32_t user_process_current_ppid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->ppid : 0U;
}

uint32_t user_process_process_count(void)
{
    uint32_t count = 0U;

    for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
        if (g_processes[i].used)
            count++;
    }
    return count;
}

uint64_t user_process_current_fs_base(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->fs_base : 0U;
}

int user_process_set_fs_base(uint64_t base)
{
    struct user_process *process = user_process_current();

    if (process != NULL)
        process->fs_base = base;
    mykernel_set_fs_base(base);
    return 0;
}

void user_process_exit(int status)
{
    struct user_process *process = user_process_current();

    if (process == NULL)
        kt_task_exit(status);
    process->exited = true;
    kt_port_irq_enable();
    kt_task_exit(status);
    __builtin_unreachable();
}
