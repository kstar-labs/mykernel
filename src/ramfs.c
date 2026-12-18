/* Minimal read-only ramfs for the initial busybox root. */
#include "ramfs.h"

#include "kb.h"
#include "serial.h"

#define RAMFS_MAX_FDS 16
#define RAMFS_PATH_MAX 128
#define RAMFS_EROFS 30
#define RAMFS_ENOENT 2
#define RAMFS_EISDIR 21
#define RAMFS_ENOTDIR 20
#define RAMFS_EBADF 9
#define RAMFS_ENAMETOOLONG 36
#define RAMFS_ESPIPE 29
#define RAMFS_EACCES 13

extern char busybox_elf_start[];
extern char busybox_elf_end[];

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

struct ramfs_fd {
    const struct ramfs_node *node;
    uint64_t offset;
    int flags;
    bool used;
};

static const char root_hello[] = "hello from rootfs\n";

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
};

static struct ramfs_fd g_fds[RAMFS_MAX_FDS];

static int path_join(const char *path, char *out, size_t capacity)
{
    const char *src = path;
    size_t len = 0U;

    if (path == NULL || path[0] == '\0')
        return -RAMFS_ENOENT;
    if (path[0] == '.' && (path[1] == '\0' ||
                           (path[1] == '.' && path[2] == '\0') ||
                           path[1] == '/')) {
        if (path[1] == '/')
            src = path + 1;
        else
            src = "/";
    }
    if (src[0] != '/') {
        if (capacity < 2U)
            return -RAMFS_ENAMETOOLONG;
        out[len++] = '/';
    }
    while (src[len - (src[0] != '/' ? 1U : 0U)] != '\0') {
        if (len + 1U >= capacity)
            return -RAMFS_ENAMETOOLONG;
        out[len] = src[len - (src[0] != '/' ? 1U : 0U)];
        len++;
    }
    out[len] = '\0';
    return 0;
}

