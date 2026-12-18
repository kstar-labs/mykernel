#ifndef MYKERNEL_RAMFS_H
#define MYKERNEL_RAMFS_H

#include "ks_shim.h"
#include "ks.h"

#define RAMFS_MAX_FDS 16U
#define RAMFS_MAX_OFDS 128U

struct ramfs_node;
struct ramfs_ofd;

struct ramfs_fd {
    struct ramfs_ofd *ofd;
    bool used;
    bool cloexec;
};

void ramfs_init(void);
int ramfs_get_file(const char *path, const uint8_t **data, uint64_t *size);
int ramfs_get_file_at(int dirfd, const char *path,
                      const uint8_t **data, uint64_t *size);
int ramfs_fd_file_data(int fd, const uint8_t **data, uint64_t *size);
void ramfs_fd_table_init(struct ramfs_fd *fds);
/* fork 语义：复制 fd 表项并共享 open file description。 */
void ramfs_fd_table_copy(struct ramfs_fd *dst, const struct ramfs_fd *src);
void ramfs_fd_table_clear(struct ramfs_fd *fds);
void ramfs_fd_table_close_cloexec(struct ramfs_fd *fds);
void ramfs_set_active_fds(struct ramfs_fd *fds);
int64_t ramfs_openat(int dirfd, const char *path, int flags, int mode);
int64_t ramfs_close(int fd);
int64_t ramfs_read(int fd, void *kbuf, uint64_t len);
int64_t ramfs_write(int fd, const void *kbuf, uint64_t len);
int64_t ramfs_lseek(int fd, int64_t offset, int whence);
int64_t ramfs_fstat(int fd, struct ks_host_stat *out);
int64_t ramfs_newfstatat(int dirfd, const char *path,
                         struct ks_host_stat *out, int flags);
int64_t ramfs_getcwd(char *buf, uint64_t size);
int64_t ramfs_chdir(const char *path);
int64_t ramfs_faccessat(int dirfd, const char *path, int mode, int flags);
int64_t ramfs_fcntl(int fd, int cmd, uint64_t arg);
int64_t ramfs_ioctl(int fd, uint32_t request, void *kbuf, uint64_t len);
int64_t ramfs_getdents64(int fd, void *kbuf, uint64_t count);
int64_t ramfs_dup(int oldfd);
int64_t ramfs_dup3(int oldfd, int newfd, int flags);
int64_t ramfs_poll(struct ks_host_pollfd *fds, uint32_t nfds, int timeout_ms);
int64_t ramfs_pipe2(int fds[2], int flags);
int64_t ramfs_eventfd2(uint32_t initval, int flags);
int64_t ramfs_epoll_create1(int flags);
int64_t ramfs_epoll_ctl(int epfd, int op, int fd, uint32_t events,
                        uint64_t data);
int64_t ramfs_epoll_pwait(int epfd, struct ks_host_epoll_event *events,
                          int maxevents, int timeout_ms);
int64_t ramfs_unlinkat(int dirfd, const char *path, int flags);
int64_t ramfs_mkdirat(int dirfd, const char *path, int mode);
int64_t ramfs_mount(const char *source, const char *target,
                    const char *fstype, uint64_t flags);
int64_t ramfs_umount2(const char *target, int flags);
int64_t ramfs_renameat2(int olddirfd, const char *oldpath, int newdirfd,
                        const char *newpath, int flags);
int64_t ramfs_ftruncate(int fd, int64_t length);
int64_t ramfs_fsync(int fd);
int64_t ramfs_fdatasync(int fd);
int64_t ramfs_readlinkat(int dirfd, const char *path, char *buf, uint64_t len);
int64_t ramfs_mknodat(int dirfd, const char *path, int mode, uint64_t dev);
int64_t ramfs_chmodat(int dirfd, const char *path, int mode, int flags);
int64_t ramfs_fchmod(int fd, int mode);
int64_t ramfs_chownat(int dirfd, const char *path, uint32_t uid, uint32_t gid,
                      int flags);
int64_t ramfs_fchown(int fd, uint32_t uid, uint32_t gid);
int64_t ramfs_utimensat(int dirfd, const char *path,
                        const struct ks_host_timespec *times, int flags);
int64_t ramfs_statfs(const char *path, struct ks_host_statfs *out);
int64_t ramfs_fstatfs(int fd, struct ks_host_statfs *out);
int64_t ramfs_linkat(int olddirfd, const char *oldpath, int newdirfd,
                     const char *newpath, int flags);
int64_t ramfs_symlinkat(const char *target, int newdirfd,
                        const char *linkpath);

#endif /* MYKERNEL_RAMFS_H */
