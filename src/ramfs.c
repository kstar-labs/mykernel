/* Minimal read-only ramfs for the initial busybox root. */
#include "ramfs.h"

#include "kb.h"
#include "kt.h"
#include "serial.h"
#include "user_process.h"

#define RAMFS_PATH_MAX 128
#define RAMFS_MAX_PIPES 16U
#define RAMFS_MAX_EVENTFDS 16U
#define RAMFS_MAX_EPOLLS 8U
#define RAMFS_MAX_EPOLL_ITEMS 16U
#define RAMFS_MAX_PTYS 4U
#define RAMFS_MAX_MOUNTS 4U
#define RAMFS_PIPE_CAPACITY 4096U
#define RAMFS_EROFS 30
#define RAMFS_ENOENT 2
#define RAMFS_EISDIR 21
#define RAMFS_ENOTDIR 20
#define RAMFS_EBADF 9
#define RAMFS_ENAMETOOLONG 36
#define RAMFS_ESPIPE 29
#define RAMFS_EACCES 13
#define RAMFS_EINTR 4
#define RAMFS_EAGAIN 11
#define RAMFS_EINVAL 22
#define RAMFS_EPIPE 32
#define RAMFS_EBUSY 16
#define RAMFS_EEXIST 17
#define RAMFS_ENODEV 19
#define RAMFS_MS_RDONLY 1U
#define RAMFS_MS_SILENT 0x8000U
#define RAMFS_MS_MGC_VAL 0xC0ED0000U

extern char busybox_elf_start[];
extern char busybox_elf_end[];
extern char user_elf_start[];
extern char user_elf_end[];

enum ramfs_type {
    RAMFS_DIR = 1,
    RAMFS_FILE = 2,
    RAMFS_CHAR = 3,
};

struct ramfs_node {
    const char *path;
    enum ramfs_type type;
    const uint8_t *data;
    uint64_t size;
    uint64_t ino;
};

struct ramfs_pipe {
    uint8_t data[RAMFS_PIPE_CAPACITY];
    uint64_t head;
    uint64_t tail;
    uint64_t bytes;
    uint32_t readers;
    uint32_t writers;
    bool used;
};

struct ramfs_eventfd {
    uint64_t counter;
    bool semaphore;
    bool used;
};

struct ramfs_epoll_item {
    int fd;
    uint32_t events;
    uint64_t data;
};

struct ramfs_epoll {
    struct ramfs_epoll_item items[RAMFS_MAX_EPOLL_ITEMS];
    uint32_t count;
    bool used;
};

struct ramfs_pty_ring {
    uint8_t data[RAMFS_PIPE_CAPACITY];
    uint64_t head;
    uint64_t tail;
    uint64_t bytes;
};

struct ramfs_pty {
    struct ramfs_pty_ring m2s;
    struct ramfs_pty_ring s2m;
    struct ks_host_termios termios;
    struct ks_host_winsize winsize;
    uint32_t fg_pgid;
    uint32_t master_refs;
    uint32_t slave_refs;
    bool used;
};

struct ramfs_mount {
    char source[RAMFS_PATH_MAX];
    char target[RAMFS_PATH_MAX];
    bool used;
};

struct ramfs_ofd {
    const struct ramfs_node *node;
    struct ramfs_pipe *pipe;
    struct ramfs_eventfd *eventfd;
    struct ramfs_epoll *epoll;
    struct ramfs_pty *pty;
    uint64_t offset;
    int flags;
    uint32_t refs;
    bool used;
    bool pipe_write;
    bool pty_master;
};

static const char root_hello[] = "hello from rootfs\n";
static const char root_passwd[] = "root:x:0:0:root:/root:/bin/sh\n";
static const char root_group[] = "root:x:0:\n";

static bool strcmp_p(const char *a, const char *b);

static struct ramfs_node g_nodes[] = {
    { "/", RAMFS_DIR, NULL, 0U, 1U },
    { "/bin", RAMFS_DIR, NULL, 0U, 2U },
    { "/dev", RAMFS_DIR, NULL, 0U, 3U },
    { "/hello", RAMFS_FILE, (const uint8_t *)root_hello,
      sizeof(root_hello) - 1U, 4U },
    { "/bin/busybox", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 5U },
    { "/bin/sh", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 6U },
    { "/bin/cat", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 7U },
    { "/bin/echo", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 8U },
    { "/dev/console", RAMFS_CHAR, NULL, 0U, 9U },
    { "/bin/ls", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 10U },
    { "/dev/null", RAMFS_CHAR, NULL, 0U, 11U },
    { "/bin/usertest", RAMFS_FILE, (const uint8_t *)user_elf_start, 0U, 12U },
    { "/dev/ptmx", RAMFS_CHAR, NULL, 0U, 13U },
    { "/dev/pts", RAMFS_DIR, NULL, 0U, 14U },
    { "/dev/pts/0", RAMFS_CHAR, NULL, 0U, 15U },
    { "/dev/pts/1", RAMFS_CHAR, NULL, 0U, 16U },
    { "/dev/pts/2", RAMFS_CHAR, NULL, 0U, 17U },
    { "/dev/pts/3", RAMFS_CHAR, NULL, 0U, 18U },
    { "/mnt", RAMFS_DIR, NULL, 0U, 19U },
    { "/bin/[", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 20U },
    { "/bin/[[", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 21U },
    { "/bin/ash", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 22U },
    { "/bin/awk", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 23U },
    { "/bin/base64", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 24U },
    { "/bin/basename", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 25U },
    { "/bin/chmod", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 26U },
    { "/bin/chown", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 27U },
    { "/bin/clear", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 28U },
    { "/bin/cmp", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 29U },
    { "/bin/comm", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 30U },
    { "/bin/cp", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 31U },
    { "/bin/cut", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 32U },
    { "/bin/date", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 33U },
    { "/bin/dd", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 34U },
    { "/bin/diff", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 35U },
    { "/bin/dirname", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 36U },
    { "/bin/du", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 37U },
    { "/bin/env", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 38U },
    { "/bin/expr", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 39U },
    { "/bin/false", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 40U },
    { "/bin/find", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 41U },
    { "/bin/free", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 42U },
    { "/bin/grep", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 43U },
    { "/bin/gunzip", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 44U },
    { "/bin/gzip", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 45U },
    { "/bin/head", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 46U },
    { "/bin/hostname", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 47U },
    { "/bin/id", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 48U },
    { "/bin/ifconfig", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 49U },
    { "/bin/install", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 50U },
    { "/bin/ip", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 51U },
    { "/bin/kill", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 52U },
    { "/bin/less", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 53U },
    { "/bin/md5sum", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 54U },
    { "/bin/mkdir", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 55U },
    { "/bin/mktemp", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 56U },
    { "/bin/more", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 57U },
    { "/bin/mount", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 58U },
    { "/bin/mv", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 59U },
    { "/bin/nc", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 60U },
    { "/bin/od", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 61U },
    { "/bin/paste", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 62U },
    { "/bin/ping", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 63U },
    { "/bin/printenv", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 64U },
    { "/bin/printf", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 65U },
    { "/bin/ps", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 66U },
    { "/bin/pwd", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 67U },
    { "/bin/rm", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 68U },
    { "/bin/rmdir", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 69U },
    { "/bin/route", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 70U },
    { "/bin/sed", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 71U },
    { "/bin/seq", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 72U },
    { "/bin/sha256sum", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 73U },
    { "/bin/sleep", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 74U },
    { "/bin/sort", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 75U },
    { "/bin/stat", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 76U },
    { "/bin/stty", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 77U },
    { "/bin/sync", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 78U },
    { "/bin/tail", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 79U },
    { "/bin/tar", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 80U },
    { "/bin/tee", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 81U },
    { "/bin/test", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 82U },
    { "/bin/timeout", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 83U },
    { "/bin/touch", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 84U },
    { "/bin/tr", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 85U },
    { "/bin/true", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 86U },
    { "/bin/tty", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 87U },
    { "/bin/umount", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 88U },
    { "/bin/uname", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 89U },
    { "/bin/uniq", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 90U },
    { "/bin/uptime", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 91U },
    { "/bin/vi", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 92U },
    { "/bin/wc", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 93U },
    { "/bin/wget", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 94U },
    { "/bin/which", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 95U },
    { "/bin/whoami", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 96U },
    { "/bin/xargs", RAMFS_FILE, (const uint8_t *)busybox_elf_start, 0U, 97U },
    { "/etc", RAMFS_DIR, NULL, 0U, 98U },
    { "/etc/passwd", RAMFS_FILE, (const uint8_t *)root_passwd,
      sizeof(root_passwd) - 1U, 99U },
    { "/etc/group", RAMFS_FILE, (const uint8_t *)root_group,
      sizeof(root_group) - 1U, 100U },
};

static struct ramfs_fd g_boot_fds[RAMFS_MAX_FDS];
static struct ramfs_fd *g_active_fds;
static struct ramfs_ofd g_ofds[RAMFS_MAX_OFDS];
static struct ramfs_pipe g_pipes[RAMFS_MAX_PIPES];
static struct ramfs_eventfd g_eventfds[RAMFS_MAX_EVENTFDS];
static struct ramfs_epoll g_epolls[RAMFS_MAX_EPOLLS];
static struct ramfs_pty g_ptys[RAMFS_MAX_PTYS];
static struct ramfs_mount g_mounts[RAMFS_MAX_MOUNTS];

static struct ramfs_fd *ramfs_fds(void)
{
    return g_active_fds != NULL ? g_active_fds : g_boot_fds;
}

