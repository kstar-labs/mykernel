/* Linux user-process host state on top of kproc and kt task_ext. */
#include "user_process.h"

#include "ks_shim.h"
#include "ks.h"

#include "cpu.h"
#include "idt.h"
#include "kb.h"
#include "km.h"
#include "kproc.h"
#include "kt.h"
#include "ramfs.h"
#include "syscall.h"
#include "tss.h"
#include "user_layout.h"
#include "user_vm.h"

extern void mykernel_enter_user_frame(struct trap_frame *frame,
                                      uint64_t root_pa, uint64_t kstack_top)
    __attribute__((noreturn));
extern char busybox_elf_start[];
extern char busybox_elf_end[];


#define USER_MAX_PROCESSES KPROC_CONFIG_MAX_PROCESSES
#define USER_MAX_GROUPS KPROC_CONFIG_MAX_GROUPS

struct user_process {
    struct kproc_process *proc;
    struct ks_host_task_policy policy;
    struct ks_host_signal_state signal;
    struct ramfs_fd fds[RAMFS_MAX_FDS];
    uint64_t signal_mask;
    uint64_t signal_saved_mask;
    bool used;
    struct kt_task_handle self_handle;
    uint64_t ctid_ptr;
};

struct user_ext {
    struct kt_task_ext base;
    struct user_process *process;
    struct trap_frame start_frame;
};

static struct user_process g_processes[USER_MAX_PROCESSES];
static struct user_ext g_exts[USER_MAX_PROCESSES];

#define USER_FUTEX_SLOTS 64U

struct user_futex_waiter {
    uint64_t uaddr;
    struct kt_task_handle handle;
    bool used;
};

static struct user_futex_waiter g_futex_waiters[USER_FUTEX_SLOTS];
static uint32_t g_futex_lock;

static const struct kt_task_ext_ops g_user_ext_ops = {
    .name = "uthread-mykernel",
};

static bool g_kproc_ready;
static struct user_process *user_process_current(void);
static struct user_process *user_process_from_proc(struct kproc_process *proc);
static struct kproc_process *user_process_current_proc(void);
static int user_process_alloc_slot(void);
static void user_process_free_ext(struct user_process *process);
static enum kproc_status user_process_task_start(struct kproc_process *process);
static enum kproc_status user_process_task_join(struct kproc_process *process,
                                                int *status);
static void user_process_task_exit(int status);
static enum kproc_status user_process_wait_sleep(void);
static enum kproc_status user_process_host_fork(
    struct kproc_process *parent, struct kproc_process *child,
    const struct kproc_fork_args *args);
static void user_process_host_exec(struct kproc_process *process,
                                   const struct kproc_exec_args *args);
static void user_process_host_exit(struct kproc_process *process, int status,
                                   int exit_signal);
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
    .host_exit = user_process_host_exit,
    .host_release = user_process_host_release,
    .host_switch = user_process_host_switch,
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

struct ks_host_task_policy *user_process_task_policy(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? &process->policy : NULL;
}

const char *user_process_current_cwd(void)
{
    struct user_process *process = user_process_current();

    if (process == NULL || process->proc->cwd[0] == '\0')
        return "/";
    return process->proc->cwd;
}

int user_process_chdir(const char *path)
{
    struct user_process *process = user_process_current();
    uint32_t i;

    if (process == NULL || path == NULL)
        return -EINVAL;
    for (i = 0U; i < USER_CWD_MAX; i++) {
        if (path[i] == '\0') {
            for (uint32_t j = 0U; j <= i; j++)
                process->proc->cwd[j] = path[j];
            return 0;
        }
    }
    return -ENAMETOOLONG;
}

static uint64_t user_futex_lock_irq(void)
{
    uint64_t flags = kt_port_irq_save();

    while (__atomic_exchange_n(&g_futex_lock, 1U, __ATOMIC_ACQUIRE) != 0U)
        __asm__ volatile("pause");
    return flags;
}

static void user_futex_unlock_irq(uint64_t flags)
{
    __atomic_store_n(&g_futex_lock, 0U, __ATOMIC_RELEASE);
    kt_port_irq_restore(flags);
}

