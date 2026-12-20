/* config/dte/langinfo.h — minimal UTF-8 codeset shim for dte on OS01. */
#ifndef _DTE_OS01_LANGINFO_H
#define _DTE_OS01_LANGINFO_H

typedef int nl_item;

#define CODESET 14

static inline char *nl_langinfo(nl_item item)
{
    if (item == CODESET) {
        return (char *)"UTF-8";
    }
    return (char *)"";
}

#endif