static struct ramfs_ofd *ramfs_ofd_alloc(const struct ramfs_node *node,
                                         int flags)
{
    for (uint32_t i = 0U; i < RAMFS_MAX_OFDS; i++) {
        if (g_ofds[i].used)
            continue;
        g_ofds[i] = (struct ramfs_ofd){ 0 };
        g_ofds[i].used = true;
        g_ofds[i].refs = 1U;
        g_ofds[i].node = node;
        g_ofds[i].flags = flags;
        return &g_ofds[i];
    }
    return NULL;
}

static void ramfs_ofd_get(struct ramfs_ofd *ofd)
{
    if (ofd != NULL && ofd->used)
        ofd->refs++;
}

static void ramfs_ofd_put(struct ramfs_ofd *ofd)
{
    if (ofd == NULL || !ofd->used)
        return;
    if (ofd->refs > 1U) {
        ofd->refs--;
        return;
    }
    if (ofd->pipe != NULL) {
        if (ofd->pipe_write) {
            if (ofd->pipe->writers > 0U)
                ofd->pipe->writers--;
        } else {
            if (ofd->pipe->readers > 0U)
                ofd->pipe->readers--;
        }
        if (ofd->pipe->readers == 0U && ofd->pipe->writers == 0U)
            ofd->pipe->used = false;
    }
    if (ofd->eventfd != NULL)
        ofd->eventfd->used = false;
    if (ofd->epoll != NULL)
        ofd->epoll->used = false;
    if (ofd->pty != NULL) {
        if (ofd->pty_master) {
            if (ofd->pty->master_refs > 0U)
                ofd->pty->master_refs--;
        } else {
            if (ofd->pty->slave_refs > 0U)
                ofd->pty->slave_refs--;
        }
        if (ofd->pty->master_refs == 0U && ofd->pty->slave_refs == 0U)
            ofd->pty->used = false;
    }
    *ofd = (struct ramfs_ofd){ 0 };
}

static struct ramfs_fd *ramfs_fd_slot(int fd)
{
    struct ramfs_fd *fds = ramfs_fds();

    if (fd < 0 || (uint32_t)fd >= RAMFS_MAX_FDS || !fds[fd].used)
        return NULL;
    return &fds[fd];
}

static struct ramfs_ofd *ramfs_get_ofd(int fd)
{
    struct ramfs_fd *entry = ramfs_fd_slot(fd);

    return entry != NULL ? entry->ofd : NULL;
}

static int ramfs_append_path(char *out, size_t capacity, size_t *len,
                             const char *src)
{
    while (*src != '\0') {
        if (*len + 1U >= capacity)
            return -RAMFS_ENAMETOOLONG;
        out[(*len)++] = *src++;
    }
    out[*len] = '\0';
    return 0;
}

static int ramfs_resolve_path(int dirfd, const char *path, char *out,
                              size_t capacity)
{
    char combined[RAMFS_PATH_MAX];
    const char *base = NULL;
    size_t combined_len = 0U;
    size_t component_start[RAMFS_PATH_MAX / 2U + 1U];
    size_t component_len[RAMFS_PATH_MAX / 2U + 1U];
    size_t component_count = 0U;
    size_t i;
    int rc;

    if (path == NULL || path[0] == '\0')
        return -RAMFS_ENOENT;
    if (path[0] != '/') {
        if (dirfd == KS_AT_FDCWD) {
            base = user_process_current_cwd();
        } else {
            struct ramfs_ofd *ofd = ramfs_get_ofd(dirfd);

            if (ofd == NULL)
                return -RAMFS_EBADF;
            if (ofd->pipe != NULL || ofd->node == NULL ||
                ofd->node->type != RAMFS_DIR)
                return -RAMFS_ENOTDIR;
            base = ofd->node->path;
        }
    }
    if (base != NULL) {
        if (base[0] == '\0')
            base = "/";
        rc = ramfs_append_path(combined, sizeof(combined), &combined_len, base);
        if (rc < 0)
            return rc;
        if (combined[combined_len - 1U] != '/') {
            rc = ramfs_append_path(combined, sizeof(combined), &combined_len,
                                   "/");
            if (rc < 0)
                return rc;
        }
    }
    rc = ramfs_append_path(combined, sizeof(combined), &combined_len, path);
    if (rc < 0)
        return rc;

    i = 0U;
    while (combined[i] != '\0') {
        size_t start;

        while (combined[i] == '/')
            i++;
        if (combined[i] == '\0')
            break;
        start = i;
        while (combined[i] != '\0' && combined[i] != '/')
            i++;
        if (i - start == 1U && combined[start] == '.')
            continue;
        if (i - start == 2U && combined[start] == '.' &&
            combined[start + 1U] == '.') {
            if (component_count > 0U)
                component_count--;
            continue;
        }
        if (component_count >=
            sizeof(component_start) / sizeof(component_start[0]))
            return -RAMFS_ENAMETOOLONG;
        component_start[component_count] = start;
        component_len[component_count] = i - start;
        component_count++;
    }
    if (capacity < 2U)
        return -RAMFS_ENAMETOOLONG;
    {
        size_t out_len = 1U;

        out[0] = '/';
        for (size_t c = 0U; c < component_count; c++) {
            if (out_len + 1U + component_len[c] >= capacity)
                return -RAMFS_ENAMETOOLONG;
            if (out_len > 1U)
                out[out_len++] = '/';
            for (size_t k = 0U; k < component_len[c]; k++)
                out[out_len++] = combined[component_start[c] + k];
        }
        out[out_len] = '\0';
    }
    return 0;
}

static bool ramfs_path_prefix(const char *path, const char *prefix,
                              size_t *prefix_len)
{
    size_t i = 0U;

    while (prefix[i] != '\0') {
        if (path[i] != prefix[i])
            return false;
        i++;
    }
    if (path[i] != '\0' && path[i] != '/')
        return false;
    if (prefix_len != NULL)
        *prefix_len = i;
    return true;
}

static int ramfs_mount_translate(const char *path, char *out, size_t capacity)
{
    int best = -1;
    size_t best_len = 0U;
    size_t pos = 0U;

    for (uint32_t i = 0U; i < RAMFS_MAX_MOUNTS; i++) {
        size_t len;

        if (!g_mounts[i].used ||
            !ramfs_path_prefix(path, g_mounts[i].target, &len))
            continue;
        if (best < 0 || len > best_len) {
            best = (int)i;
            best_len = len;
        }
    }
    if (best < 0) {
        while (path[pos] != '\0') {
            if (pos + 1U >= capacity)
                return -RAMFS_ENAMETOOLONG;
            out[pos] = path[pos];
            pos++;
        }
        out[pos] = '\0';
        return 0;
    }
    {
        const char *source = g_mounts[best].source;
        const char *suffix = path + best_len;

        while (*source != '\0') {
            if (pos + 1U >= capacity)
                return -RAMFS_ENAMETOOLONG;
            out[pos++] = *source++;
        }
        while (*suffix != '\0') {
            if (pos + 1U >= capacity)
                return -RAMFS_ENAMETOOLONG;
            out[pos++] = *suffix++;
        }
        out[pos] = '\0';
    }
    return 0;
}

static const struct ramfs_node *ramfs_lookup_raw_full(const char *full)
{
    for (size_t i = 0U; i < sizeof(g_nodes) / sizeof(g_nodes[0]); i++) {
        const char *name = g_nodes[i].path;
        size_t j = 0U;

        while (name[j] != '\0' && full[j] == name[j])
            j++;
        if (name[j] == '\0' && full[j] == '\0')
            return &g_nodes[i];
    }
    return NULL;
}

static const struct ramfs_node *ramfs_lookup_full(const char *full)
{
    char mapped[RAMFS_PATH_MAX];

    if (ramfs_mount_translate(full, mapped, sizeof(mapped)) < 0)
        return NULL;
    return ramfs_lookup_raw_full(mapped);
}

static int ramfs_find_node(int dirfd, const char *path,
                           const struct ramfs_node **node)
{
    char full[RAMFS_PATH_MAX];
    int rc;

    rc = ramfs_resolve_path(dirfd, path, full, sizeof(full));
    if (rc < 0)
        return rc;
    *node = ramfs_lookup_full(full);
    if (*node == NULL)
        return -RAMFS_ENOENT;
    return 0;
}

static int ramfs_mount_copy_path(const char *path, char *out, size_t capacity)
{
    return ramfs_resolve_path(KS_AT_FDCWD, path, out, capacity);
}

static bool ramfs_mount_path_busy(const char *path, const char *prefix)
{
    size_t len;

    return ramfs_path_prefix(path, prefix, &len);
}

static bool ramfs_mount_busy(const char *target, const char *source)
{
    struct ramfs_fd *fds = ramfs_fds();

    for (uint32_t i = 0U; i < RAMFS_MAX_FDS; i++) {
        struct ramfs_ofd *ofd;

        if (!fds[i].used)
            continue;
        ofd = fds[i].ofd;
        if (ofd == NULL || ofd->node == NULL)
            continue;
        if (ramfs_mount_path_busy(ofd->node->path, target) ||
            ramfs_mount_path_busy(ofd->node->path, source))
            return true;
    }
    return false;
}

