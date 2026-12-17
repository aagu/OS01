/* config/dte/sys/stat.h — declare utimensat() and expose struct timespec. */
#ifndef _DTE_OS01_SYS_STAT_H
#define _DTE_OS01_SYS_STAT_H

#include_next <sys/stat.h>
#include <sys/time.h>

int utimensat(int dirfd, const char *pathname, const struct timespec times[2], int flags);

#endif