int user_process_futex_wait(uint64_t uaddr, uint32_t expected,
                            uint64_t deadline_ns)
{
    struct user_process *process = user_process_current();
    struct kt_task_handle self;
    uint32_t value;
    uint64_t flags;

    if (process == NULL)
        return -EINVAL;
    self = process->self_handle;

    for (;;) {
        int slot;

        if (!user_vm_copy_from_user(&value,
                                       (const void *)(uintptr_t)uaddr,
                                       sizeof(value)))
            return -EFAULT;
        if (value != expected)
            return -EAGAIN;
        if (user_process_signal_pending_effective())
            return -EINTR;
        if (deadline_ns != UINT64_MAX && kt_time_now_ns() >= deadline_ns)
            return -ETIMEDOUT;

        flags = user_futex_lock_irq();
        if (!user_vm_copy_from_user(&value,
                                       (const void *)(uintptr_t)uaddr,
                                       sizeof(value))) {
            user_futex_unlock_irq(flags);
            return -EFAULT;
        }
        if (value != expected) {
            user_futex_unlock_irq(flags);
            return -EAGAIN;
        }
        for (slot = 0; slot < (int)USER_FUTEX_SLOTS; slot++) {
            if (!g_futex_waiters[slot].used)
                break;
        }
        if (slot >= (int)USER_FUTEX_SLOTS) {
            user_futex_unlock_irq(flags);
            return -ENOMEM;
        }
        g_futex_waiters[slot].uaddr = uaddr;
        g_futex_waiters[slot].handle = self;
        g_futex_waiters[slot].used = true;
        user_futex_unlock_irq(flags);

        {
            uint64_t sleep_flags = kt_port_irq_save();

            kt_port_irq_enable();
            kt_task_sleep_until_ns(deadline_ns);
            kt_port_irq_restore(sleep_flags);
        }

        flags = user_futex_lock_irq();
        {
            bool still_waiting = false;

            for (int i = 0; i < (int)USER_FUTEX_SLOTS; i++) {
                if (!g_futex_waiters[i].used ||
                    g_futex_waiters[i].uaddr != uaddr)
                    continue;
                if (g_futex_waiters[i].handle.slot != self.slot ||
                    g_futex_waiters[i].handle.generation !=
                        self.generation)
                    continue;
                g_futex_waiters[i].used = false;
                still_waiting = true;
                break;
            }
            user_futex_unlock_irq(flags);
            if (!still_waiting)
                return 0;
        }
        if (user_process_signal_pending_effective())
            return -EINTR;
        if (deadline_ns != UINT64_MAX && kt_time_now_ns() >= deadline_ns)
            return -ETIMEDOUT;
    }
}

