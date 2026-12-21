/* Linux user-process host glue on top of kproc, kt task_ext and the host FS. */
#include "user_process.h"

#include "ks_shim.h"
#include "ks_host_ops.h"

#include "cpu.h"
#include "kb.h"
#include "km.h"
#include "kproc.h"
#include "kt.h"
#include "memory.h"
#include "ramfs.h"
#include "syscall.h"
#if defined(__x86_64__)
#include "tss.h"
#endif
#include "user_layout.h"
#include "user_vm.h"

#if defined(__aarch64__)
#define MYKERNEL_ELF_MACHINE KPROC_ELF_MACHINE_AARCH64
#define MYKERNEL_PLATFORM "aarch64"
#else
#define MYKERNEL_ELF_MACHINE KPROC_ELF_MACHINE_X86_64
#define MYKERNEL_PLATFORM "x86_64"
#endif

extern void mykernel_enter_user_frame(struct trap_frame *frame,
                                      uint64_t root_pa, uint64_t kstack_top)
    __attribute__((noreturn));
extern char busybox_elf_start[];
extern char busybox_elf_end[];

struct user_process {
    struct user_ext {
        struct kt_task_ext base;
        struct user_process *process;
        struct trap_frame start_frame;
    } ext;
    struct kproc_process *proc;
    struct kt_task_handle self_handle;

    /* POSIX ITIMER_REAL state. Deadlines use kt_time_now_ns(). */
    bool itimer_armed;
    uint64_t itimer_interval_ns;
    uint64_t itimer_deadline_ns;
};

static const struct kt_task_ext_ops g_user_ext_ops = {
    .name = "uthread-mykernel",
};

static bool g_kproc_ready;

static struct user_process *user_process_of_task(const struct kt_task *task);
static struct user_process *user_process_from_proc(struct kproc_process *proc);
static struct kproc_process *user_process_current_proc(void);
static struct user_ext *user_ext_of_task(const struct kt_task *task);
static struct user_process *user_process_alloc_ext(struct kproc_process *proc);
static enum kproc_status user_process_task_start(struct kproc_process *process);
static enum kproc_status user_process_task_join(struct kproc_process *process,
                                                int *status);
static void user_process_task_exit(int status);
static enum kproc_status user_process_wait_sleep(void);
static enum kproc_status user_process_task_block(struct kproc_process *process,
                                                 uint64_t deadline_ns);
static void user_process_task_wake(struct kproc_process *process);
static void user_process_task_yield(void);
static uint64_t user_process_time_now_ns(void);
static uint64_t user_process_irq_save(void);
static void user_process_irq_restore(uint64_t flags);
static void user_process_set_hw_fs_base(uint64_t base);
static enum kproc_status user_process_host_fork(
    struct kproc_process *parent, struct kproc_process *child,
    const struct kproc_fork_args *args);
static void user_process_host_exec(struct kproc_process *process,
                                   const struct kproc_exec_args *args);
static void user_process_fd_closed(struct kproc_process *process, int fd);
static void user_process_host_release(struct kproc_process *process);
static void user_process_host_switch(struct kproc_process *prev,
                                     struct kproc_process *next);

static const struct kproc_process_ops g_kproc_process_ops = {
    .current = user_process_current_proc,
    .task_start = user_process_task_start,
    .task_join = user_process_task_join,
    .task_exit = user_process_task_exit,
    .wait_sleep = user_process_wait_sleep,
    .host_fork = user_process_host_fork,
    .host_exec = user_process_host_exec,
    .fd_closed = user_process_fd_closed,
    .host_release = user_process_host_release,
    .host_switch = user_process_host_switch,
    .task_block = user_process_task_block,
    .task_wake = user_process_task_wake,
    .task_yield = user_process_task_yield,
    .time_now_ns = user_process_time_now_ns,
    .irq_save = user_process_irq_save,
    .irq_restore = user_process_irq_restore,
    .set_fs_base = user_process_set_hw_fs_base,
};

