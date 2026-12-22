/*
 * Minimal mykernel VFS dispatch.
 *
 * ramfs remains the root filesystem and owns pseudo file objects (pipes,
 * ttys, eventfd, epoll). A kernel-mounted ext4 filesystem is exposed as a
 * subtree, currently /mnt, through the same ks host file operations.
 */
#include "vfs.h"

#include "net/klwip_socket.h"

#include "ramfs.h"
#include "klwext4_port.h"

#include "kproc.h"
#include "kt.h"

#include "klwext4.h"

#ifndef EXDEV
#define EXDEV 18
#endif

#ifndef EOK
#define EOK 0
#endif

#define VFS_PATH_MAX          512U
#define VFS_MAX_MOUNTS        4U
#define VFS_EXT4_MAX_OFDS     128U
#define VFS_UTIME_NOW         ((int64_t)((1U << 30) - 1U))
#define VFS_UTIME_OMIT        ((int64_t)((1U << 30) - 2U))

#ifndef KS_S_IFBLK
#define KS_S_IFBLK            0060000
#endif

enum vfs_fs_type {
    VFS_FS_NONE = 0,
    VFS_FS_RAMFS = 1,
    VFS_FS_EXT4 = 2,
};

struct vfs_mount {
    bool used;
    enum vfs_fs_type type;
    char target[VFS_PATH_MAX];
};

struct vfs_ext4_pending {
    bool valid;
    uint8_t inode_type;
    uint8_t name_len;
    uint32_t inode;
    char name[256];
};

struct vfs_ext4_ofd {
    struct kproc_file file;
    bool used;
    bool is_dir;
    int flags;
    uint64_t dir_seq;
    struct vfs_ext4_pending pending;
    union {
        struct ext4_file file;
        struct ext4_dir dir;
    } u;
    char path[VFS_PATH_MAX];
};

static struct vfs_mount g_mounts[VFS_MAX_MOUNTS];
static struct vfs_ext4_ofd g_ext4_ofds[VFS_EXT4_MAX_OFDS];

static struct vfs_ext4_ofd *vfs_ext4_lookup_fd(int fd);

static void vfs_zero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;

    while (n-- > 0U)
        *p++ = 0U;
}

static size_t vfs_strlen(const char *s)
{
    size_t n = 0U;

    while (s[n] != '\0')
        n++;
    return n;
}