int user_process_futex_wake(uint64_t uaddr, int count)
{
    struct kt_task_handle wake[USER_FUTEX_SLOTS];
    int n = 0;
    uint64_t flags;

    if (count <= 0)
        return 0;
    flags = user_futex_lock_irq();
    for (uint32_t i = 0U; i < USER_FUTEX_SLOTS && n < count; i++) {
        if (!g_futex_waiters[i].used ||
            g_futex_waiters[i].uaddr != uaddr)
            continue;
        wake[n++] = g_futex_waiters[i].handle;
        g_futex_waiters[i].used = false;
    }
    user_futex_unlock_irq(flags);
    for (int i = 0; i < n; i++)
        (void)kt_task_handle_unblock(wake[i]);
    return n;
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

#define USER_RLIMIT_STACK 3U
#define USER_RLIMIT_CORE 4U
#define USER_RLIMIT_NOFILE 7U
#define USER_RLIMIT_NICE 13U
#define USER_RLIMIT_RTPRIO 14U

static void user_process_policy_defaults(struct ks_host_task_policy *policy)
{
    static const char init_name[] = "mykernel";

    for (uint32_t i = 0U; i < KS_RLIMIT_COUNT; i++) {
        policy->rlimits[i].cur = UINT64_MAX;
        policy->rlimits[i].max = UINT64_MAX;
    }
    policy->rlimits[USER_RLIMIT_STACK].cur = 8U * 1024U * 1024U;
    policy->rlimits[USER_RLIMIT_CORE].cur = 0U;
    policy->rlimits[USER_RLIMIT_NOFILE].cur = 1024U;
    policy->rlimits[USER_RLIMIT_NOFILE].max = 1024U * 1024U;
    policy->rlimits[USER_RLIMIT_NICE].cur = 0U;
    policy->rlimits[USER_RLIMIT_NICE].max = 0U;
    policy->rlimits[USER_RLIMIT_RTPRIO].cur = 0U;
    policy->rlimits[USER_RLIMIT_RTPRIO].max = 0U;
    policy->umask = 0022U;
    policy->dumpable = 1U;
    policy->no_new_privs = 0U;
    policy->pdeathsig = 0U;
    for (uint32_t i = 0U; i < KS_TASK_NAME_LEN; i++)
        policy->name[i] = '\0';
    for (uint32_t i = 0U;
         i < (uint32_t)(sizeof(init_name) - 1U) && i < KS_TASK_NAME_LEN;
         i++)
        policy->name[i] = init_name[i];
    policy->start_time_ns = kt_time_now_ns();
    policy->robust_list = 0U;
    policy->personality = 0U;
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
    tss_set_rsp0((uintptr_t)task->stack_high);
    g_syscall_kernel_rsp = task->stack_high;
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
    struct user_ext *ext;
    struct kproc_process *proc;
    struct kproc_elf_image image;
    struct kproc_elf_options options;
    struct kproc_stack_args stack_args;
    enum kproc_status status;
    uint64_t rsp = 0U;
    int slot;
    int exit_status = -1;
    bool ok;

    user_process_init();
    slot = user_process_alloc_slot();
    if (slot < 0)
        return -1;
    process = &g_processes[slot];
    ext = &g_exts[slot];
    proc = kproc_process_alloc();
    if (proc == NULL) {
        user_process_free_ext(process);
        return -1;
    }
    process->proc = proc;
    proc->host = process;
    proc->ppid = 0U;
    proc->brk_base = USER_BRK_BASE;
    proc->brk_current = USER_BRK_BASE;
    proc->map_base = USER_MAP_BASE;
    proc->map_next = USER_MAP_BASE;
    proc->map_limit = USER_MAP_LIMIT;
    proc->cwd[0] = '/';
    proc->cwd[1] = '\0';
    proc->fs_base = 0U;
    ramfs_fd_table_init(process->fds);
    user_process_policy_defaults(&process->policy);

    status = kproc_space_create(user_vm_ops(), USER_STACK_TOP,
                                USER_STACK_PAGES, &proc->space);
    if (status != KPROC_OK)
        goto fail;
    options = (struct kproc_elf_options){
        .machine = KPROC_ELF_MACHINE_X86_64,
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
        .platform = "x86_64",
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
    ext->process = process;
    user_process_make_start_frame(&ext->start_frame, proc->entry, proc->rsp);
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

static int user_process_alloc_slot(void)
{
    for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
        if (!g_processes[i].used) {
            g_processes[i] = (struct user_process){ 0 };
            g_exts[i] = (struct user_ext){ 0 };
            g_processes[i].used = true;
            return (int)i;
        }
    }
    return -1;
}

static int user_process_slot_index(const struct user_process *process)
{
    if (process == NULL)
        return -1;
    return (int)(process - g_processes);
}

static void user_process_free_ext(struct user_process *process)
{
    int slot;

    if (process == NULL)
        return;
    slot = user_process_slot_index(process);
    if (slot < 0 || (uint32_t)slot >= USER_MAX_PROCESSES)
        return;
    g_processes[slot] = (struct user_process){ 0 };
    g_exts[slot] = (struct user_ext){ 0 };
}

int user_process_clone_current(uint64_t flags, uint64_t child_stack,
                               uint64_t parent_tidptr, uint64_t tls,
                               uint64_t child_tidptr, void *frame_ptr)
{
    struct user_process *parent = user_process_current();
    struct kproc_fork_args args;
    enum kproc_status status;
    uint32_t child_pid = 0U;

    if (parent == NULL || parent->proc == NULL || frame_ptr == NULL)
        return -EINVAL;
    if ((flags & CLONE_VM) != 0U) {
        if ((flags & CLONE_THREAD) != 0U)
            return -ENOSYS;
        /* Match native clone(): vfork and non-thread CLONE_VM degrade to fork. */
        flags &= ~(CLONE_VM | CLONE_VFORK | CLONE_SETTLS |
                   CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID);
    }
    if (child_stack != 0U)
        return -EINVAL;
    args = (struct kproc_fork_args){
        .flags = flags,
        .child_stack = child_stack,
        .parent_tidptr = parent_tidptr,
        .tls = tls,
        .child_tidptr = child_tidptr,
        .frame = frame_ptr,
    };
    status = kproc_process_fork(&args, &child_pid);
    switch (status) {
    case KPROC_OK:
        return (int)child_pid;
    case KPROC_ERR_UNSUPPORTED:
        return -ENOSYS;
    case KPROC_ERR_NO_CHILD:
        return -ECHILD;
    case KPROC_ERR_INVALID:
        return -EINVAL;
    case KPROC_ERR_RANGE:
        return -EINVAL;
    default:
        return -EAGAIN;
    }
}

int user_process_wait_child(int pid, int options, int *exit_code,
                            int *exit_signal, uint64_t *utime_ns,
                            uint64_t *stime_ns)
{
    struct user_process *parent = user_process_current();
    struct kproc_wait_result result;
    enum kproc_status status;

    if (parent == NULL || parent->proc == NULL)
        return -ECHILD;
    status = kproc_process_wait(pid, (options & 1) != 0 ? KPROC_WNOHANG : 0U,
                                &result);
    switch (status) {
    case KPROC_OK:
        if (exit_code != NULL)
            *exit_code = result.exit_code;
        if (exit_signal != NULL)
            *exit_signal = result.exit_signal;
        if (utime_ns != NULL)
            *utime_ns = result.utime_ns;
        if (stime_ns != NULL)
            *stime_ns = result.stime_ns;
        return (int)result.pid;
    case KPROC_ERR_AGAIN:
        return 0;
    case KPROC_ERR_NO_CHILD:
        return -ECHILD;
    case KPROC_ERR_UNSUPPORTED:
        return -ENOSYS;
    default:
        return -ECHILD;
    }
}

int user_process_exec_current(int dirfd, const char *path, uint64_t flags,
                              char *const argv[], char *const envp[],
                              void *frame_ptr)
{
    static const uint8_t random_bytes[16] = {
        0xD3U, 0x08U, 0xA3U, 0x85U, 0x88U, 0x6AU, 0x3FU, 0x24U,
        0x44U, 0x73U, 0x70U, 0x03U, 0x2EU, 0x8AU, 0x19U, 0x13U,
    };
    struct user_process *current = user_process_current();
    struct kproc_process *process;
    struct kproc_exec_args args;
    const uint8_t *image = NULL;
    uint64_t image_size = 0U;
    enum kproc_status status;

    (void)flags;
    if (current == NULL || current->proc == NULL || frame_ptr == NULL ||
        argv == NULL || envp == NULL || path == NULL)
        return -EINVAL;
    process = current->proc;
    if (user_path_is_proc_self(path)) {
        image = process->image;
        image_size = process->image_size;
    } else {
        int rc = ramfs_get_file_at(dirfd, path, &image, &image_size);

        if (rc < 0)
            return rc;
    }
    if (image == NULL || image_size == 0U)
        return -ENOEXEC;
    args = (struct kproc_exec_args){
        .image = image,
        .image_size = (size_t)image_size,
        .argv = (const char *const *)argv,
        .envp = (const char *const *)envp,
        .platform = "x86_64",
        .machine = KPROC_ELF_MACHINE_X86_64,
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
        return -ENOEXEC;
    case KPROC_ERR_NOMEM:
        return -ENOMEM;
    case KPROC_ERR_UNSUPPORTED:
        return -ENOSYS;
    default:
        return -EFAULT;
    }
}

uint32_t user_process_set_tid_address(uint64_t uaddr)
{
    struct user_process *process = user_process_current();

    if (process != NULL)
        process->ctid_ptr = uaddr;
    return user_process_current_tid();
}

void user_process_exit_group(int status)
{
    user_process_exit(status);
    __builtin_unreachable();
}

void user_process_context_switch(struct kt_task *prev, struct kt_task *next)
{
    struct user_process *prev_process = user_process_of_task(prev);
    struct user_process *next_process = user_process_of_task(next);

    kproc_process_switch(prev_process != NULL ? prev_process->proc : NULL,
                         next_process != NULL ? next_process->proc : NULL);
}

bool user_process_current_is_user(void)
{
    return user_process_current() != NULL;
}

uint32_t user_process_current_pid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->pid : 0U;
}

uint32_t user_process_current_tid(void)
{
    return user_process_current_pid();
}

uint32_t user_process_current_ppid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->ppid : 0U;
}

