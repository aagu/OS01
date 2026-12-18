// kernel/syscall/sys_socket.c — native socket routing
//
// All 15 socket syscalls route through here by pinned descriptor: a local
// AF_UNIX endpoint (FD_UNIX_SOCKET) takes the VFS-local path in
// kernel/fs/unix_socket.c, everything else keeps the existing lwIP backend
// (when the build has one).  AF_UNIX exists whenever VFS + userspace are
// enabled, so a product kernel built with ARCH_ENABLE_LWIP=0 still provides
// full local IPC; there AF_INET socket() reports ENETDOWN.

#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/sockaddr.h>
#include <uapi/uio.h>
#include <arch/features.h>
#include <fs/file.h>
#include <fs/unix_socket.h>
#include <net/socket.h>   // SOCK_STREAM / SOCK_DGRAM (shared type values)
#include <sched/task.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if OS01_HAS_NET
extern int64_t sys_net_dispatch(syscall_ctx_t *ctx);
#endif

// Kernel-side LP64 msghdr / cmsghdr layout matching libc/include/sys/socket.h.
typedef struct k_msghdr {
    uint64_t msg_name;
    uint32_t msg_namelen;
    uint32_t _pad0;
    uint64_t msg_iov;
    uint64_t msg_iovlen;
    uint64_t msg_control;
    uint64_t msg_controllen;
    int32_t  msg_flags;
    int32_t  _pad1;
} k_msghdr_t;

typedef struct k_cmsghdr {
    uint64_t cmsg_len;
    int32_t  cmsg_level;
    int32_t  cmsg_type;
} k_cmsghdr_t;

_Static_assert(sizeof(k_msghdr_t) == 56, "k_msghdr_t ABI mismatch");
_Static_assert(offsetof(k_msghdr_t, msg_iov) == 16, "k_msghdr_t msg_iov offset");
_Static_assert(offsetof(k_msghdr_t, msg_control) == 32, "k_msghdr_t msg_control offset");
_Static_assert(offsetof(k_msghdr_t, msg_flags) == 48, "k_msghdr_t msg_flags offset");
_Static_assert(sizeof(k_cmsghdr_t) == 16, "k_cmsghdr_t ABI mismatch");

#define K_CMSG_ALIGN(len) (((size_t)(len) + sizeof(uint64_t) - 1u) & ~(sizeof(uint64_t) - 1u))
#define K_CMSG_LEN(len)   (K_CMSG_ALIGN(sizeof(k_cmsghdr_t)) + (size_t)(len))
#define K_CMSG_SPACE(len) (K_CMSG_ALIGN(sizeof(k_cmsghdr_t)) + K_CMSG_ALIGN(len))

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

static void unix_put_files(file_t **arr, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (arr[i]) {
            file_put(arr[i]);
            arr[i] = NULL;
        }
    }
}

static void unix_rollback_installed_fds(files_t *fs, const int *fds, size_t count)
{
    if (!fs || count == 0)
        return;
    files_pin(fs);
    for (size_t i = 0; i < count; i++) {
        if (fds[i] >= 0)
            fd_close(fs, fds[i]);
    }
    files_unpin(fs);
}