int64_t ramfs_mount(const char *source, const char *target,
                    const char *fstype, uint64_t flags)
{
    char source_path[RAMFS_PATH_MAX];
    char target_path[RAMFS_PATH_MAX];
    const struct ramfs_node *source_node;
    const struct ramfs_node *target_node;
    uint64_t cleaned = flags &
                       ~(uint64_t)(RAMFS_MS_SILENT | RAMFS_MS_MGC_VAL);
    int rc;
    int slot = -1;

    if (cleaned & ~(uint64_t)RAMFS_MS_RDONLY)
        return -RAMFS_EINVAL;
    if (fstype != NULL && fstype[0] != '\0' &&
        !strcmp_p(fstype, "ramfs") && !strcmp_p(fstype, "tmpfs"))
        return -RAMFS_ENODEV;
    rc = ramfs_mount_copy_path(source, source_path, sizeof(source_path));
    if (rc < 0)
        return rc;
    rc = ramfs_mount_copy_path(target, target_path, sizeof(target_path));
    if (rc < 0)
        return rc;
    if (strcmp_p(source_path, "/") || strcmp_p(target_path, "/"))
        return -RAMFS_EINVAL;
    if (strcmp_p(source_path, target_path))
        return -RAMFS_EINVAL;
    for (uint32_t i = 0U; i < RAMFS_MAX_MOUNTS; i++) {
        if (!g_mounts[i].used)
            continue;
        if (strcmp_p(g_mounts[i].target, target_path) ||
            strcmp_p(g_mounts[i].target, source_path) ||
            strcmp_p(g_mounts[i].source, target_path) ||
            strcmp_p(g_mounts[i].source, source_path))
            return -RAMFS_EBUSY;
    }
    source_node = ramfs_lookup_raw_full(source_path);
    if (source_node == NULL)
        return -RAMFS_ENOENT;
    if (source_node->type != RAMFS_DIR)
        return -RAMFS_ENOTDIR;
    target_node = ramfs_lookup_raw_full(target_path);
    if (target_node == NULL)
        return -RAMFS_ENOENT;
    if (target_node->type != RAMFS_DIR)
        return -RAMFS_ENOTDIR;
    for (uint32_t i = 0U; i < RAMFS_MAX_MOUNTS; i++) {
        if (!g_mounts[i].used) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0)
        return -RAMFS_EBUSY;
    {
        size_t i = 0U;

        while (source_path[i] != '\0') {
            g_mounts[slot].source[i] = source_path[i];
            i++;
        }
        g_mounts[slot].source[i] = '\0';
        i = 0U;
        while (target_path[i] != '\0') {
            g_mounts[slot].target[i] = target_path[i];
            i++;
        }
        g_mounts[slot].target[i] = '\0';
    }
    g_mounts[slot].used = true;
    return 0;
}

int64_t ramfs_umount2(const char *target, int flags)
{
    char target_path[RAMFS_PATH_MAX];
    int found = -1;
    int rc;

    if (flags != 0)
        return -RAMFS_EINVAL;
    rc = ramfs_mount_copy_path(target, target_path, sizeof(target_path));
    if (rc < 0)
        return rc;
    for (uint32_t i = 0U; i < RAMFS_MAX_MOUNTS; i++) {
        if (g_mounts[i].used && strcmp_p(g_mounts[i].target, target_path)) {
            found = (int)i;
            break;
        }
    }
    if (found < 0)
        return -RAMFS_EINVAL;
    if (ramfs_mount_busy(g_mounts[found].target,
                         g_mounts[found].source))
        return -RAMFS_EBUSY;
    g_mounts[found].used = false;
    return 0;
}

static int ramfs_fd_alloc(struct ramfs_ofd *ofd, bool cloexec)
{
    struct ramfs_fd *fds = ramfs_fds();

    for (int fd = 0; fd < (int)RAMFS_MAX_FDS; fd++) {
        if (fds[fd].used)
            continue;
        fds[fd].used = true;
        fds[fd].ofd = ofd;
        fds[fd].cloexec = cloexec;
        return fd;
    }
    return -24; /* EMFILE */
}

static uint64_t ramfs_pty_ring_read(struct ramfs_pty_ring *ring, void *dst,
                                    uint64_t len)
{
    uint64_t n = len < ring->bytes ? len : ring->bytes;

    for (uint64_t i = 0U; i < n; i++) {
        ((uint8_t *)dst)[i] =
            ring->data[(ring->head + i) % RAMFS_PIPE_CAPACITY];
    }
    ring->head = (ring->head + n) % RAMFS_PIPE_CAPACITY;
    ring->bytes -= n;
    return n;
}

static uint64_t ramfs_pty_ring_write(struct ramfs_pty_ring *ring,
                                     const void *src, uint64_t len)
{
    uint64_t n = len;
    uint64_t space = RAMFS_PIPE_CAPACITY - ring->bytes;

    if (n > space)
        n = space;
    for (uint64_t i = 0U; i < n; i++) {
        ring->data[(ring->tail + i) % RAMFS_PIPE_CAPACITY] =
            ((const uint8_t *)src)[i];
    }
    ring->tail = (ring->tail + n) % RAMFS_PIPE_CAPACITY;
    ring->bytes += n;
    return n;
}

static struct ramfs_pty *ramfs_pty_alloc(void)
{
    for (uint32_t i = 0U; i < RAMFS_MAX_PTYS; i++) {
        struct ramfs_pty *pty = &g_ptys[i];
        size_t k;

        if (pty->used)
            continue;
        for (k = 0U; k < sizeof(*pty); k++)
            ((uint8_t *)pty)[k] = 0U;
        pty->used = true;
        pty->termios.c_iflag = 0x00000500U;
        pty->termios.c_oflag = 0x00000005U;
        pty->termios.c_cflag = 0x000000BFU;
        pty->termios.c_lflag = 0x00008A3BU;
        pty->termios.c_cc[4] = 0x04U;
        pty->termios.c_cc[6] = 0x01U;
        pty->winsize.ws_row = 24U;
        pty->winsize.ws_col = 80U;
        return pty;
    }
    return NULL;
}

static int ramfs_pty_slave_index(const char *path)
{
    static const char *const names[RAMFS_MAX_PTYS] = {
        "/dev/pts/0",
        "/dev/pts/1",
        "/dev/pts/2",
        "/dev/pts/3",
    };

    for (uint32_t i = 0U; i < RAMFS_MAX_PTYS; i++) {
        if (strcmp_p(path, names[i]))
            return (int)i;
    }
    return -1;
}

static int64_t ramfs_open_pty(const struct ramfs_node *node, bool master,
                              uint32_t index, int flags)
{
    struct ramfs_pty *pty;
    struct ramfs_ofd *ofd;
    int fd;

    if (master) {
        pty = ramfs_pty_alloc();
        if (pty == NULL)
            return -24; /* EMFILE */
    } else {
        if (index >= RAMFS_MAX_PTYS)
            return -RAMFS_ENOENT;
        pty = &g_ptys[index];
        if (!pty->used || pty->master_refs == 0U)
            return -RAMFS_ENOENT;
    }
    ofd = ramfs_ofd_alloc(node, flags & ~KS_O_CLOEXEC);
    if (ofd == NULL) {
        if (master)
            pty->used = false;
        return -23; /* ENFILE */
    }
    ofd->pty = pty;
    ofd->pty_master = master;
    if (master)
        pty->master_refs = 1U;
    else
        pty->slave_refs++;
    fd = ramfs_fd_alloc(ofd, (flags & KS_O_CLOEXEC) != 0);
    if (fd < 0) {
        ramfs_ofd_put(ofd);
        return fd;
    }
    return fd;
}

static struct ramfs_pipe *ramfs_pipe_alloc(void)
{
    for (uint32_t i = 0U; i < RAMFS_MAX_PIPES; i++) {
        if (g_pipes[i].used)
            continue;
        g_pipes[i] = (struct ramfs_pipe){ 0 };
        g_pipes[i].used = true;
        return &g_pipes[i];
    }
    return NULL;
}

static struct ramfs_ofd *ramfs_pipe_ofd_alloc(struct ramfs_pipe *pipe,
                                              bool write, int flags)
{
    struct ramfs_ofd *ofd;
    int oflags;

    ofd = ramfs_ofd_alloc(NULL, flags & ~KS_O_CLOEXEC);
    if (ofd == NULL)
        return NULL;
    oflags = ofd->flags & ~KS_O_ACCMODE;
    ofd->flags = oflags | (write ? KS_O_WRONLY : KS_O_RDONLY);
    ofd->pipe = pipe;
    ofd->pipe_write = write;
    if (write)
        pipe->writers++;
    else
        pipe->readers++;
    return ofd;
}

static void ramfs_console_write(const uint8_t *data, uint64_t len)
{
    for (uint64_t i = 0U; i < len; i++)
        kb_debug_putc((char)data[i]);
}

static void ramfs_u64_to_bytes(uint8_t *dst, uint64_t value)
{
    for (uint32_t i = 0U; i < 8U; i++)
        dst[i] = (uint8_t)(value >> (i * 8U));
}

static uint64_t ramfs_bytes_to_u64(const uint8_t *src)
{
    uint64_t value = 0U;

    for (uint32_t i = 0U; i < 8U; i++)
        value |= (uint64_t)src[i] << (i * 8U);
    return value;
}

static void ramfs_epoll_drop_fd(int fd)
{
    for (uint32_t e = 0U; e < RAMFS_MAX_EPOLLS; e++) {
        struct ramfs_epoll *epoll = &g_epolls[e];

        if (!epoll->used)
            continue;
        for (uint32_t i = 0U; i < epoll->count;) {
            if (epoll->items[i].fd != fd) {
                i++;
                continue;
            }
            epoll->items[i] = epoll->items[epoll->count - 1U];
            epoll->count--;
        }
    }
}

void ramfs_fd_table_clear(struct ramfs_fd *fds)
{
    if (fds == NULL)
        return;
    for (uint32_t i = 0U; i < RAMFS_MAX_FDS; i++) {
        if (fds[i].used) {
            ramfs_epoll_drop_fd((int)i);
            ramfs_ofd_put(fds[i].ofd);
        }
        fds[i] = (struct ramfs_fd){ 0 };
    }
}

