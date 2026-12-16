#ifndef _SYS_THREAD_H
#define _SYS_THREAD_H 1

#include <stdint.h>
#include <sys/types.h>
#include <sys/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Mirrors kernel/include/uapi/thread.h (OS01 native thread creation ABI). */
struct os01_thread_create_args {
    uint64_t entry;           /* user entry point (rip / elr_el1) */
    uint64_t stack_top;       /* 16-byte aligned top of user stack */
    uint64_t arg;             /* first argument (rdi / x0) */
    uint64_t tls_base;        /* initial TLS base (FS_BASE / TPIDR_EL0) */
    uint64_t clear_child_tid; /* user int* cleared + futex_wake(1) on exit */
    uint64_t flags;           /* reserved, must be 0 in v1 */
};

_Static_assert(sizeof(struct os01_thread_create_args) == 48,
               "os01_thread_create_args ABI size drift");

pid_t gettid(void);
int   tgkill(pid_t tgid, pid_t tid, int sig);

static inline int64_t os01_thread_create(const struct os01_thread_create_args *args)
{
    return syscall(SYS_thread_create, (uint64_t)(uintptr_t)args, 0, 0);
}

static inline __attribute__((noreturn)) void os01_thread_exit(uint64_t exit_code)
{
    (void)syscall(SYS_thread_exit, exit_code, 0, 0);
    for (;;) {
    }
}

#ifdef __cplusplus
}
#endif

#endif /* _SYS_THREAD_H */
