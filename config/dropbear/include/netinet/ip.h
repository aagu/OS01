#ifndef OS01_DROPBEAR_NETINET_IP_H
#define OS01_DROPBEAR_NETINET_IP_H

#include <netinet/in.h>

#ifndef IPTOS_LOWDELAY
#define IPTOS_LOWDELAY   0x10
#endif
#ifndef IPTOS_THROUGHPUT
#define IPTOS_THROUGHPUT 0x08
#endif
#ifndef IPTOS_DSCP_AF21
#define IPTOS_DSCP_AF21  0x48
#endif
#ifndef IPTOS_DSCP_CS1
#define IPTOS_DSCP_CS1   0x20
#endif

#endif /* OS01_DROPBEAR_NETINET_IP_H */
