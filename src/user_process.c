/* kt task_ext-backed user process state and user-task context switching. */
#include "user_process.h"

#include "ks_shim.h"
#include "ks.h"

#include "cpu.h"
#include "elf_loader.h"
#include "idt.h"
#include "kb.h"
#include "km.h"
#include "kt.h"
#include "ramfs.h"
#include "syscall.h"
#include "tss.h"
#include "user_loader.h"
#include "user_memory.h"
#include "user_stack.h"
#include "user_space.h"

extern void mykernel_enter_user_frame(struct trap_frame *frame,
                                      uint64_t root_pa, uint64_t kstack_top)
    __attribute__((noreturn));
extern char busybox_elf_start[];
extern char busybox_elf_end[];


#define USER_MAX_PROCESSES 8U
#define USER_MAX_GROUPS 32U
#define USER_STACK_PAGE_SIZE 4096U

struct user_process {
    struct km_pgtable table;
    uint64_t fs_base;
    uint64_t brk_current;
    uint64_t map_next;
    char cwd[USER_CWD_MAX];
    uint32_t pid;
    uint32_t ppid;
    uint32_t uid;
    uint32_t euid;
    uint32_t gid;
    uint32_t egid;
    uint32_t pgid;
    uint32_t sid;
    uint32_t ngroups;
    uint32_t groups[USER_MAX_GROUPS];
    struct ks_host_task_policy policy;
    struct ks_host_signal_state signal;
    struct ramfs_fd fds[RAMFS_MAX_FDS];
    uint64_t signal_mask;
    uint64_t signal_saved_mask;
    bool used;
    bool exited;
    struct kt_task_handle self_handle;
    uint64_t ctid_ptr;
    int exit_signal;
    const uint8_t *image;
    uint64_t image_size;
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

struct ks_host_task_policy *user_process_task_policy(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? &process->policy : NULL;
}

const char *user_process_current_cwd(void)
{
    struct user_process *process = user_process_current();

    if (process == NULL || process->cwd[0] == '\0')
        return "/";
    return process->cwd;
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
                process->cwd[j] = path[j];
            return 0;
        }
    }
    return -ENAMETOOLONG;
}

uint64_t user_process_brk_current(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->brk_current : USER_BRK_BASE;
}

void user_process_set_brk_current(uint64_t value)
{
    struct user_process *process = user_process_current();

    if (process != NULL)
        process->brk_current = value;
}

uint64_t user_process_map_next(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->map_next : USER_MAP_BASE;
}

