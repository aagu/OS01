#ifndef _LIMITS_H
#define _LIMITS_H 1

#include <sys/cdefs.h>

#define CHAR_BIT    8
#define SCHAR_MIN   (-128)
#define SCHAR_MAX   127
#define UCHAR_MAX   255
#define CHAR_MIN    SCHAR_MIN
#define CHAR_MAX    SCHAR_MAX

#define SHRT_MIN    (-32768)
#define SHRT_MAX    32767
#define USHRT_MAX   65535

#define INT_MIN     (-2147483648)
#define INT_MAX     2147483647
#define UINT_MAX    4294967295U

#define LONG_MIN    (-9223372036854775808L)
#define LONG_MAX    9223372036854775807L
#define ULONG_MAX   18446744073709551615UL
#define LONG_BIT    64

#define LLONG_MIN   (-9223372036854775808LL)
#define LLONG_MAX   9223372036854775807LL
#define ULLONG_MAX  18446744073709551615ULL

/* Largest value of a signed size (POSIX).  ssize_t is `long` in this
 * environment, so the bound is the signed 64-bit max.  The static
 * assert tying this to the ssize_t width lives next to the typedef in
 * <sys/types.h> — it cannot live here, because sys/types.h includes
 * stdint.h, which includes this header BEFORE the typedef is reached. */
#define SSIZE_MAX   __PTRDIFF_MAX__

/* PATH_MAX — the maximum length of a path, INCLUDING the terminating NUL.
 * It is deliberately equal to the kernel's VFS_NAME_MAX
 * (kernel/include/fs/vfs.h); this round does NOT enlarge the kernel's
 * capacity.  The two are tied together twice: by a compile-time assert on
 * the kernel side (kernel/include/fs/vfs.h) and by the host audit in
 * scripts/audit_libc_api.py, which reads both headers. */
#define PATH_MAX    256

/* POSIX multibyte and regular expression bounds. */
#ifndef MB_LEN_MAX
#define MB_LEN_MAX          4
#endif
#ifndef RE_DUP_MAX
#define RE_DUP_MAX          255
#endif
#ifndef CHARCLASS_NAME_MAX
#define CHARCLASS_NAME_MAX  14
#endif

#endif
