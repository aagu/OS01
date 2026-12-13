// kernel/include/uapi/sockaddr.h — shared socket address & credential ABI (kernel)
#ifndef _UAPI_SOCKADDR_H
#define _UAPI_SOCKADDR_H

#include <stdint.h>

#define AF_UNSPEC     0
#define AF_UNIX       1
#define AF_INET       2

#define UNIX_PATH_MAX 108

struct sockaddr_in {
    uint16_t sin_family;   // AF_INET
    uint16_t sin_port;     // network byte order
    uint32_t sin_addr;     // 4-byte IPv4 address (network byte order)
    uint8_t  sin_zero[8];  // padding to sizeof(struct sockaddr)
} __attribute__((packed));

struct sockaddr_un {
    uint16_t sun_family;
    char     sun_path[UNIX_PATH_MAX];
};

struct os01_ucred {
    int32_t  pid;
    uint32_t uid;
    uint32_t gid;
};

#if !defined(__cplusplus)
_Static_assert(sizeof(struct sockaddr_un) == 110, "sockaddr_un size");
_Static_assert(sizeof(struct os01_ucred) == 12, "os01_ucred size");
#endif

#endif
