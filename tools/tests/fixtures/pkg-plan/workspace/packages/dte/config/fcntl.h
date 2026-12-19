/* config/dte/fcntl.h — ensure open() is visible when including <fcntl.h>. */
#ifndef _DTE_OS01_FCNTL_H
#define _DTE_OS01_FCNTL_H

#include_next <fcntl.h>
#include <unistd.h>

#endif