static const struct ramfs_node *ramfs_lookup(const char *path)
{
    char full[RAMFS_PATH_MAX];

    if (path_join(path, full, sizeof(full)) != 0)
        return NULL;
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

static struct ramfs_fd *ramfs_get_fd(int fd)
{
    if (fd < 0 || fd >= RAMFS_MAX_FDS || !g_fds[fd].used)
        return NULL;
    return &g_fds[fd];
}

static void ramfs_console_write(const uint8_t *data, uint64_t len)
{
    for (uint64_t i = 0U; i < len; i++)
        kb_debug_putc((char)data[i]);
}

void ramfs_init(void)
{
    for (size_t i = 0U; i < RAMFS_MAX_FDS; i++)
        g_fds[i] = (struct ramfs_fd){ 0 };
    g_fds[0].used = true;
    g_fds[0].node = &g_nodes[8];
    g_fds[0].flags = KS_O_RDONLY;
    g_fds[1].used = true;
    g_fds[1].node = &g_nodes[8];
    g_fds[1].flags = KS_O_WRONLY;
    g_fds[2].used = true;
    g_fds[2].node = &g_nodes[8];
    g_fds[2].flags = KS_O_WRONLY;
    for (size_t i = 4U; i <= 7U; i++)
        g_nodes[i].size = (uint64_t)(busybox_elf_end - busybox_elf_start);
    g_nodes[9].size = (uint64_t)(busybox_elf_end - busybox_elf_start);
}

int64_t ramfs_openat(int dirfd, const char *path, int flags, int mode)
{
    const struct ramfs_node *node;
    int access_mode = flags & KS_O_ACCMODE;

    (void)dirfd;
    (void)mode;
    if (path == NULL)
        return -RAMFS_ENOENT;
    node = ramfs_lookup(path);
    if (node == NULL)
        return -RAMFS_ENOENT;
    if ((flags & KS_O_DIRECTORY) != 0 && node->type != RAMFS_DIR)
        return -RAMFS_ENOTDIR;
    if (node->type == RAMFS_FILE && access_mode != KS_O_RDONLY)
        return -RAMFS_EROFS;
    if (node->type == RAMFS_DIR && access_mode != KS_O_RDONLY)
        return -RAMFS_EISDIR;
    for (int fd = 3; fd < RAMFS_MAX_FDS; fd++) {
        if (g_fds[fd].used)
            continue;
        g_fds[fd].used = true;
        g_fds[fd].node = node;
        g_fds[fd].offset = 0U;
        g_fds[fd].flags = flags;
        return fd;
    }
    return -24; /* EMFILE */
}

int64_t ramfs_close(int fd)
{
    struct ramfs_fd *entry = ramfs_get_fd(fd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (fd >= 3)
        *entry = (struct ramfs_fd){ 0 };
    return 0;
}

int64_t ramfs_read(int fd, void *kbuf, uint64_t len)
{
    struct ramfs_fd *entry = ramfs_get_fd(fd);
    const struct ramfs_node *node;
    uint64_t available;
    uint8_t *dst = (uint8_t *)kbuf;

    if (entry == NULL || (kbuf == NULL && len != 0U))
        return -RAMFS_EBADF;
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
    struct ramfs_fd *entry = ramfs_get_fd(fd);
    const uint8_t *src = (const uint8_t *)kbuf;

    if (entry == NULL || (kbuf == NULL && len != 0U))
        return -RAMFS_EBADF;
    if (entry->node->type != RAMFS_CHAR)
        return -RAMFS_EROFS;
    if (entry->node->ino != 11U)
        ramfs_console_write(src, len);
    return (int64_t)len;
}

int64_t ramfs_lseek(int fd, int64_t offset, int whence)
{
    struct ramfs_fd *entry = ramfs_get_fd(fd);
    int64_t base;

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (entry->node->type == RAMFS_CHAR)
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
    struct ramfs_fd *entry = ramfs_get_fd(fd);

    if (entry == NULL || out == NULL)
        return -RAMFS_EBADF;
    ramfs_fill_stat(entry->node, out);
    return 0;
}

int64_t ramfs_newfstatat(int dirfd, const char *path,
                         struct ks_host_stat *out, int flags)
{
    const struct ramfs_node *node;

    (void)dirfd;
    (void)flags;
    if (out == NULL)
        return -RAMFS_EBADF;
    node = ramfs_lookup(path);
    if (node == NULL)
        return -RAMFS_ENOENT;
    ramfs_fill_stat(node, out);
    return 0;
}

int64_t ramfs_getcwd(char *buf, uint64_t size)
{
    if (buf == NULL || size < 2U)
        return -34; /* ERANGE */
    buf[0] = '/';
    buf[1] = '\0';
    return 2;
}

int64_t ramfs_dup(int oldfd)
{
    struct ramfs_fd *entry = ramfs_get_fd(oldfd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    for (int new_fd = 0; new_fd < RAMFS_MAX_FDS; new_fd++) {
        if (g_fds[new_fd].used)
            continue;
        g_fds[new_fd] = *entry;
        return new_fd;
    }
    return -24; /* EMFILE */
}

int64_t ramfs_dup3(int oldfd, int newfd, int flags)
{
    struct ramfs_fd *entry = ramfs_get_fd(oldfd);

    (void)flags;
    if (entry == NULL || newfd < 0 || newfd >= RAMFS_MAX_FDS || oldfd == newfd)
        return -RAMFS_EBADF;
    g_fds[newfd] = *entry;
    return newfd;
}

int64_t ramfs_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms)
{
    int ready = 0;

    (void)timeout_ms;
    if (fds == NULL)
        return -RAMFS_EBADF;
    for (uint32_t i = 0U; i < nfds; i++) {
        struct ramfs_fd *entry = ramfs_get_fd(fds[i].fd);

        fds[i].revents = 0U;
        if (entry == NULL) {
            fds[i].revents = KS_POLLNVAL;
            ready++;
            continue;
        }
        if (entry->node->type == RAMFS_FILE && entry->offset < entry->node->size)
            fds[i].revents |= KS_POLLIN;
        else if (entry->node->type == RAMFS_CHAR)
            fds[i].revents |= KS_POLLIN;
        if (fds[i].revents != 0U)
            ready++;
    }
    return ready;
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
};
static const struct ramfs_dirent_desc bin_entries[] = {
    { ".", KS_DT_DIR, 2U },
    { "..", KS_DT_DIR, 1U },
    { "busybox", KS_DT_REG, 5U },
    { "sh", KS_DT_REG, 6U },
    { "cat", KS_DT_REG, 7U },
    { "echo", KS_DT_REG, 8U },
    { "ls", KS_DT_REG, 10U },
};
static const struct ramfs_dirent_desc dev_entries[] = {
    { ".", KS_DT_DIR, 3U },
    { "..", KS_DT_DIR, 1U },
    { "console", KS_DT_CHR, 9U },
    { "null", KS_DT_CHR, 11U },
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
    *count = 0U;
    return NULL;
}

int64_t ramfs_getdents64(int fd, void *kbuf, uint64_t count)
{
    struct ramfs_fd *entry = ramfs_get_fd(fd);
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
    struct ramfs_fd *entry = ramfs_get_fd(fd);

    if (entry == NULL)
        return -RAMFS_EBADF;
    if (entry->node->type != RAMFS_CHAR)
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
    struct ramfs_fd *entry = ramfs_get_fd(fd);
    int start_fd;

    if (entry == NULL)
        return -RAMFS_EBADF;
    switch (cmd) {
    case KS_F_DUPFD:
    case KS_F_DUPFD_CLOEXEC:
        start_fd = arg > 3U ? (int)arg : 3;
        for (int new_fd = start_fd; new_fd < RAMFS_MAX_FDS; new_fd++) {
            if (g_fds[new_fd].used)
                continue;
            g_fds[new_fd] = *entry;
            return new_fd;
        }
        return -24; /* EMFILE */
    case KS_F_GETFD:
        return 0;
    case KS_F_SETFD:
        return 0;
    case KS_F_GETFL:
        return entry->flags;
    case KS_F_SETFL:
        entry->flags = (int)arg;
        return 0;
    default:
        return -RAMFS_EBADF;
    }
}

int64_t ramfs_faccessat(int dirfd, const char *path, int mode, int flags)
{
    const struct ramfs_node *node;

    (void)dirfd;
    (void)mode;
    (void)flags;
    node = ramfs_lookup(path);
    if (node == NULL)
        return -RAMFS_ENOENT;
    return 0;
}
