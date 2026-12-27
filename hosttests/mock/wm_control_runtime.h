/* Host-only runtime surface for compiling kernel/driver/wm_control.c
 * in isolation with real wait_queue_t and list_t semantics. */
#ifndef OS01_WM_CONTROL_RUNTIME_H
#define OS01_WM_CONTROL_RUNTIME_H

#include "test_platform.h"
#include <list.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KERNEL_TASK_H
#define KERNEL_SCHED_INTERNAL_H
#define _KERNEL_PERCPU_H
#define _ARCH_IRQ_H
#define _ARCH_CPU_H
#define _KERNEL_SLAB_H
#define _ARCH_SPINLOCK_H
#define _KERNEL_UACCESS_H
#define KERNEL_SCHED_THREAD_H
#define KERNEL_SCHED_SIGNAL_H

typedef struct task_struct {
    list_t list;
    volatile int64_t state;
    int64_t pid;
    int64_t tgid;
    list_t io_wait_node;
    int64_t signal;
    int64_t blocked;
} task_t;

#define TASK_RUNNING       (1 << 0)
#define TASK_INTERRUPTIBLE (1 << 1)

extern task_t *wm_ctl_test_current;
#define current wm_ctl_test_current

static inline int64_t task_tgid(const task_t *t)
{
    return t ? t->tgid : 0;
}

bool signal_wait_should_abort(const struct task_struct *owner);
void schedule(void);
void *kmalloc(size_t size);
size_t kfree(void *ptr);

/* Fault-safe user copy surface (implemented by test TU). */
int copy_from_user_ft(void *dst, const void *src, size_t n);
int copy_to_user_ft(void *dst, const void *src, size_t n);
int user_access_ok_read(const void *ptr, size_t len);
int user_access_ok_write(const void *ptr, size_t len);
int prefault_user_read(const void *ptr, size_t len);
int prefault_user_write(void *ptr, size_t len);

#ifndef OS01_TICK_HZ
#define OS01_TICK_HZ 100ULL
#endif

static inline uint64_t arch_cycle_counter(void) { return 0; }

/* Minimal poll surface for isolated wm_control host test. */
#ifndef _KERNEL_POLL_H
#define _KERNEL_POLL_H
#include <sync/wait.h>
#define POLLIN      0x0001u
#define POLLOUT     0x0004u
#define POLLERR     0x0008u
#define POLLHUP     0x0010u
#define POLLRDNORM  0x0040u
#define POLLWRNORM  0x0100u
typedef struct poll_wait_entry {
    list_t        node;
    wait_queue_t *poll_wq;
    spinlock_T   *fd_lock;
    void         *owner;
} poll_wait_entry_t;
typedef struct poll_table {
    wait_queue_t       wq;
    poll_wait_entry_t *entries;
    int                max_entries;
    int                nent;
    bool               triggered;
    int                error;
} poll_table_t;
void poll_wait(poll_table_t *pt, list_t *poll_list, spinlock_T *fd_lock);
#endif

#endif /* OS01_WM_CONTROL_RUNTIME_H */