uint32_t user_process_current_uid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->uid : 0U;
}

uint32_t user_process_current_euid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->euid : 0U;
}

uint32_t user_process_current_gid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->gid : 0U;
}

uint32_t user_process_current_egid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->egid : 0U;
}

int user_process_set_current_ids(uint32_t uid, uint32_t euid,
                                 uint32_t gid, uint32_t egid)
{
    struct user_process *process = user_process_current();

    if (process == NULL)
        return -ESRCH;
    process->proc->uid = uid;
    process->proc->euid = euid;
    process->proc->gid = gid;
    process->proc->egid = egid;
    return 0;
}

static struct user_process *user_process_find(uint32_t pid)
{
    struct kproc_process *process;

    if (pid == 0U)
        return user_process_current();
    process = kproc_process_find(pid);
    return user_process_from_proc(process);
}

static struct user_process *user_process_next(struct user_process *prev)
{
    struct kproc_process *process;

    process = kproc_process_next(prev != NULL ? prev->proc : NULL);
    return user_process_from_proc(process);
}

struct ks_host_task_policy *user_process_task_policy_by_pid(
    int pid, uint32_t *uid, uint32_t *euid)
{
    struct user_process *process = user_process_find((uint32_t)pid);

    if (process == NULL)
        return NULL;
    if (uid != NULL)
        *uid = process->proc->uid;
    if (euid != NULL)
        *euid = process->proc->euid;
    return &process->policy;
}

