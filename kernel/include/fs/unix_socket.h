// kernel/include/fs/unix_socket.h — anonymous AF_UNIX stream endpoints
#ifndef _KERNEL_UNIX_SOCKET_H
#define _KERNEL_UNIX_SOCKET_H

#include <stdint.h>
#include <fs/file.h>

// Per-direction byte ring for one socketpair.  Bounded so a blocking
// writer has a well-defined EAGAIN/EINTR point.
#define UNIX_RING_SIZE  4096

// socketpair(2) type flag: the open file description starts non-blocking.
#define SOCK_NONBLOCK   0x800

// shutdown(2) `how` values (shared userspace ABI).
#define SHUT_RD     0
#define SHUT_WR     1
#define SHUT_RDWR   2

// Create the anonymous pair.  Arguments are already validated by the
// syscall entry (domain/type/protocol/output range); on success both
// file references are transferred to the caller's fd table.
int64_t do_unix_socketpair(int domain, int type, int protocol, int *user_fds);

// SHUT_RD / SHUT_WR / SHUT_RDWR on a local endpoint.
int64_t unix_socket_shutdown(file_t *f, int how);

// read/write/poll/close for the FD_UNIX_SOCKET file type.
extern const file_ops_t unix_socket_file_ops;

#endif // _KERNEL_UNIX_SOCKET_H
