#ifndef MYKERNEL_VFS_H
#define MYKERNEL_VFS_H

#include "ks_shim.h"
#include "ks.h"

/*
 * Minimal filesystem dispatch layer for mykernel.
 *
 * ramfs owns the root and the pseudo filesystem objects. One kernel-mounted
 * ext4 instance is exposed under a mount target (currently /mnt). Path
 * operations are routed by the longest mount target; fd operations are
 * routed by the kproc_file backend ops.
 */

void vfs_init(void);
int vfs_mount_ext4(const char *target);
int vfs_umount_ext4(const char *target);

int64_t vfs_openat(int dirfd, const char *path, int flags, int mode);
int64_t vfs_close(int fd);
int64_t vfs_read(int fd, void *kbuf, uint64_t len);
int64_t vfs_write(int fd, const void *kbuf, uint64_t len);
int64_t vfs_lseek(int fd, int64_t offset, int whence);
int64_t vfs_fstat(int fd, struct ks_host_stat *out);
int64_t vfs_newfstatat(int dirfd, const char *path,
                       struct ks_host_stat *out, int flags);
int64_t vfs_getcwd(char *buf, uint64_t size);
int64_t vfs_chdir(const char *path);
int64_t vfs_faccessat(int dirfd, const char *path, int mode, int flags);
int64_t vfs_unlinkat(int dirfd, const char *path, int flags);
int64_t vfs_mkdirat(int dirfd, const char *path, int mode);
int64_t vfs_renameat2(int olddirfd, const char *oldpath, int newdirfd,
                      const char *newpath, int flags);
int64_t vfs_ftruncate(int fd, int64_t length);
int64_t vfs_fsync(int fd);
int64_t vfs_fdatasync(int fd);
int64_t vfs_dup(int oldfd);
int64_t vfs_dup3(int oldfd, int newfd, int flags);
int64_t vfs_fcntl(int fd, int cmd, uint64_t arg);
int64_t vfs_getdents64(int fd, void *kbuf, uint64_t count);
int64_t vfs_eventfd2(uint32_t initval, int flags);
int64_t vfs_ioctl(int fd, uint32_t request, void *kbuf, uint64_t len);
int64_t vfs_epoll_create1(int flags);
int64_t vfs_epoll_ctl(int epfd, int op, int fd, uint32_t events,
                      uint64_t data);
int64_t vfs_epoll_pwait(int epfd, struct ks_host_epoll_event *events,
                        int maxevents, int timeout_ms);
int64_t vfs_pipe2(int fds[2], int flags);
int64_t vfs_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms);
int64_t vfs_readlinkat(int dirfd, const char *path, char *buf, uint64_t len);
int64_t vfs_mknodat(int dirfd, const char *path, int mode, uint64_t dev);
int64_t vfs_chmodat(int dirfd, const char *path, int mode, int flags);
int64_t vfs_fchmod(int fd, int mode);
int64_t vfs_chownat(int dirfd, const char *path, uint32_t uid, uint32_t gid,
                    int flags);
int64_t vfs_fchown(int fd, uint32_t uid, uint32_t gid);
int64_t vfs_utimensat(int dirfd, const char *path,
                      const struct ks_host_timespec *times, int flags);
int64_t vfs_statfs(const char *path, struct ks_host_statfs *out);
int64_t vfs_fstatfs(int fd, struct ks_host_statfs *out);
int64_t vfs_linkat(int olddirfd, const char *oldpath, int newdirfd,
                   const char *newpath, int flags);
int64_t vfs_symlinkat(const char *target, int newdirfd,
                      const char *linkpath);
int64_t vfs_mount(const char *source, const char *target, const char *fstype,
                  uint64_t flags);
int64_t vfs_umount2(const char *target, int flags);

#endif /* MYKERNEL_VFS_H */