static bool vfs_streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int vfs_copy_path(char *dst, size_t capacity, const char *src)
{
    size_t n = 0U;

    if (src == NULL || capacity == 0U)
        return -EINVAL;
    while (src[n] != '\0') {
        if (n + 1U >= capacity)
            return -ENAMETOOLONG;
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
    return 0;
}

static int vfs_normalize_mount_target(const char *target, char *out,
                                      size_t capacity)
{
    size_t len;

    if (target == NULL || target[0] != '/')
        return -EINVAL;
    len = vfs_strlen(target);
    while (len > 1U && target[len - 1U] == '/')
        len--;
    if (len + 1U > capacity)
        return -ENAMETOOLONG;
    for (size_t i = 0U; i < len; i++)
        out[i] = target[i];
    out[len] = '\0';
    return 0;
}

static bool vfs_path_prefix(const char *path, const char *prefix,
                            size_t *prefix_len)
{
    size_t len = vfs_strlen(prefix);

    for (size_t i = 0U; i < len; i++) {
        if (path[i] != prefix[i])
            return false;
    }
    if (path[len] != '\0' && path[len] != '/')
        return false;
    if (prefix_len != NULL)
        *prefix_len = len;
    return true;
}

void vfs_init(void)
{
    vfs_zero(g_mounts, sizeof(g_mounts));
}

int vfs_mount_ext4(const char *target)
{
    char normalized[VFS_PATH_MAX];
    int rc;

    rc = vfs_normalize_mount_target(target, normalized, sizeof(normalized));
    if (rc < 0)
        return rc;
    if (vfs_streq(normalized, "/"))
        return -EINVAL;

    for (uint32_t i = 0U; i < VFS_MAX_MOUNTS; i++) {
        if (g_mounts[i].used && vfs_streq(g_mounts[i].target, normalized)) {
            if (g_mounts[i].type == VFS_FS_EXT4)
                return 0;
            return -EBUSY;
        }
    }
    for (uint32_t i = 0U; i < VFS_MAX_MOUNTS; i++) {
        if (g_mounts[i].used)
            continue;
        g_mounts[i].used = true;
        g_mounts[i].type = VFS_FS_EXT4;
        rc = vfs_copy_path(g_mounts[i].target, sizeof(g_mounts[i].target),
                           normalized);
        if (rc < 0) {
            g_mounts[i].used = false;
            return rc;
        }
        return 0;
    }
    return -ENOSPC;
}

int vfs_umount_ext4(const char *target)
{
    char normalized[VFS_PATH_MAX];
    int rc;

    rc = vfs_normalize_mount_target(target, normalized, sizeof(normalized));
    if (rc < 0)
        return rc;
    for (uint32_t i = 0U; i < VFS_MAX_MOUNTS; i++) {
        if (!g_mounts[i].used || g_mounts[i].type != VFS_FS_EXT4)
            continue;
        if (!vfs_streq(g_mounts[i].target, normalized))
            continue;
        g_mounts[i].used = false;
        g_mounts[i].type = VFS_FS_NONE;
        g_mounts[i].target[0] = '\0';
        return 0;
    }
    return -ENOENT;
}

static struct vfs_mount *vfs_find_mount(const char *path)
{
    struct vfs_mount *best = NULL;
    size_t best_len = 0U;

    for (uint32_t i = 0U; i < VFS_MAX_MOUNTS; i++) {
        size_t len;

        if (!g_mounts[i].used)
            continue;
        if (!vfs_path_prefix(path, g_mounts[i].target, &len))
            continue;
        if (best == NULL || len > best_len) {
            best = &g_mounts[i];
            best_len = len;
        }
    }
    return best;
}

static int vfs_path_to_ext4(const char *path, const struct vfs_mount *mount,
                            char *out, size_t capacity)
{
    size_t target_len = vfs_strlen(mount->target);

    if (vfs_streq(path, mount->target)) {
        if (target_len + 2U > capacity)
            return -ENAMETOOLONG;
        for (size_t i = 0U; i < target_len; i++)
            out[i] = mount->target[i];
        out[target_len] = '/';
        out[target_len + 1U] = '\0';
        return 0;
    }
    return vfs_copy_path(out, capacity, path);
}

static int vfs_normalize_path(int dirfd, const char *path, char *out,
                              size_t capacity)
{
    char combined[VFS_PATH_MAX];
    char base[VFS_PATH_MAX];
    uint16_t component_start[VFS_PATH_MAX / 2U + 1U];
    uint16_t component_len[VFS_PATH_MAX / 2U + 1U];
    size_t component_count = 0U;
    size_t combined_len = 0U;
    int rc;

    if (path == NULL || path[0] == '\0')
        return -ENOENT;

    if (path[0] == '/') {
        rc = vfs_copy_path(combined, sizeof(combined), path);
        if (rc < 0)
            return rc;
    } else {
        if (dirfd == KS_AT_FDCWD) {
            const char *cwd = kproc_process_current_cwd();

            if (cwd == NULL || cwd[0] == '\0')
                cwd = "/";
            rc = vfs_copy_path(base, sizeof(base), cwd);
            if (rc < 0)
                return rc;
        } else {
            struct vfs_ext4_ofd *ofd = vfs_ext4_lookup_fd(dirfd);

            if (ofd != NULL) {
                if (!ofd->is_dir)
                    return -ENOTDIR;
                rc = vfs_copy_path(base, sizeof(base), ofd->path);
            } else {
                int64_t path_rc = ramfs_fd_dir_path(dirfd, base,
                                                    sizeof(base));

                rc = path_rc < 0 ? (int)path_rc : 0;
            }
            if (rc < 0)
                return rc;
        }
        combined_len = vfs_strlen(base);
        if (combined_len + 2U + vfs_strlen(path) > sizeof(combined))
            return -ENAMETOOLONG;
        for (size_t i = 0U; i < combined_len; i++)
            combined[i] = base[i];
        if (combined_len == 0U || combined[combined_len - 1U] != '/')
            combined[combined_len++] = '/';
        for (size_t i = 0U; path[i] != '\0'; i++)
            combined[combined_len++] = path[i];
        combined[combined_len] = '\0';
    }

    {
        size_t i = 0U;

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
                return -ENAMETOOLONG;
            component_start[component_count] = (uint16_t)start;
            component_len[component_count] = (uint16_t)(i - start);
            component_count++;
        }
    }

    if (capacity < 2U)
        return -ENAMETOOLONG;
    {
        size_t out_len = 1U;

        out[0] = '/';
        for (size_t c = 0U; c < component_count; c++) {
            if (out_len > 1U)
                out[out_len++] = '/';
            if (out_len + component_len[c] + 1U > capacity)
                return -ENAMETOOLONG;
            for (size_t k = 0U; k < component_len[c]; k++)
                out[out_len++] = combined[component_start[c] + k];
        }
        out[out_len] = '\0';
    }
    return 0;
}

static void vfs_ext4_file_release(struct kproc_file *file)
{
    struct vfs_ext4_ofd *ofd = file != NULL
        ? (struct vfs_ext4_ofd *)file->data : NULL;

    if (ofd == NULL || !ofd->used)
        return;
    mykernel_klwext4_lock();
    if (ofd->is_dir)
        (void)ext4_dir_close(&ofd->u.dir);
    else
        (void)ext4_fclose(&ofd->u.file);
    mykernel_klwext4_unlock();
    vfs_zero(ofd, sizeof(*ofd));
}

static const struct kproc_file_ops g_vfs_ext4_file_ops = {
    .release = vfs_ext4_file_release,
    .data = NULL,
};

static struct vfs_ext4_ofd *vfs_ext4_lookup_fd(int fd)
{
    struct kproc_process *process = kproc_process_current();
    struct kproc_file *file;

    if (process == NULL)
        return NULL;
    file = kproc_process_fd_get(process, fd);
    if (file == NULL || file->ops != &g_vfs_ext4_file_ops ||
        file->data == NULL)
        return NULL;
    return (struct vfs_ext4_ofd *)file->data;
}

