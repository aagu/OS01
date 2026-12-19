#ifndef _OS01_SQLITE3_SHELL_COMPAT_H
#define _OS01_SQLITE3_SHELL_COMPAT_H

#include <stddef.h>
#include <stdio.h>
#include <sys/resource.h>

#ifndef _IOFBF
#define _IOFBF 0
#endif
#ifndef _IOLBF
#define _IOLBF 1
#endif
#ifndef _IONBF
#define _IONBF 2
#endif

#ifndef RUSAGE_SELF
#define RUSAGE_SELF 0
#endif
#ifndef RUSAGE_CHILDREN
#define RUSAGE_CHILDREN (-1)
#endif

int   gethostname(char *name, size_t len);
int   getrusage(int who, struct rusage *usage);
int   setvbuf(FILE *stream, char *buf, int mode, size_t size);
int   system(const char *command);
FILE *popen(const char *command, const char *type);
int   pclose(FILE *stream);

#endif /* _OS01_SQLITE3_SHELL_COMPAT_H */
