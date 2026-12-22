#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H 1

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Socket types */
#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOCK_RAW       3
#define SOCK_RDM       4
#define SOCK_SEQPACKET 5
#define SOCK_TYPE_MASK 0x0F
#define SOCK_NONBLOCK  0x800   /* type flag: start the description non-blocking */
#define SOCK_CLOEXEC   0x80000 /* type flag: matches O_CLOEXEC (no-op in OS01) */

/* Message flags */
#define MSG_CTRUNC        0x08
#define MSG_DONTWAIT      0x40
#define MSG_NOSIGNAL      0x4000
#define MSG_CMSG_CLOEXEC  0x40000000

/* Ancillary data control message types */
#define SCM_RIGHTS        1

/* Address families */
#define AF_UNSPEC       0
#define AF_UNIX         1
#define AF_INET         2
#define AF_INET6        10

/* Protocol families */
#define PF_UNSPEC      AF_UNSPEC
#define PF_UNIX        AF_UNIX
#define PF_INET        AF_INET

/* Socket options */
#define SOL_SOCKET     1
#define SO_REUSEADDR   2
#define SO_ERROR       4
#define SO_BROADCAST   6
#define SO_KEEPALIVE   9
#define SO_PEERCRED    17

/* shutdown() how */
#define SHUT_RD    0
#define SHUT_WR    1
#define SHUT_RDWR  2

typedef unsigned int socklen_t;
typedef unsigned short sa_family_t;

struct ucred {
    pid_t pid;
    uid_t uid;
    gid_t gid;
};

struct sockaddr {
    unsigned short sa_family;
    char sa_data[14];
};

/* in_addr needed by sockaddr_in; defined here to avoid
   circular dependency with netinet/in.h */
typedef uint32_t in_addr_t;

struct in_addr {
    in_addr_t s_addr;
};

struct sockaddr_in {
    unsigned short  sin_family;
    unsigned short  sin_port;
    struct in_addr  sin_addr;
    unsigned char   sin_zero[8];
};

struct msghdr {
    void         *msg_name;
    socklen_t     msg_namelen;
    struct iovec *msg_iov;
    size_t        msg_iovlen;
    void         *msg_control;
    size_t        msg_controllen;
    int           msg_flags;
};

struct cmsghdr {
    size_t cmsg_len;
    int    cmsg_level;
    int    cmsg_type;
};

#if !defined(__cplusplus)
_Static_assert(sizeof(struct msghdr) == 56, "struct msghdr ABI mismatch");
_Static_assert(offsetof(struct msghdr, msg_iov) == 16, "msg_iov offset mismatch");
_Static_assert(offsetof(struct msghdr, msg_control) == 32, "msg_control offset mismatch");
_Static_assert(offsetof(struct msghdr, msg_flags) == 48, "msg_flags offset mismatch");
_Static_assert(sizeof(struct cmsghdr) == 16, "struct cmsghdr ABI mismatch");
#endif

#define CMSG_ALIGN(len) (((size_t)(len) + sizeof(size_t) - 1u) & ~(sizeof(size_t) - 1u))
#define CMSG_SPACE(len) (CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(len))
#define CMSG_LEN(len)   (CMSG_ALIGN(sizeof(struct cmsghdr)) + (size_t)(len))
#define CMSG_DATA(cmsg) ((unsigned char *)((struct cmsghdr *)(cmsg) + 1))
#define CMSG_FIRSTHDR(mhdr) \
    ((size_t)(mhdr)->msg_controllen >= sizeof(struct cmsghdr) \
        ? (struct cmsghdr *)(mhdr)->msg_control : (struct cmsghdr *)0)
static inline struct cmsghdr *__os01_cmsg_nxthdr(const struct msghdr *mhdr,
                                                 const struct cmsghdr *cmsg)
{
    if (!mhdr || !cmsg || cmsg->cmsg_len < sizeof(struct cmsghdr))
        return (struct cmsghdr *)0;
    const unsigned char *base = (const unsigned char *)mhdr->msg_control;
    const unsigned char *end = base + mhdr->msg_controllen;
    const unsigned char *next = (const unsigned char *)cmsg + CMSG_ALIGN(cmsg->cmsg_len);
    if (next < base || next > end || (size_t)(end - next) < sizeof(struct cmsghdr))
        return (struct cmsghdr *)0;
    return (struct cmsghdr *)next;
}
#define CMSG_NXTHDR(mhdr, cmsg) __os01_cmsg_nxthdr((mhdr), (cmsg))

int  socket(int domain, int type, int protocol);
int  bind(int sockfd, const struct sockaddr *addr, socklen_t addrlen);
int  listen(int sockfd, int backlog);
int  accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
int  connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen);
ssize_t recv(int sockfd, void *buf, size_t len, int flags);
ssize_t recvfrom(int sockfd, void *buf, size_t len, int flags, struct sockaddr *src, socklen_t *addrlen);
int  setsockopt(int sockfd, int level, int optname, const void *optval, socklen_t optlen);
int  getsockopt(int sockfd, int level, int optname, void *optval, socklen_t *optlen);
ssize_t send(int sockfd, const void *buf, size_t len, int flags);
ssize_t sendto(int sockfd, const void *buf, size_t len, int flags, const struct sockaddr *dest, socklen_t addrlen);
int  getsockname(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
int  getpeername(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
int  socketpair(int domain, int type, int protocol, int sv[2]);
int  shutdown(int sockfd, int how);
ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags);
ssize_t recvmsg(int sockfd, struct msghdr *msg, int flags);

#ifdef __cplusplus
}
#endif

#endif
