#ifndef _SYS_IOCTL_H
#define _SYS_IOCTL_H 1

#include <sys/cdefs.h>
#ifdef __cplusplus
extern "C" {
#endif

int ioctl(int fd, unsigned long request, ...);

/* Terminal ioctls */
#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414
#define TIOCGPGRP   0x540F
#define TIOCSPGRP   0x5410
#define TIOCNOTTY   0x5422
#define TIOCSCTTY   0x540E
#define FIONREAD    0x541B
#define TIOCSPTLCK  0x40045431
#define TIOCGPTN    0x80045430

/* Block device ioctls (Linux-compatible request numbers) */
#define BLKROGET     0x0000125EU
#define BLKRRPART    0x0000125FU
#define BLKFLSBUF    0x00001261U
#define BLKSSZGET    0x00001268U
#define BLKGETSIZE64 0x80081272U

#ifdef __cplusplus
}
#endif

#endif