static struct user_ext *user_ext_of_task(const struct kt_task *task)
{
    if (task == NULL || task->ext == NULL ||
        task->ext->domain != KT_TASK_DOMAIN_UTHREAD)
        return NULL;
    return (struct user_ext *)task->ext;
}

static struct user_process *user_process_of_task(const struct kt_task *task)
{
    struct user_ext *ext = user_ext_of_task(task);

    return ext != NULL ? ext->process : NULL;
}

static struct user_process *user_process_current(void)
{
    return user_process_of_task(kt_sched_current());
}

static struct user_process *user_process_from_proc(struct kproc_process *proc)
{
    return proc != NULL ? (struct user_process *)proc->host : NULL;
}

static struct kproc_process *user_process_current_proc(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc : NULL;
}

static struct km_pgtable *user_process_table(struct user_process *process)
{
    if (process == NULL || process->proc == NULL ||
        process->proc->space.ctx == NULL)
        return NULL;
    return (struct km_pgtable *)process->proc->space.ctx;
}

static struct user_process *user_process_alloc_ext(struct kproc_process *proc)
{
    struct user_process *process;

    if (proc == NULL)
        return NULL;
    process = (struct user_process *)mykernel_kmalloc(sizeof(*process));
    if (process == NULL)
        return NULL;
    *process = (struct user_process){ 0 };
    process->proc = proc;
    process->ext.process = process;
    proc->host = process;
    return process;
}

static void user_process_free_ext(struct user_process *process)
{
    if (process == NULL)
        return;
    if (process->proc != NULL)
        process->proc->host = NULL;
    (void)mykernel_kfree(process);
}

static void user_process_make_start_frame(struct trap_frame *frame,
                                          uint64_t entry, uint64_t rsp)
{
    *frame = (struct trap_frame){ 0 };
#if defined(__aarch64__)
    frame->elr = entry;
    frame->usp = rsp;
    frame->spsr = 0x340U;
#else
    frame->rip = entry;
    frame->rsp = rsp;
    frame->cs = 0x23U;
    frame->ss = 0x2BU;
    frame->rflags = 0x202U;
#endif
}

static void user_task_entry(void *arg)
{
    struct user_process *process = (struct user_process *)arg;
    struct kt_task *task = kt_sched_current();
    struct user_ext *ext = user_ext_of_task(task);
    struct km_pgtable *table;

    if (process == NULL || task == NULL || ext == NULL)
        kt_task_exit(-1);
    table = user_process_table(process);
    if (table == NULL)
        kt_task_exit(-1);
#if defined(__x86_64__)
    tss_set_rsp0((uintptr_t)task->stack_high);
    g_syscall_kernel_rsp = task->stack_high;
#endif
    mykernel_load_cr3(table->root_pa);
    mykernel_enter_user_frame(&ext->start_frame, table->root_pa,
                              task->stack_high);
}

void user_process_init(void)
{
    if (g_kproc_ready)
        return;
    if (kproc_process_init(&g_kproc_process_ops) != KPROC_OK)
        kb_system_poweroff();
    g_kproc_ready = true;
}

