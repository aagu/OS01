#ifndef _OS01_UAPI_THREAD_H
#define _OS01_UAPI_THREAD_H

#include <stdint.h>

struct os01_thread_create_args {
    uint64_t entry;           /* user entry PC (trampoline) */
    uint64_t stack_top;       /* user SP (16-byte aligned) */
    uint64_t arg;             /* argument passed in rdi (x86_64) / x0 (aarch64) */
    uint64_t tls_base;        /* FS_BASE (x86_64) / TPIDR_EL0 (aarch64), 0 = none */
    uint64_t clear_child_tid; /* user int* zeroed + futex-woken on thread exit */
    uint64_t flags;           /* reserved, must be 0 in v1 */
};

#endif /* _OS01_UAPI_THREAD_H */