void user_process_set_map_next(uint64_t value)
{
    struct user_process *process = user_process_current();

    if (process != NULL)
        process->map_next = value;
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

        if (!user_space_copy_from_user(&value,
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
        if (!user_space_copy_from_user(&value,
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
    process->brk_current = USER_BRK_BASE;
    process->map_next = USER_MAP_BASE;
    process->cwd[0] = '/';
    process->cwd[1] = '\0';
    process->pid = 0U;
    process->ppid = 1U;
    process->used = true;
    process->exited = false;
    process->image = (const uint8_t *)busybox_elf_start;
    process->image_size = (uint64_t)(busybox_elf_end - busybox_elf_start);
    ramfs_fd_table_init(process->fds);

    ext->base.domain = KT_TASK_DOMAIN_UTHREAD;
    ext->base.ops = &g_user_ext_ops;
    ext->base.flags = 0U;
    ext->process = process;
    user_process_policy_defaults(&process->policy);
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
    process->pgid = process->pid;
    process->sid = process->pid;
    if (!kt_task_handle_from_task(task, &handle))
        return -1;
    process->self_handle = handle;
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

static struct user_process *user_process_alloc_slot(void)
{
    for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
        if (!g_processes[i].used)
            return &g_processes[i];
    }
    return NULL;
}

static int user_process_slot_index(const struct user_process *process)
{
    if (process == NULL)
        return -1;
    return (int)(process - g_processes);
}

int user_process_clone_current(uint64_t flags, uint64_t child_stack,
                               uint64_t parent_tidptr, uint64_t tls,
                               uint64_t child_tidptr, void *frame_ptr)
{
    struct user_process *parent = user_process_current();
    struct user_process *child;
    struct user_ext *child_ext;
    struct kt_task *task;
    struct kt_task_handle handle;
    struct kt_task_attr attr;
    struct trap_frame *parent_frame = (struct trap_frame *)frame_ptr;
    int slot;

    if (parent == NULL || parent_frame == NULL)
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

    child = user_process_alloc_slot();
    if (child == NULL)
        return -EAGAIN;
    slot = user_process_slot_index(child);
    child_ext = &g_exts[slot];
    *child = (struct user_process){ 0 };
    *child_ext = (struct user_ext){ 0 };
    child->used = true;
    child->ppid = parent->pid;
    child->uid = parent->uid;
    child->euid = parent->euid;
    child->gid = parent->gid;
    child->egid = parent->egid;
    child->pgid = parent->pgid;
    child->sid = parent->sid;
    child->ngroups = parent->ngroups;
    child->policy = parent->policy;
    child->policy.pdeathsig = 0U;
    child->policy.robust_list = 0U;
    child->policy.start_time_ns = kt_time_now_ns();
    ramfs_fd_table_copy(child->fds, parent->fds);
    child->signal = parent->signal;
    child->signal.pending = 0U;
    for (uint32_t i = 0U; i < KS_NSIG; i++)
        child->signal.pending_tid[i] = 0U;
    /* The alternate signal stack is per task and is not inherited by fork. */
    child->signal.altstack_sp = 0U;
    child->signal.altstack_size = 0U;
    child->signal.frame_sp = 0U;
    child->signal.restart_syscall_nr = 0U;
    child->signal.restart_rip = 0U;
    child->signal_mask = parent->signal_mask;
    child->signal_saved_mask = 0U;
    child->signal.blocked = child->signal_mask;
    child->signal.saved_blocked = 0U;
    child->fs_base = (flags & CLONE_SETTLS) != 0U ? tls : parent->fs_base;
    child->brk_current = parent->brk_current;
    child->map_next = parent->map_next;
    for (uint32_t i = 0U; i < parent->ngroups; i++)
        child->groups[i] = parent->groups[i];
    for (uint32_t i = 0U; i < USER_CWD_MAX; i++) {
        child->cwd[i] = parent->cwd[i];
        if (parent->cwd[i] == '\0')
            break;
    }
    child->ctid_ptr = (flags & CLONE_CHILD_CLEARTID) != 0U ? child_tidptr : 0U;
    child->image = parent->image;
    child->image_size = parent->image_size;
    if (!user_space_clone(&child->table)) {
        if (child->table.root_pa != 0U)
            (void)user_space_destroy_clone(&child->table);
        ramfs_fd_table_clear(child->fds);
        *child = (struct user_process){ 0 };
        return -ENOMEM;
    }

    child_ext->base.domain = KT_TASK_DOMAIN_UTHREAD;
    child_ext->base.ops = &g_user_ext_ops;
    child_ext->process = child;
    child_ext->start_frame = *parent_frame;
    child_ext->start_frame.rax = 0U;

    attr = (struct kt_task_attr){ 0 };
    attr.cpu = 0U;
    attr.pinned = true;
    attr.policy = KT_TASK_SCHED_NORMAL;
    attr.rt_priority = 0U;
    task = kt_task_create_with_ext(user_task_entry, child, &attr,
                                   &child_ext->base, "user-child");
    if (task == NULL) {
        (void)user_space_destroy_clone(&child->table);
        ramfs_fd_table_clear(child->fds);
        *child = (struct user_process){ 0 };
        *child_ext = (struct user_ext){ 0 };
        return -EAGAIN;
    }
    child->pid = task->id;
    if (!kt_task_handle_from_task(task, &handle) ||
        !kt_task_handle_set_affinity(handle, 0U) ||
        !kt_task_handle_set_weight(handle, KT_SCHED_WEIGHT_DEFAULT) ||
        !kt_task_handle_enqueue(handle)) {
        (void)user_space_destroy_clone(&child->table);
        ramfs_fd_table_clear(child->fds);
        *child = (struct user_process){ 0 };
        *child_ext = (struct user_ext){ 0 };
        return -EAGAIN;
    }
    if ((flags & CLONE_PARENT_SETTID) != 0U && parent_tidptr != 0U) {
        uint32_t child_pid = child->pid;

        (void)user_space_copy_to_user((void *)(uintptr_t)parent_tidptr,
                                      &child_pid, sizeof(child_pid));
    }
    child->self_handle = handle;
    return (int)child->pid;
}

static bool user_process_wait_matches(const struct user_process *parent,
                                      const struct user_process *child, int pid)
{
    if (!child->used || child == parent || child->ppid != parent->pid)
        return false;
    if (pid > 0)
        return child->pid == (uint32_t)pid;
    if (pid == 0)
        return child->pgid == parent->pgid;
    if (pid < -1)
        return child->pgid == (uint32_t)(-(int64_t)pid);
    return true;
}

int user_process_wait_child(int pid, int options, int *exit_code,
                            int *exit_signal, uint64_t *utime_ns,
                            uint64_t *stime_ns)
{
    struct user_process *parent = user_process_current();
    uint64_t irq_flags;
    int status = 0;
    int child_pid;
    int child_exit_signal = 0;

    if (parent == NULL)
        return -ECHILD;

    for (;;) {
        struct user_process *child = NULL;
        struct user_ext *child_ext;
        int child_slot = -1;
        bool have_matching = false;

        for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
            struct user_process *candidate = &g_processes[i];

            if (!user_process_wait_matches(parent, candidate, pid))
                continue;
            have_matching = true;
            if (candidate->exited) {
                child = candidate;
                child_slot = (int)i;
                break;
            }
        }
        if (!have_matching)
            return -ECHILD;
        if (child == NULL) {
            if ((options & 1) != 0)
                return 0;
            /*
               wait4(2) can block until any matching child exits.  A child exit
               sends SIGCHLD and unblocks this task; rescan after every wakeup.
            */
            irq_flags = kt_port_irq_save();
            kt_port_irq_enable();
            kt_task_sleep_until_ns(UINT64_MAX);
            kt_port_irq_restore(irq_flags);
            continue;
        }
        child_ext = &g_exts[child_slot];
        irq_flags = kt_port_irq_save();
        kt_port_irq_enable();
        if (!kt_task_handle_join(child->self_handle, &status)) {
            kt_port_irq_restore(irq_flags);
            return -ECHILD;
        }
        kt_port_irq_restore(irq_flags);
        child_pid = (int)child->pid;
        child_exit_signal = child->exit_signal;
        (void)user_space_destroy_clone(&child->table);
        ramfs_fd_table_clear(child->fds);
        *child = (struct user_process){ 0 };
        *child_ext = (struct user_ext){ 0 };
        if (exit_code != NULL)
            *exit_code = status;
        if (exit_signal != NULL)
            *exit_signal = child_exit_signal;
        if (utime_ns != NULL)
            *utime_ns = 0U;
        if (stime_ns != NULL)
            *stime_ns = 0U;
        return child_pid;
    }
}

int user_process_exec_current(int dirfd, const char *path, uint64_t flags,
                              char *const argv[], char *const envp[],
                              void *frame_ptr)
{
    struct user_process *process = user_process_current();
    struct user_process *current;
    struct trap_frame *frame = (struct trap_frame *)frame_ptr;
    struct km_pgtable old_table;
    struct km_pgtable new_table;
    const uint8_t *image = NULL;
    uint64_t image_size = 0U;
    uint64_t entry = 0U;
    uint64_t phdr = 0U;
    uint64_t rsp = 0U;
    uint16_t phnum = 0U;

    (void)flags;
    current = process;
    if (current == NULL || frame == NULL || argv == NULL || envp == NULL ||
        path == NULL)
        return -EINVAL;
    if (user_path_is_proc_self(path)) {
        image = current->image;
        image_size = current->image_size;
    } else {
        int rc = ramfs_get_file_at(dirfd, path, &image, &image_size);

        if (rc < 0)
            return rc;
    }
    if (image == NULL || image_size == 0U)
        return -ENOEXEC;

    old_table = current->table;
    if (!user_space_create(&new_table))
        return -ENOMEM;

    /* Temporarily point the user-space helpers at the fresh table. */
    user_space_set_table(&new_table);
    if (!elf_load_user_image(image, (size_t)image_size,
                             &entry, &phdr, &phnum) ||
        !user_stack_build((const char *const *)argv,
                          (const char *const *)envp, entry, phdr, phnum,
                          &rsp)) {
        user_space_set_table(&old_table);
        (void)user_space_destroy_clone(&new_table);
        return -ENOEXEC;
    }

    current->table = new_table;
    current->image = image;
    current->image_size = image_size;
    ramfs_fd_table_close_cloexec(current->fds);
    current->fs_base = 0U;
    current->brk_current = USER_BRK_BASE;
    current->map_next = USER_MAP_BASE;
    current->policy.robust_list = 0U;
    current->exit_signal = 0;
    {
        for (uint32_t i = 0U; i < KS_NSIG; i++) {
            if (current->signal.actions[i].handler != KS_SIG_IGN)
                current->signal.actions[i] =
                    (struct ks_host_sigaction){ 0 };
        }
        current->signal.frame_sp = 0U;
        current->signal.restart_syscall_nr = 0U;
        current->signal.restart_rip = 0U;
        current->signal_saved_mask = 0U;
        current->signal.blocked = current->signal_mask;
        current->signal.saved_blocked = 0U;
    }
    mykernel_set_fs_base(0U);
    mykernel_load_cr3(new_table.root_pa);
    if (old_table.root_pa != 0U)
        (void)user_space_destroy_clone(&old_table);

    *frame = (struct trap_frame){ 0 };
    frame->rip = entry;
    frame->rsp = rsp;
    frame->cs = 0x23U;
    frame->ss = 0x2BU;
    frame->rflags = 0x202U;
    return 0;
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
        ramfs_set_active_fds(next_process->fds);
    } else {
        boot_root = km_host_virt_to_phys(kb_x86_64_boot_pml4);
        next_root = boot_root;
        ramfs_set_active_fds(NULL);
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

uint32_t user_process_current_uid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->uid : 0U;
}

uint32_t user_process_current_euid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->euid : 0U;
}

uint32_t user_process_current_gid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->gid : 0U;
}

uint32_t user_process_current_egid(void)
{
    struct user_process *process = user_process_current();

    return process != NULL ? process->egid : 0U;
}

int user_process_set_current_ids(uint32_t uid, uint32_t euid,
                                 uint32_t gid, uint32_t egid)
{
    struct user_process *process = user_process_current();

    if (process == NULL)
        return -ESRCH;
    process->uid = uid;
    process->euid = euid;
    process->gid = gid;
    process->egid = egid;
    return 0;
}

static struct user_process *user_process_find(uint32_t pid)
{
    if (pid == 0U)
        return user_process_current();
    for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
        if (g_processes[i].used && g_processes[i].pid == pid)
            return &g_processes[i];
    }
    return NULL;
}