int user_process_run_init(void)
{
    static const char *const argv[] = { "/bin/sh", NULL };
    static const char *const envp[] = {
        "PATH=/bin:/sbin:/usr/bin:/usr/sbin",
        "HOME=/",
        "TERM=linux",
        NULL,
    };
    static const uint8_t random_bytes[16] = {
        0xD3U, 0x08U, 0xA3U, 0x85U, 0x88U, 0x6AU, 0x3FU, 0x24U,
        0x44U, 0x73U, 0x70U, 0x03U, 0x2EU, 0x8AU, 0x19U, 0x13U,
    };
    struct user_process *process;
    struct kproc_process *proc;
    struct kproc_elf_image image;
    struct kproc_elf_options options;
    struct kproc_stack_args stack_args;
    enum kproc_status status;
    uint64_t rsp = 0U;
    int exit_status = -1;
    bool ok;

    user_process_init();
    proc = kproc_process_alloc();
    if (proc == NULL)
        return -1;
    process = user_process_alloc_ext(proc);
    if (process == NULL) {
        kproc_process_release(proc);
        return -1;
    }
    proc->ppid = 0U;
    proc->brk_base = USER_BRK_BASE;
    proc->brk_current = USER_BRK_BASE;
    proc->map_base = USER_MAP_BASE;
    proc->map_next = USER_MAP_BASE;
    proc->map_limit = USER_MAP_LIMIT;
    proc->fs_base = 0U;
    ramfs_stdio_init(proc);

    status = kproc_space_create(user_vm_ops(), USER_STACK_TOP,
                                USER_STACK_PAGES, &proc->space);
    if (status != KPROC_OK)
        goto fail;
    options = (struct kproc_elf_options){
        .machine = MYKERNEL_ELF_MACHINE,
        .va_limit = 0U,
    };
    status = kproc_elf_load(&proc->space, busybox_elf_start,
                            (size_t)(busybox_elf_end - busybox_elf_start),
                            &options, &image);
    if (status != KPROC_OK)
        goto fail;
    stack_args = (struct kproc_stack_args){
        .argv = argv,
        .envp = envp,
        .platform = MYKERNEL_PLATFORM,
        .entry = image.entry,
        .phdr = image.phdr,
        .phnum = image.phnum,
        .phent = 0U,
        .uid = proc->uid,
        .euid = proc->euid,
        .gid = proc->gid,
        .egid = proc->egid,
        .random_bytes = random_bytes,
        .secure = false,
    };
    status = kproc_stack_build(&proc->space, &stack_args, &rsp);
    if (status != KPROC_OK)
        goto fail;
    proc->entry = image.entry;
    proc->rsp = rsp;
    proc->image = (const void *)busybox_elf_start;
    proc->image_size = (uint64_t)(busybox_elf_end - busybox_elf_start);
    user_process_make_start_frame(&process->ext.start_frame, proc->entry,
                                  proc->rsp);
    status = kproc_process_start(proc);
    if (status != KPROC_OK)
        goto fail;
    ok = kt_task_handle_join(process->self_handle, &exit_status);
    if (!ok)
        return -1;
    kproc_process_release(proc);
    return exit_status;

fail:
    kproc_process_release(proc);
    return -1;
}

static bool user_path_is_proc_self(const char *path)
{
    static const char proc_exe[] = "/proc/self/exe";
    size_t i;

    if (path == NULL)
        return false;
    for (i = 0U; proc_exe[i] != '\0'; i++) {
        if (path[i] != proc_exe[i])
            return false;
    }
    return path[i] == '\0';
}

int ks_host_task_exec_current(int dirfd, const char *path, uint64_t flags,
                              char *const argv[], char *const envp[],
                              void *frame_ptr)
{
    static const uint8_t random_bytes[16] = {
        0xD3U, 0x08U, 0xA3U, 0x85U, 0x88U, 0x6AU, 0x3FU, 0x24U,
        0x44U, 0x73U, 0x70U, 0x03U, 0x2EU, 0x8AU, 0x19U, 0x13U,
    };
    struct kproc_process *process = kproc_process_current();
    struct kproc_exec_args args;
    const uint8_t *image = NULL;
    uint64_t image_size = 0U;
    enum kproc_status status;
    int rc;

    (void)flags;
    if (process == NULL || frame_ptr == NULL || argv == NULL ||
        envp == NULL || path == NULL)
        return -KPROC_EINVAL;
    if (user_path_is_proc_self(path)) {
        image = process->image;
        image_size = process->image_size;
    } else {
        rc = ramfs_get_file_at(dirfd, path, &image, &image_size);
        if (rc < 0)
            return rc;
    }
    if (image == NULL || image_size == 0U)
        return -KPROC_ENOEXEC;
    args = (struct kproc_exec_args){
        .image = image,
        .image_size = (size_t)image_size,
        .argv = (const char *const *)argv,
        .envp = (const char *const *)envp,
        .platform = MYKERNEL_PLATFORM,
        .machine = MYKERNEL_ELF_MACHINE,
        .random_bytes = random_bytes,
        .frame = frame_ptr,
    };
    status = kproc_process_exec(&args);
    switch (status) {
    case KPROC_OK:
        return 0;
    case KPROC_ERR_BAD_IMAGE:
    case KPROC_ERR_INVALID:
    case KPROC_ERR_RANGE:
        return -KPROC_ENOEXEC;
    case KPROC_ERR_NOMEM:
        return -KPROC_ENOMEM;
    case KPROC_ERR_UNSUPPORTED:
        return -KPROC_ENOSYS;
    default:
        return -KPROC_EFAULT;
    }
}

