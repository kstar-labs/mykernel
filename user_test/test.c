/* Minimal freestanding user-mode syscall test harness. */
typedef unsigned long u64;
typedef long i64;

struct timespec {
    i64 tv_sec;
    i64 tv_nsec;
};

struct kernel_sigaction {
    void (*handler)(int);
    u64 flags;
    void (*restorer)(void);
    u64 mask;
};

static long syscall6(long n, long a1, long a2, long a3, long a4, long a5,
                     long a6)
{
    register long r10 __asm__("r10") = a4;
    register long r8 __asm__("r8") = a5;
    register long r9 __asm__("r9") = a6;
    long ret;

    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10),
                       "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

static long syscall0(long n)
{
    return syscall6(n, 0, 0, 0, 0, 0, 0);
}

static long syscall1(long n, long a1)
{
    return syscall6(n, a1, 0, 0, 0, 0, 0);
}

static long syscall2(long n, long a1, long a2)
{
    return syscall6(n, a1, a2, 0, 0, 0, 0);
}

static long syscall3(long n, long a1, long a2, long a3)
{
    return syscall6(n, a1, a2, a3, 0, 0, 0);
}

static long syscall4(long n, long a1, long a2, long a3, long a4)
{
    return syscall6(n, a1, a2, a3, a4, 0, 0);
}

static long syscall5(long n, long a1, long a2, long a3, long a4, long a5)
{
    return syscall6(n, a1, a2, a3, a4, a5, 0);
}

static void write_text(const char *text, u64 length)
{
    (void)syscall3(1, 1, (long)text, (long)length);
}

static void exit_now(int status)
{
    (void)syscall1(60, status);
    for (;;) {
    }
}

static void pdeath_handler(int sig)
{
    static const char message[] = "pdeathsig-ok\n";

    (void)sig;
    write_text(message, sizeof(message) - 1U);
    exit_now(0);
}

static void child_main(void)
{
    struct kernel_sigaction act;
    long rc;

    act.handler = pdeath_handler;
    act.flags = 0U;
    act.restorer = 0;
    act.mask = 0U;
    rc = syscall4(13, 10, (long)&act, 0, 8);
    if (rc < 0) {
        static const char message[] = "sigaction-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    rc = syscall5(157, 1, 10, 0, 0, 0);
    if (rc < 0) {
        static const char message[] = "prctl-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    for (;;) {
        __asm__ volatile("pause");
    }
}

int user_test_main(int argc, char **argv)
{
    struct timespec delay;
    long pid;

    (void)argc;
    (void)argv;
    pid = syscall0(57);
    if (pid == 0)
        child_main();
    if (pid < 0) {
        static const char message[] = "fork-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    delay.tv_sec = 1;
    delay.tv_nsec = 0;
    (void)syscall2(35, (long)&delay, 0);
    exit_now(0);
    return 0;
}