struct ks_host_task_policy *user_process_task_policy_by_pid(
    int pid, uint32_t *uid, uint32_t *euid)
{
    struct user_process *process = user_process_find((uint32_t)pid);

    if (process == NULL)
        return NULL;
    if (uid != NULL)
        *uid = process->uid;
    if (euid != NULL)
        *euid = process->euid;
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
        if (pid > 0 && (uint32_t)pid != target->pid)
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
            pgid = current->pgid;
        else if (pid < -1)
            pgid = (uint32_t)(-(int64_t)pid);
        else
            return -ESRCH;
        for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
            if (!g_processes[i].used || g_processes[i].pgid != pgid)
                continue;
            user_process_signal_deliver_one(&g_processes[i], sig);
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
    for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
        if (g_processes[i].used && g_processes[i].pgid == pgid)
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
        target->pgid = (uint32_t)pgid;
    else if (pid != 0)
        target->pgid = (uint32_t)pid;
    else
        target->pgid = current->pid;
    return 0;
}

int user_process_getpgid(int pid, uint32_t *pgid)
{
    struct user_process *target = user_process_find((uint32_t)pid);

    if (target == NULL)
        return -ESRCH;
    if (pgid != NULL)
        *pgid = target->pgid;
    return 0;
}

int user_process_getsid(int pid, uint32_t *sid)
{
    struct user_process *target = user_process_find((uint32_t)pid);

    if (target == NULL)
        return -ESRCH;
    if (sid != NULL)
        *sid = target->sid;
    return 0;
}

