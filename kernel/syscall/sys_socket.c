// kernel/syscall/sys_socket.c — native socket routing
//
// All 13 socket syscalls route through here by pinned descriptor: a local
// AF_UNIX endpoint (FD_UNIX_SOCKET) takes the VFS-local path in
// kernel/fs/unix_socket.c, everything else keeps the existing lwIP backend
// (when the build has one).  AF_UNIX exists whenever VFS + userspace are
// enabled, so a product kernel built with ARCH_ENABLE_LWIP=0 still provides
// full local IPC; there AF_INET socket() reports ENETDOWN.

#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/sockaddr.h>
#include <arch/features.h>
#include <fs/file.h>
#include <fs/unix_socket.h>
#include <net/socket.h>   // SOCK_STREAM / SOCK_DGRAM (shared type values)
#include <sched/task.h>
#include <memory/uaccess.h>
#include <errno.h>
#include <string.h>

#if OS01_HAS_NET
extern int64_t sys_net_dispatch(syscall_ctx_t *ctx);
#endif

static int copy_user_sockaddr_un(uint64_t uaddr, uint64_t ulen,
                                 struct sockaddr_un *out)
{
    if (ulen < sizeof(uint16_t) || ulen > sizeof(*out))
        return -EINVAL;
    if (!uaddr || !syscall_check_user_range(uaddr, ulen, false))
        return -EFAULT;
    memset(out, 0, sizeof(*out));
    if (copy_from_user_ft(out, (const void *)uaddr, ulen) < 0)
        return -EFAULT;
    return 0;
}

static int64_t unix_copy_sockname_out(uint64_t uaddr, uint64_t uaddrlen,
                                      const struct sockaddr_un *sun,
                                      uint32_t out_len)
{
    if (!uaddr || !uaddrlen)
        return -EFAULT;
    if (!syscall_check_user_range(uaddrlen, sizeof(uint32_t), true))
        return -EFAULT;
    uint32_t in_len = 0;
    if (copy_from_user_ft(&in_len, (const void *)uaddrlen, sizeof(in_len)) < 0)
        return -EFAULT;
    if ((int32_t)in_len < 0)
        return -EINVAL;

    uint32_t copy_n = in_len < out_len ? in_len : out_len;
    if (copy_n > 0) {
        if (!syscall_check_user_range(uaddr, copy_n, true) ||
            copy_to_user_ft((void *)uaddr, sun, copy_n) < 0)
            return -EFAULT;
    }
    if (copy_to_user_ft((void *)uaddrlen, &out_len, sizeof(out_len)) < 0)
        return -EFAULT;
    return 0;
}

static int64_t unix_do_accept_syscall(file_t *f, uint64_t uaddr, uint64_t uaddrlen)
{
    /* Pre-validate user output pointers BEFORE dequeuing a connection so a
     * bad pointer fails with -EFAULT/-EINVAL without dropping a peer. */
    uint32_t in_len = 0;
    if (uaddr != 0 && uaddrlen == 0)
        return -EFAULT;
    if (uaddrlen != 0) {
        if (!syscall_check_user_range(uaddrlen, sizeof(uint32_t), true) ||
            copy_from_user_ft(&in_len, (const void *)uaddrlen, sizeof(in_len)) < 0)
            return -EFAULT;
        if ((int32_t)in_len < 0)
            return -EINVAL;
        if (uaddr != 0 && in_len > 0 &&
            !syscall_check_user_range(uaddr, in_len, true))
            return -EFAULT;
    }

    struct sockaddr_un peer;
    uint32_t out_len = 0;
    int64_t new_fd = unix_socket_accept(f, uaddrlen ? &peer : NULL,
                                        uaddrlen ? &out_len : NULL);
    if (new_fd < 0)
        return new_fd;

    if (uaddrlen != 0) {
        if (uaddr != 0) {
            uint32_t copy_n = in_len < out_len ? in_len : out_len;
            if (copy_n > 0 &&
                copy_to_user_ft((void *)uaddr, &peer, copy_n) < 0) {
                fd_close(current->files, (int)new_fd);
                return -EFAULT;
            }
        }
        if (copy_to_user_ft((void *)uaddrlen, &out_len, sizeof(out_len)) < 0) {
            fd_close(current->files, (int)new_fd);
            return -EFAULT;
        }
    }
    return new_fd;
}

static int64_t unix_do_getsockopt_syscall(file_t *f, int level, int optname,
                                          uint64_t uoptval, uint64_t uoptlen)
{
    if (!uoptval || !uoptlen)
        return -EFAULT;
    if (!syscall_check_user_range(uoptlen, sizeof(uint32_t), true))
        return -EFAULT;
    uint32_t in_len = 0;
    if (copy_from_user_ft(&in_len, (const void *)uoptlen, sizeof(in_len)) < 0)
        return -EFAULT;
    if ((int32_t)in_len < 0)
        return -EINVAL;

    uint8_t kbuf[64];
    memset(kbuf, 0, sizeof(kbuf));
    uint32_t klen = in_len < (uint32_t)sizeof(kbuf) ? in_len : (uint32_t)sizeof(kbuf);
    int64_t ret = unix_socket_getsockopt(f, level, optname, kbuf, &klen);
    if (ret < 0)
        return ret;

    if (klen > 0) {
        if (!syscall_check_user_range(uoptval, klen, true) ||
            copy_to_user_ft((void *)uoptval, kbuf, klen) < 0)
            return -EFAULT;
    }
    if (copy_to_user_ft((void *)uoptlen, &klen, sizeof(klen)) < 0)
        return -EFAULT;
    return 0;
}