static __attribute__((noinline)) int64_t unix_do_sendmsg_syscall(
    file_t *f, uint64_t umsg, int flags)
{
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL))
        return -EOPNOTSUPP;
    if (!umsg || !syscall_check_user_range(umsg, sizeof(k_msghdr_t), false))
        return -EFAULT;

    k_msghdr_t kmsg;
    if (copy_from_user_ft(&kmsg, (const void *)umsg, sizeof(kmsg)) < 0)
        return -EFAULT;

    if (kmsg.msg_name != 0 && kmsg.msg_namelen > 0)
        return -EISCONN;
    if (kmsg.msg_iovlen > UNIX_MSG_MAX_IOV)
        return -EMSGSIZE;

    struct iovec *iov = NULL;
    size_t iovcnt = (size_t)kmsg.msg_iovlen;
    if (iovcnt > 0) {
        size_t iov_bytes = iovcnt * sizeof(struct iovec);
        if (!kmsg.msg_iov || !syscall_check_user_range(kmsg.msg_iov, iov_bytes, false))
            return -EFAULT;
        iov = (struct iovec *)kmalloc(iov_bytes);
        if (!iov)
            return -ENOMEM;
        if (copy_from_user_ft(iov, (const void *)kmsg.msg_iov, iov_bytes) < 0) {
            kfree(iov);
            return -EFAULT;
        }
    }

    size_t total_len = 0;
    for (size_t i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len > 0) {
            if (!iov[i].iov_base ||
                !syscall_check_user_range((uint64_t)iov[i].iov_base, iov[i].iov_len, false)) {
                kfree(iov);
                return -EFAULT;
            }
        }
        if (iov[i].iov_len > (size_t)0x7FFFFFFFu - total_len) {
            kfree(iov);
            return -EINVAL;
        }
        total_len += iov[i].iov_len;
    }

    file_t *rights[UNIX_SCM_MAX_FDS];
    size_t nrights = 0;
    if (kmsg.msg_controllen > 0) {
        if (!kmsg.msg_control) {
            kfree(iov);
            return -EFAULT;
        }
        if (kmsg.msg_controllen > UNIX_SCM_MAX_CMSG) {
            kfree(iov);
            return -EINVAL;
        }
        size_t ctrl_len = (size_t)kmsg.msg_controllen;
        if (!syscall_check_user_range(kmsg.msg_control, ctrl_len, false)) {
            kfree(iov);
            return -EFAULT;
        }

        uint8_t *cmsg_buf = (uint8_t *)kmalloc(ctrl_len);
        if (!cmsg_buf) {
            kfree(iov);
            return -ENOMEM;
        }
        if (copy_from_user_ft(cmsg_buf, (const void *)kmsg.msg_control, ctrl_len) < 0) {
            kfree(cmsg_buf);
            kfree(iov);
            return -EFAULT;
        }

        int err = 0;
        size_t off = 0;
        while (off < ctrl_len) {
            if (ctrl_len - off < sizeof(k_cmsghdr_t)) {
                err = -EINVAL;
                break;
            }
            k_cmsghdr_t ch;
            memcpy(&ch, cmsg_buf + off, sizeof(ch));
            if (ch.cmsg_len < sizeof(k_cmsghdr_t) || ch.cmsg_len > ctrl_len - off ||
                ch.cmsg_level != SOL_SOCKET || ch.cmsg_type != SCM_RIGHTS) {
                err = -EINVAL;
                break;
            }
            size_t data_len = (size_t)ch.cmsg_len - K_CMSG_LEN(0);
            if ((data_len % sizeof(int)) != 0) {
                err = -EINVAL;
                break;
            }
            size_t count = data_len / sizeof(int);
            if (nrights + count > UNIX_SCM_MAX_FDS) {
                err = -EINVAL;
                break;
            }
            const uint8_t *dp = cmsg_buf + off + K_CMSG_LEN(0);
            for (size_t j = 0; j < count; j++) {
                int sfd = -1;
                memcpy(&sfd, dp + j * sizeof(int), sizeof(int));
                file_t *rf = files_get_file(current->files, sfd);
                if (!rf) {
                    err = -EBADF;
                    break;
                }
                /* Hard cycle guard: disallow passing AF_UNIX sockets or kqueues. */
                if (rf->type == FD_UNIX_SOCKET || rf->type == FD_KQUEUE) {
                    file_put(rf);
                    err = -EOPNOTSUPP;
                    break;
                }
                rights[nrights++] = rf;
            }
            if (err < 0)
                break;
            size_t step = K_CMSG_ALIGN(ch.cmsg_len);
            if (step == 0 || step > ctrl_len - off)
                break;
            off += step;
        }
        kfree(cmsg_buf);
        if (err < 0) {
            unix_put_files(rights, nrights);
            kfree(iov);
            return err;
        }
    }

    if (nrights > 0 && total_len == 0) {
        unix_put_files(rights, nrights);
        kfree(iov);
        return -EINVAL;
    }
    if (total_len == 0) {
        kfree(iov);
        return 0;
    }

    size_t copy_len = total_len < UNIX_RING_SIZE ? total_len : UNIX_RING_SIZE;
    uint8_t *kbuf = (uint8_t *)kmalloc(copy_len);
    if (!kbuf) {
        unix_put_files(rights, nrights);
        kfree(iov);
        return -ENOMEM;
    }

    size_t copied = 0;
    for (size_t i = 0; i < iovcnt && copied < copy_len; i++) {
        size_t take = iov[i].iov_len;
        if (take > copy_len - copied)
            take = copy_len - copied;
        if (take > 0) {
            if (copy_from_user_ft(kbuf + copied, iov[i].iov_base, take) < 0) {
                kfree(kbuf);
                kfree(iov);
                unix_put_files(rights, nrights);
                return -EFAULT;
            }
            copied += take;
        }
    }
    kfree(iov);

    int64_t ret = unix_socket_sendmsg(f, kbuf, copied, rights, nrights, flags);
    kfree(kbuf);
    if (ret <= 0)
        unix_put_files(rights, nrights);
    return ret;
}