void ramfs_fd_table_close_cloexec(struct ramfs_fd *fds)
{
    if (fds == NULL)
        return;
    for (uint32_t i = 0U; i < RAMFS_MAX_FDS; i++) {
        if (!fds[i].used || !fds[i].cloexec)
            continue;
        ramfs_epoll_drop_fd((int)i);
        ramfs_ofd_put(fds[i].ofd);
        fds[i] = (struct ramfs_fd){ 0 };
    }
}

void ramfs_fd_table_init(struct ramfs_fd *fds)
{
    struct ramfs_ofd *ofd;

    if (fds == NULL)
        return;
    ramfs_fd_table_clear(fds);
    ofd = ramfs_ofd_alloc(&g_nodes[8], KS_O_RDONLY);
    if (ofd != NULL) {
        fds[0].used = true;
        fds[0].ofd = ofd;
    }
    ofd = ramfs_ofd_alloc(&g_nodes[8], KS_O_WRONLY);
    if (ofd != NULL) {
        fds[1].used = true;
        fds[1].ofd = ofd;
    }
    ofd = ramfs_ofd_alloc(&g_nodes[8], KS_O_WRONLY);
    if (ofd != NULL) {
        fds[2].used = true;
        fds[2].ofd = ofd;
    }
}

void ramfs_fd_table_copy(struct ramfs_fd *dst, const struct ramfs_fd *src)
{
    if (dst == NULL || src == NULL || dst == src)
        return;
    ramfs_fd_table_clear(dst);
    for (uint32_t i = 0U; i < RAMFS_MAX_FDS; i++) {
        if (!src[i].used)
            continue;
        dst[i].used = true;
        dst[i].ofd = src[i].ofd;
        dst[i].cloexec = src[i].cloexec;
        ramfs_ofd_get(src[i].ofd);
    }
}

void ramfs_set_active_fds(struct ramfs_fd *fds)
{
    g_active_fds = fds != NULL ? fds : g_boot_fds;
}

int ramfs_get_file_at(int dirfd, const char *path,
                      const uint8_t **data, uint64_t *size)
{
    const struct ramfs_node *node;
    int rc;

    if (path == NULL || data == NULL || size == NULL)
        return -RAMFS_ENOENT;
    rc = ramfs_find_node(dirfd, path, &node);
    if (rc < 0)
        return rc;
    if (node->type != RAMFS_FILE)
        return -RAMFS_EISDIR;
    if (node->data == NULL || node->size == 0U)
        return -RAMFS_ENOENT;
    *data = node->data;
    *size = node->size;
    return 0;
}

int ramfs_get_file(const char *path, const uint8_t **data, uint64_t *size)
{
    return ramfs_get_file_at(KS_AT_FDCWD, path, data, size);
}

int ramfs_fd_file_data(int fd, const uint8_t **data, uint64_t *size)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (entry->node == NULL || entry->node->type != RAMFS_FILE)
        return -RAMFS_EACCES;
    if (data != NULL)
        *data = entry->node->data;
    if (size != NULL)
        *size = entry->node->size;
    return 0;
}

void ramfs_init(void)
{
    ramfs_fd_table_init(g_boot_fds);
    ramfs_set_active_fds(g_boot_fds);
    for (size_t i = 0U; i < sizeof(g_nodes) / sizeof(g_nodes[0]); i++) {
        if (g_nodes[i].data == (const uint8_t *)busybox_elf_start)
            g_nodes[i].size =
                (uint64_t)(busybox_elf_end - busybox_elf_start);
        else if (g_nodes[i].data == (const uint8_t *)user_elf_start)
            g_nodes[i].size = (uint64_t)(user_elf_end - user_elf_start);
    }
}

int64_t ramfs_openat(int dirfd, const char *path, int flags, int mode)
{
    const struct ramfs_node *node;
    struct ramfs_fd *fds = ramfs_fds();
    int access_mode = flags & KS_O_ACCMODE;

    (void)mode;
    if (path == NULL)
        return -RAMFS_ENOENT;
    {
        int rc = ramfs_find_node(dirfd, path, &node);

        if (rc < 0)
            return rc;
    }
    if ((flags & KS_O_DIRECTORY) != 0 && node->type != RAMFS_DIR)
        return -RAMFS_ENOTDIR;
    if (strcmp_p(node->path, "/dev/ptmx"))
        return ramfs_open_pty(node, true, 0U, flags);
    {
        int pty_index = ramfs_pty_slave_index(node->path);

        if (pty_index >= 0)
            return ramfs_open_pty(node, false, (uint32_t)pty_index, flags);
    }
    if (node->type == RAMFS_FILE && access_mode != KS_O_RDONLY)
        return -RAMFS_EROFS;
    if (node->type == RAMFS_DIR && access_mode != KS_O_RDONLY)
        return -RAMFS_EISDIR;
    for (int fd = 0; fd < (int)RAMFS_MAX_FDS; fd++) {
        struct ramfs_ofd *ofd;

        if (fds[fd].used)
            continue;
        ofd = ramfs_ofd_alloc(node, flags & ~KS_O_CLOEXEC);
        if (ofd == NULL)
            return -23; /* ENFILE */
        fds[fd].used = true;
        fds[fd].ofd = ofd;
        fds[fd].cloexec = (flags & KS_O_CLOEXEC) != 0;
        return fd;
    }
    return -24; /* EMFILE */
}

int64_t ramfs_close(int fd)
{
    struct ramfs_fd *entry = ramfs_fd_slot(fd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    ramfs_epoll_drop_fd(fd);
    ramfs_ofd_put(entry->ofd);
    *entry = (struct ramfs_fd){ 0 };
    return 0;
}

int64_t ramfs_read(int fd, void *kbuf, uint64_t len)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);
    const struct ramfs_node *node;
    uint64_t available;
    uint8_t *dst = (uint8_t *)kbuf;

    if (entry == NULL || (kbuf == NULL && len != 0U))
        return -RAMFS_EBADF;
    if (entry->pipe != NULL) {
        struct ramfs_pipe *pipe = entry->pipe;
        uint64_t n;

        if (entry->pipe_write)
            return -RAMFS_EBADF;
        if (len == 0U)
            return 0;
        for (;;) {
            if (pipe->bytes > 0U)
                break;
            if (pipe->writers == 0U)
                return 0;
            if ((entry->flags & KS_O_NONBLOCK) != 0)
                return -RAMFS_EAGAIN;
            if (user_process_signal_pending_effective())
                return -RAMFS_EINTR;
            kt_sched_yield();
        }
        n = len < pipe->bytes ? len : pipe->bytes;
        for (uint64_t i = 0U; i < n; i++)
            dst[i] = pipe->data[(pipe->head + i) %
                                RAMFS_PIPE_CAPACITY];
        pipe->head = (pipe->head + n) % RAMFS_PIPE_CAPACITY;
        pipe->bytes -= n;
        return (int64_t)n;
    }
    if (entry->eventfd != NULL) {
        struct ramfs_eventfd *eventfd = entry->eventfd;
        uint64_t value;

        if (len < 8U)
            return -RAMFS_EINVAL;
        for (;;) {
            if (eventfd->counter > 0U)
                break;
            if ((entry->flags & KS_O_NONBLOCK) != 0)
                return -RAMFS_EAGAIN;
            if (user_process_signal_pending_effective())
                return -RAMFS_EINTR;
            kt_sched_yield();
        }
        if (!eventfd->semaphore && eventfd->counter == ~(uint64_t)0)
            return -RAMFS_EAGAIN;
        if (eventfd->semaphore) {
            value = 1U;
            eventfd->counter -= 1U;
        } else {
            value = eventfd->counter;
            eventfd->counter = 0U;
        }
        ramfs_u64_to_bytes((uint8_t *)kbuf, value);
        return 8;
    }
    if (entry->epoll != NULL)
        return -RAMFS_EINVAL;
    if (entry->pty != NULL) {
        struct ramfs_pty *pty = entry->pty;
        struct ramfs_pty_ring *ring =
            entry->pty_master ? &pty->m2s : &pty->s2m;

        if (len == 0U)
            return 0;
        for (;;) {
            if (ring->bytes > 0U)
                break;
            if ((entry->pty_master ? pty->slave_refs
                                   : pty->master_refs) == 0U)
                return 0;
            if ((entry->flags & KS_O_NONBLOCK) != 0)
                return -RAMFS_EAGAIN;
            if (user_process_signal_pending_effective())
                return -RAMFS_EINTR;
            kt_sched_yield();
        }
        return (int64_t)ramfs_pty_ring_read(ring, dst, len);
    }
    node = entry->node;
    if (node->type == RAMFS_DIR)
        return -RAMFS_EISDIR;
    if (node->type == RAMFS_CHAR) {
        if (node->ino == 11U || len == 0U)
            return 0;
        dst[0] = mykernel_serial_getc();
        return 1;
    }
    if (entry->offset >= node->size)
        return 0;
    available = node->size - entry->offset;
    if (len > available)
        len = available;
    for (uint64_t i = 0U; i < len; i++)
        dst[i] = node->data[entry->offset + i];
    entry->offset += len;
    return (int64_t)len;
}

