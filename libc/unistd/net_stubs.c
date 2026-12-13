#include <netdb.h>
#include <string.h>
#include <errno.h>
#include <sys/socket.h>

int h_errno = 0;

const char *hstrerror(int err) {
    (void)err;
    return "Unknown host";
}

/* getaddrinfo / freeaddrinfo / inet_aton are in libc/network/getaddrinfo.c */

/* gethostbyname stub — busybox wget uses getaddrinfo() */
struct hostent *gethostbyname(const char *name) {
    (void)name;
    return NULL;
}

struct servent *getservbyname(const char *name, const char *proto) {
    (void)name; (void)proto;
    return NULL;
}

uint16_t htons(uint16_t n) { return __builtin_bswap16(n); }
uint16_t ntohs(uint16_t n) { return __builtin_bswap16(n); }
uint32_t htonl(uint32_t n) { return __builtin_bswap32(n); }
uint32_t ntohl(uint32_t n) { return __builtin_bswap32(n); }

#include <sys/syscall.h>

int getsockname(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
    (void)addrlen;
    int64_t ret = syscall(SYS_getsockname, sockfd, (uint64_t)addr, (uint64_t)addrlen);
    if (ret < 0) { errno = (int)(-ret); return -1; }
    return (int)ret;
}

#include <stdio.h>
#include <netinet/in.h>

int getpeername(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
    int64_t ret = syscall(SYS_getpeername, sockfd, (uint64_t)addr, (uint64_t)addrlen);
    if (ret < 0) { errno = (int)(-ret); return -1; }
    return (int)ret;
}

int socketpair(int domain, int type, int protocol, int sv[2]) {
    int64_t ret = syscall4(SYS_socketpair, (uint64_t)domain, (uint64_t)type,
                           (uint64_t)protocol, (uint64_t)sv);
    if (ret < 0) { errno = (int)(-ret); return -1; }
    return (int)ret;
}

int getnameinfo(const struct sockaddr *sa, socklen_t salen,
                char *host, socklen_t hostlen,
                char *serv, socklen_t servlen, int flags) {
    (void)flags;
    if (!sa || salen < (socklen_t)sizeof(struct sockaddr_in)) {
        return EAI_FAIL;
    }
    if (sa->sa_family != AF_INET) {
        return EAI_FAIL;
    }
    const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
    if (host && hostlen > 0) {
        uint32_t ip = sin->sin_addr.s_addr;
        int n = snprintf(host, hostlen, "%u.%u.%u.%u",
                         (unsigned)(ip & 0xff),
                         (unsigned)((ip >> 8) & 0xff),
                         (unsigned)((ip >> 16) & 0xff),
                         (unsigned)((ip >> 24) & 0xff));
        if (n < 0 || (socklen_t)n >= hostlen) {
            return EAI_FAIL;
        }
    }
    if (serv && servlen > 0) {
        uint16_t port = ntohs(sin->sin_port);
        int n = snprintf(serv, servlen, "%u", (unsigned)port);
        if (n < 0 || (socklen_t)n >= servlen) {
            return EAI_FAIL;
        }
    }
    return 0;
}
