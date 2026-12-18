/* Minimal read-only ramfs for the initial busybox root. */
#include "ramfs.h"

#include "kb.h"
#include "serial.h"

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

struct ramfs_ofd {
    const struct ramfs_node *node;
    uint64_t offset;
    int flags;
    uint32_t refs;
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
    { "/bin/usertest", RAMFS_FILE, (const uint8_t *)user_elf_start, 0U, 12U },
};

static struct ramfs_fd g_boot_fds[RAMFS_MAX_FDS];
static struct ramfs_fd *g_active_fds;
static struct ramfs_ofd g_ofds[RAMFS_MAX_OFDS];

static struct ramfs_fd *ramfs_fds(void)
{
    return g_active_fds != NULL ? g_active_fds : g_boot_fds;
}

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

static void ramfs_console_write(const uint8_t *data, uint64_t len)
{
    for (uint64_t i = 0U; i < len; i++)
        kb_debug_putc((char)data[i]);
}

void ramfs_fd_table_clear(struct ramfs_fd *fds)
{
    if (fds == NULL)
        return;
    for (uint32_t i = 0U; i < RAMFS_MAX_FDS; i++) {
        if (fds[i].used)
            ramfs_ofd_put(fds[i].ofd);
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

int ramfs_get_file(const char *path, const uint8_t **data, uint64_t *size)
{
    const struct ramfs_node *node;

    if (path == NULL || data == NULL || size == NULL)
        return -RAMFS_ENOENT;
    node = ramfs_lookup(path);
    if (node == NULL)
        return -RAMFS_ENOENT;
    if (node->type != RAMFS_FILE)
        return -RAMFS_EISDIR;
    if (node->data == NULL || node->size == 0U)
        return -RAMFS_ENOENT;
    *data = node->data;
    *size = node->size;
    return 0;
}

void ramfs_init(void)
{
    ramfs_fd_table_init(g_boot_fds);
    ramfs_set_active_fds(g_boot_fds);
    for (size_t i = 4U; i <= 7U; i++)
        g_nodes[i].size = (uint64_t)(busybox_elf_end - busybox_elf_start);
    g_nodes[9].size = (uint64_t)(busybox_elf_end - busybox_elf_start);
    g_nodes[11].size = (uint64_t)(user_elf_end - user_elf_start);
}

int64_t ramfs_openat(int dirfd, const char *path, int flags, int mode)
{
    const struct ramfs_node *node;
    struct ramfs_fd *fds = ramfs_fds();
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
    struct ramfs_ofd *entry = ramfs_get_ofd(fd);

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

int64_t ramfs_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms)
{
    int ready = 0;

    (void)timeout_ms;
    if (fds == NULL)
        return -RAMFS_EBADF;
    for (uint32_t i = 0U; i < nfds; i++) {
        struct ramfs_ofd *entry = ramfs_get_ofd(fds[i].fd);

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
    { "usertest", KS_DT_REG, 12U },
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

    (void)dirfd;
    (void)mode;
    (void)flags;
    node = ramfs_lookup(path);
    if (node == NULL)
        return -RAMFS_ENOENT;
    return 0;
}
