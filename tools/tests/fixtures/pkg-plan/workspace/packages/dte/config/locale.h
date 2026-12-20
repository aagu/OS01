/* config/dte/locale.h — minimal UTF-8 locale shim for dte on OS01. */
#ifndef _DTE_OS01_LOCALE_H
#define _DTE_OS01_LOCALE_H

#define LC_CTYPE    0
#define LC_NUMERIC  1
#define LC_TIME     2
#define LC_COLLATE  3
#define LC_MONETARY 4
#define LC_MESSAGES 5
#define LC_ALL      6

static inline char *setlocale(int category, const char *locale)
{
    (void)category;
    (void)locale;
    return (char *)"C.UTF-8";
}

#endif