struct mykernel_itimer_timeval {
    int64_t tv_sec;
    int64_t tv_usec;
};

struct mykernel_itimer_value {
    struct mykernel_itimer_timeval it_interval;
    struct mykernel_itimer_timeval it_value;
};

static bool mykernel_itimer_tv_to_ns(const struct mykernel_itimer_timeval *tv,
                                     uint64_t *out)
{
    uint64_t usec_ns;
    uint64_t sec_ns;

    if (tv->tv_sec < 0 || tv->tv_usec < 0 || tv->tv_usec >= 1000000)
        return false;
    usec_ns = (uint64_t)tv->tv_usec * 1000ULL;
    if ((uint64_t)tv->tv_sec > (UINT64_MAX - usec_ns) / 1000000000ULL)
        return false;
    sec_ns = (uint64_t)tv->tv_sec * 1000000000ULL;
    *out = sec_ns + usec_ns;
    return true;
}

static void mykernel_itimer_ns_to_tv(uint64_t ns,
                                     struct mykernel_itimer_timeval *tv)
{
    tv->tv_sec = (int64_t)(ns / 1000000000ULL);
    tv->tv_usec = (int64_t)((ns % 1000000000ULL) / 1000ULL);
}

static void mykernel_itimer_fill(struct user_process *up, uint64_t now,
                                 struct mykernel_itimer_value *out)
{
    uint64_t remaining = 0U;

    if (up->itimer_armed && up->itimer_deadline_ns > now)
        remaining = up->itimer_deadline_ns - now;
    mykernel_itimer_ns_to_tv(up->itimer_interval_ns, &out->it_interval);
    mykernel_itimer_ns_to_tv(remaining, &out->it_value);
}

int user_process_itimer_syscall(int which, const void *new_value,
                                void *old_value, bool get)
{
    struct mykernel_itimer_value new_timer;
    struct mykernel_itimer_value old_timer;
    struct user_process *up = user_process_from_proc(kproc_process_current());
    uint64_t new_interval_ns = 0U;
    uint64_t new_value_ns = 0U;
    uint64_t now;

    if (which != 0)
        return -EINVAL;
    if (up == NULL)
        return -ESRCH;
    now = kt_time_now_ns();

    if (get) {
        if (old_value == NULL)
            return -EFAULT;
        mykernel_itimer_fill(up, now, &old_timer);
        if (copy_to_user_bytes(&old_timer, old_value,
                               sizeof(old_timer)) < 0)
            return -EFAULT;
        return 0;
    }

    if (new_value == NULL)
        return -EFAULT;
    if (copy_from_user_bytes(new_value, &new_timer,
                             sizeof(new_timer)) < 0)
        return -EFAULT;
    if (!mykernel_itimer_tv_to_ns(&new_timer.it_interval,
                                  &new_interval_ns) ||
        !mykernel_itimer_tv_to_ns(&new_timer.it_value, &new_value_ns))
        return -EINVAL;

    if (old_value != NULL) {
        mykernel_itimer_fill(up, now, &old_timer);
        if (copy_to_user_bytes(&old_timer, old_value,
                               sizeof(old_timer)) < 0)
            return -EFAULT;
    }

    if (new_value_ns > UINT64_MAX - now)
        return -EINVAL;
    up->itimer_interval_ns = new_interval_ns;
    if (new_value_ns == 0U) {
        up->itimer_armed = false;
        up->itimer_deadline_ns = 0U;
        return 0;
    }
    up->itimer_armed = true;
    up->itimer_deadline_ns = now + new_value_ns;
    return 0;
}

