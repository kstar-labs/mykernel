/* Minimal AArch64 EL0 syscall smoke test for mykernel. */
typedef unsigned long u64;
typedef long i64;

static long syscall6(long n, long a1, long a2, long a3, long a4, long a5,
                     long a6)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a1;
    register long x1 __asm__("x1") = a2;
    register long x2 __asm__("x2") = a3;
    register long x3 __asm__("x3") = a4;
    register long x4 __asm__("x4") = a5;
    register long x5 __asm__("x5") = a6;

    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return x0;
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

static void write_text(const char *text, u64 length)
{
    (void)syscall3(64, 1, (long)text, (long)length);
}

static void exit_now(int status)
{
    (void)syscall1(94, status);
    for (;;) {
    }
}

struct kernel_sigaction {
    void (*handler)(int);
    u64 flags;
    void (*restorer)(void);
    u64 mask;
};

static volatile int g_signal_seen;

static void signal_handler(int sig)
{
    if (sig == 10)
        g_signal_seen = 1;
}

static void signal_restorer(void)
{
    register long x8 __asm__("x8") = 139;

    __asm__ volatile("svc #0" : : "r"(x8) : "memory");
    for (;;) {
    }
}

static int run_signal_test(void)
{
    struct kernel_sigaction act;
    long pid = syscall0(172);

    if (pid <= 0)
        return -1;
    act.handler = signal_handler;
    act.flags = 0x04000000U; /* SA_RESTORER */
    act.restorer = signal_restorer;
    act.mask = 0U;
    if (syscall4(134, 10, (long)&act, 0, 8) < 0)
        return -1;
    g_signal_seen = 0;
    if (syscall2(129, pid, 10) < 0)
        return -1;
    return g_signal_seen == 1 ? 0 : -1;
}

static int run_memory_test(void)
{
    static const char hello[] = "/hello";
    static const char expected[] = "hello from rootfs\n";
    unsigned long brk0;
    unsigned long brk1;
    unsigned long page;
    unsigned char *mem;
    int fd;
    char buf[18];

    brk0 = (unsigned long)syscall1(214, 0);
    if (brk0 == 0)
        return -1;
    brk1 = (unsigned long)syscall1(214, (long)(brk0 + 4096U));
    if (brk1 != brk0 + 4096U)
        return -1;
    *(volatile unsigned char *)brk0 = 0x5AU;
    if (*(volatile unsigned char *)brk0 != 0x5AU)
        return -1;
    if ((unsigned long)syscall1(214, (long)brk0) != brk0)
        return -1;

    page = (unsigned long)syscall6(222, 0, 4096, 3, 0x22, -1, 0);
    if ((long)page < 0)
        return -1;
    mem = (unsigned char *)page;
    mem[0] = 0x11U;
    mem[4095] = 0x22U;
    if (mem[0] != 0x11U || mem[4095] != 0x22U)
        return -1;
    if (syscall3(226, (long)page, 4096, 1) != 0)
        return -1;
    if (mem[0] != 0x11U || mem[4095] != 0x22U)
        return -1;
    if (syscall3(226, (long)page, 4096, 3) != 0)
        return -1;
    if (syscall3(226, (long)page, 4096, 0) != 0)
        return -1;
    if (syscall3(226, (long)page, 4096, 3) != 0)
        return -1;
    if (mem[0] != 0U || mem[4095] != 0U)
        return -1;

    fd = (int)syscall3(56, -100, (long)hello, 0);
    if (fd < 0)
        return -1;
    if (syscall3(63, fd, (long)buf, (long)sizeof(buf)) !=
        (long)sizeof(buf))
        return -1;
    if (syscall1(57, fd) != 0)
        return -1;
    for (unsigned long i = 0; i < sizeof(buf); i++) {
        if (buf[i] != expected[i])
            return -1;
    }
    if (syscall6(215, (long)page, 4096, 0, 0, 0, 0) != 0)
        return -1;
    return 0;
}

int user_test_main(int argc, char **argv)
{
    static const char ok[] = "aarch64-usertest-ok\n";
    static const char fail[] = "aarch64-usertest-failed\n";
    long pid;

    (void)argc;
    (void)argv;
    pid = syscall0(172);
    if (pid <= 0 || run_memory_test() != 0 || run_signal_test() != 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);
    return 0;
}