static struct vfs_ext4_ofd *vfs_ext4_ofd_alloc(void)
{
    for (uint32_t i = 0U; i < VFS_EXT4_MAX_OFDS; i++) {
        if (g_ext4_ofds[i].used)
            continue;
        vfs_zero(&g_ext4_ofds[i], sizeof(g_ext4_ofds[i]));
        g_ext4_ofds[i].used = true;
        return &g_ext4_ofds[i];
    }
    return NULL;
}

static void vfs_ext4_ofd_clear(struct vfs_ext4_ofd *ofd)
{
    if (ofd != NULL)
        vfs_zero(ofd, sizeof(*ofd));
}

static int vfs_ext4_ofd_path(const struct vfs_ext4_ofd *ofd, char *out,
                             size_t capacity)
{
    struct vfs_mount *mount;

    if (ofd == NULL || ofd->path[0] != '/')
        return -EBADF;
    mount = vfs_find_mount(ofd->path);
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return -ENOENT;
    return vfs_path_to_ext4(ofd->path, mount, out, capacity);
}

static int vfs_ext4_probe_locked(const char *path, struct ext4_sblock **sb,
                                 struct ext4_inode *inode, uint32_t *ino,
                                 bool *exists)
{
    int rc;

    rc = ext4_get_sblock(path, sb);
    if (rc != EOK)
        return -rc;
    rc = ext4_raw_inode_fill(path, ino, inode);
    if (rc == ENOENT) {
        *exists = false;
        return 0;
    }
    if (rc != EOK)
        return -rc;
    *exists = true;
    return 0;
}

static int vfs_ext4_fill_stat_locked(const char *path,
                                     struct ks_host_stat *out)
{
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    uint32_t mode;
    int rc;

    rc = vfs_ext4_probe_locked(path, &sb, &inode, &ino, &exists);
    if (rc < 0)
        return rc;
    if (!exists)
        return -ENOENT;

    vfs_zero(out, sizeof(*out));
    mode = ext4_inode_get_mode(sb, &inode);
    out->dev = 0U;
    out->ino = ino;
    out->nlink = ext4_inode_get_links_cnt(&inode);
    out->mode = mode;
    out->uid = ext4_inode_get_uid(&inode);
    out->gid = ext4_inode_get_gid(&inode);
    out->size = (int64_t)ext4_inode_get_size(sb, &inode);
    out->blksize = (int64_t)ext4_sb_get_block_size(sb);
    out->blocks = (int64_t)ext4_inode_get_blocks_count(sb, &inode);
    out->atime_sec = (int64_t)ext4_inode_get_access_time(&inode);
    out->mtime_sec = (int64_t)ext4_inode_get_modif_time(&inode);
    out->ctime_sec = (int64_t)ext4_inode_get_change_inode_time(&inode);
    if ((mode & KS_S_IFMT) == KS_S_IFCHR ||
        (mode & KS_S_IFMT) == KS_S_IFBLK)
        out->rdev = ext4_inode_get_dev(&inode);
    return 0;
}

static int vfs_ext4_fill_statfs_locked(const char *path,
                                       struct ks_host_statfs *out)
{
    struct ext4_mount_stats stats;
    int rc;

    rc = ext4_mount_point_stats(path, &stats);
    if (rc != EOK)
        return -rc;
    vfs_zero(out, sizeof(*out));
    out->f_type = EXT4_SUPERBLOCK_MAGIC;
    out->f_bsize = stats.block_size;
    out->f_blocks = stats.blocks_count;
    out->f_bfree = stats.free_blocks_count;
    out->f_bavail = stats.free_blocks_count;
    out->f_files = stats.inodes_count;
    out->f_ffree = stats.free_inodes_count;
    out->f_namelen = 255;
    out->f_frsize = stats.block_size;
    return 0;
}

static uint8_t vfs_ext4_dir_type(uint8_t type)
{
    switch (type) {
    case EXT4_DE_REG_FILE:
        return KS_DT_REG;
    case EXT4_DE_DIR:
        return KS_DT_DIR;
    case EXT4_DE_CHRDEV:
        return KS_DT_CHR;
    case EXT4_DE_BLKDEV:
        return KS_DT_BLK;
    case EXT4_DE_FIFO:
        return KS_DT_FIFO;
    case EXT4_DE_SOCK:
        return KS_DT_SOCK;
    case EXT4_DE_SYMLINK:
        return KS_DT_LNK;
    default:
        return KS_DT_UNKNOWN;
    }
}

static void vfs_ext4_save_pending(struct vfs_ext4_ofd *ofd,
                                  const struct ext4_direntry *de)
{
    ofd->pending.valid = true;
    ofd->pending.inode = de->inode;
    ofd->pending.inode_type = de->inode_type;
    ofd->pending.name_len = de->name_length;
    for (uint16_t i = 0U; i < de->name_length; i++)
        ofd->pending.name[i] = (char)de->name[i];
    ofd->pending.name[de->name_length] = '\0';
}

