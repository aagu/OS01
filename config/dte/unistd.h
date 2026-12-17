/* config/dte/unistd.h — expose access()/faccessat() and access mode bits. */
#ifndef _DTE_OS01_UNISTD_H
#define _DTE_OS01_UNISTD_H

#include_next <unistd.h>
#include <sys/stat.h>

#ifndef F_OK
#define F_OK 0
#endif
#ifndef X_OK
#define X_OK 1
#endif
#ifndef W_OK
#define W_OK 2
#endif
#ifndef R_OK
#define R_OK 4
#endif

int access(const char *path, int mode);
int faccessat(int dirfd, const char *path, int mode, int flags);

#endif
