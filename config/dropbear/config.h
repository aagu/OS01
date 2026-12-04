/* OS01 Dropbear static config.h (bypasses Autoconf for Clang/lld cross builds). */
#ifndef OS01_DROPBEAR_CONFIG_H
#define OS01_DROPBEAR_CONFIG_H

#define PACKAGE_NAME "dropbear"
#define PACKAGE_TARNAME "dropbear"
#define PACKAGE_VERSION "2026.94"
#define PACKAGE_STRING "dropbear 2026.94"

#define BUNDLED_LIBTOM 1

/* Disable unsupported host subsystems. */
#define DISABLE_ZLIB 1
#define DISABLE_PAM 1
#define DISABLE_SYSLOG 1
#define DISABLE_UTMP 1
#define DISABLE_UTMPX 1
#define DISABLE_WTMP 1
#define DISABLE_WTMPX 1
#define DISABLE_LASTLOG 1
#define DISABLE_PUTUTLINE 1
#define DISABLE_PUTUTXLINE 1

/* PTY allocation: OS01 provides /dev/ptmx + TIOCGPTN/TIOCSPTLCK + /dev/ptsN. */
#define USE_DEV_PTMX 1
#define HAVE_PTY_H 1

/* Standard & POSIX headers present in OS01 sysroot. */
#define STDC_HEADERS 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_UNISTD_H 1
#define HAVE_ENDIAN_H 1
#define HAVE_LIBGEN_H 1
#define HAVE_PATHS_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_SYS_UIO_H 1
#define HAVE_SYS_RANDOM_H 1
#define HAVE_SYS_PRCTL_H 1

/* Types & keywords. */
#define HAVE_UINT8_T 1
#define HAVE_UINT16_T 1
#define HAVE_UINT32_T 1
#define HAVE_UNDERSCORE_STATIC_ASSERT 1
#define HAVE_STRUCT_ADDRINFO 1
#define HAVE_STRUCT_IN6_ADDR 1
#define HAVE_STRUCT_SOCKADDR_IN6 1
/* #undef HAVE_STRUCT_SOCKADDR_STORAGE */
/* #undef HAVE_STRUCT_SOCKADDR_STORAGE_SS_FAMILY */

/* Functions present in OS01 libc. */
#define HAVE_FORK 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_GETRANDOM 1
#define HAVE_GETADDRINFO 1
#define HAVE_FREEADDRINFO 1
#define HAVE_GAI_STRERROR 1
#define HAVE_CONST_GAI_STRERROR_PROTO 1
#define HAVE_GETNAMEINFO 1
#define HAVE_BASENAME 1
#define HAVE_PUTENV 1
#define HAVE_WRITEV 1

/* select() argument types. */
#define SELECT_TYPE_ARG1 int
#define SELECT_TYPE_ARG234 (fd_set *)
#define SELECT_TYPE_ARG5 (struct timeval *)


/* Minimal POSIX/BSD compatibility typedefs/macros for OS01 sysroot. */
typedef long suseconds_t;
typedef unsigned int u_int;
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef SO_ERROR
#define SO_ERROR 4
#endif
#ifndef TCP_NODELAY
#define TCP_NODELAY 1
#endif

#endif /* OS01_DROPBEAR_CONFIG_H */

