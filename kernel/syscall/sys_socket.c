// kernel/syscall/sys_socket.c — native socket routing
//
// The five entries below serve BOTH transports.  A request is routed by
// the pinned descriptor: a local AF_UNIX endpoint takes the VFS-local
// path, everything else keeps the existing lwIP backend (when the build
// has one).  socketpair exists whenever VFS + userspace are enabled, so
// a product kernel built with ARCH_ENABLE_LWIP=0 still provides local
// IPC; there AF_INET socket() reports ENETDOWN.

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

#if OS01_HAS_NET
extern int64_t sys_net_dispatch(syscall_ctx_t *ctx);
#endif

// ── transport.  Both rely on the callers below pinning the fd.
static int64_t socket_local_op(syscall_ctx_t *ctx, file_t *f)
{
    switch (ctx->nr) {
    case SYS_sendto: {
        int flags = (int)ctx->args[3];
        if (flags != 0)
            return -EOPNOTSUPP;
        if (ctx->args[4] != 0)
            return -EISCONN;          // already connected: no destination
        return fd_write(f, (const void *)ctx->args[1], ctx->args[2]);
    }
    case SYS_recvfrom: {
        int flags = (int)ctx->args[3];
        if (flags != 0)
            return -EOPNOTSUPP;
        if (ctx->args[4] != 0)
            return -EOPNOTSUPP;       // no peer address to report
        return fd_read(f, (void *)ctx->args[1], ctx->args[2]);
    }
    case SYS_shutdown:
        return unix_socket_shutdown(f, (int)ctx->args[1]);
    default:
        return -EBADF;
    }
}

int64_t sys_socket_dispatch(syscall_ctx_t *ctx)
{
    switch (ctx->nr) {
    case SYS_socket: {
        if ((int)ctx->args[0] != AF_INET)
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
        if ((type & ~SOCK_NONBLOCK) != SOCK_STREAM)
            return -ESOCKTNOSUPPORT;
        if (protocol != 0)
            return -EPROTONOSUPPORT;
        if (!sv || !syscall_check_user_range((uint64_t)ctx->args[3],
                                             2 * sizeof(int), true))
            return -EFAULT;

        return do_unix_socketpair(domain, type, protocol, sv);
    }

    case SYS_sendto:
    case SYS_recvfrom:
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