static int64_t vfs_ext4_getdents64(struct vfs_ext4_ofd *ofd, void *kbuf,
                                   uint64_t count)
{
    uint8_t *out = (uint8_t *)kbuf;
    uint64_t used = 0U;

    if (kbuf == NULL && count != 0U)
        return -EBADF;
    if (!ofd->is_dir)
        return -ENOTDIR;
    if (count == 0U)
        return 0;

    for (;;) {
        struct ext4_direntry de;
        const struct ext4_direntry *src;
        uint64_t reclen;
        struct ks_host_dirent64 *record;

        if (ofd->pending.valid) {
            de.inode = ofd->pending.inode;
            de.inode_type = ofd->pending.inode_type;
            de.name_length = ofd->pending.name_len;
            for (uint16_t i = 0U; i < sizeof(de.name); i++) {
                if (i < ofd->pending.name_len)
                    de.name[i] = (uint8_t)ofd->pending.name[i];
                else
                    de.name[i] = 0U;
            }
            src = &de;
        } else {
            src = ext4_dir_entry_next(&ofd->u.dir);
            if (src == NULL)
                break;
        }
        reclen = KS_DIRENT64_RECLEN(src->name_length);
        if (reclen > count - used) {
            if (!ofd->pending.valid)
                vfs_ext4_save_pending(ofd, src);
            break;
        }
        if (ofd->pending.valid)
            ofd->pending.valid = false;

        record = (struct ks_host_dirent64 *)(void *)(out + used);
        vfs_zero(out + used, (size_t)reclen);
        record->d_ino = src->inode;
        record->d_off = (int64_t)(ofd->dir_seq + 1U);
        record->d_reclen = (uint16_t)reclen;
        record->d_type = vfs_ext4_dir_type(src->inode_type);
        for (uint16_t i = 0U; i < src->name_length; i++)
            record->d_name[i] = (char)src->name[i];
        record->d_name[src->name_length] = '\0';
        used += reclen;
        ofd->dir_seq++;
    }
    return (int64_t)used;
}

static int vfs_resolve(int dirfd, const char *path, char *full,
                       struct vfs_mount **mount_out)
{
    int rc = vfs_normalize_path(dirfd, path, full, VFS_PATH_MAX);

    if (rc < 0)
        return rc;
    *mount_out = vfs_find_mount(full);
    return 0;
}

int64_t vfs_openat(int dirfd, const char *path, int flags, int mode)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct vfs_ext4_ofd *ofd;
    struct kproc_process *process;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    bool created = false;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_openat(KS_AT_FDCWD, full, flags, mode);

    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;

    ofd = vfs_ext4_ofd_alloc();
    if (ofd == NULL)
        return -ENFILE;

    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    if (rc < 0)
        goto out_locked;

    if (exists) {
        uint32_t type = ext4_inode_get_mode(sb, &inode) &
                        EXT4_INODE_MODE_TYPE_MASK;

        if ((flags & (KS_O_CREAT | KS_O_EXCL)) ==
            (KS_O_CREAT | KS_O_EXCL)) {
            rc = -EEXIST;
            goto out_locked;
        }
        if (type == EXT4_INODE_MODE_DIRECTORY) {
            if ((flags & KS_O_ACCMODE) != KS_O_RDONLY) {
                rc = -EISDIR;
                goto out_locked;
            }
            rc = ext4_dir_open(&ofd->u.dir, ext4_path);
            if (rc != EOK) {
                rc = -rc;
                goto out_locked;
            }
            ofd->is_dir = true;
        } else {
            int ext4_flags = flags &
                (KS_O_ACCMODE | KS_O_CREAT | KS_O_TRUNC | KS_O_APPEND);

            if ((flags & KS_O_DIRECTORY) != 0) {
                rc = -ENOTDIR;
                goto out_locked;
            }
            rc = ext4_fopen2(&ofd->u.file, ext4_path, ext4_flags);
            if (rc != EOK) {
                rc = -rc;
                goto out_locked;
            }
        }
    } else {
        int ext4_flags = flags &
            (KS_O_ACCMODE | KS_O_CREAT | KS_O_TRUNC | KS_O_APPEND);

        if ((flags & KS_O_CREAT) == 0 || (flags & KS_O_DIRECTORY) != 0) {
            rc = -ENOENT;
            goto out_locked;
        }
        rc = ext4_fopen2(&ofd->u.file, ext4_path, ext4_flags);
        if (rc != EOK) {
            rc = -rc;
            goto out_locked;
        }
        created = true;
    }

    if (created) {
        rc = ext4_mode_set(ext4_path, (uint32_t)mode & 07777U);
        if (rc != EOK) {
            if (!ofd->is_dir)
                (void)ext4_fclose(&ofd->u.file);
            rc = -rc;
            goto out_locked;
        }
    }

    ofd->flags = flags & ~KS_O_CLOEXEC;
    rc = vfs_copy_path(ofd->path, sizeof(ofd->path), full);
    if (rc < 0) {
        if (ofd->is_dir)
            (void)ext4_dir_close(&ofd->u.dir);
        else
            (void)ext4_fclose(&ofd->u.file);
        goto out_locked;
    }
    rc = 0;

out_locked:
    mykernel_klwext4_unlock();
    if (rc < 0) {
        vfs_ext4_ofd_clear(ofd);
        return rc;
    }

    kproc_file_init(&ofd->file, &g_vfs_ext4_file_ops, ofd);
    process = kproc_process_current();
    if (process == NULL) {
        kproc_file_release(&ofd->file);
        return -EBADF;
    }
    rc = kproc_process_fd_install(process, &ofd->file,
                                  (flags & KS_O_CLOEXEC) != 0);
    if (rc < 0) {
        kproc_file_release(&ofd->file);
        return rc;
    }
    return rc;
}

