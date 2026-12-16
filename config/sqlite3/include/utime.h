#ifndef _OS01_SQLITE3_UTIME_H
#define _OS01_SQLITE3_UTIME_H

#include <sys/types.h>
#include <time.h>

struct utimbuf {
    time_t actime;
    time_t modtime;
};

int utime(const char *filename, const struct utimbuf *times);

#endif /* _OS01_SQLITE3_UTIME_H */
