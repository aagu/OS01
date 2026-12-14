// kernel/include/fs/unix_socket.h — AF_UNIX stream sockets
#ifndef _KERNEL_UNIX_SOCKET_H
#define _KERNEL_UNIX_SOCKET_H

#include <stddef.h>
#include <stdint.h>
#include <fs/file.h>
#include <uapi/sockaddr.h>
#include <uapi/uio.h>

// Per-direction byte ring for one connection.  Bounded so a blocking
// writer has a well-defined EAGAIN/EINTR point.
#define UNIX_RING_SIZE     16384u
#define UNIX_BACKLOG_MAX   32u
#define UNIX_MAX_BOUND     64u

// SCM_RIGHTS ancillary data limits.
#define UNIX_SCM_MAX_FDS   16u
#define UNIX_SCM_MAX_QUEUE 16u
#define UNIX_MSG_MAX_IOV   64u
#define UNIX_SCM_MAX_CMSG  512u

// socket(2) / socketpair(2) type mask and flags (shared userspace ABI).
#define SOCK_TYPE_MASK  0x0F
#define SOCK_NONBLOCK   0x800
#define SOCK_CLOEXEC    0x80000

// sendto(2) / recvfrom(2) / sendmsg(2) / recvmsg(2) flags on AF_UNIX sockets.
#define MSG_CTRUNC        0x08
#define MSG_DONTWAIT      0x40
#define MSG_NOSIGNAL      0x4000
#define MSG_CMSG_CLOEXEC  0x40000000

// Ancillary data control message types.
#define SCM_RIGHTS        1

// getsockopt(2) peer credentials option (SOL_SOCKET level).
#ifndef SOL_SOCKET
#define SOL_SOCKET      1
#endif
#define SO_PEERCRED     17

// shutdown(2) `how` values (shared userspace ABI).
#define SHUT_RD     0
#define SHUT_WR     1
#define SHUT_RDWR   2

// Create an unbound AF_UNIX SOCK_STREAM socket and install it into the
// caller's fd table.  Returns new fd >= 0 or negative errno.
int64_t do_unix_socket(int type, int protocol);

// Create the anonymous pair.  Arguments are already validated by the
// syscall entry (domain/type/protocol/output range); on success both
// file references are transferred to the caller's fd table.
int64_t do_unix_socketpair(int domain, int type, int protocol, int *user_fds);

// Named AF_UNIX lifecycle and socket options.
int64_t unix_socket_bind(file_t *f, const struct sockaddr_un *addr, uint32_t addrlen);
int64_t unix_socket_listen(file_t *f, int backlog);
int64_t unix_socket_accept(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len);
int64_t unix_socket_connect(file_t *f, const struct sockaddr_un *addr, uint32_t addrlen);
int64_t unix_socket_getsockname(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len);
int64_t unix_socket_getpeername(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len);
int64_t unix_socket_getsockopt(file_t *f, int level, int optname, void *optval, uint32_t *optlen);
int64_t unix_socket_setsockopt(file_t *f, int level, int optname, const void *optval, uint64_t optlen);

// SHUT_RD / SHUT_WR / SHUT_RDWR on a local endpoint.
int64_t unix_socket_shutdown(file_t *f, int how);

// Flag-aware read/write used by sendto/recvfrom (MSG_DONTWAIT | MSG_NOSIGNAL).
int64_t unix_read_flags(file_t *f, void *buf, uint64_t size, int flags);
int64_t unix_write_flags(file_t *f, const void *buf, uint64_t size, int flags);

// Ancillary-data-aware sendmsg/recvmsg for AF_UNIX stream sockets.
//
// unix_socket_sendmsg():
//   - `kbuf` holds `len` bytes already copied from user space.
//   - On return > 0, ownership of `rights[0..nrights-1]` transfers to the
//     peer's receive queue.  On error or 0, caller retains ownership.
// unix_socket_recvmsg():
//   - Copies directly into user `iov[0..iovcnt-1]` while holding the read
//     reservation so -EFAULT does not consume bytes or rights.
//   - Transfers up to `max_rights` file references to `out_rights` and sets
//     `*out_nrights` and `*out_msg_flags` (e.g. MSG_CTRUNC).
int64_t unix_socket_sendmsg(file_t *f, const uint8_t *kbuf, size_t len,
                            file_t **rights, size_t nrights, int flags);
int64_t unix_socket_recvmsg(file_t *f, const struct iovec *iov, size_t iovcnt,
                            file_t **out_rights, size_t max_rights,
                            size_t *out_nrights, int *out_msg_flags,
                            int flags);

// Remove a bound AF_UNIX path from the in-memory bind table (called as a
// fallback from SYS_unlink when VFS returns -ENOENT).  Returns 0 or -ENOENT.
int unix_bind_unlink_path(const char *raw_path, const char *cwd);

// read/write/poll/close for the FD_UNIX_SOCKET file type.
extern const file_ops_t unix_socket_file_ops;

#ifdef OS01_HOST_TEST
int32_t unix_sock_live_count_for_test(void);
void    unix_bind_table_reset_for_test(void);
#endif

#endif // _KERNEL_UNIX_SOCKET_H