int64_t vfs_close(int fd)
{
    struct kproc_process *process = kproc_process_current();

    if (process == NULL)
        return -EBADF;
    return kproc_process_fd_close(process, fd);
}

int64_t vfs_read(int fd, void *kbuf, uint64_t len)
{
    struct vfs_ext4_ofd *ofd;
    size_t rcnt = 0U;
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_read(fd, kbuf, len);
    if (mykernel_socket_is_socket(fd))
        return mykernel_socket_read(fd, kbuf, len);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    if (kbuf == NULL && len != 0U)
        return -EBADF;
    if (ofd->is_dir)
        return -EISDIR;

    mykernel_klwext4_lock();
    rc = ext4_fread(&ofd->u.file, kbuf, (size_t)len, &rcnt);
    mykernel_klwext4_unlock();
    if (rc != EOK)
        return -rc;
    return (int64_t)rcnt;
}

int64_t vfs_write(int fd, const void *kbuf, uint64_t len)
{
    struct vfs_ext4_ofd *ofd;
    size_t wcnt = 0U;
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_write(fd, kbuf, len);
    if (mykernel_socket_is_socket(fd))
        return mykernel_socket_write(fd, kbuf, len);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    if (kbuf == NULL && len != 0U)
        return -EBADF;
    if (ofd->is_dir)
        return -EISDIR;

    mykernel_klwext4_lock();
    rc = ext4_fwrite(&ofd->u.file, kbuf, (size_t)len, &wcnt);
    mykernel_klwext4_unlock();
    if (rc != EOK)
        return -rc;
    return (int64_t)wcnt;
}

int64_t vfs_lseek(int fd, int64_t offset, int whence)
{
    struct vfs_ext4_ofd *ofd;
    uint64_t pos;
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_lseek(fd, offset, whence);
    if (mykernel_socket_is_socket(fd))
        return -29; /* ESPIPE */
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    if (ofd->is_dir)
        return -EINVAL;
    if (whence != KS_SEEK_SET && whence != KS_SEEK_CUR &&
        whence != KS_SEEK_END)
        return -EINVAL;

    mykernel_klwext4_lock();
    rc = ext4_fseek(&ofd->u.file, offset, (uint32_t)whence);
    if (rc != EOK) {
        mykernel_klwext4_unlock();
        return -rc;
    }
    pos = ext4_ftell(&ofd->u.file);
    mykernel_klwext4_unlock();
    return (int64_t)pos;
}