struct ks_host_signal_state *user_process_signal_state(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? &process->signal : NULL;
}

bool user_process_signal_pending_effective(void)
{
    struct user_process *process = user_process_current();
    uint64_t pending;

    if (process == NULL)
        return false;
    pending = process->signal.pending & ~process->signal_mask;
    for (uint32_t i = 0U; i < KS_NSIG; i++) {
        uint64_t handler;
        uint32_t signo;

        if ((pending & (1ULL << i)) == 0U)
            continue;
        signo = i + 1U;
        handler = process->signal.actions[i].handler;
        if (handler == KS_SIG_IGN)
            continue;
        if (handler != KS_SIG_DFL)
            return true;
        switch (signo) {
        case KS_SIGCHLD:
        case KS_SIGCONT:
        case KS_SIGURG:
        case KS_SIGWINCH:
        case KS_SIGTTIN:
        case KS_SIGTTOU:
        case KS_SIGTSTP:
            continue;
        default:
            return true;
        }
    }
    return false;
}

static void user_process_signal_deliver_one(struct user_process *target, int sig)
{
    struct user_process *current = user_process_current();

    if (target == NULL || sig <= 0 || sig > (int)KS_NSIG)
        return;
    target->signal.pending |= 1ULL << (uint32_t)(sig - 1);
    target->signal.pending_tid[sig - 1] = 0U;
    if (target != current &&
        kt_task_handle_is_valid(target->self_handle))
        (void)kt_task_handle_unblock(target->self_handle);
}

