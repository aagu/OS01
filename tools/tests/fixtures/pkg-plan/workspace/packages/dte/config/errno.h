/* config/dte/errno.h — define ENOTSUP for dte on OS01. */
#ifndef _DTE_OS01_ERRNO_H
#define _DTE_OS01_ERRNO_H

#include_next <errno.h>

#ifndef ENOTSUP
#define ENOTSUP EOPNOTSUPP
#endif

#endif
