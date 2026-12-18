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

static int string_equal(const char *left, const char *right)
{
    while (*left != '\0' && *left == *right) {
        left++;
        right++;
    }
    return *left == *right;
}

static void install_signal_handler(int signo, void (*handler)(int))
{
    struct kernel_sigaction act;

    act.handler = handler;
    act.flags = 0U;
    act.restorer = 0;
    act.mask = 0U;
    if (syscall4(13, signo, (long)&act, 0, 8) < 0) {
        static const char message[] = "sigaction-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
}

/* ── PR_SET_PDEATHSIG test ───────────────────────────────────────── */

static void pdeath_handler(int sig)
{
    static const char message[] = "pdeathsig-ok\n";

    (void)sig;
    write_text(message, sizeof(message) - 1U);
    exit_now(0);
}

static void child_pdeath_main(void)
{
    install_signal_handler(10, pdeath_handler);
    if (syscall5(157, 1, 10, 0, 0, 0) < 0) {
        static const char message[] = "prctl-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    for (;;) {
        __asm__ volatile("pause");
    }
}

static void run_pdeath_test(void)
{
    struct timespec delay;
    long pid = syscall0(57);

    if (pid == 0)
        child_pdeath_main();
    if (pid < 0) {
        static const char message[] = "fork-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    delay.tv_sec = 1;
    delay.tv_nsec = 0;
    (void)syscall2(35, (long)&delay, 0);
    exit_now(0);
}

/* ── nanosleep EINTR test ─────────────────────────────────────────── */

static volatile int g_sleep_signal;

static void sleep_handler(int sig)
{
    g_sleep_signal = sig;
}

static void child_sleep_main(void)
{
    struct timespec request;
    struct timespec remaining;

    install_signal_handler(10, sleep_handler);
    request.tv_sec = 5;
    request.tv_nsec = 0;
    remaining.tv_sec = -1;
    remaining.tv_nsec = -1;
    if (syscall2(35, (long)&request, (long)&remaining) != -4 ||
        g_sleep_signal != 10 ||
        (remaining.tv_sec <= 0 && remaining.tv_nsec <= 0)) {
        static const char message[] = "sleep-eintr-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    {
        static const char message[] = "sleep-eintr-ok\n";
        write_text(message, sizeof(message) - 1U);
    }
    exit_now(0);
}

static void run_sleep_test(void)
{
    struct timespec delay;
    int status = 0;
    long pid = syscall0(57);

    if (pid == 0)
        child_sleep_main();
    if (pid < 0) {
        static const char message[] = "fork-failed\n";
        write_text(message, sizeof(message) - 1U);
        exit_now(1);
    }
    delay.tv_sec = 1;
    delay.tv_nsec = 0;
    (void)syscall2(35, (long)&delay, 0);
    (void)syscall2(62, pid, 10);
    (void)syscall4(61, pid, (long)&status, 0, 0);
    exit_now(0);
}

/* ── fork-open-file-description sharing test ─────────────────────── */

static void run_ofd_test(void)
{
    static const char path[] = "/hello";
    static const char ok[] = "ofd-shared-ok\n";
    static const char fail[] = "ofd-shared-failed\n";
    char c = 0;
    int status = 0;
    long fd = syscall3(2, (long)path, 0, 0);
    long pid;

    if (fd < 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    pid = syscall0(57);
    if (pid == 0) {
        if (syscall3(0, fd, (long)&c, 1) != 1)
            exit_now(1);
        exit_now(0);
    }
    if (pid < 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    (void)syscall4(61, pid, (long)&status, 0, 0);
    if (syscall3(0, fd, (long)&c, 1) == 1 && c == 'e') {
        write_text(ok, sizeof(ok) - 1U);
        exit_now(0);
    }
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

int user_test_main(int argc, char **argv)
{
    if (argc > 1 && string_equal(argv[1], "sleep"))
        run_sleep_test();
    else if (argc > 1 && string_equal(argv[1], "ofd"))
        run_ofd_test();
    else
        run_pdeath_test();
    return 0;
}