int64_t ramfs_write(int fd, const void *kbuf, uint64_t len)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);
    const uint8_t *src = (const uint8_t *)kbuf;

    if (entry == NULL || (kbuf == NULL && len != 0U))
        return -RAMFS_EBADF;
    if (entry->pipe != NULL) {
        struct ramfs_pipe *pipe = entry->pipe;
        uint64_t n;

        if (!entry->pipe_write)
            return -RAMFS_EBADF;
        if (len == 0U)
            return 0;
        for (;;) {
            if (pipe->readers == 0U) {
                (void)user_process_send_signal(
                    (int)user_process_current_pid(), 0, 13);
                return -RAMFS_EPIPE;
            }
            if (pipe->bytes < RAMFS_PIPE_CAPACITY)
                break;
            if ((entry->flags & KS_O_NONBLOCK) != 0)
                return -RAMFS_EAGAIN;
            if (user_process_signal_pending_effective())
                return -RAMFS_EINTR;
            kt_sched_yield();
        }
        n = len;
        if (n > RAMFS_PIPE_CAPACITY - pipe->bytes)
            n = RAMFS_PIPE_CAPACITY - pipe->bytes;
        for (uint64_t i = 0U; i < n; i++) {
            pipe->data[(pipe->tail + i) % RAMFS_PIPE_CAPACITY] =
                src[i];
        }
        pipe->tail = (pipe->tail + n) % RAMFS_PIPE_CAPACITY;
        pipe->bytes += n;
        return (int64_t)n;
    }
    if (entry->eventfd != NULL) {
        struct ramfs_eventfd *eventfd = entry->eventfd;
        uint64_t value;

        if (len < 8U)
            return -RAMFS_EINVAL;
        value = ramfs_bytes_to_u64((const uint8_t *)kbuf);
        if (value == ~(uint64_t)0)
            return -RAMFS_EINVAL;
        for (;;) {
            if (~(uint64_t)0 - eventfd->counter >= value) {
                eventfd->counter += value;
                return 8;
            }
            if ((entry->flags & KS_O_NONBLOCK) != 0)
                return -RAMFS_EAGAIN;
            if (user_process_signal_pending_effective())
                return -RAMFS_EINTR;
            kt_sched_yield();
        }
    }
    if (entry->epoll != NULL)
        return -RAMFS_EINVAL;
    if (entry->pty != NULL) {
        struct ramfs_pty *pty = entry->pty;
        struct ramfs_pty_ring *ring =
            entry->pty_master ? &pty->s2m : &pty->m2s;

        if (len == 0U)
            return 0;
        for (;;) {
            if ((entry->pty_master ? pty->slave_refs
                                   : pty->master_refs) == 0U)
                return -RAMFS_EPIPE;
            if (ring->bytes < RAMFS_PIPE_CAPACITY)
                break;
            if ((entry->flags & KS_O_NONBLOCK) != 0)
                return -RAMFS_EAGAIN;
            if (user_process_signal_pending_effective())
                return -RAMFS_EINTR;
            kt_sched_yield();
        }
        return (int64_t)ramfs_pty_ring_write(ring, src, len);
    }
    if (entry->node->type != RAMFS_CHAR)
        return -RAMFS_EROFS;
    if (entry->node->ino != 11U)
        ramfs_console_write(src, len);
    return (int64_t)len;
}

int64_t ramfs_lseek(int fd, int64_t offset, int whence)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);
    int64_t base;

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (entry->pipe != NULL || entry->eventfd != NULL ||
        entry->epoll != NULL || entry->node->type == RAMFS_CHAR)
        return -RAMFS_ESPIPE;
    if (whence == 0)
        base = 0;
    else if (whence == 1)
        base = (int64_t)entry->offset;
    else if (whence == 2)
        base = (int64_t)entry->node->size;
    else
        return -RAMFS_EBADF;
    if (offset < 0 || base < 0 || offset > INT64_MAX - base)
        return -RAMFS_EBADF;
    entry->offset = (uint64_t)(base + offset);
    return (int64_t)entry->offset;
}

static void ramfs_fill_stat(const struct ramfs_node *node,
                            struct ks_host_stat *out)
{
    for (size_t i = 0U; i < sizeof(*out); i++)
        ((uint8_t *)out)[i] = 0U;
    out->ino = node->ino;
    out->nlink = node->type == RAMFS_DIR ? 2U : 1U;
    if (node->type == RAMFS_DIR)
        out->mode = KS_S_IFDIR | 0755U;
    else if (node->type == RAMFS_CHAR)
        out->mode = KS_S_IFCHR | 0666U;
    else
        out->mode = KS_S_IFREG | 0644U;
    out->size = (int64_t)node->size;
    out->blksize = 4096;
    out->blocks = (int64_t)((node->size + 511U) / 512U);
}

int64_t ramfs_fstat(int fd, struct ks_host_stat *out)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);

    if (entry == NULL || out == NULL)
        return -RAMFS_EBADF;
    if (entry->pipe != NULL) {
        for (size_t i = 0U; i < sizeof(*out); i++)
            ((uint8_t *)out)[i] = 0U;
        out->mode = KS_S_IFIFO | 0666U;
        out->nlink = 1U;
        out->blksize = 4096;
        return 0;
    }
    if (entry->eventfd != NULL || entry->epoll != NULL) {
        for (size_t i = 0U; i < sizeof(*out); i++)
            ((uint8_t *)out)[i] = 0U;
        out->mode = KS_S_IFREG | 0600U;
        out->nlink = 1U;
        out->blksize = 4096;
        return 0;
    }
    ramfs_fill_stat(entry->node, out);
    return 0;
}

int64_t ramfs_newfstatat(int dirfd, const char *path,
                         struct ks_host_stat *out, int flags)
{
    const struct ramfs_node *node;

    (void)flags;
    if (out == NULL)
        return -RAMFS_EBADF;
    {
        int rc = ramfs_find_node(dirfd, path, &node);

        if (rc < 0)
            return rc;
    }
    ramfs_fill_stat(node, out);
    return 0;
}

int64_t ramfs_getcwd(char *buf, uint64_t size)
{
    const char *cwd = user_process_current_cwd();
    uint64_t len = 0U;

    if (buf == NULL)
        return -14; /* EFAULT */
    while (cwd[len] != '\0')
        len++;
    if (size < len + 1U)
        return -34; /* ERANGE */
    for (uint64_t i = 0U; i <= len; i++)
        buf[i] = cwd[i];
    return (int64_t)(len + 1U);
}

int64_t ramfs_chdir(const char *path)
{
    char full[RAMFS_PATH_MAX];
    const struct ramfs_node *node;
    int rc;

    rc = ramfs_resolve_path(KS_AT_FDCWD, path, full, sizeof(full));
    if (rc < 0)
        return rc;
    node = ramfs_lookup_full(full);
    if (node == NULL)
        return -RAMFS_ENOENT;
    if (node->type != RAMFS_DIR)
        return -RAMFS_ENOTDIR;
    return user_process_chdir(full);
}

int64_t ramfs_dup(int oldfd)
{
    struct ramfs_ofd *ofd = ramfs_get_ofd(oldfd);
    struct ramfs_fd *fds = ramfs_fds();

    if (ofd == NULL)
        return -RAMFS_EBADF;
    for (int new_fd = 0; new_fd < (int)RAMFS_MAX_FDS; new_fd++) {
        if (fds[new_fd].used)
            continue;
        fds[new_fd].used = true;
        fds[new_fd].ofd = ofd;
        fds[new_fd].cloexec = false;
        ramfs_ofd_get(ofd);
        return new_fd;
    }
    return -24; /* EMFILE */
}

int64_t ramfs_dup3(int oldfd, int newfd, int flags)
{
    struct ramfs_ofd *ofd = ramfs_get_ofd(oldfd);
    struct ramfs_fd *fds = ramfs_fds();

    if ((flags & ~KS_O_CLOEXEC) != 0 || oldfd == newfd)
        return -22; /* EINVAL */
    if (ofd == NULL || newfd < 0 || (uint32_t)newfd >= RAMFS_MAX_FDS)
        return -RAMFS_EBADF;
    if (fds[newfd].used) {
        ramfs_ofd_put(fds[newfd].ofd);
        fds[newfd] = (struct ramfs_fd){ 0 };
    }
    fds[newfd].used = true;
    fds[newfd].ofd = ofd;
    fds[newfd].cloexec = (flags & KS_O_CLOEXEC) != 0;
    ramfs_ofd_get(ofd);
    return newfd;
}

static uint16_t ramfs_poll_revents(const struct ramfs_ofd *entry,
                                   uint16_t events)
{
    uint16_t revents = 0U;

    if (entry->pipe != NULL) {
        const struct ramfs_pipe *pipe = entry->pipe;

        if (entry->pipe_write) {
            if (pipe->readers == 0U)
                revents |= KS_POLLERR | KS_POLLHUP;
            if ((events & KS_POLLOUT) != 0U &&
                pipe->bytes < RAMFS_PIPE_CAPACITY)
                revents |= KS_POLLOUT;
        } else {
            if ((events & KS_POLLIN) != 0U && pipe->bytes > 0U)
                revents |= KS_POLLIN;
            if (pipe->writers == 0U)
                revents |= KS_POLLHUP;
        }
        return revents;
    }
    if (entry->pty != NULL) {
        const struct ramfs_pty *pty = entry->pty;
        const struct ramfs_pty_ring *in =
            entry->pty_master ? &pty->m2s : &pty->s2m;
        const struct ramfs_pty_ring *out =
            entry->pty_master ? &pty->s2m : &pty->m2s;

        if ((events & KS_POLLIN) != 0U && in->bytes > 0U)
            revents |= KS_POLLIN;
        if ((events & KS_POLLOUT) != 0U &&
            out->bytes < RAMFS_PIPE_CAPACITY)
            revents |= KS_POLLOUT;
        if ((entry->pty_master ? pty->slave_refs
                               : pty->master_refs) == 0U)
            revents |= KS_POLLHUP;
        return revents;
    }
    if (entry->eventfd != NULL) {
        if (entry->eventfd->counter > 0U &&
            (events & KS_POLLIN) != 0U)
            revents |= KS_POLLIN;
        if (entry->eventfd->counter < ~(uint64_t)0 &&
            (events & KS_POLLOUT) != 0U)
            revents |= KS_POLLOUT;
        return revents;
    }
    if (entry->epoll != NULL)
        return 0U;
    if (entry->node->type == RAMFS_FILE) {
        if ((events & KS_POLLIN) != 0U)
            revents |= KS_POLLIN;
        if ((events & KS_POLLOUT) != 0U)
            revents |= KS_POLLOUT;
    } else if (entry->node->type == RAMFS_CHAR) {
        if (entry->node->ino == 9U) {
            /* /dev/console is readable only when COM1 has a byte ready. */
            if ((events & KS_POLLIN) != 0U &&
                mykernel_serial_has_data())
                revents |= KS_POLLIN;
        } else if ((events & KS_POLLIN) != 0U) {
            revents |= KS_POLLIN;
        }
        if ((events & KS_POLLOUT) != 0U)
            revents |= KS_POLLOUT;
    }
    return revents;
}

