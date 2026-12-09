/* hosttests/mock/arch9/cadence_gem_runtime.h — Host test runtime for cadence_gem */
#ifndef ARCH9_CADENCE_GEM_RUNTIME_H
#define ARCH9_CADENCE_GEM_RUNTIME_H

#include "net_runtime.h"

/* Intercept kernel/include/ipc/mbox.h so hosttests provide sys_mbox_wake */
#ifndef _IPC_MBOX_H
#define _IPC_MBOX_H 1
#endif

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

extern int fake_sys_mbox_wake_calls __attribute__((weak));
extern bool fake_pbuf_alloc_fail __attribute__((weak));

static inline struct pbuf *pbuf_alloc(pbuf_layer layer, uint16_t length, pbuf_type type)
{
    (void)layer;
    (void)type;
    if (&fake_pbuf_alloc_fail && fake_pbuf_alloc_fail)
        return NULL;
    return fake_pbuf_alloc(length);
}

static inline void sys_mbox_wake(void)
{
    if (&fake_sys_mbox_wake_calls)
        fake_sys_mbox_wake_calls++;
}

static inline uint32_t arch_cpu_id(void)
{
    return 0U;
}

#endif /* ARCH9_CADENCE_GEM_RUNTIME_H */