// ── Local AF_UNIX transport dispatch (caller holds a file_t reference).
static int64_t socket_local_op(syscall_ctx_t *ctx, file_t *f)
{
    struct sockaddr_un sun;
    uint32_t out_len = 0;

    switch (ctx->nr) {
    case SYS_sendto: {
        int flags = (int)ctx->args[3];
        if ((flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL)) != 0)
            return -EOPNOTSUPP;
        if (ctx->args[4] != 0)
            return -EISCONN;          // stream socket: no per-packet dest
        return unix_write_flags(f, (const void *)ctx->args[1], ctx->args[2], flags);
    }
    case SYS_recvfrom: {
        int flags = (int)ctx->args[3];
        if ((flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL)) != 0)
            return -EOPNOTSUPP;
        if (ctx->args[4] != 0)
            return -EOPNOTSUPP;       // stream socket: use getpeername/accept
        return unix_read_flags(f, (void *)ctx->args[1], ctx->args[2], flags);
    }
    case SYS_shutdown:
        return unix_socket_shutdown(f, (int)ctx->args[1]);

    case SYS_bind: {
        int rc = copy_user_sockaddr_un(ctx->args[1], ctx->args[2], &sun);
        if (rc < 0)
            return rc;
        return unix_socket_bind(f, &sun, (uint32_t)ctx->args[2]);
    }
    case SYS_listen:
        return unix_socket_listen(f, (int)ctx->args[1]);

    case SYS_connect: {
        int rc = copy_user_sockaddr_un(ctx->args[1], ctx->args[2], &sun);
        if (rc < 0)
            return rc;
        return unix_socket_connect(f, &sun, (uint32_t)ctx->args[2]);
    }
    case SYS_accept:
        return unix_do_accept_syscall(f, ctx->args[1], ctx->args[2]);

    case SYS_getsockname: {
        int64_t rc = unix_socket_getsockname(f, &sun, &out_len);
        if (rc < 0)
            return rc;
        return unix_copy_sockname_out(ctx->args[1], ctx->args[2], &sun, out_len);
    }
    case SYS_getpeername: {
        int64_t rc = unix_socket_getpeername(f, &sun, &out_len);
        if (rc < 0)
            return rc;
        return unix_copy_sockname_out(ctx->args[1], ctx->args[2], &sun, out_len);
    }
    case SYS_getsockopt:
        return unix_do_getsockopt_syscall(f, (int)ctx->args[1], (int)ctx->args[2],
                                          ctx->args[3], ctx->args[4]);
    case SYS_setsockopt:
        return unix_socket_setsockopt(f, (int)ctx->args[1], (int)ctx->args[2],
                                      (const void *)ctx->args[3],
                                      (uint32_t)ctx->args[4]);
    default:
        return -EBADF;
    }
}

int64_t sys_socket_dispatch(syscall_ctx_t *ctx)
{
    switch (ctx->nr) {
    case SYS_socket: {
        int domain = (int)ctx->args[0];
        int type = (int)ctx->args[1];
        int protocol = (int)ctx->args[2];

        if (domain == AF_UNIX) {
            if ((type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) != SOCK_STREAM)
                return -ESOCKTNOSUPPORT;
            if (protocol != 0)
                return -EPROTONOSUPPORT;
            return do_unix_socket(type, protocol);
        }
        if (domain != AF_INET)
            return -EAFNOSUPPORT;
#if OS01_HAS_NET
        return sys_net_dispatch(ctx);
#else
        return -ENETDOWN;
#endif
    }

    case SYS_socketpair: {
        int domain = (int)ctx->args[0];
        int type = (int)ctx->args[1];
        int protocol = (int)ctx->args[2];
        int *sv = (int *)ctx->args[3];

        /* Fixed order: domain, type, protocol, output. */
        if (domain != AF_UNIX)
            return -EAFNOSUPPORT;
        if ((type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) != SOCK_STREAM)
            return -ESOCKTNOSUPPORT;
        if (protocol != 0)
            return -EPROTONOSUPPORT;
        if (!sv || !syscall_check_user_range((uint64_t)ctx->args[3],
                                             2 * sizeof(int), true))
            return -EFAULT;

        return do_unix_socketpair(domain, type, protocol, sv);
    }

    case SYS_bind:
    case SYS_connect:
    case SYS_listen:
    case SYS_accept:
    case SYS_sendto:
    case SYS_recvfrom:
    case SYS_setsockopt:
    case SYS_getsockopt:
    case SYS_getsockname:
    case SYS_getpeername:
    case SYS_shutdown: {
        if (!current || !current->files)
            return -EBADF;
        int fd = (int)ctx->args[0];
        file_t *f = files_get_file(current->files, fd);
        if (!f)
            return -EBADF;

        int64_t ret;
        if (f->type == FD_UNIX_SOCKET) {
            ret = socket_local_op(ctx, f);
        } else {
#if OS01_HAS_NET
            ret = sys_net_dispatch(ctx);
#else
            ret = -ENOTSOCK;
#endif
        }
        files_put_file(f);
        return ret;
    }

    default:
        return -EINVAL;
    }
}