int64_t ramfs_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms)
{
    uint64_t deadline_ns = 0U;

    if (fds == NULL)
        return -RAMFS_EBADF;
    if (timeout_ms > 0)
        deadline_ns = kt_time_now_ns() +
                      (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        int ready = 0;

        if (user_process_signal_pending_effective())
            return -RAMFS_EINTR;
        for (uint32_t i = 0U; i < nfds; i++) {
            struct ramfs_ofd *entry;

            if (fds[i].fd < 0) {
                fds[i].revents = 0U;
                continue;
            }
            entry = ramfs_get_ofd(fds[i].fd);
            fds[i].revents = 0U;
            if (entry == NULL) {
                fds[i].revents = KS_POLLNVAL;
                ready++;
                continue;
            }
            fds[i].revents = ramfs_poll_revents(entry, fds[i].events);
            if (fds[i].revents != 0U)
                ready++;
        }
        if (ready > 0 || timeout_ms == 0)
            return ready;
        if (timeout_ms > 0 && kt_time_now_ns() >= deadline_ns)
            return 0;
        kt_sched_yield();
    }
}

int64_t ramfs_pipe2(int fds[2], int flags)
{
    struct ramfs_pipe *pipe;
    struct ramfs_ofd *rd;
    struct ramfs_ofd *wr;
    int rfd;
    int wfd;

    if (fds == NULL)
        return -14; /* EFAULT */
    if ((flags & ~(KS_O_CLOEXEC | KS_O_NONBLOCK | KS_O_DIRECT)) != 0)
        return -RAMFS_EINVAL;
    pipe = ramfs_pipe_alloc();
    if (pipe == NULL)
        return -23; /* ENFILE */
    rd = ramfs_pipe_ofd_alloc(pipe, false, flags);
    if (rd == NULL) {
        pipe->used = false;
        return -23; /* ENFILE */
    }
    wr = ramfs_pipe_ofd_alloc(pipe, true, flags);
    if (wr == NULL) {
        ramfs_ofd_put(rd);
        return -23; /* ENFILE */
    }
    rfd = ramfs_fd_alloc(rd, (flags & KS_O_CLOEXEC) != 0);
    if (rfd < 0) {
        ramfs_ofd_put(rd);
        ramfs_ofd_put(wr);
        return rfd;
    }
    wfd = ramfs_fd_alloc(wr, (flags & KS_O_CLOEXEC) != 0);
    if (wfd < 0) {
        (void)ramfs_close(rfd);
        ramfs_ofd_put(wr);
        return wfd;
    }
    fds[0] = rfd;
    fds[1] = wfd;
    return 0;
}

static bool strcmp_p(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

struct ramfs_dirent_desc {
    const char *name;
    uint8_t type;
    uint64_t ino;
};

static const struct ramfs_dirent_desc root_entries[] = {
    { ".", KS_DT_DIR, 1U },
    { "..", KS_DT_DIR, 1U },
    { "bin", KS_DT_DIR, 2U },
    { "dev", KS_DT_DIR, 3U },
    { "hello", KS_DT_REG, 4U },
    { "mnt", KS_DT_DIR, 19U },
    { "etc", KS_DT_DIR, 98U },
};
static const struct ramfs_dirent_desc bin_entries[] = {
    { ".", KS_DT_DIR, 2U },
    { "..", KS_DT_DIR, 1U },
    { "[", KS_DT_REG, 20U },
    { "[[", KS_DT_REG, 21U },
    { "ash", KS_DT_REG, 22U },
    { "awk", KS_DT_REG, 23U },
    { "base64", KS_DT_REG, 24U },
    { "basename", KS_DT_REG, 25U },
    { "busybox", KS_DT_REG, 5U },
    { "cat", KS_DT_REG, 7U },
    { "chmod", KS_DT_REG, 26U },
    { "chown", KS_DT_REG, 27U },
    { "clear", KS_DT_REG, 28U },
    { "cmp", KS_DT_REG, 29U },
    { "comm", KS_DT_REG, 30U },
    { "cp", KS_DT_REG, 31U },
    { "cut", KS_DT_REG, 32U },
    { "date", KS_DT_REG, 33U },
    { "dd", KS_DT_REG, 34U },
    { "diff", KS_DT_REG, 35U },
    { "dirname", KS_DT_REG, 36U },
    { "du", KS_DT_REG, 37U },
    { "echo", KS_DT_REG, 8U },
    { "env", KS_DT_REG, 38U },
    { "expr", KS_DT_REG, 39U },
    { "false", KS_DT_REG, 40U },
    { "find", KS_DT_REG, 41U },
    { "free", KS_DT_REG, 42U },
    { "grep", KS_DT_REG, 43U },
    { "gunzip", KS_DT_REG, 44U },
    { "gzip", KS_DT_REG, 45U },
    { "head", KS_DT_REG, 46U },
    { "hostname", KS_DT_REG, 47U },
    { "id", KS_DT_REG, 48U },
    { "ifconfig", KS_DT_REG, 49U },
    { "install", KS_DT_REG, 50U },
    { "ip", KS_DT_REG, 51U },
    { "kill", KS_DT_REG, 52U },
    { "less", KS_DT_REG, 53U },
    { "ls", KS_DT_REG, 10U },
    { "md5sum", KS_DT_REG, 54U },
    { "mkdir", KS_DT_REG, 55U },
    { "mktemp", KS_DT_REG, 56U },
    { "more", KS_DT_REG, 57U },
    { "mount", KS_DT_REG, 58U },
    { "mv", KS_DT_REG, 59U },
    { "nc", KS_DT_REG, 60U },
    { "od", KS_DT_REG, 61U },
    { "paste", KS_DT_REG, 62U },
    { "ping", KS_DT_REG, 63U },
    { "printenv", KS_DT_REG, 64U },
    { "printf", KS_DT_REG, 65U },
    { "ps", KS_DT_REG, 66U },
    { "pwd", KS_DT_REG, 67U },
    { "rm", KS_DT_REG, 68U },
    { "rmdir", KS_DT_REG, 69U },
    { "route", KS_DT_REG, 70U },
    { "sed", KS_DT_REG, 71U },
    { "seq", KS_DT_REG, 72U },
    { "sh", KS_DT_REG, 6U },
    { "sha256sum", KS_DT_REG, 73U },
    { "sleep", KS_DT_REG, 74U },
    { "sort", KS_DT_REG, 75U },
    { "stat", KS_DT_REG, 76U },
    { "stty", KS_DT_REG, 77U },
    { "sync", KS_DT_REG, 78U },
    { "tail", KS_DT_REG, 79U },
    { "tar", KS_DT_REG, 80U },
    { "tee", KS_DT_REG, 81U },
    { "test", KS_DT_REG, 82U },
    { "timeout", KS_DT_REG, 83U },
    { "touch", KS_DT_REG, 84U },
    { "tr", KS_DT_REG, 85U },
    { "true", KS_DT_REG, 86U },
    { "tty", KS_DT_REG, 87U },
    { "umount", KS_DT_REG, 88U },
    { "uname", KS_DT_REG, 89U },
    { "uniq", KS_DT_REG, 90U },
    { "uptime", KS_DT_REG, 91U },
    { "vi", KS_DT_REG, 92U },
    { "wc", KS_DT_REG, 93U },
    { "wget", KS_DT_REG, 94U },
    { "which", KS_DT_REG, 95U },
    { "whoami", KS_DT_REG, 96U },
    { "xargs", KS_DT_REG, 97U },
    { "usertest", KS_DT_REG, 12U },
};
static const struct ramfs_dirent_desc dev_entries[] = {
    { ".", KS_DT_DIR, 3U },
    { "..", KS_DT_DIR, 1U },
    { "console", KS_DT_CHR, 9U },
    { "null", KS_DT_CHR, 11U },
    { "ptmx", KS_DT_CHR, 13U },
    { "pts", KS_DT_DIR, 14U },
};
static const struct ramfs_dirent_desc pts_entries[] = {
    { ".", KS_DT_DIR, 14U },
    { "..", KS_DT_DIR, 3U },
    { "0", KS_DT_CHR, 15U },
    { "1", KS_DT_CHR, 16U },
    { "2", KS_DT_CHR, 17U },
    { "3", KS_DT_CHR, 18U },
};

static const struct ramfs_dirent_desc mnt_entries[] = {
    { ".", KS_DT_DIR, 19U },
    { "..", KS_DT_DIR, 1U },
};

static const struct ramfs_dirent_desc etc_entries[] = {
    { ".", KS_DT_DIR, 98U },
    { "..", KS_DT_DIR, 1U },
    { "passwd", KS_DT_REG, 99U },
    { "group", KS_DT_REG, 100U },
};

static const struct ramfs_dirent_desc *ramfs_dir_table(
    const struct ramfs_node *node, size_t *count)
{
    if (strcmp_p(node->path, "/")) {
        *count = sizeof(root_entries) / sizeof(root_entries[0]);
        return root_entries;
    }
    if (strcmp_p(node->path, "/bin")) {
        *count = sizeof(bin_entries) / sizeof(bin_entries[0]);
        return bin_entries;
    }
    if (strcmp_p(node->path, "/dev")) {
        *count = sizeof(dev_entries) / sizeof(dev_entries[0]);
        return dev_entries;
    }
    if (strcmp_p(node->path, "/dev/pts")) {
        *count = sizeof(pts_entries) / sizeof(pts_entries[0]);
        return pts_entries;
    }
    if (strcmp_p(node->path, "/mnt")) {
        *count = sizeof(mnt_entries) / sizeof(mnt_entries[0]);
        return mnt_entries;
    }
    if (strcmp_p(node->path, "/etc")) {
        *count = sizeof(etc_entries) / sizeof(etc_entries[0]);
        return etc_entries;
    }
    *count = 0U;
    return NULL;
}

int64_t ramfs_getdents64(int fd, void *kbuf, uint64_t count)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);
    const struct ramfs_dirent_desc *table;
    uint8_t *out = (uint8_t *)kbuf;
    size_t table_count = 0U;
    uint64_t used = 0U;

    if (entry == NULL || (kbuf == NULL && count != 0U))
        return -RAMFS_EBADF;
    if (entry->node->type != RAMFS_DIR)
        return -RAMFS_ENOTDIR;
    table = ramfs_dir_table(entry->node, &table_count);
    if (table == NULL)
        return 0;
    while (entry->offset < table_count) {
        const struct ramfs_dirent_desc *d = &table[entry->offset];
        size_t name_len = 0U;
        uint64_t reclen;
        struct ks_host_dirent64 *record;

        while (d->name[name_len] != '\0')
            name_len++;
        reclen = (KS_DIRENT64_HEADER_SIZE + name_len + 1U + 7U) & ~7ULL;
        if (reclen > count - used)
            break;
        record = (struct ks_host_dirent64 *)(void *)(out + used);
        for (size_t i = 0U; i < reclen; i++)
            out[used + i] = 0U;
        record->d_ino = d->ino;
        record->d_off = (int64_t)(entry->offset + 1U);
        record->d_reclen = (uint16_t)reclen;
        record->d_type = d->type;
        for (size_t i = 0U; i <= name_len; i++)
            record->d_name[i] = d->name[i];
        used += reclen;
        entry->offset++;
    }
    return (int64_t)used;
}

