/* config/dte/signal.h — define sig_atomic_t for dte on OS01. */
#ifndef _DTE_OS01_SIGNAL_H
#define _DTE_OS01_SIGNAL_H

#include_next <signal.h>

typedef int sig_atomic_t;

#endif