int user_process_send_signal(int pid, int tid, int sig)
{
    struct user_process *current = user_process_current();
    struct user_process *target;
    int count = 0;

    if (current == NULL)
        return -ESRCH;
    if (sig < 0 || sig > (int)KS_NSIG)
        return -EINVAL;
    if (sig == 0)
        return 0;
    if (tid != 0) {
        target = user_process_find((uint32_t)tid);
        if (target == NULL)
            return -ESRCH;
        if (pid > 0 && (uint32_t)pid != target->proc->pid)
            return -ESRCH;
        user_process_signal_deliver_one(target, sig);
        return 0;
    }
    if (pid > 0) {
        target = user_process_find((uint32_t)pid);
        if (target == NULL)
            return -ESRCH;
        user_process_signal_deliver_one(target, sig);
        return 0;
    }
    {
        uint32_t pgid;

        if (pid == 0 || pid == -1)
            pgid = current->proc->pgid;
        else if (pid < -1)
            pgid = (uint32_t)(-(int64_t)pid);
        else
            return -ESRCH;
        for (struct user_process *process = user_process_next(NULL);
             process != NULL; process = user_process_next(process)) {
            if (process->proc->pgid != pgid)
                continue;
            user_process_signal_deliver_one(process, sig);
            count++;
        }
    }
    return count > 0 ? 0 : -ESRCH;
}

uint64_t user_process_signal_mask_get(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->signal_mask : 0U;
}

void user_process_signal_mask_set(uint64_t mask)
{
    struct user_process *process = user_process_current();

    if (process != NULL) {
        process->signal_mask = mask;
        process->signal.blocked = mask;
    }
}

uint64_t user_process_signal_saved_mask_get(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->signal_saved_mask : 0U;
}

void user_process_signal_saved_mask_set(uint64_t mask)
{
    struct user_process *process = user_process_current();

    if (process != NULL) {
        process->signal_saved_mask = mask;
        process->signal.saved_blocked = mask;
    }
}

static bool user_process_group_exists(uint32_t pgid)
{
    for (struct user_process *process = user_process_next(NULL);
         process != NULL; process = user_process_next(process)) {
        if (process->proc->pgid == pgid)
            return true;
    }
    return false;
}

int user_process_setpgid(int pid, int pgid)
{
    struct user_process *current = user_process_current();
    struct user_process *target;

    if (current == NULL)
        return -ESRCH;
    target = user_process_find((uint32_t)pid);
    if (target == NULL)
        return -ESRCH;
    if (pgid != 0)
        target->proc->pgid = (uint32_t)pgid;
    else if (pid != 0)
        target->proc->pgid = (uint32_t)pid;
    else
        target->proc->pgid = current->proc->pid;
    return 0;
}

int user_process_getpgid(int pid, uint32_t *pgid)
{
    struct user_process *target = user_process_find((uint32_t)pid);

    if (target == NULL)
        return -ESRCH;
    if (pgid != NULL)
        *pgid = target->proc->pgid;
    return 0;
}

int user_process_getsid(int pid, uint32_t *sid)
{
    struct user_process *target = user_process_find((uint32_t)pid);

    if (target == NULL)
        return -ESRCH;
    if (sid != NULL)
        *sid = target->proc->sid;
    return 0;
}

int user_process_setsid(uint32_t *sid)
{
    struct user_process *current = user_process_current();

    if (current == NULL)
        return -ESRCH;
    if (user_process_group_exists(current->proc->pid))
        return -EPERM;
    current->proc->sid = current->proc->pid;
    current->proc->pgid = current->proc->pid;
    if (sid != NULL)
        *sid = current->proc->sid;
    return 0;
}

int user_process_getgroups(uint32_t *groups, uint32_t capacity,
                           uint32_t *count)
{
    struct user_process *current = user_process_current();

    if (current == NULL)
        return -ESRCH;
    if (capacity < current->proc->ngroups)
        return -EINVAL;
    if (groups != NULL) {
        for (uint32_t i = 0U; i < current->proc->ngroups; i++)
            groups[i] = current->proc->groups[i];
    }
    if (count != NULL)
        *count = current->proc->ngroups;
    return 0;
}