int64_t vfs_fstat(int fd, struct ks_host_stat *out)
{
    struct vfs_ext4_ofd *ofd;
    char ext4_path[VFS_PATH_MAX];
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_fstat(fd, out);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL || out == NULL)
        return -EBADF;
    rc = vfs_ext4_ofd_path(ofd, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;

    mykernel_klwext4_lock();
    rc = vfs_ext4_fill_stat_locked(ext4_path, out);
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_getdents64(int fd, void *kbuf, uint64_t count)
{
    struct vfs_ext4_ofd *ofd;
    int64_t rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_getdents64(fd, kbuf, count);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;

    mykernel_klwext4_lock();
    rc = vfs_ext4_getdents64(ofd, kbuf, count);
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_ftruncate(int fd, int64_t length)
{
    struct vfs_ext4_ofd *ofd;
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_ftruncate(fd, length);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    if (length < 0)
        return -EINVAL;
    if (ofd->is_dir)
        return -EISDIR;

    mykernel_klwext4_lock();
    rc = ext4_ftruncate(&ofd->u.file, (uint64_t)length);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_fsync(int fd)
{
    struct vfs_ext4_ofd *ofd;
    char ext4_path[VFS_PATH_MAX];
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_fsync(fd);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    rc = vfs_ext4_ofd_path(ofd, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_cache_flush(ext4_path);
    if (rc == EOK)
        rc = mykernel_klwext4_flush_device();
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_fdatasync(int fd)
{
    return vfs_fsync(fd);
}

int64_t vfs_dup(int oldfd)
{
    struct kproc_process *process = kproc_process_current();

    if (process == NULL)
        return -EBADF;
    return kproc_process_fd_dup_from(process, oldfd, 0, false);
}

int64_t vfs_dup3(int oldfd, int newfd, int flags)
{
    struct kproc_process *process = kproc_process_current();

    if (process == NULL)
        return -EBADF;
    return kproc_process_fd_dup3(process, oldfd, newfd, (uint32_t)flags);
}

int64_t vfs_fcntl(int fd, int cmd, uint64_t arg)
{
    struct kproc_process *process = kproc_process_current();
    struct vfs_ext4_ofd *ofd;

    if (process == NULL)
        return -EBADF;
    if (ramfs_fd_is_ramfs(fd))
        return ramfs_fcntl(fd, cmd, arg);
    if (mykernel_socket_is_socket(fd))
        return mykernel_socket_fcntl(fd, cmd, arg);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;

    switch (cmd) {
    case KS_F_DUPFD:
    case KS_F_DUPFD_CLOEXEC:
        return kproc_process_fd_dup_from(process, fd, (int)arg,
                                         cmd == KS_F_DUPFD_CLOEXEC);
    case KS_F_GETFD: {
        bool cloexec = false;

        if (kproc_process_fd_get_cloexec(process, fd, &cloexec) < 0)
            return -EBADF;
        return cloexec ? KS_FD_CLOEXEC : 0;
    }
    case KS_F_SETFD:
        return kproc_process_fd_set_cloexec(
                   process, fd, (arg & KS_FD_CLOEXEC) != 0) < 0
                   ? -EBADF : 0;
    case KS_F_GETFL:
        return ofd->flags;
    case KS_F_SETFL: {
        int mask = KS_O_APPEND | KS_O_NONBLOCK | KS_O_ASYNC;

        ofd->flags = (ofd->flags & ~mask) | ((int)arg & mask);
        if (!ofd->is_dir)
            ofd->u.file.flags = (uint32_t)ofd->flags;
        return 0;
    }
    default:
        return -EBADF;
    }
}


int64_t vfs_fstatfs(int fd, struct ks_host_statfs *out)
{
    struct vfs_ext4_ofd *ofd;
    char ext4_path[VFS_PATH_MAX];
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_fstatfs(fd, out);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL || out == NULL)
        return -EBADF;
    rc = vfs_ext4_ofd_path(ofd, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_fill_statfs_locked(ext4_path, out);
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_fchmod(int fd, int mode)
{
    struct vfs_ext4_ofd *ofd;
    char ext4_path[VFS_PATH_MAX];
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_fchmod(fd, mode);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    rc = vfs_ext4_ofd_path(ofd, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_mode_set(ext4_path, (uint32_t)mode & 07777U);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_fchown(int fd, uint32_t uid, uint32_t gid)
{
    struct vfs_ext4_ofd *ofd;
    char ext4_path[VFS_PATH_MAX];
    int rc;

    if (ramfs_fd_is_ramfs(fd))
        return ramfs_fchown(fd, uid, gid);
    ofd = vfs_ext4_lookup_fd(fd);
    if (ofd == NULL)
        return -EBADF;
    rc = vfs_ext4_ofd_path(ofd, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_owner_set(ext4_path, uid, gid);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_ioctl(int fd, uint32_t request, void *kbuf, uint64_t len)
{
    if (ramfs_fd_is_ramfs(fd))
        return ramfs_ioctl(fd, request, kbuf, len);
    if (vfs_ext4_lookup_fd(fd) == NULL)
        return -EBADF;
    return -ENOTTY;
}

int64_t vfs_eventfd2(uint32_t initval, int flags)
{
    return ramfs_eventfd2(initval, flags);
}

int64_t vfs_epoll_create1(int flags)
{
    return ramfs_epoll_create1(flags);
}

int64_t vfs_epoll_ctl(int epfd, int op, int fd, uint32_t events,
                      uint64_t data)
{
    return ramfs_epoll_ctl(epfd, op, fd, events, data);
}

int64_t vfs_epoll_pwait(int epfd, struct ks_host_epoll_event *events,
                        int maxevents, int timeout_ms)
{
    return ramfs_epoll_pwait(epfd, events, maxevents, timeout_ms);
}

int64_t vfs_pipe2(int fds[2], int flags)
{
    return ramfs_pipe2(fds, flags);
}

int64_t vfs_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms)
{
    return ramfs_poll(fds, nfds, timeout_ms);
}

int64_t vfs_getcwd(char *buf, uint64_t size)
{
    return ramfs_getcwd(buf, size);
}

int64_t vfs_chdir(const char *path)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    int rc;

    rc = vfs_resolve(KS_AT_FDCWD, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_chdir(full);

    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    if (rc == 0) {
        if (!exists)
            rc = -ENOENT;
        else if ((ext4_inode_get_mode(sb, &inode) &
                  EXT4_INODE_MODE_TYPE_MASK) !=
                 EXT4_INODE_MODE_DIRECTORY)
            rc = -ENOTDIR;
    }
    mykernel_klwext4_unlock();
    if (rc < 0)
        return rc;
    rc = kproc_process_chdir(full);
    return rc < 0 ? rc : 0;
}

int64_t vfs_newfstatat(int dirfd, const char *path,
                       struct ks_host_stat *out, int flags)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    int rc;

    if (out == NULL)
        return -EBADF;
    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_newfstatat(KS_AT_FDCWD, full, out, flags);
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;

    mykernel_klwext4_lock();
    rc = vfs_ext4_fill_stat_locked(ext4_path, out);
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_faccessat(int dirfd, const char *path, int mode, int flags)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_faccessat(KS_AT_FDCWD, full, mode, flags);

    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    mykernel_klwext4_unlock();
    if (rc < 0)
        return rc;
    return exists ? 0 : -ENOENT;
}

int64_t vfs_unlinkat(int dirfd, const char *path, int flags)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    uint32_t type;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_unlinkat(KS_AT_FDCWD, full, flags);
    if ((flags & ~KS_AT_REMOVEDIR) != 0)
        return -EINVAL;

    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    if (rc == 0 && !exists)
        rc = -ENOENT;
    if (rc == 0) {
        type = ext4_inode_get_mode(sb, &inode) &
               EXT4_INODE_MODE_TYPE_MASK;
        if ((flags & KS_AT_REMOVEDIR) != 0) {
            if (type != EXT4_INODE_MODE_DIRECTORY)
                rc = -ENOTDIR;
            else
                rc = ext4_dir_rm(ext4_path);
        } else {
            if (type == EXT4_INODE_MODE_DIRECTORY)
                rc = -EISDIR;
            else
                rc = ext4_fremove(ext4_path);
        }
        if (rc > 0)
            rc = -rc;
    }
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_mkdirat(int dirfd, const char *path, int mode)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_mkdirat(KS_AT_FDCWD, full, mode);

    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    if (rc == 0) {
        if (exists) {
            rc = -EEXIST;
        } else {
            rc = ext4_dir_mk(ext4_path);
            if (rc == EOK)
                rc = ext4_mode_set(ext4_path, (uint32_t)mode & 07777U);
            if (rc > 0)
                rc = -rc;
        }
    }
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_renameat2(int olddirfd, const char *oldpath, int newdirfd,
                      const char *newpath, int flags)
{
    char old_full[VFS_PATH_MAX];
    char new_full[VFS_PATH_MAX];
    char old_ext4[VFS_PATH_MAX];
    char new_ext4[VFS_PATH_MAX];
    struct vfs_mount *old_mount;
    struct vfs_mount *new_mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    int rc;

    rc = vfs_resolve(olddirfd, oldpath, old_full, &old_mount);
    if (rc < 0)
        return rc;
    rc = vfs_resolve(newdirfd, newpath, new_full, &new_mount);
    if (rc < 0)
        return rc;
    if ((old_mount != NULL && old_mount->type == VFS_FS_EXT4) !=
        (new_mount != NULL && new_mount->type == VFS_FS_EXT4))
        return -EXDEV;
    if (old_mount == NULL || old_mount->type != VFS_FS_EXT4)
        return ramfs_renameat2(KS_AT_FDCWD, old_full, KS_AT_FDCWD,
                               new_full, flags);
    if ((flags & ~KS_RENAME_NOREPLACE) != 0)
        return -EINVAL;

    rc = vfs_path_to_ext4(old_full, old_mount, old_ext4, sizeof(old_ext4));
    if (rc < 0)
        return rc;
    rc = vfs_path_to_ext4(new_full, new_mount, new_ext4, sizeof(new_ext4));
    if (rc < 0)
        return rc;

    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(old_ext4, &sb, &inode, &ino, &exists);
    if (rc == 0 && !exists)
        rc = -ENOENT;
    if (rc == 0 && (flags & KS_RENAME_NOREPLACE) != 0) {
        bool target_exists = false;
        struct ext4_inode target_inode;
        uint32_t target_ino = 0U;

        rc = vfs_ext4_probe_locked(new_ext4, &sb, &target_inode,
                                   &target_ino, &target_exists);
        if (rc == 0 && target_exists)
            rc = -EEXIST;
    }
    if (rc == 0) {
        if ((ext4_inode_get_mode(sb, &inode) &
             EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY)
            rc = ext4_dir_mv(old_ext4, new_ext4);
        else
            rc = ext4_frename(old_ext4, new_ext4);
        if (rc > 0)
            rc = -rc;
    }
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_readlinkat(int dirfd, const char *path, char *buf, uint64_t len)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    size_t rcnt = 0U;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_readlinkat(KS_AT_FDCWD, full, buf, len);
    if (buf == NULL)
        return -EFAULT;
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_readlink(ext4_path, buf, (size_t)len, &rcnt);
    mykernel_klwext4_unlock();
    if (rc != EOK)
        return -rc;
    return (int64_t)rcnt;
}

static int vfs_mode_to_ext4_type(int mode)
{
    switch (mode & KS_S_IFMT) {
    case KS_S_IFCHR:
        return EXT4_DE_CHRDEV;
    case KS_S_IFBLK:
        return EXT4_DE_BLKDEV;
    case KS_S_IFIFO:
        return EXT4_DE_FIFO;
    case KS_S_IFSOCK:
        return EXT4_DE_SOCK;
    default:
        return -EINVAL;
    }
}

int64_t vfs_mknodat(int dirfd, const char *path, int mode, uint64_t dev)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    int filetype;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_mknodat(KS_AT_FDCWD, full, mode, dev);

    filetype = vfs_mode_to_ext4_type(mode);
    if (filetype < 0)
        return filetype;
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;

    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    if (rc == 0) {
        if (exists) {
            rc = -EEXIST;
        } else {
            rc = ext4_mknod(ext4_path, filetype, (uint32_t)dev);
            if (rc == EOK)
                rc = ext4_mode_set(ext4_path, (uint32_t)mode & 07777U);
            if (rc > 0)
                rc = -rc;
        }
    }
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_chmodat(int dirfd, const char *path, int mode, int flags)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_chmodat(KS_AT_FDCWD, full, mode, flags);
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_mode_set(ext4_path, (uint32_t)mode & 07777U);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_chownat(int dirfd, const char *path, uint32_t uid, uint32_t gid,
                    int flags)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_chownat(KS_AT_FDCWD, full, uid, gid, flags);
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_owner_set(ext4_path, uid, gid);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_utimensat(int dirfd, const char *path,
                      const struct ks_host_timespec *times, int flags)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    uint64_t now_sec;
    int64_t atime;
    int64_t mtime;
    int rc;

    rc = vfs_resolve(dirfd, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_utimensat(KS_AT_FDCWD, full, times, flags);
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;

    now_sec = kt_time_now_ns() / 1000000000ULL;
    if (times == NULL) {
        atime = (int64_t)now_sec;
        mtime = (int64_t)now_sec;
    } else {
        if (times[0].tv_nsec == VFS_UTIME_OMIT)
            atime = -1;
        else if (times[0].tv_nsec == VFS_UTIME_NOW)
            atime = (int64_t)now_sec;
        else
            atime = times[0].tv_sec;
        if (times[1].tv_nsec == VFS_UTIME_OMIT)
            mtime = -1;
        else if (times[1].tv_nsec == VFS_UTIME_NOW)
            mtime = (int64_t)now_sec;
        else
            mtime = times[1].tv_sec;
    }

    mykernel_klwext4_lock();
    rc = ext4_time_set(ext4_path, atime, mtime, (int64_t)now_sec);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_statfs(const char *path, struct ks_host_statfs *out)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    int rc;

    if (out == NULL)
        return -EFAULT;
    rc = vfs_resolve(KS_AT_FDCWD, path, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_statfs(full, out);
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_fill_statfs_locked(ext4_path, out);
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_linkat(int olddirfd, const char *oldpath, int newdirfd,
                   const char *newpath, int flags)
{
    char old_full[VFS_PATH_MAX];
    char new_full[VFS_PATH_MAX];
    char old_ext4[VFS_PATH_MAX];
    char new_ext4[VFS_PATH_MAX];
    struct vfs_mount *old_mount;
    struct vfs_mount *new_mount;
    int rc;

    rc = vfs_resolve(olddirfd, oldpath, old_full, &old_mount);
    if (rc < 0)
        return rc;
    rc = vfs_resolve(newdirfd, newpath, new_full, &new_mount);
    if (rc < 0)
        return rc;
    if ((old_mount != NULL && old_mount->type == VFS_FS_EXT4) !=
        (new_mount != NULL && new_mount->type == VFS_FS_EXT4))
        return -EXDEV;
    if (old_mount == NULL || old_mount->type != VFS_FS_EXT4)
        return ramfs_linkat(KS_AT_FDCWD, old_full, KS_AT_FDCWD, new_full,
                            flags);
    (void)flags;

    rc = vfs_path_to_ext4(old_full, old_mount, old_ext4, sizeof(old_ext4));
    if (rc < 0)
        return rc;
    rc = vfs_path_to_ext4(new_full, new_mount, new_ext4, sizeof(new_ext4));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = ext4_flink(old_ext4, new_ext4);
    mykernel_klwext4_unlock();
    return rc == EOK ? 0 : -rc;
}

int64_t vfs_symlinkat(const char *target, int newdirfd,
                      const char *linkpath)
{
    char full[VFS_PATH_MAX];
    char ext4_path[VFS_PATH_MAX];
    struct vfs_mount *mount;
    struct ext4_sblock *sb = NULL;
    struct ext4_inode inode;
    uint32_t ino = 0U;
    bool exists = false;
    int rc;

    if (target == NULL)
        return -EINVAL;
    rc = vfs_resolve(newdirfd, linkpath, full, &mount);
    if (rc < 0)
        return rc;
    if (mount == NULL || mount->type != VFS_FS_EXT4)
        return ramfs_symlinkat(target, KS_AT_FDCWD, full);
    rc = vfs_path_to_ext4(full, mount, ext4_path, sizeof(ext4_path));
    if (rc < 0)
        return rc;
    mykernel_klwext4_lock();
    rc = vfs_ext4_probe_locked(ext4_path, &sb, &inode, &ino, &exists);
    if (rc == 0) {
        if (exists) {
            rc = -EEXIST;
        } else {
            rc = ext4_fsymlink(target, ext4_path);
            if (rc > 0)
                rc = -rc;
        }
    }
    mykernel_klwext4_unlock();
    return rc;
}

int64_t vfs_mount(const char *source, const char *target, const char *fstype,
                  uint64_t flags)
{
    char source_full[VFS_PATH_MAX];
    char target_full[VFS_PATH_MAX];
    struct vfs_mount *source_mount;
    struct vfs_mount *target_mount;
    int rc;

    rc = vfs_resolve(KS_AT_FDCWD, source, source_full, &source_mount);
    if (rc < 0)
        return rc;
    rc = vfs_resolve(KS_AT_FDCWD, target, target_full, &target_mount);
    if (rc < 0)
        return rc;
    if (source_mount != NULL || target_mount != NULL)
        return -EBUSY;
    return ramfs_mount(source_full, target_full, fstype, flags);
}

int64_t vfs_umount2(const char *target, int flags)
{
    char target_full[VFS_PATH_MAX];
    struct vfs_mount *target_mount;
    int rc;

    rc = vfs_resolve(KS_AT_FDCWD, target, target_full, &target_mount);
    if (rc < 0)
        return rc;
    if (target_mount != NULL)
        return -EBUSY;
    return ramfs_umount2(target_full, flags);
}
