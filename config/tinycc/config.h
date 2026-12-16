/* config/tinycc/config.h — OS01 static-only TinyCC configuration. */
#ifndef CONFIG_H
#define CONFIG_H

#define TCC_VERSION "0.9.28rc"

#define CONFIG_OS01 1
#define CONFIG_TCC_STATIC 1
#define CONFIG_TCC_SEMLOCK 0
#define CONFIG_TCC_BCHECK 0
#define CONFIG_TCC_BACKTRACE 0
#define CONFIG_TCC_PREDEFS 1

#define CONFIG_SYSROOT ""
#define CONFIG_TCCDIR "/usr/lib/tcc"
#define CONFIG_TCC_CRTPREFIX "/usr/lib"
#define CONFIG_TCC_LIBPATHS "{B}:/usr/lib"
#define CONFIG_TCC_SYSINCLUDEPATHS "{B}/include:/usr/include"

/* Phase 1: OS01 TinyCC targets static ET_EXEC executables by default. */
#define CONFIG_TCC_SWITCHES "-static"

#include <sys/stat.h>

/* Provide ldexpl prototype (implemented in config/tinycc/tcc_os01_compat.c). */
extern long double ldexpl(long double x, int exp);

#endif /* CONFIG_H */
