/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* Straight to the kernel: IDF VFS is never initialized here (no IDF startup), so its close/fcntl/read fail with EBADF */
int __wrap_socket(int domain, int type, int protocol)
{
    return (int)syscall(SYS_socket, domain, type, protocol);
}

int __wrap_accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    return (int)syscall(SYS_accept, sockfd, addr, addrlen);
}

int __wrap_fcntl(int fd, int cmd, ...)
{
    va_list args;
    int arg = 0;

    /* Only pull va_arg for cmds that take an int arg (not F_GETFD/F_GETFL/…). */
    switch (cmd) {
    case F_DUPFD:
#ifdef F_DUPFD_CLOEXEC
    case F_DUPFD_CLOEXEC:
#endif
    case F_SETFD:
    case F_SETFL:
#ifdef F_SETOWN
    case F_SETOWN:
#endif
#ifdef F_SETSIG
    case F_SETSIG:
#endif
#ifdef F_SETLEASE
    case F_SETLEASE:
#endif
#ifdef F_NOTIFY
    case F_NOTIFY:
#endif
#ifdef F_SETPIPE_SZ
    case F_SETPIPE_SZ:
#endif
#ifdef F_ADD_SEALS
    case F_ADD_SEALS:
#endif
        va_start(args, cmd);
        arg = va_arg(args, int);
        va_end(args);
        break;
    default:
        break;
    }
    return (int)syscall(SYS_fcntl, fd, cmd, arg);
}

int __wrap_close(int fd)
{
    return (int)syscall(SYS_close, fd);
}

ssize_t __wrap_send(int sockfd, const void *buf, size_t len, int flags)
{
    return (ssize_t)syscall(SYS_sendto, sockfd, buf, len, flags, NULL, 0);
}

ssize_t __wrap_read(int fd, void *buf, size_t count)
{
    return (ssize_t)syscall(SYS_read, fd, buf, count);
}

int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    struct timespec ts = { .tv_sec = timeout / 1000, .tv_nsec = (timeout % 1000) * 1000000L };
    return (int)syscall(SYS_ppoll, fds, nfds, timeout < 0 ? NULL : &ts, NULL, 0);
}

/*
 * Path open/mkdir/write must not go through IDF VFS on Linux host builds:
 * VFS has no path mount for the host FS, so esp_vfs_open/mkdir return ENOENT
 * and libgcov fails with "Cannot open" / empty .gcda (0% coverage).
 * Use syscalls directly; sockets already use the wraps above.
 */
int __wrap_mkdir(const char *path, mode_t mode)
{
    return (int)syscall(SYS_mkdirat, AT_FDCWD, path, mode);
}

int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = (mode_t)va_arg(args, int);
        va_end(args);
    }
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
}

ssize_t __wrap_write(int fd, const void *buf, size_t count)
{
    return (ssize_t)syscall(SYS_write, fd, buf, count);
}