int64_t ramfs_ioctl(int fd, uint32_t request, void *kbuf, uint64_t len)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (entry->pty != NULL) {
        struct ramfs_pty *pty = entry->pty;

        if (request == KS_TCGETS) {
            if (kbuf == NULL || len < sizeof(pty->termios))
                return -RAMFS_EBADF;
            for (size_t i = 0U; i < sizeof(pty->termios); i++)
                ((uint8_t *)kbuf)[i] = ((const uint8_t *)&pty->termios)[i];
            return 0;
        }
        if (request == KS_TCSETS || request == KS_TCSETSW ||
            request == KS_TCSETSF) {
            if (kbuf == NULL || len < sizeof(pty->termios))
                return -RAMFS_EBADF;
            for (size_t i = 0U; i < sizeof(pty->termios); i++)
                ((uint8_t *)&pty->termios)[i] = ((const uint8_t *)kbuf)[i];
            return 0;
        }
        if (request == KS_TIOCGWINSZ) {
            if (kbuf == NULL || len < sizeof(pty->winsize))
                return -RAMFS_EBADF;
            for (size_t i = 0U; i < sizeof(pty->winsize); i++)
                ((uint8_t *)kbuf)[i] = ((const uint8_t *)&pty->winsize)[i];
            return 0;
        }
        if (request == KS_TIOCSWINSZ) {
            if (kbuf == NULL || len < sizeof(pty->winsize))
                return -RAMFS_EBADF;
            for (size_t i = 0U; i < sizeof(pty->winsize); i++)
                ((uint8_t *)&pty->winsize)[i] = ((const uint8_t *)kbuf)[i];
            return 0;
        }
        if (request == (uint32_t)TIOCGPGRP) {
            if (kbuf == NULL || len < sizeof(uint32_t))
                return -RAMFS_EBADF;
            *(uint32_t *)kbuf = pty->fg_pgid;
            return 0;
        }
        if (request == (uint32_t)TIOCSPGRP) {
            if (kbuf == NULL || len < sizeof(uint32_t))
                return -RAMFS_EBADF;
            pty->fg_pgid = *(uint32_t *)kbuf;
            return 0;
        }
        return -25; /* ENOTTY */
    }
    if (entry->pipe != NULL || entry->eventfd != NULL ||
        entry->epoll != NULL || entry->node->type != RAMFS_CHAR)
        return -25; /* ENOTTY */
    if (request == KS_TCGETS) {
        struct ks_host_termios *term = (struct ks_host_termios *)kbuf;

        if (term == NULL || len < sizeof(*term))
            return -RAMFS_EBADF;
        for (size_t i = 0U; i < sizeof(*term); i++)
            ((uint8_t *)term)[i] = 0U;
        term->c_iflag = 0U;
        term->c_oflag = 0U;
        term->c_cflag = 0U;
        term->c_lflag = 0U;
        return 0;
    }
    if (request == KS_TIOCGWINSZ) {
        struct ks_host_winsize *win = (struct ks_host_winsize *)kbuf;

        if (win == NULL || len < sizeof(*win))
            return -RAMFS_EBADF;
        win->ws_row = 24U;
        win->ws_col = 80U;
        win->ws_xpixel = 0U;
        win->ws_ypixel = 0U;
        return 0;
    }
    if (request == KS_TCSETS || request == KS_TCSETSW ||
        request == KS_TCSETSF || request == KS_TIOCSWINSZ)
        return 0;
    return -25; /* ENOTTY */
}

int64_t ramfs_fcntl(int fd, int cmd, uint64_t arg)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);
    struct ramfs_fd *fds = ramfs_fds();
    int start_fd;

    if (entry == NULL)
        return -RAMFS_EBADF;
    switch (cmd) {
    case KS_F_DUPFD:
    case KS_F_DUPFD_CLOEXEC:
        start_fd = arg > RAMFS_MAX_FDS ? (int)RAMFS_MAX_FDS : (int)arg;
        for (int new_fd = start_fd; new_fd < (int)RAMFS_MAX_FDS; new_fd++) {
            if (fds[new_fd].used)
                continue;
            fds[new_fd].used = true;
            fds[new_fd].ofd = entry;
            fds[new_fd].cloexec = cmd == KS_F_DUPFD_CLOEXEC;
            ramfs_ofd_get(entry);
            return new_fd;
        }
        return -24; /* EMFILE */
    case KS_F_GETFD:
        return fds[fd].cloexec ? KS_FD_CLOEXEC : 0;
    case KS_F_SETFD:
        fds[fd].cloexec = (arg & KS_FD_CLOEXEC) != 0;
        return 0;
    case KS_F_GETFL:
        return entry->flags;
    case KS_F_SETFL: {
        int mask = KS_O_APPEND | KS_O_NONBLOCK | KS_O_ASYNC;

        entry->flags = (entry->flags & ~mask) | ((int)arg & mask);
        return 0;
    }
    default:
        return -RAMFS_EBADF;
    }
}

int64_t ramfs_faccessat(int dirfd, const char *path, int mode, int flags)
{
    const struct ramfs_node *node;

    (void)mode;
    (void)flags;
    {
        int rc = ramfs_find_node(dirfd, path, &node);

        if (rc < 0)
            return rc;
    }
    return 0;
}

static void ramfs_fill_statfs(struct ks_host_statfs *out)
{
    for (size_t i = 0U; i < sizeof(*out); i++)
        ((uint8_t *)out)[i] = 0U;
    out->f_type = 0x01021994; /* TMPFS_MAGIC */
    out->f_bsize = 4096;
    out->f_blocks = 1024U;
    out->f_bfree = 0U;
    out->f_bavail = 0U;
    out->f_files = sizeof(g_nodes) / sizeof(g_nodes[0]);
    out->f_ffree = 0U;
    out->f_namelen = 255;
    out->f_frsize = 4096;
    out->f_flags = 1; /* ST_RDONLY */
}

int64_t ramfs_unlinkat(int dirfd, const char *path, int flags)
{
    (void)dirfd;
    (void)path;
    (void)flags;
    return -RAMFS_EROFS;
}

int64_t ramfs_mkdirat(int dirfd, const char *path, int mode)
{
    (void)dirfd;
    (void)path;
    (void)mode;
    return -RAMFS_EROFS;
}

int64_t ramfs_renameat2(int olddirfd, const char *oldpath, int newdirfd,
                        const char *newpath, int flags)
{
    (void)olddirfd;
    (void)oldpath;
    (void)newdirfd;
    (void)newpath;
    (void)flags;
    return -RAMFS_EROFS;
}

int64_t ramfs_ftruncate(int fd, int64_t length)
{
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (length < 0)
        return -RAMFS_EINVAL;
    if (entry->pipe != NULL ||
        entry->node == NULL || entry->node->type != RAMFS_FILE)
        return -RAMFS_EINVAL;
    return -RAMFS_EROFS;
}

