/*
 * Fixed-name ks file host ops backed by mykernel ramfs.
 *
 * The ks host contract generates the function-pointer table; mykernel
 * supplies the fixed symbols until a reusable filesystem adapter exists.
 */
#include "ks_shim.h"
#include "ks_host_ops.h"
#include "vfs.h"

int64_t ks_host_file_openat(int dirfd, const char *path, int flags, int mode)
{
    return vfs_openat(dirfd, path, flags, mode);
}

int64_t ks_host_file_close(int fd)
{
    return vfs_close(fd);
}

int64_t ks_host_file_read(int fd, void *kbuf, uint64_t len)
{
    return vfs_read(fd, kbuf, len);
}

int64_t ks_host_file_write(int fd, const void *kbuf, uint64_t len)
{
    return vfs_write(fd, kbuf, len);
}

int64_t ks_host_file_lseek(int fd, int64_t offset, int whence)
{
    return vfs_lseek(fd, offset, whence);
}

int64_t ks_host_file_fstat(int fd, struct ks_host_stat *out)
{
    return vfs_fstat(fd, out);
}

int64_t ks_host_file_newfstatat(int dirfd, const char *path, struct ks_host_stat *out, int flags)
{
    return vfs_newfstatat(dirfd, path, out, flags);
}

int64_t ks_host_file_getcwd(char *buf, uint64_t size)
{
    return vfs_getcwd(buf, size);
}

int64_t ks_host_file_chdir(const char *path)
{
    return vfs_chdir(path);
}

int64_t ks_host_file_faccessat(int dirfd, const char *path, int mode, int flags)
{
    return vfs_faccessat(dirfd, path, mode, flags);
}

int64_t ks_host_file_unlinkat(int dirfd, const char *path, int flags)
{
    return vfs_unlinkat(dirfd, path, flags);
}

int64_t ks_host_file_mkdirat(int dirfd, const char *path, int mode)
{
    return vfs_mkdirat(dirfd, path, mode);
}

int64_t ks_host_file_renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags)
{
    return vfs_renameat2(olddirfd, oldpath, newdirfd, newpath, flags);
}

int64_t ks_host_file_ftruncate(int fd, int64_t length)
{
    return vfs_ftruncate(fd, length);
}

int64_t ks_host_file_fsync(int fd)
{
    return vfs_fsync(fd);
}

int64_t ks_host_file_fdatasync(int fd)
{
    return vfs_fdatasync(fd);
}

int64_t ks_host_file_dup(int oldfd)
{
    return vfs_dup(oldfd);
}

int64_t ks_host_file_dup3(int oldfd, int newfd, int flags)
{
    return vfs_dup3(oldfd, newfd, flags);
}

int64_t ks_host_file_fcntl(int fd, int cmd, uint64_t arg)
{
    return vfs_fcntl(fd, cmd, arg);
}

int64_t ks_host_file_getdents64(int fd, void *kbuf, uint64_t count)
{
    return vfs_getdents64(fd, kbuf, count);
}

int64_t ks_host_file_eventfd2(uint32_t initval, int flags)
{
    return vfs_eventfd2(initval, flags);
}

int64_t ks_host_file_ioctl(int fd, uint32_t request, void *kbuf, uint64_t len)
{
    return vfs_ioctl(fd, request, kbuf, len);
}

int64_t ks_host_file_epoll_create1(int flags)
{
    return vfs_epoll_create1(flags);
}

int64_t ks_host_file_epoll_ctl(int epfd, int op, int fd, uint32_t events, uint64_t data)
{
    return vfs_epoll_ctl(epfd, op, fd, events, data);
}

int64_t ks_host_file_epoll_pwait(int epfd, struct ks_host_epoll_event *events, int maxevents, int timeout_ms)
{
    return vfs_epoll_pwait(epfd, events, maxevents, timeout_ms);
}

int64_t ks_host_file_pipe2(int fds[2], int flags)
{
    return vfs_pipe2(fds, flags);
}

int64_t ks_host_file_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms)
{
    return vfs_poll(fds, nfds, timeout_ms);
}

int64_t ks_host_file_readlinkat(int dirfd, const char *path, char *buf, uint64_t len)
{
    return vfs_readlinkat(dirfd, path, buf, len);
}

int64_t ks_host_file_mknodat(int dirfd, const char *path, int mode, uint64_t dev)
{
    return vfs_mknodat(dirfd, path, mode, dev);
}

int64_t ks_host_file_chmodat(int dirfd, const char *path, int mode, int flags)
{
    return vfs_chmodat(dirfd, path, mode, flags);
}

int64_t ks_host_file_fchmod(int fd, int mode)
{
    return vfs_fchmod(fd, mode);
}

int64_t ks_host_file_chownat(int dirfd, const char *path, uint32_t uid, uint32_t gid, int flags)
{
    return vfs_chownat(dirfd, path, uid, gid, flags);
}

int64_t ks_host_file_fchown(int fd, uint32_t uid, uint32_t gid)
{
    return vfs_fchown(fd, uid, gid);
}

int64_t ks_host_file_utimensat(int dirfd, const char *path, const struct ks_host_timespec *times, int flags)
{
    return vfs_utimensat(dirfd, path, times, flags);
}

int64_t ks_host_file_statfs(const char *path, struct ks_host_statfs *out)
{
    return vfs_statfs(path, out);
}

int64_t ks_host_file_fstatfs(int fd, struct ks_host_statfs *out)
{
    return vfs_fstatfs(fd, out);
}

int64_t ks_host_file_linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags)
{
    return vfs_linkat(olddirfd, oldpath, newdirfd, newpath, flags);
}

int64_t ks_host_file_symlinkat(const char *target, int newdirfd, const char *linkpath)
{
    return vfs_symlinkat(target, newdirfd, linkpath);
}

int64_t ks_host_file_mount(const char *source, const char *target, const char *fstype, uint64_t flags)
{
    return vfs_mount(source, target, fstype, flags);
}

int64_t ks_host_file_umount2(const char *target, int flags)
{
    return vfs_umount2(target, flags);
}