int user_process_setsid(uint32_t *sid)
{
    struct user_process *current = user_process_current();

    if (current == NULL)
        return -ESRCH;
    if (user_process_group_exists(current->pid))
        return -EPERM;
    current->sid = current->pid;
    current->pgid = current->pid;
    if (sid != NULL)
        *sid = current->sid;
    return 0;
}

int user_process_getgroups(uint32_t *groups, uint32_t capacity,
                           uint32_t *count)
{
    struct user_process *current = user_process_current();

    if (current == NULL)
        return -ESRCH;
    if (capacity < current->ngroups)
        return -EINVAL;
    if (groups != NULL) {
        for (uint32_t i = 0U; i < current->ngroups; i++)
            groups[i] = current->groups[i];
    }
    if (count != NULL)
        *count = current->ngroups;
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
        current->groups[i] = groups[i];
    current->ngroups = count;
    return 0;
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

static void user_process_notify_parent(struct user_process *child)
{
    struct user_process *parent;

    if (child->ppid == 0U)
        return;
    parent = user_process_find(child->ppid);
    if (parent == NULL || parent->exited)
        return;
    user_process_signal_deliver_one(parent, (int)KS_SIGCHLD);
}

static void user_process_deliver_pdeathsig(struct user_process *parent)
{
    for (uint32_t i = 0U; i < USER_MAX_PROCESSES; i++) {
        struct user_process *child = &g_processes[i];
        uint32_t sig;

        if (!child->used || child->exited || child == parent ||
            child->ppid != parent->pid)
            continue;
        sig = child->policy.pdeathsig;
        if (sig == 0U || sig > KS_NSIG)
            continue;
        user_process_signal_deliver_one(child, (int)sig);
    }
}

static void user_process_exit_common(int status, int exit_signal)
{
    struct user_process *process = user_process_current();

    if (process == NULL)
        kt_task_exit(status);
    ramfs_fd_table_clear(process->fds);
    user_process_notify_parent(process);
    user_process_deliver_pdeathsig(process);
    if (process->ctid_ptr != 0U) {
        uint32_t zero = 0U;

        (void)user_space_copy_to_user((void *)(uintptr_t)process->ctid_ptr,
                                      &zero, sizeof(zero));
    }
    process->exit_signal = exit_signal;
    process->exited = true;
    kt_port_irq_enable();
    kt_task_exit(status);
    __builtin_unreachable();
}

void user_process_exit(int status)
{
    user_process_exit_common(status, 0);
}

void user_process_exit_signal(int sig)
{
    user_process_exit_common(128 + sig, sig);
}