int64_t ramfs_fsync(int fd)
{
    if (ramfs_get_ofd(fd) == NULL)
        return -RAMFS_EBADF;
    return 0;
}

int64_t ramfs_fdatasync(int fd)
{
    return ramfs_fsync(fd);
}

int64_t ramfs_readlinkat(int dirfd, const char *path, char *buf, uint64_t len)
{
    const struct ramfs_node *node;
    int rc;

    (void)buf;
    (void)len;
    rc = ramfs_find_node(dirfd, path, &node);
    if (rc < 0)
        return rc;
    return -RAMFS_EINVAL; /* The read-only ramfs has no symlink nodes. */
}

int64_t ramfs_mknodat(int dirfd, const char *path, int mode, uint64_t dev)
{
    (void)dirfd;
    (void)path;
    (void)mode;
    (void)dev;
    return -RAMFS_EROFS;
}

int64_t ramfs_chmodat(int dirfd, const char *path, int mode, int flags)
{
    (void)dirfd;
    (void)path;
    (void)mode;
    (void)flags;
    return -RAMFS_EROFS;
}

int64_t ramfs_fchmod(int fd, int mode)
{
    (void)mode;
    if (ramfs_get_ofd(fd) == NULL)
        return -RAMFS_EBADF;
    return -RAMFS_EROFS;
}

int64_t ramfs_chownat(int dirfd, const char *path, uint32_t uid, uint32_t gid,
                      int flags)
{
    (void)dirfd;
    (void)path;
    (void)uid;
    (void)gid;
    (void)flags;
    return -RAMFS_EROFS;
}

int64_t ramfs_fchown(int fd, uint32_t uid, uint32_t gid)
{
    (void)uid;
    (void)gid;
    if (ramfs_get_ofd(fd) == NULL)
        return -RAMFS_EBADF;
    return -RAMFS_EROFS;
}

int64_t ramfs_utimensat(int dirfd, const char *path,
                        const struct ks_host_timespec *times, int flags)
{
    (void)dirfd;
    (void)path;
    (void)times;
    (void)flags;
    return -RAMFS_EROFS;
}

int64_t ramfs_statfs(const char *path, struct ks_host_statfs *out)
{
    const struct ramfs_node *node;
    int rc;

    if (out == NULL)
        return -14; /* EFAULT */
    rc = ramfs_find_node(KS_AT_FDCWD, path, &node);
    if (rc < 0)
        return rc;
    ramfs_fill_statfs(out);
    return 0;
}

int64_t ramfs_fstatfs(int fd, struct ks_host_statfs *out)
{
    if (out == NULL)
        return -14; /* EFAULT */
    if (ramfs_get_ofd(fd) == NULL)
        return -RAMFS_EBADF;
    ramfs_fill_statfs(out);
    return 0;
}

int64_t ramfs_linkat(int olddirfd, const char *oldpath, int newdirfd,
                     const char *newpath, int flags)
{
    (void)olddirfd;
    (void)oldpath;
    (void)newdirfd;
    (void)newpath;
    (void)flags;
    return -RAMFS_EROFS;
}

int64_t ramfs_symlinkat(const char *target, int newdirfd,
                        const char *linkpath)
{
    (void)target;
    (void)newdirfd;
    (void)linkpath;
    return -RAMFS_EROFS;
}

static struct ramfs_eventfd *ramfs_eventfd_alloc(void)
{
    for (uint32_t i = 0U; i < RAMFS_MAX_EVENTFDS; i++) {
        if (g_eventfds[i].used)
            continue;
        g_eventfds[i] = (struct ramfs_eventfd){ 0 };
        g_eventfds[i].used = true;
        return &g_eventfds[i];
    }
    return NULL;
}

static struct ramfs_epoll *ramfs_epoll_alloc(void)
{
    for (uint32_t i = 0U; i < RAMFS_MAX_EPOLLS; i++) {
        if (g_epolls[i].used)
            continue;
        g_epolls[i] = (struct ramfs_epoll){ 0 };
        g_epolls[i].used = true;
        return &g_epolls[i];
    }
    return NULL;
}

int64_t ramfs_eventfd2(uint32_t initval, int flags)
{
    struct ramfs_eventfd *eventfd;
    struct ramfs_ofd *ofd;
    int fd;

    if ((flags & ~(KS_EFD_SEMAPHORE | KS_EFD_NONBLOCK |
                   KS_EFD_CLOEXEC)) != 0)
        return -RAMFS_EINVAL;
    eventfd = ramfs_eventfd_alloc();
    if (eventfd == NULL)
        return -24; /* EMFILE */
    ofd = ramfs_ofd_alloc(NULL, KS_O_RDWR |
                                   ((flags & KS_EFD_NONBLOCK) != 0
                                        ? KS_O_NONBLOCK
                                        : 0));
    if (ofd == NULL) {
        eventfd->used = false;
        return -23; /* ENFILE */
    }
    eventfd->counter = initval;
    eventfd->semaphore = (flags & KS_EFD_SEMAPHORE) != 0;
    ofd->eventfd = eventfd;
    fd = ramfs_fd_alloc(ofd, (flags & KS_EFD_CLOEXEC) != 0);
    if (fd < 0) {
        ramfs_ofd_put(ofd);
        return fd;
    }
    return fd;
}

int64_t ramfs_epoll_create1(int flags)
{
    struct ramfs_epoll *epoll;
    struct ramfs_ofd *ofd;
    int fd;

    if ((flags & ~KS_EPOLL_CLOEXEC) != 0)
        return -RAMFS_EINVAL;
    epoll = ramfs_epoll_alloc();
    if (epoll == NULL)
        return -24; /* EMFILE */
    ofd = ramfs_ofd_alloc(NULL, KS_O_RDWR);
    if (ofd == NULL) {
        epoll->used = false;
        return -23; /* ENFILE */
    }
    ofd->epoll = epoll;
    fd = ramfs_fd_alloc(ofd, (flags & KS_EPOLL_CLOEXEC) != 0);
    if (fd < 0) {
        ramfs_ofd_put(ofd);
        return fd;
    }
    return fd;
}

int64_t ramfs_epoll_ctl(int epfd, int op, int fd, uint32_t events,
                        uint64_t data)
{
    struct ramfs_ofd *ep_ofd = ramfs_get_ofd(epfd);
    struct ramfs_epoll *epoll;
    uint32_t i;

    if (ep_ofd == NULL || ep_ofd->epoll == NULL)
        return -RAMFS_EBADF;
    if (fd == epfd)
        return -RAMFS_EINVAL;
    if (ramfs_get_ofd(fd) == NULL)
        return -RAMFS_EBADF;
    epoll = ep_ofd->epoll;
    if (op == KS_EPOLL_CTL_ADD) {
        for (i = 0U; i < epoll->count; i++) {
            if (epoll->items[i].fd == fd)
                return -17; /* EEXIST */
        }
        if (epoll->count >= RAMFS_MAX_EPOLL_ITEMS)
            return -12; /* ENOMEM */
        epoll->items[epoll->count].fd = fd;
        epoll->items[epoll->count].events = events;
        epoll->items[epoll->count].data = data;
        epoll->count++;
        return 0;
    }
    if (op == KS_EPOLL_CTL_DEL) {
        for (i = 0U; i < epoll->count; i++) {
            if (epoll->items[i].fd != fd)
                continue;
            epoll->items[i] = epoll->items[epoll->count - 1U];
            epoll->count--;
            return 0;
        }
        return -2; /* ENOENT */
    }
    if (op == KS_EPOLL_CTL_MOD) {
        for (i = 0U; i < epoll->count; i++) {
            if (epoll->items[i].fd != fd)
                continue;
            epoll->items[i].events = events;
            epoll->items[i].data = data;
            return 0;
        }
        return -2; /* ENOENT */
    }
    return -RAMFS_EINVAL;
}

int64_t ramfs_epoll_pwait(int epfd, struct ks_host_epoll_event *events,
                          int maxevents, int timeout_ms)
{
    struct ramfs_ofd *ep_ofd = ramfs_get_ofd(epfd);
    uint64_t deadline_ns = 0U;
    uint32_t limit;

    if (events == NULL || maxevents <= 0)
        return -RAMFS_EINVAL;
    if (ep_ofd == NULL || ep_ofd->epoll == NULL)
        return -RAMFS_EBADF;
    limit = (uint32_t)maxevents;
    if (limit > RAMFS_MAX_EPOLL_ITEMS)
        limit = RAMFS_MAX_EPOLL_ITEMS;
    if (timeout_ms > 0)
        deadline_ns = kt_time_now_ns() +
                      (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        struct ramfs_epoll *epoll = ep_ofd->epoll;
        uint32_t ready = 0U;

        if (user_process_signal_pending_effective())
            return -RAMFS_EINTR;
        for (uint32_t i = 0U; i < epoll->count && ready < limit; i++) {
            struct ramfs_ofd *target = ramfs_get_ofd(epoll->items[i].fd);
            uint16_t revents;

            if (target == NULL)
                continue;
            revents = ramfs_poll_revents(target,
                                         (uint16_t)epoll->items[i].events);
            revents &= (uint16_t)(epoll->items[i].events |
                                  KS_POLLERR | KS_POLLHUP);
            if (revents == 0U)
                continue;
            events[ready].events = revents;
            events[ready].data = epoll->items[i].data;
            ready++;
        }
        if (ready > 0U)
            return (int64_t)ready;
        if (timeout_ms == 0)
            return 0;
        if (timeout_ms > 0 && kt_time_now_ns() >= deadline_ns)
            return 0;
        kt_sched_yield();
    }
}