bool user_process_itimer_check_current(void)
{
    struct kproc_process *proc = kproc_process_current();
    struct user_process *up = user_process_from_proc(proc);
    uint64_t now;

    if (up == NULL || !up->itimer_armed)
        return false;
    now = kt_time_now_ns();
    if (now < up->itimer_deadline_ns)
        return false;
    if (kproc_process_send_signal((int)proc->pid, 0, KPROC_SIGALRM) != 0)
        return false;

    if (up->itimer_interval_ns != 0U) {
        uint64_t interval = up->itimer_interval_ns;
        uint64_t next = up->itimer_deadline_ns + interval;

        if (next <= now || next < up->itimer_deadline_ns)
            next = now + interval;
        up->itimer_deadline_ns = next;
    } else {
        up->itimer_armed = false;
        up->itimer_deadline_ns = 0U;
    }
    return true;
}

void user_process_context_switch(struct kt_task *prev, struct kt_task *next)
{
    struct user_process *prev_process = user_process_of_task(prev);
    struct user_process *next_process = user_process_of_task(next);

    kproc_process_switch(prev_process != NULL ? prev_process->proc : NULL,
                         next_process != NULL ? next_process->proc : NULL);
}

static enum kproc_status user_process_task_start(struct kproc_process *process)
{
    struct user_process *process_ext = user_process_from_proc(process);
    struct kt_task_attr attr;
    struct kt_task *task;
    struct kt_task_handle handle;

    if (process_ext == NULL || process->space.ops == NULL)
        return KPROC_ERR_INVALID;
    process_ext->ext.base.domain = KT_TASK_DOMAIN_UTHREAD;
    process_ext->ext.base.ops = &g_user_ext_ops;
    process_ext->ext.base.flags = 0U;
    process_ext->ext.process = process_ext;

    attr = (struct kt_task_attr){ 0 };
    attr.cpu = 0U;
    attr.pinned = true;
    attr.policy = KT_TASK_SCHED_NORMAL;
    attr.rt_priority = 0U;
    task = kt_task_create_with_ext(user_task_entry, process_ext, &attr,
                                   &process_ext->ext.base, "user-task");
    if (task == NULL)
        return KPROC_ERR_NOMEM;
    process->task_state = task;
    if (!kt_task_handle_from_task(task, &handle))
        return KPROC_ERR_FAULT;
    process_ext->self_handle = handle;
    if (!kt_task_handle_set_affinity(handle, 0U) ||
        !kt_task_handle_set_weight(handle, KT_SCHED_WEIGHT_DEFAULT) ||
        !kt_task_handle_enqueue(handle))
        return KPROC_ERR_FAULT;
    return KPROC_OK;
}

static enum kproc_status user_process_task_join(struct kproc_process *process,
                                                int *status)
{
    struct user_process *process_ext = user_process_from_proc(process);
    uint64_t flags;
    int result = 0;
    bool ok;

    if (process_ext == NULL)
        return KPROC_ERR_INVALID;
    flags = kt_port_irq_save();
    kt_port_irq_enable();
    ok = kt_task_handle_join(process_ext->self_handle, &result);
    kt_port_irq_restore(flags);
    if (!ok)
        return KPROC_ERR_FAULT;
    if (status != NULL)
        *status = result;
    return KPROC_OK;
}

static void user_process_task_exit(int status)
{
    kt_port_irq_enable();
    kt_task_exit(status);
}

static enum kproc_status user_process_wait_sleep(void)
{
    uint64_t flags = kt_port_irq_save();

    kt_port_irq_enable();
    kt_task_sleep_until_ns(UINT64_MAX);
    kt_port_irq_restore(flags);
    return KPROC_OK;
}

static enum kproc_status user_process_task_block(struct kproc_process *process,
                                                 uint64_t deadline_ns)
{
    uint64_t flags;

    if (process != kproc_process_current())
        return KPROC_ERR_INVALID;
    flags = kt_port_irq_save();
    kt_port_irq_enable();
    kt_task_sleep_until_ns(deadline_ns);
    kt_port_irq_restore(flags);
    return KPROC_OK;
}

