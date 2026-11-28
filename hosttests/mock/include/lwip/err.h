#ifndef OS01_POLL_TEST_LWIP_ERR_H
#define OS01_POLL_TEST_LWIP_ERR_H

typedef int err_t;

#define ERR_OK          0
#define ERR_CLSD       -1
#define ERR_OS01_INTERRUPTED ((err_t)-17)
#define ERR_WOULDBLOCK -2

#endif
