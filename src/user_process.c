/* Synchronous small-process fork/wait for the busybox shell. */
#include "user_process.h"

#include "context.h"
#include "idt.h"
#include "cpu.h"
#include "kb.h"
#include "km.h"
#include "syscall.h"
#include "tss.h"
#include "user_space.h"

#define CHILD_KSTACK_SIZE 16384U
#define CLONE_VM 0x00000100ULL
#define ECHILD 10
#define ENOMEM 12

extern void mykernel_enter_user_frame(struct trap_frame *frame,
                                      uint64_t root_pa, uint64_t kstack_top)
    __attribute__((noreturn));

static struct km_pgtable g_parent_table;
static struct km_pgtable g_child_table;
static struct trap_frame g_child_frame;
static struct mykernel_jmp_buf g_parent_ctx;
static uint8_t g_child_kstack[CHILD_KSTACK_SIZE] __attribute__((aligned(16)));

static bool g_child_running;
static int g_child_status;
static int g_pending_child_pid;
static int g_pending_child_status;

static uint32_t g_current_pid = 42U;
static uint32_t g_current_tid = 42U;
static uint32_t g_current_ppid = 1U;
static uint32_t g_next_pid = 43U;

static uint64_t g_parent_root_pa;
static uint64_t g_parent_syscall_rsp;
static uint64_t g_parent_tss_rsp;
static uint32_t g_parent_pid;
static uint32_t g_parent_tid;
static uint32_t g_parent_ppid;

uint32_t user_process_current_pid(void) { return g_current_pid; }
uint32_t user_process_current_tid(void) { return g_current_tid; }
uint32_t user_process_current_ppid(void) { return g_current_ppid; }
uint32_t user_process_process_count(void) { return g_child_running ? 2U : 1U; }

int user_process_fork(uint64_t flags, uint64_t child_stack, void *frame_ptr)
{
    struct trap_frame *frame = (struct trap_frame *)frame_ptr;
    uint32_t child_pid;
    uint64_t child_kstack_top;

    (void)child_stack;
    if (frame == NULL || g_child_running || (flags & CLONE_VM) != 0U)
        return -ENOMEM;
    g_parent_table = (struct km_pgtable){ 0 };
    g_child_table = (struct km_pgtable){ 0 };
    user_space_get_table(&g_parent_table);
    g_parent_root_pa = g_parent_table.root_pa;
    if (!user_space_clone(&g_child_table)) {
        if (g_child_table.root_pa != 0U)
            (void)user_space_destroy_clone(&g_child_table);
        return -ENOMEM;
    }

    g_child_frame = *frame;
    g_child_frame.rax = 0U;
    child_pid = g_next_pid++;
    g_parent_pid = g_current_pid;
    g_parent_tid = g_current_tid;
    g_parent_ppid = g_current_ppid;
    g_current_pid = child_pid;
    g_current_tid = child_pid;
    g_current_ppid = g_parent_pid;
    g_parent_syscall_rsp = g_syscall_kernel_rsp;
    g_parent_tss_rsp = tss_get_rsp0();
    child_kstack_top = (uint64_t)(uintptr_t)&g_child_kstack[CHILD_KSTACK_SIZE];
    g_syscall_kernel_rsp = child_kstack_top;
    tss_set_rsp0((uintptr_t)child_kstack_top);
    g_child_running = true;
    g_child_status = 0;
    user_space_set_table(&g_child_table);

    if (mykernel_setjmp(&g_parent_ctx) == 0) {
        mykernel_enter_user_frame(&g_child_frame, g_child_table.root_pa,
                                  child_kstack_top);
    }

    mykernel_load_cr3(g_parent_root_pa);
    user_space_set_table(&g_parent_table);
    g_current_pid = g_parent_pid;
    g_current_tid = g_parent_tid;
    g_current_ppid = g_parent_ppid;
    g_syscall_kernel_rsp = g_parent_syscall_rsp;
    tss_set_rsp0((uintptr_t)g_parent_tss_rsp);
    if (!user_space_destroy_clone(&g_child_table))
        kb_debug_puts("fork: child address space cleanup failed\n");
    g_child_running = false;
    g_pending_child_pid = (int)child_pid;
    g_pending_child_status = g_child_status;
    return (int)child_pid;
}

int user_process_wait_child(int pid, int options, int *exit_code,
                            uint64_t *utime_ns, uint64_t *stime_ns)
{
    int child;

    if (g_pending_child_pid == 0) {
        if ((options & 1) != 0)
            return 0;
        return -ECHILD;
    }
    if (pid > 0 && pid != g_pending_child_pid)
        return -ECHILD;
    child = g_pending_child_pid;
    if (exit_code != NULL)
        *exit_code = g_pending_child_status;
    if (utime_ns != NULL)
        *utime_ns = 0U;
    if (stime_ns != NULL)
        *stime_ns = 0U;
    g_pending_child_pid = 0;
    g_pending_child_status = 0;
    return child;
}

void user_process_exit(int status)
{
    if (g_child_running) {
        g_child_status = status;
        g_child_running = false;
        mykernel_longjmp(&g_parent_ctx, 1);
    }
    kb_debug_puts("ks: user exit status=");
    kb_debug_hex64((uint64_t)(uint32_t)status);
    kb_debug_puts("\n");
    kb_system_poweroff();
}
