#ifndef _LIBC_PTHREAD_TCB_H
#define _LIBC_PTHREAD_TCB_H 1

/*
 * libc/include/pthread/tcb.h — PRIVATE thread control block header.
 *
 * Layout contract:
 *   offset 0: self pointer (matches x86_64 %fs:0 ABI convention)
 *   offset 8: magic tag (OS01_TCB_MAGIC) so __libc_tcb_current() can
 *             distinguish an OS01 TCB from an ELF PT_TLS block.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OS01_TCB_MAGIC                     0x4f53303154434221ULL
#define OS01_PTHREAD_KEYS_MAX              64
#define OS01_PTHREAD_DESTRUCTOR_ITERATIONS 4
#define OS01_DLERROR_BUF_SIZE              128

/* Thread join/detach lifecycle states (atomic int). */
#define OS01_TCB_STATE_JOINABLE        0
#define OS01_TCB_STATE_DETACHED        1
#define OS01_TCB_STATE_JOINING         2
#define OS01_TCB_STATE_EXITED_JOINABLE 3

typedef struct os01_tcb {
    struct os01_tcb *self;          /* offset 0: self-pointer (%fs:0 on x86_64) */
    uint64_t         magic;         /* offset 8: OS01_TCB_MAGIC */
    int              tid;           /* kernel TID */
    int              exited_futex;  /* 1 while alive; cleared to 0 by kernel clear_child_tid */
    int              errno_val;     /* per-thread errno storage */
    int              state;         /* OS01_TCB_STATE_* */
    int              is_main;       /* 1 for process main thread, 0 for workers */
    void            *retval;        /* exit value for pthread_join */
    void          *(*start_routine)(void *);
    void            *start_arg;
    void            *stack_base;    /* mmap base (NULL for main thread) */
    size_t           stack_size;    /* mmap total length including guard page */
    struct os01_tcb *reap_next;     /* deferred-reap list for detached threads */
    void            *tsd[OS01_PTHREAD_KEYS_MAX];
    int              dlerror_pending;
    char             dlerror_buf[OS01_DLERROR_BUF_SIZE];
} os01_tcb_t;

/* Zero while single-threaded; set to 1 before spawning the first worker. */
extern int __libc_multithreaded;

void        __libc_tcb_init_main(void);
os01_tcb_t *__libc_tcb_current(void);
void        __pthread_tsd_run_destructors(os01_tcb_t *tcb);

#ifdef __cplusplus
}
#endif

#endif /* _LIBC_PTHREAD_TCB_H */
