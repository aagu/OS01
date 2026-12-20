/* config/dte/termios.h — expose _POSIX_VDISABLE alongside OS01 termios.h. */
#ifndef _DTE_OS01_TERMIOS_H
#define _DTE_OS01_TERMIOS_H

#include_next <termios.h>

#ifndef _POSIX_VDISABLE
#define _POSIX_VDISABLE 0
#endif

#endif