int user_process_setgroups(const uint32_t *groups, uint32_t count)
{
    struct user_process *current = user_process_current();

    if (current == NULL)
        return -ESRCH;
    if (count > USER_MAX_GROUPS)
        return -EINVAL;
    for (uint32_t i = 0U; i < count; i++)
        current->proc->groups[i] = groups[i];
    current->proc->ngroups = count;
    return 0;
}

uint32_t user_process_process_count(void)
{
    return kproc_process_count();
}

uint64_t user_process_current_fs_base(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->proc->fs_base : 0U;
}

int user_process_set_fs_base(uint64_t base)
{
    struct user_process *process = user_process_current();

    if (process != NULL)
        process->proc->fs_base = base;
    mykernel_set_fs_base(base);
    return 0;
}

static void user_process_notify_parent(struct user_process *child)
{
    struct user_process *parent;

    if (child->proc->ppid == 0U)
        return;
    parent = user_process_find(child->proc->ppid);
    if (parent == NULL || parent->proc->exited)
        return;
    user_process_signal_deliver_one(parent, (int)KS_SIGCHLD);
}

static void user_process_deliver_pdeathsig(struct user_process *parent)
{
    for (struct user_process *child = user_process_next(NULL);
         child != NULL; child = user_process_next(child)) {
        uint32_t sig;

        if (child->proc->exited || child == parent ||
            child->proc->ppid != parent->proc->pid)
            continue;
        sig = child->policy.pdeathsig;
        if (sig == 0U || sig > KS_NSIG)
            continue;
        user_process_signal_deliver_one(child, (int)sig);
    }
}

void user_process_exit(int status)
{
    kproc_process_exit(status);
    __builtin_unreachable();
}

void user_process_exit_signal(int sig)
{
    kproc_process_exit_signal(sig);
    __builtin_unreachable();
}

static enum kproc_status user_process_task_start(struct kproc_process *process)
{
    struct user_process *process_ext = user_process_from_proc(process);
    struct user_ext *ext;
    struct kt_task_attr attr;
    struct kt_task *task;
    struct kt_task_handle handle;
    int slot;

    if (process_ext == NULL || process->space.ops == NULL)
        return KPROC_ERR_INVALID;
    slot = user_process_slot_index(process_ext);
    if (slot < 0)
        return KPROC_ERR_INVALID;
    ext = &g_exts[slot];
    ext->base.domain = KT_TASK_DOMAIN_UTHREAD;
    ext->base.ops = &g_user_ext_ops;
    ext->base.flags = 0U;
    ext->process = process_ext;

