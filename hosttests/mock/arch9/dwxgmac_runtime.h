/* hosttests/mock/arch9/dwxgmac_runtime.h — Host test runtime for dwxgmac / tc956x */
#ifndef ARCH9_DWXGMAC_RUNTIME_H
#define ARCH9_DWXGMAC_RUNTIME_H

#include "net_runtime.h"

typedef enum {
    PBUF_TRANSPORT = 0,
    PBUF_IP        = 1,
    PBUF_LINK      = 2,
    PBUF_RAW_TX    = 3,
    PBUF_RAW       = 4,
} pbuf_layer;

typedef enum {
    PBUF_RAM  = 0,
    PBUF_ROM  = 1,
    PBUF_REF  = 2,
    PBUF_POOL = 3,
} pbuf_type;

extern bool fake_pbuf_alloc_fail __attribute__((weak));

static inline struct pbuf *pbuf_alloc(pbuf_layer layer, uint16_t length, pbuf_type type)
{
    (void)layer;
    (void)type;
    if (&fake_pbuf_alloc_fail && fake_pbuf_alloc_fail)
        return NULL;
    return fake_pbuf_alloc(length);
}

#endif /* ARCH9_DWXGMAC_RUNTIME_H */
