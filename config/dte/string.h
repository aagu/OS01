/* config/dte/string.h — declare memccpy() and ffs() for dte on OS01. */
#ifndef _DTE_OS01_STRING_H
#define _DTE_OS01_STRING_H

#include_next <string.h>

void *memccpy(void *dest, const void *src, int c, size_t n);
int ffs(int i);

#endif
