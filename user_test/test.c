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

/* ── mount / umount2 test ────────────────────────────────────────── */

static void run_mount_test(void)
{
    static const char source[] = "/bin";
    static const char target[] = "/mnt";
    static const char fstype[] = "ramfs";
    static const char ext4[] = "ext4";
    static const char target_sh[] = "/mnt/sh";
    static const char ok[] = "mount-ok\n";
    static const char fail[] = "mount-failed\n";
    int fd;

    if (syscall5(165, (long)source, (long)target, (long)fstype,
                 0, 0) != 0)
        goto fail;
    if (syscall5(165, (long)source, (long)target, (long)fstype,
                 0, 0) != -16) /* already mounted */
        goto fail_umount;
    fd = (int)syscall3(2, (long)target_sh, 0, 0);
    if (fd < 0)
        goto fail_umount;
    if (syscall2(166, (long)target, 0) != -16) /* busy */
        goto fail_close;
    if (syscall1(3, fd) != 0)
        goto fail_umount;
    if (syscall2(166, (long)target, 0) != 0)
        goto fail;
    if (syscall3(2, (long)target_sh, 0, 0) != -2) /* ENOENT */
        goto fail;
    if (syscall5(165, (long)source, (long)target, (long)ext4,
                 0, 0) != -19) /* ENODEV */
        goto fail;
    if (syscall5(165, (long)source, (long)target, (long)fstype,
                 0x1000, 0) != -22) /* unsupported flags */
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close:
    (void)syscall1(3, fd);
fail_umount:
    (void)syscall2(166, (long)target, 0);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── futex test ──────────────────────────────────────────────────── */

static void run_futex_test(void)
{
    static const char ok[] = "futex-ok\n";
    static const char fail[] = "futex-failed\n";
    volatile unsigned int word = 0U;
    struct timespec timeout;
    struct timespec delay;
    int status = 0;
    long pid;
    long rc;

    if (syscall4(202, (long)&word, 0, 1, 0) != -11) /* EAGAIN */
        goto fail;
    if (syscall3(202, (long)&word, 1, 1) != 0) /* no waiters */
        goto fail;
    timeout.tv_sec = 0;
    timeout.tv_nsec = 1000000; /* 1 ms */
    if (syscall4(202, (long)&word, 0, 0, (long)&timeout) != -110)
        goto fail; /* ETIMEDOUT */

    pid = syscall0(57);
    if (pid == 0) {
        delay.tv_sec = 0;
        delay.tv_nsec = 50000000; /* 50 ms */
        (void)syscall2(35, (long)&delay, 0);
        (void)syscall3(202, (long)&word, 1, 1);
        exit_now(0);
    }
    if (pid < 0)
        goto fail;
    timeout.tv_sec = 1;
    timeout.tv_nsec = 0;
    rc = syscall4(202, (long)&word, 0, 0, (long)&timeout);
    if (rc != 0)
        goto fail;
    if (syscall4(61, pid, (long)&status, 0, 0) != pid)
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── mm test ─────────────────────────────────────────────────────── */

static void run_mm_test(void)
{
    static const char hello[] = "/hello";
    static const char expected[] = "hello from rootfs\n";
    static const char ok[] = "mm-ok\n";
    static const char fail[] = "mm-failed\n";
    unsigned long brk0;
    unsigned long brk1;
    unsigned long page;
    unsigned long file_page;
    unsigned long moved;
    unsigned long shrunk;
    unsigned long info[16];
    unsigned char *mem;
    unsigned char *file_mem;
    int fd;

    for (int i = 0; i < 16; i++)
        info[i] = 0U;
    if (syscall1(99, (long)info) != 0) /* sysinfo */
        goto fail;
    if (info[4] == 0U) /* totalram */
        goto fail;
    brk0 = (unsigned long)syscall1(12, 0);
    if (brk0 == 0)
        goto fail;
    brk1 = (unsigned long)syscall1(12, (long)(brk0 + 4096U));
    if (brk1 != brk0 + 4096U)
        goto fail;
    *(volatile unsigned char *)brk0 = 0x5AU;
    if (*(volatile unsigned char *)brk0 != 0x5AU)
        goto fail;
    if ((unsigned long)syscall1(12, (long)brk0) != brk0)
        goto fail;

    page = (unsigned long)syscall6(9, 0, 4096, 3, 0x22, -1, 0);
    if ((long)page < 0)
        goto fail;
    mem = (unsigned char *)page;
    mem[0] = 0x11U;
    mem[4095] = 0x22U;
    if (mem[0] != 0x11U || mem[4095] != 0x22U)
        goto fail;
    if (syscall3(10, (long)page, 4096, 1) != 0) /* mprotect PROT_READ */
        goto fail;
    if (mem[0] != 0x11U || mem[4095] != 0x22U)
        goto fail;
    if (syscall3(10, (long)page, 4096, 3) != 0)
        goto fail;
    if (mem[0] != 0x11U || mem[4095] != 0x22U)
        goto fail;
    if (syscall3(10, (long)page, 4096, 0) != 0) /* mprotect PROT_NONE */
        goto fail;
    if (syscall3(10, (long)page, 4096, 3) != 0)
        goto fail;
    if (mem[0] != 0U || mem[4095] != 0U)
        goto fail;

    fd = (int)syscall3(2, (long)hello, 0, 0);
    if (fd < 0)
        goto fail;
    file_page = (unsigned long)syscall6(9, 0, 4096, 1, 2, fd, 0);
    if ((long)file_page < 0)
        goto fail_close_fd;
    file_mem = (unsigned char *)file_page;
    for (int i = 0; i < 18; i++) {
        if (file_mem[i] != (unsigned char)expected[i]) {
            (void)syscall2(11, (long)file_page, 4096);
            goto fail_close_fd;
        }
    }
    if (syscall2(11, (long)file_page, 4096) != 0)
        goto fail_close_fd;
    if (syscall1(3, fd) != 0)
        goto fail;

    page = (unsigned long)syscall6(9, 0, 4096, 3, 0x22, -1, 0);
    if ((long)page < 0)
        goto fail;
    mem = (unsigned char *)page;
    mem[0] = 0x33U;
    moved = (unsigned long)syscall5(25, (long)page, 4096, 8192, 1, 0);
    if ((long)moved < 0)
        goto fail;
    mem = (unsigned char *)moved;
    if (mem[0] != 0x33U)
        goto fail;
    mem[4096] = 0x44U;
    if (mem[4096] != 0x44U)
        goto fail;
    shrunk = (unsigned long)syscall5(25, (long)moved, 8192, 4096, 1, 0);
    if ((long)shrunk < 0)
        goto fail;
    mem = (unsigned char *)shrunk;
    if (mem[0] != 0x33U)
        goto fail;
    if (syscall2(11, (long)shrunk, 4096) != 0)
        goto fail;

    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close_fd:
    (void)syscall1(3, fd);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── pty test ────────────────────────────────────────────────────── */

static void run_pty_test(void)
{
    static const char master_path[] = "/dev/ptmx";
    static const char slave_path[] = "/dev/pts/0";
    static const char out_msg[] = "pty!";
    static const char in_msg[] = "back";
    static const char ok[] = "pty-ok\n";
    static const char fail[] = "pty-failed\n";
    char buf[8];
    unsigned char tio[64];
    unsigned short ws[4];
    int mfd;
    int sfd;

    mfd = (int)syscall3(2, (long)master_path, 2, 0); /* O_RDWR */
    if (mfd < 0)
        goto fail;
    sfd = (int)syscall3(2, (long)slave_path, 2, 0);
    if (sfd < 0)
        goto fail_close_m;
    if (syscall3(16, mfd, 0x5401, (long)tio) != 0) /* TCGETS */
        goto fail_close_s;
    if (*(unsigned int *)tio != 0x500U)
        goto fail_close_s;
    *(unsigned int *)tio = 0x1234U;
    if (syscall3(16, mfd, 0x5402, (long)tio) != 0) /* TCSETS */
        goto fail_close_s;
    if (syscall3(16, mfd, 0x5401, (long)tio) != 0)
        goto fail_close_s;
    if (*(unsigned int *)tio != 0x1234U)
        goto fail_close_s;
    if (syscall3(16, mfd, 0x5413, (long)ws) != 0) /* TIOCGWINSZ */
        goto fail_close_s;
    if (ws[0] != 24U || ws[1] != 80U)
        goto fail_close_s;
    ws[0] = 40U;
    ws[1] = 100U;
    if (syscall3(16, mfd, 0x5414, (long)ws) != 0) /* TIOCSWINSZ */
        goto fail_close_s;
    ws[0] = 0U;
    ws[1] = 0U;
    if (syscall3(16, mfd, 0x5413, (long)ws) != 0 ||
        ws[0] != 40U || ws[1] != 100U)
        goto fail_close_s;
    if (syscall3(1, mfd, (long)out_msg, 4) != 4)
        goto fail_close_s;
    if (syscall3(0, sfd, (long)buf, 8) != 4)
        goto fail_close_s;
    for (int i = 0; i < 4; i++) {
        if (buf[i] != out_msg[i])
            goto fail_close_s;
    }
    if (syscall3(1, sfd, (long)in_msg, 4) != 4)
        goto fail_close_s;
    if (syscall3(0, mfd, (long)buf, 8) != 4)
        goto fail_close_s;
    for (int i = 0; i < 4; i++) {
        if (buf[i] != in_msg[i])
            goto fail_close_s;
    }
    if (syscall1(3, sfd) != 0)
        goto fail_close_m;
    if (syscall1(3, mfd) != 0)
        goto fail;
    if (syscall3(2, (long)slave_path, 2, 0) != -2) /* ENOENT */
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close_s:
    (void)syscall1(3, sfd);
fail_close_m:
    (void)syscall1(3, mfd);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── pselect/ppoll/epoll_pwait signal mask test ──────────────────── */

static void run_sigmask_test(void)
{
    static const char ok[] = "sigmask-ok\n";
    static const char fail[] = "sigmask-failed\n";
    unsigned long mask = 1UL << 9; /* SIGUSR1 = 10 */
    const unsigned long zero_timeout[2] = { 0, 0 };
    char epoll_events[32];
    int epfd;

    if (syscall4(14, 0, (long)&mask, 0, 8) != 0) /* SIG_BLOCK */
        goto fail;
    if (syscall2(62, syscall0(39), 10) != 0) /* kill(getpid(), SIGUSR1) */
        goto fail;
    if (syscall6(270, 0, 0, 0, 0, (long)zero_timeout,
                 (long)&mask) != -4) /* pselect6 */
        goto fail;
    if (syscall4(271, 0, 0, (long)zero_timeout,
                 (long)&mask) != -4) /* ppoll */
        goto fail;
    epfd = (int)syscall1(291, 0); /* epoll_create1 */
    if (epfd < 0)
        goto fail;
    if (syscall6(281, epfd, (long)epoll_events, 2, 0, (long)&mask,
                 8) != -4) { /* epoll_pwait */
        (void)syscall1(3, epfd);
        goto fail;
    }
    if (syscall1(3, epfd) != 0)
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── eventfd and epoll test ──────────────────────────────────────── */

struct test_epoll_event {
    unsigned int events;
    unsigned long data;
} __attribute__((packed));

static void run_io_test(void)
{
    static const char ok[] = "io-ok\n";
    static const char fail[] = "io-failed\n";
    unsigned long value = 5U;
    unsigned long readback = 0U;
    struct test_epoll_event ctl;
    struct test_epoll_event events[2];
    int efd;
    int old_efd;
    int epfd;
    long rc;

    efd = (int)syscall2(290, 0, 0); /* eventfd2 */
    if (efd < 0)
        goto fail;
    if (syscall3(1, efd, (long)&value, 8) != 8)
        goto fail_close_efd;
    if (syscall3(0, efd, (long)&readback, 8) != 8 || readback != 5U)
        goto fail_close_efd;
    epfd = (int)syscall2(291, 0, 0); /* epoll_create1 */
    if (epfd < 0)
        goto fail_close_efd;
    ctl.events = 0x1U; /* EPOLLIN */
    ctl.data = 123U;
    rc = syscall5(233, epfd, 1, efd, (long)&ctl, 0); /* epoll_ctl ADD */
    if (rc != 0)
        goto fail_close_epfd;
    rc = syscall4(232, epfd, (long)events, 2, 0); /* epoll_pwait */
    if (rc != 0)
        goto fail_close_epfd;
    if (syscall3(1, efd, (long)&value, 8) != 8)
        goto fail_close_epfd;
    rc = syscall4(232, epfd, (long)events, 2, 0);
    if (rc != 1 || events[0].events != 0x1U || events[0].data != 123U)
        goto fail_close_epfd;
    old_efd = efd;
    if (syscall1(3, efd) != 0)
        goto fail_close_epfd;
    efd = (int)syscall2(290, 0, 0); /* eventfd2 reuses the fd */
    if (efd < 0 || efd != old_efd)
        goto fail_close_epfd;
    if (syscall3(1, efd, (long)&value, 8) != 8)
        goto fail_close_epfd;
    rc = syscall4(232, epfd, (long)events, 2, 0);
    if (rc != 0) /* stale epoll item must have been removed */
        goto fail_close_epfd;
    if (syscall1(3, epfd) != 0)
        goto fail_close_efd;
    if (syscall1(3, efd) != 0)
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close_epfd:
    (void)syscall1(3, epfd);
fail_close_efd:
    (void)syscall1(3, efd);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── metadata and read-only ramfs test ───────────────────────────── */

static void run_fsops_test(void)
{
    static const char hello[] = "/hello";
    static const char xpath[] = "/x";
    static const char ok[] = "fsops-ok\n";
    static const char fail[] = "fsops-failed\n";
    char fsbuf[256];
    char linkbuf[16];
    int fd;
    long rc;

    rc = syscall2(137, (long)hello, (long)fsbuf); /* statfs */
    if (rc != 0)
        goto fail;
    fd = (int)syscall3(2, (long)hello, 0, 0); /* open */
    if (fd < 0)
        goto fail;
    rc = syscall2(138, fd, (long)fsbuf); /* fstatfs */
    if (rc != 0)
        goto fail_close;
    if (syscall1(74, fd) != 0) /* fsync */
        goto fail_close;
    if (syscall1(75, fd) != 0) /* fdatasync */
        goto fail_close;
    if (syscall3(3, fd, 0, 0) != 0)
        goto fail;
    if (syscall2(87, (long)hello, 0) != -30) /* unlink EROFS */
        goto fail;
    if (syscall2(83, (long)xpath, 0755) != -30) /* mkdir EROFS */
        goto fail;
    if (syscall4(267, -100, (long)hello, (long)linkbuf,
                 sizeof(linkbuf)) != -22) /* not symlink */
        goto fail;
    if (syscall2(90, (long)hello, 0600) != -30) /* chmod EROFS */
        goto fail;
    if (syscall3(86, (long)hello, (long)xpath, 0) != -30) /* link EROFS */
        goto fail;
    if (syscall3(88, (long)hello, (long)xpath, 0) != -30) /* symlink EROFS */
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close:
    (void)syscall3(3, fd, 0, 0);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── cwd / dirfd path test ───────────────────────────────────────── */

static void run_cwd_test(void)
{
    static const char dev[] = "/dev";
    static const char bin[] = "/bin";
    static const char up[] = "../hello";
    static const char sh[] = "sh";
    static const char ok[] = "cwd-ok\n";
    static const char fail[] = "cwd-failed\n";
    char cwd[16];
    int dirfd;
    int fd;
    long rc;

    if (syscall3(80, (long)dev, 0, 0) != 0)
        goto fail;
    rc = syscall3(79, (long)cwd, sizeof(cwd), 0);
    if (rc != 5 || cwd[0] != '/' || cwd[1] != 'd' || cwd[2] != 'e' ||
        cwd[3] != 'v' || cwd[4] != '\0')
        goto fail;
    fd = (int)syscall3(257, -100, (long)up, 0);
    if (fd < 0)
        goto fail;
    if (syscall3(3, fd, 0, 0) != 0)
        goto fail;
    dirfd = (int)syscall3(2, (long)bin, 0, 0);
    if (dirfd < 0)
        goto fail;
    fd = (int)syscall3(257, dirfd, (long)sh, 0);
    if (fd < 0)
        goto fail_close_dir;
    if (syscall3(3, fd, 0, 0) != 0)
        goto fail_close_dir;
    if (syscall3(3, dirfd, 0, 0) != 0)
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close_dir:
    (void)syscall3(3, dirfd, 0, 0);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── pipe2 test ──────────────────────────────────────────────────── */

static void run_pipe_test(void)
{
    static const char msg[] = "pipe!";
    static const char ok[] = "pipe-ok\n";
    static const char fail[] = "pipe-failed\n";
    int fds[2];
    char buf[8];
    long rc;

    rc = syscall3(293, (long)fds, 0, 0);
    if (rc != 0)
        goto fail;
    if (syscall3(1, fds[1], (long)msg, 5) != 5)
        goto fail_close;
    if (syscall3(0, fds[0], (long)buf, sizeof(buf)) != 5)
        goto fail_close;
    for (int i = 0; i < 5; i++) {
        if (buf[i] != msg[i])
            goto fail_close;
    }
    if (syscall3(3, fds[1], 0, 0) != 0)
        goto fail_close;
    if (syscall3(0, fds[0], (long)buf, sizeof(buf)) != 0)
        goto fail_close;
    if (syscall3(3, fds[0], 0, 0) != 0)
        goto fail;

    rc = syscall3(293, (long)fds, 0x800, 0); /* O_NONBLOCK */
    if (rc != 0)
        goto fail;
    if (syscall3(0, fds[0], (long)buf, 1) != -11) /* EAGAIN */
        goto fail_close;
    if (syscall3(3, fds[0], 0, 0) != 0)
        goto fail_close;
    if (syscall3(3, fds[1], 0, 0) != 0)
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);

fail_close:
    (void)syscall3(3, fds[0], 0, 0);
    (void)syscall3(3, fds[1], 0, 0);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── RLIMIT_NOFILE test ──────────────────────────────────────────── */

struct test_rlimit {
    unsigned long cur;
    unsigned long max;
};

static void run_rlimit_test(void)
{
    static const char path[] = "/hello";
    static const char ok[] = "rlimit-nofile-ok\n";
    static const char fail[] = "rlimit-nofile-failed\n";
    struct test_rlimit limit;
    long rc;

    limit.cur = 3;
    limit.max = 3;
    rc = syscall2(160, 7, (long)&limit);
    if (rc != 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    rc = syscall3(2, (long)path, 0, 0);
    if (rc != -24) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);
}

/* ── TTY ioctl pgrp/session test ─────────────────────────────────── */

static void run_ttyioctl_test(void)
{
    static const char ok[] = "ttyioctl-ok\n";
    static const char fail[] = "ttyioctl-failed\n";
    int pgrp = 1234;
    int out = 0;
    long rc;

    rc = syscall3(16, 1, 0x5410, (long)&pgrp); /* TIOCSPGRP */
    if (rc != 0)
        goto fail;
    rc = syscall3(16, 1, 0x540f, (long)&out); /* TIOCGPGRP */
    if (rc != 0 || out != 1234)
        goto fail;
    if (syscall3(16, 1, 0x540e, 0) != 0) /* TIOCSCTTY */
        goto fail;
    if (syscall3(16, 1, 0x5422, 0) != 0) /* TIOCNOTTY */
        goto fail;
    if (syscall3(16, 1, 0x540f, 0) != -14) /* EFAULT */
        goto fail;
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);
fail:
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── /proc/self/exe image tracking test ──────────────────────────── */

static void run_self_ok(void)
{
    static const char ok[] = "self-exec-ok\n";

    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);
}

static void run_self_exec_test(void)
{
    static const char path[] = "/proc/self/exe";
    static const char name[] = "/bin/usertest";
    static const char mode[] = "self-ok";
    static const char fail[] = "self-exec-failed\n";
    char *args[3];
    char *envp[1];

    args[0] = (char *)name;
    args[1] = (char *)mode;
    args[2] = 0;
    envp[0] = 0;
    (void)syscall3(59, (long)path, (long)args, (long)envp);
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── multiple-child wait4(-1) test ───────────────────────────────── */

static void run_waitmany_test(void)
{
    static const char ok[] = "waitmany-ok\n";
    static const char fail[] = "waitmany-failed\n";
    struct timespec delay;
    int status = 0;
    long first = syscall0(57);
    long second;
    long r1;
    long r2;

    if (first == 0)
        exit_now(0);
    second = syscall0(57);
    if (second == 0) {
        delay.tv_sec = 1;
        delay.tv_nsec = 0;
        (void)syscall2(35, (long)&delay, 0);
        exit_now(0);
    }
    if (first < 0 || second < 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    r1 = syscall4(61, -1, (long)&status, 0, 0);
    r2 = syscall4(61, -1, (long)&status, 0, 0);
    if (r1 > 0 && r2 > 0 && r1 != r2) {
        write_text(ok, sizeof(ok) - 1U);
        exit_now(0);
    }
    write_text(fail, sizeof(fail) - 1U);
    exit_now(1);
}

/* ── FD_CLOEXEC test ─────────────────────────────────────────────── */

static void format_long(long value, char *out)
{
    char tmp[24];
    int n = 0;
    int i = 0;

    if (value == 0) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    if (value < 0) {
        out[i++] = '-';
        value = -value;
    }
    while (value > 0) {
        tmp[n++] = (char)('0' + (int)(value % 10));
        value /= 10;
    }
    while (n > 0)
        out[i++] = tmp[--n];
    out[i] = '\0';
}

static long parse_long(const char *text)
{
    long value = 0;
    int negative = 0;

    if (*text == '-') {
        negative = 1;
        text++;
    }
    while (*text >= '0' && *text <= '9') {
        value = value * 10 + (long)(*text - '0');
        text++;
    }
    return negative ? -value : value;
}

static void run_cloexec_child(const char *fd1_text, const char *fd2_text,
                              const char *dup_text)
{
    static const char ok[] = "cloexec-ok\n";
    static const char fail[] = "cloexec-failed\n";
    char c = 0;
    long fd1 = parse_long(fd1_text);
    long fd2 = parse_long(fd2_text);
    long dupfd = parse_long(dup_text);

    if (syscall3(0, fd1, (long)&c, 1) != -9) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    if (syscall3(0, dupfd, (long)&c, 1) != -9) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    if (syscall3(0, fd2, (long)&c, 1) != 1 || c != 'h') {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    write_text(ok, sizeof(ok) - 1U);
    exit_now(0);
}

static void run_cloexec_test(void)
{
    static const char path[] = "/hello";
    static const char usertest[] = "/bin/usertest";
    static const char child_mode[] = "cloexec-child";
    static const char fail[] = "cloexec-failed\n";
    char fd1_text[24];
    char fd2_text[24];
    char dup_text[24];
    char c;
    long fd1;
    long fd2;
    long dupfd;
    long pid;
    int status = 0;
    char *child_argv[6];
    char *child_envp[1];
    int target;

    fd1 = syscall3(2, (long)path, 0x80000, 0); /* O_CLOEXEC */
    fd2 = syscall3(2, (long)path, 0, 0);
    if (fd1 < 0 || fd2 < 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    if (syscall3(72, fd1, 1, 0) != 1 ||
        syscall3(72, fd1, 2, 0) != 0 ||
        syscall3(72, fd1, 1, 0) != 0 ||
        syscall3(72, fd1, 2, 1) != 0 ||
        syscall3(72, fd1, 1, 0) != 1 ||
        syscall3(72, fd2, 1, 0) != 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    target = -1;
    for (int i = 14; i >= 3; i--) {
        if (i != fd1 && i != fd2) {
            target = i;
            break;
        }
    }
    if (target < 0 ||
        syscall3(292, fd2, fd2, 0) != -22 ||
        syscall3(292, fd2, target, 0x100) != -22 ||
        syscall3(292, fd2, target, 0x80000) != target ||
        syscall3(72, target, 1, 0) != 1) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    dupfd = target;
    format_long(fd1, fd1_text);
    format_long(fd2, fd2_text);
    format_long(dupfd, dup_text);
    child_argv[0] = (char *)usertest;
    child_argv[1] = (char *)child_mode;
    child_argv[2] = fd1_text;
    child_argv[3] = fd2_text;
    child_argv[4] = dup_text;
    child_argv[5] = 0;
    child_envp[0] = 0;
    pid = syscall0(57);
    if (pid == 0) {
        (void)syscall3(59, (long)usertest, (long)child_argv,
                        (long)child_envp);
        exit_now(1);
    }
    if (pid < 0) {
        write_text(fail, sizeof(fail) - 1U);
        exit_now(1);
    }
    (void)syscall4(61, pid, (long)&status, 0, 0);
    (void)c;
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
    else if (argc > 4 && string_equal(argv[1], "cloexec-child"))
        run_cloexec_child(argv[2], argv[3], argv[4]);
    else if (argc > 1 && string_equal(argv[1], "cloexec"))
        run_cloexec_test();
    else if (argc > 1 && string_equal(argv[1], "waitmany"))
        run_waitmany_test();
    else if (argc > 1 && string_equal(argv[1], "self"))
        run_self_exec_test();
    else if (argc > 1 && string_equal(argv[1], "ttyioctl"))
        run_ttyioctl_test();
    else if (argc > 1 && string_equal(argv[1], "rlimit"))
        run_rlimit_test();
    else if (argc > 1 && string_equal(argv[1], "pipe"))
        run_pipe_test();
    else if (argc > 1 && string_equal(argv[1], "cwd"))
        run_cwd_test();
    else if (argc > 1 && string_equal(argv[1], "fsops"))
        run_fsops_test();
    else if (argc > 1 && string_equal(argv[1], "io"))
        run_io_test();
    else if (argc > 1 && string_equal(argv[1], "sigmask"))
        run_sigmask_test();
    else if (argc > 1 && string_equal(argv[1], "pty"))
        run_pty_test();
    else if (argc > 1 && string_equal(argv[1], "mm"))
        run_mm_test();
    else if (argc > 1 && string_equal(argv[1], "futex"))
        run_futex_test();
    else if (argc > 1 && string_equal(argv[1], "mount"))
        run_mount_test();
    else if (argc > 1 && string_equal(argv[1], "self-ok"))
        run_self_ok();
    else
        run_pdeath_test();
    return 0;
}