static __attribute__((noinline)) int64_t unix_do_recvmsg_syscall(
    file_t *f, uint64_t umsg, int flags)
{
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL | MSG_CMSG_CLOEXEC))
        return -EOPNOTSUPP;
    if (!umsg || !syscall_check_user_range(umsg, sizeof(k_msghdr_t), true))
        return -EFAULT;

    k_msghdr_t kmsg;
    if (copy_from_user_ft(&kmsg, (const void *)umsg, sizeof(kmsg)) < 0)
        return -EFAULT;
    if (kmsg.msg_iovlen > UNIX_MSG_MAX_IOV)
        return -EMSGSIZE;

    struct iovec *iov = NULL;
    size_t iovcnt = (size_t)kmsg.msg_iovlen;
    if (iovcnt > 0) {
        size_t iov_bytes = iovcnt * sizeof(struct iovec);
        if (!kmsg.msg_iov || !syscall_check_user_range(kmsg.msg_iov, iov_bytes, false))
            return -EFAULT;
        iov = (struct iovec *)kmalloc(iov_bytes);
        if (!iov)
            return -ENOMEM;
        if (copy_from_user_ft(iov, (const void *)kmsg.msg_iov, iov_bytes) < 0) {
            kfree(iov);
            return -EFAULT;
        }
        for (size_t i = 0; i < iovcnt; i++) {
            if (iov[i].iov_len > 0 &&
                (!iov[i].iov_base ||
                 !syscall_check_user_range((uint64_t)iov[i].iov_base, iov[i].iov_len, true))) {
                kfree(iov);
                return -EFAULT;
            }
        }
    }

    size_t orig_ctrl_len = (size_t)kmsg.msg_controllen;
    if (orig_ctrl_len > 0) {
        if (!kmsg.msg_control ||
            !syscall_check_user_range(kmsg.msg_control, orig_ctrl_len, true)) {
            kfree(iov);
            return -EFAULT;
        }
    }

    size_t cap_fds = 0;
    if (orig_ctrl_len >= K_CMSG_LEN(sizeof(int))) {
        cap_fds = (orig_ctrl_len - K_CMSG_LEN(0)) / sizeof(int);
        if (cap_fds > UNIX_SCM_MAX_FDS)
            cap_fds = UNIX_SCM_MAX_FDS;
    }

    file_t *out_files[UNIX_SCM_MAX_FDS];
    size_t out_nfiles = 0;
    int out_mflags = 0;
    int64_t ret = unix_socket_recvmsg(f, iov, iovcnt, out_files, cap_fds,
                                      &out_nfiles, &out_mflags, flags);
    kfree(iov);
    if (ret < 0)
        return ret;

    int installed_fds[UNIX_SCM_MAX_FDS];
    size_t installed = 0;
    files_t *fs = current->files;

    if (out_nfiles > 0) {
        files_pin(fs);
        for (size_t i = 0; i < out_nfiles; i++) {
            int new_fd = fd_alloc(fs, out_files[i]);
            if (new_fd < 0) {
                out_mflags |= MSG_CTRUNC;
                for (size_t j = 0; j < installed; j++)
                    fd_close(fs, installed_fds[j]);
                installed = 0;
                files_unpin(fs);
                unix_put_files(&out_files[i], out_nfiles - i);
                fs = NULL;
                break;
            }
            if (flags & MSG_CMSG_CLOEXEC)
                fd_set_flags(fs, new_fd, FD_CLOEXEC);
            installed_fds[installed++] = new_fd;
        }
        if (fs)
            files_unpin(fs);
    }

    if (installed > 0) {
        size_t data_bytes = installed * sizeof(int);
        size_t cmsg_len = K_CMSG_LEN(data_bytes);
        size_t cmsg_space = K_CMSG_SPACE(data_bytes);
        size_t copy_ctrl = cmsg_space < orig_ctrl_len ? cmsg_space : orig_ctrl_len;

        uint8_t cmsg_out[K_CMSG_SPACE(UNIX_SCM_MAX_FDS * sizeof(int))];
        memset(cmsg_out, 0, cmsg_space);
        k_cmsghdr_t ch;
        ch.cmsg_len = cmsg_len;
        ch.cmsg_level = SOL_SOCKET;
        ch.cmsg_type = SCM_RIGHTS;
        memcpy(cmsg_out, &ch, sizeof(ch));
        memcpy(cmsg_out + K_CMSG_LEN(0), installed_fds, data_bytes);

        if (copy_to_user_ft((void *)kmsg.msg_control, cmsg_out, copy_ctrl) < 0) {
            unix_rollback_installed_fds(current->files, installed_fds, installed);
            return -EFAULT;
        }
        kmsg.msg_controllen = copy_ctrl;
    } else {
        kmsg.msg_controllen = 0;
    }

    kmsg.msg_flags = out_mflags;
    if (copy_to_user_ft((void *)umsg, &kmsg, sizeof(kmsg)) < 0) {
        unix_rollback_installed_fds(current->files, installed_fds, installed);
        return -EFAULT;
    }

    return ret;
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
    case SYS_sendmsg:
        return unix_do_sendmsg_syscall(f, ctx->args[1], (int)ctx->args[2]);
    case SYS_recvmsg:
        return unix_do_recvmsg_syscall(f, ctx->args[1], (int)ctx->args[2]);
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

    case SYS_sendmsg:
    case SYS_recvmsg: {
        if (!current || !current->files)
            return -EBADF;
        int fd = (int)ctx->args[0];
        file_t *f = files_get_file(current->files, fd);
        if (!f)
            return -EBADF;

        int64_t ret;
        if (f->type == FD_UNIX_SOCKET) {
            ret = socket_local_op(ctx, f);
        } else if (f->type == FD_SOCKET) {
            ret = -EOPNOTSUPP;
        } else {
            ret = -ENOTSOCK;
        }
        files_put_file(f);
        return ret;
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
