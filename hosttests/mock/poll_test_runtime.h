/* Host-only runtime surface for compiling the real poll/select sources. */
#ifndef OS01_POLL_TEST_RUNTIME_H
#define OS01_POLL_TEST_RUNTIME_H

#include "test_platform.h"
#include <list.h>
#include <uapi/time.h>

/* Keep heavyweight scheduler/architecture headers out of host objects. */
#define KERNEL_TASK_H
#define KERNEL_SCHED_INTERNAL_H
#define _KERNEL_PERCPU_H
#define _ARCH_IRQ_H
#define _ARCH_CPU_H
#define _KERNEL_SLAB_H
/* The host spinlock surface comes from test_platform.h. */
#define _ARCH_SPINLOCK_H

/* PF_KTHREAD — kernel/include/sched/task.h skips this header in host
 * builds, but kernel/sched/signal.c (linked for the wait-interruption
 * classification) reads the flag. */
#ifndef PF_KTHREAD
#define PF_KTHREAD (1 << 0)
#endif
#ifndef PF_THREAD
#define PF_THREAD (1 << 5)
#endif

struct files_struct;
struct thread_group;

typedef struct task_struct {
    list_t list;
    volatile int64_t state;
    uint64_t flags;
    uint64_t addr_limit;
    int64_t pid;
    int64_t tgid;
    struct thread_group *tg;
    list_t tg_node;
    pid_t pgrp;
    pid_t session;
    int64_t signal;
    int64_t blocked;
    struct sigaction sighand[NSIG];
    struct files_struct *files;
    list_t io_wait_node;
    int ctty_type;
    void *ctty;
    uint64_t kq_sig_interest;
    struct task_struct *parent;
    int stop_sig;
    bool wait_stop_pending;
    bool wait_cont_pending;
    uint32_t cont_seq;
    spinlock_T sigq_lock;
    uint32_t   sigq_seq;
    struct sigqueue_entry {
        uint8_t  used;
        uint8_t  sig;
        int16_t  si_code;
        int32_t  sender_pid;
        uint32_t sender_uid;
        uint32_t seq;
        uint64_t sigval_raw;
    } sigq[32];
    bool     syscall_restart_pending;
    uint64_t syscall_restart_nr;
    uint64_t syscall_restart_arg0;
} task_t;
#define OS01_SIGQUEUE_MAX 32
typedef struct sigqueue_entry sigqueue_entry_t;

typedef struct {
    task_t task;
} poll_test_task_union_t;

#include <fs/file.h>

#define TASK_RUNNING       (1 << 0)
#define TASK_INTERRUPTIBLE (1 << 1)
#define TASK_ZOMBIE        (1 << 3)
#define TASK_STOPPED       (1 << 4)
#define CTTY_PTY           2

extern task_t *poll_test_current;
#define current poll_test_current

/* ── ARCH-10 Task 6: RLIMIT_NOFILE soft-limit snapshot ───────
 * kernel/fs/file.c installs a descriptor only below the installing
 * task's NOFILE soft limit, read through task_nofile_soft()
 * (declared by <sched/resource.h>).  The mock task_t above has no
 * nofile fields, so the production kernel/sched/resource.c cannot
 * be compiled against it.  This harness therefore links
 * hosttests/mock/nofile_soft_stub.c, which supplies the snapshot.
 * Every binary that links a kernel/fs/file.c object compiled against
 * THIS runtime must link that stub too — otherwise the undefined
 * reference to task_nofile_soft is only masked by --gc-sections
 * dropping the unreferenced install functions. */
uint64_t task_nofile_soft(task_t *t);

void task_wake(task_t *task);
static inline void sched_notify_stop_parent_locked(task_t *parent) { (void)parent; }
void schedule(void);
extern spinlock_T task_list_lock;
extern poll_test_task_union_t init_task_union;
list_t *task_list_next(list_t *pos);

static inline task_t *task_find_by_pid_locked(int pid)
{
    list_t *pos = init_task_union.task.list.next;
    while (pos && pos != &init_task_union.task.list) {
        task_t *t = (task_t *)((char *)pos - __builtin_offsetof(task_t, list));
        if ((int)t->pid == pid)
            return t;
        pos = pos->next;
    }
    return NULL;
}
#ifndef CTTY_NONE
#define CTTY_NONE 0
#define CTTY_PHYS 1
#define CTTY_PTY  2
#endif
int signal_pgrp(pid_t target, int sig);

static inline void arch_local_irq_enable(void) {}
static inline uint64_t arch_cycle_counter(void) { return 0; }
static inline int arch_do_signal_delivery(void *regs)
{
    (void)regs;
    return 0;
}

void *kmalloc(size_t size);
size_t kfree(void *ptr);

#endif
