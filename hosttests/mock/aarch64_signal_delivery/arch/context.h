#ifndef _HOSTTEST_AARCH64_SIGDELIV_ARCH_CONTEXT_H
#define _HOSTTEST_AARCH64_SIGDELIV_ARCH_CONTEXT_H

/*
 * Host-test shim for <arch/context.h> used when compiling the production
 * kernel/arch/aarch64/intr/signal.c TU on an x86_64 host.
 */

#include <stddef.h>
#include <stdint.h>

#define STACK_SIZE (32 * 1024)

struct task_struct;
typedef struct task_struct task_t;

struct aarch64_user_task;

typedef struct thread_struct {
    struct aarch64_user_task *user_task;
} thread_t;

extern task_t *host_test_current;

static inline task_t *arch_current_task(void)
{
    return host_test_current;
}

#endif /* _HOSTTEST_AARCH64_SIGDELIV_ARCH_CONTEXT_H */