    attr = (struct kt_task_attr){ 0 };
    attr.cpu = 0U;
    attr.pinned = true;
    attr.policy = KT_TASK_SCHED_NORMAL;
    attr.rt_priority = 0U;
    task = kt_task_create_with_ext(user_task_entry, process_ext, &attr,
                                   &ext->base, "user-task");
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

static enum kproc_status user_process_host_fork(
    struct kproc_process *parent, struct kproc_process *child,
    const struct kproc_fork_args *args)
{
    struct user_process *parent_ext = user_process_from_proc(parent);
    struct user_process *child_ext;
    struct user_ext *child_uext;
    int slot;

    if (parent_ext == NULL || child == NULL || args == NULL ||
        args->frame == NULL)
        return KPROC_ERR_INVALID;
    slot = user_process_alloc_slot();
    if (slot < 0)
        return KPROC_ERR_NOMEM;
    child_ext = &g_processes[slot];
    child_uext = &g_exts[slot];
    child_ext->proc = child;
    child->host = child_ext;
    child_ext->policy = parent_ext->policy;
    child_ext->policy.pdeathsig = 0U;
    child_ext->policy.robust_list = 0U;
    child_ext->policy.start_time_ns = kt_time_now_ns();
    ramfs_fd_table_copy(child_ext->fds, parent_ext->fds);
    child_ext->signal = parent_ext->signal;
    child_ext->signal.pending = 0U;
    for (uint32_t i = 0U; i < KS_NSIG; i++)
        child_ext->signal.pending_tid[i] = 0U;
    child_ext->signal.altstack_sp = 0U;
    child_ext->signal.altstack_size = 0U;
    child_ext->signal.frame_sp = 0U;
    child_ext->signal.restart_syscall_nr = 0U;
    child_ext->signal.restart_rip = 0U;
    child_ext->signal_mask = parent_ext->signal_mask;
    child_ext->signal_saved_mask = 0U;
    child_ext->signal.blocked = child_ext->signal_mask;
    child_ext->signal.saved_blocked = 0U;
    child_ext->ctid_ptr = (args->flags & CLONE_CHILD_CLEARTID) != 0U
                              ? args->child_tidptr
                              : 0U;
    if ((args->flags & CLONE_SETTLS) != 0U)
        child->fs_base = args->tls;
    child_uext->start_frame = *(struct trap_frame *)args->frame;
    child_uext->start_frame.rax = 0U;
    if ((args->flags & CLONE_PARENT_SETTID) != 0U &&
        args->parent_tidptr != 0U) {
        uint32_t child_pid = child->pid;

        (void)kproc_space_copy_to_user(&parent->space, args->parent_tidptr,
                                       &child_pid, sizeof(child_pid));
    }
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
    ramfs_fd_table_close_cloexec(process_ext->fds);
    process_ext->policy.robust_list = 0U;
    for (uint32_t i = 0U; i < KS_NSIG; i++) {
        if (process_ext->signal.actions[i].handler != KS_SIG_IGN)
            process_ext->signal.actions[i] = (struct ks_host_sigaction){ 0 };
    }
    process_ext->signal.frame_sp = 0U;
    process_ext->signal.restart_syscall_nr = 0U;
    process_ext->signal.restart_rip = 0U;
    process_ext->signal_saved_mask = 0U;
    process_ext->signal.blocked = process_ext->signal_mask;
    process_ext->signal.saved_blocked = 0U;
    mykernel_set_fs_base(0U);
    if (table != NULL)
        mykernel_load_cr3(table->root_pa);
    *frame = (struct trap_frame){ 0 };
    frame->rip = process->entry;
    frame->rsp = process->rsp;
    frame->cs = 0x23U;
    frame->ss = 0x2BU;
    frame->rflags = 0x202U;
}

static void user_process_host_exit(struct kproc_process *process, int status,
                                   int exit_signal)
{
    struct user_process *process_ext = user_process_from_proc(process);

    (void)status;
    (void)exit_signal;
    if (process_ext == NULL)
        return;
    ramfs_fd_table_clear(process_ext->fds);
    user_process_notify_parent(process_ext);
    user_process_deliver_pdeathsig(process_ext);
    if (process_ext->ctid_ptr != 0U) {
        uint32_t zero = 0U;

        (void)kproc_space_copy_to_user(&process->space,
                                       process_ext->ctid_ptr, &zero,
                                       sizeof(zero));
    }
}

static void user_process_host_release(struct kproc_process *process)
{
    struct user_process *process_ext = user_process_from_proc(process);

    if (process_ext == NULL)
        return;
    ramfs_fd_table_clear(process_ext->fds);
    process->host = NULL;
    user_process_free_ext(process_ext);
}

static void user_process_host_switch(struct kproc_process *prev,
                                     struct kproc_process *next)
{
    struct user_process *next_ext = user_process_from_proc(next);
    struct kt_task *next_task = next != NULL ? (struct kt_task *)next->task_state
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
        tss_set_rsp0((uintptr_t)next_task->stack_high);
        g_syscall_kernel_rsp = next_task->stack_high;
        mykernel_set_fs_base(next->fs_base);
        ramfs_set_active_fds(next_ext->fds);
        next_root = table->root_pa;
    } else {
        next_root = km_host_virt_to_phys(kb_x86_64_boot_pml4);
        ramfs_set_active_fds(NULL);
    }
    mykernel_load_cr3(next_root);
}