static void user_process_task_wake(struct kproc_process *process)
{
    struct user_process *process_ext = user_process_from_proc(process);

    if (process_ext != NULL &&
        kt_task_handle_is_valid(process_ext->self_handle))
        (void)kt_task_handle_unblock(process_ext->self_handle);
}

static void user_process_task_yield(void)
{
    kt_sched_yield();
}

static uint64_t user_process_time_now_ns(void)
{
    return kt_time_now_ns();
}

static uint64_t user_process_irq_save(void)
{
    return kt_port_irq_save();
}

static void user_process_irq_restore(uint64_t flags)
{
    kt_port_irq_restore(flags);
}

static void user_process_set_hw_fs_base(uint64_t base)
{
    mykernel_set_fs_base(base);
}

static enum kproc_status user_process_host_fork(
    struct kproc_process *parent, struct kproc_process *child,
    const struct kproc_fork_args *args)
{
    struct user_process *parent_ext = user_process_from_proc(parent);
    struct user_process *child_ext;

    if (parent_ext == NULL || child == NULL || args == NULL ||
        args->frame == NULL)
        return KPROC_ERR_INVALID;
    child_ext = user_process_alloc_ext(child);
    if (child_ext == NULL)
        return KPROC_ERR_NOMEM;
    child_ext->ext.start_frame = *(struct trap_frame *)args->frame;
#if defined(__aarch64__)
    child_ext->ext.start_frame.r[0] = 0U;
    if ((args->flags & KPROC_CLONE_SETTLS) != 0U)
        child_ext->ext.start_frame.tpidr_el0 = child->fs_base;
#else
    child_ext->ext.start_frame.rax = 0U;
#endif
    return KPROC_OK;
}

static void user_process_host_exec(struct kproc_process *process,
                                   const struct kproc_exec_args *args)
{
    struct user_process *process_ext = user_process_from_proc(process);
    struct km_pgtable *table;
    struct trap_frame *frame;

    if (process_ext == NULL || args == NULL || args->frame == NULL)
        return;
    table = (struct km_pgtable *)process->space.ctx;
    frame = (struct trap_frame *)args->frame;
    mykernel_set_fs_base(0U);
    if (table != NULL)
        mykernel_load_cr3(table->root_pa);
    *frame = (struct trap_frame){ 0 };
#if defined(__aarch64__)
    frame->elr = process->entry;
    frame->usp = process->rsp;
    frame->spsr = 0x340U;
#else
    frame->rip = process->entry;
    frame->rsp = process->rsp;
    frame->cs = 0x23U;
    frame->ss = 0x2BU;
    frame->rflags = 0x202U;
#endif
}


static void user_process_fd_closed(struct kproc_process *process, int fd)
{
    (void)process;
    ramfs_fd_closed(fd);
}


static void user_process_host_release(struct kproc_process *process)
{
    user_process_free_ext(user_process_from_proc(process));
}

static void user_process_host_switch(struct kproc_process *prev,
                                     struct kproc_process *next)
{
    struct user_process *next_ext = user_process_from_proc(next);
    struct kt_task *next_task = next != NULL
                                    ? (struct kt_task *)next->task_state
                                    : NULL;
    struct km_pgtable *table;
    uint64_t next_root;

    (void)prev;
    if (next_ext != NULL) {
        if (kt_port_this_cpu()->cpu_index != 0U)
            kt_host_panic("user: only CPU0 supports user tasks");
        table = (struct km_pgtable *)next->space.ctx;
        if (table == NULL || next_task == NULL)
            kt_host_panic("user: missing task or page table");
#if defined(__x86_64__)
        tss_set_rsp0((uintptr_t)next_task->stack_high);
        g_syscall_kernel_rsp = next_task->stack_high;
#endif
        mykernel_set_fs_base(next->fs_base);
        next_root = table->root_pa;
    } else {
        next_root = mykernel_kernel_address_space_root();
    }
    mykernel_load_cr3(next_root);
}
