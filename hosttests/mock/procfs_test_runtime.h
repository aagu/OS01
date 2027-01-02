/* Host-only runtime surface for compiling the REAL monitor plan Task 4
 * production sources (kernel/fs/procfs_snap.c, kernel/fs/procfs_fmt.c,
 * kernel/sched/identity.c, kernel/driver/thermal.c) for the
 * test_procfs_suite harness.
 *
 * Pattern follows gfx_test_runtime.h / accounting_test_runtime.h:
 * heavyweight kernel headers are skipped via their include guards and a
 * small controlled surface is provided instead, so the fixture drives
 * the production snapshot producers (not mocks of them).
 *
 * Headers NOT skipped (declared by production headers, stubbed by the
 * test TU): fs/vfs.h, fs/file.h (with -D__SPINLOCK_H__ on the command
 * line), fs/procfs.h, fs/procfs_fmt.h, sched/accounting.h,
 * arch/thermal.h, arch/clocksource.h, memory/pmm.h, subsys/subsys.h,
 * list.h.  The test TU must define every non-inline symbol those
 * reference: kmalloc/kfree, arch_clocksource_read_ns, pmm_get_stats,
 * vfs_read, task_list_lock, init_task_union, current.
 */
#ifndef OS01_PROCFS_TEST_RUNTIME_H
#define OS01_PROCFS_TEST_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <list.h>

/* Skip heavyweight kernel headers via their include guards. */
#define KERNEL_TASK_H
#define _KERNEL_PERCPU_H
#define _KERNEL_SLAB_H
#define _ARCH_CLOCKSOURCE_H   /* mock declares arch_clocksource_read_ns below */

#include <config/limits.h>

#ifdef TEST_PLATFORM_H
/* ── Test TU mode: test_platform.h (FRAMEWORK_INC preinclude) already
 * provided the CPU fixture / spinlock_T + spin_* stubs with the
 * poll_test_spinlock_acquire observation hook / container_of.  Only the
 * task surface and control externs are needed here. */
#else
/* ── Production-object mode: provide the whole platform surface. ── */

/* Spinlock stub — same shape/guard contract as test_platform.h. */
#ifndef OS01_HOST_SPINLOCK_T_PROVIDED
#define OS01_HOST_SPINLOCK_T_PROVIDED
typedef struct { unsigned long lock; } spinlock_T;
#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
void poll_test_spinlock_acquire(spinlock_T *lock) __attribute__((weak));
static inline void spin_init(spinlock_T *l) { l->lock = 1; }
static inline void spin_lock(spinlock_T *l) { (void)l; }
static inline void spin_unlock(spinlock_T *l) { (void)l; }
static inline uint64_t spin_lock_irqsave(spinlock_T *l)
{
    if (poll_test_spinlock_acquire) poll_test_spinlock_acquire(l);
    return 0;
}
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t f)
{ (void)l; (void)f; }
#endif /* OS01_HOST_SPINLOCK_T_PROVIDED */

#ifndef container_of
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#endif

#endif /* TEST_PLATFORM_H */

/* ── Task surface (both modes) ────────────────────────────────
 * sched/task.h is skipped, so this mirrors the production fields the
 * snapshot producers touch.  procfs_snap.c container_of()s the list
 * member, so `list` must stay first, exactly like the production
 * task_struct. */
#define TASK_RUNNING       (1 << 0)
#define TASK_INTERRUPTIBLE (1 << 1)
#define TASK_UNINTERRUPTIBLE (1 << 2)
#define TASK_ZOMBIE        (1 << 3)
#define TASK_STOPPED       (1 << 4)
#define PF_KTHREAD         (1 << 0)

#define TASK_COMM_LEN 64
#define TASK_CMDLINE_LEN 256
#ifndef NSIG
#define NSIG 65
#endif
#ifndef SIG_DFL
#define SIG_DFL ((void (*)(int))0)
#endif
#ifndef SIG_IGN
#define SIG_IGN ((void (*)(int))1)
#endif

struct procfs_test_sigaction {
    void (*sa_handler)(int);
};

typedef struct mm_struct {
    uint64_t resident_bytes;
} mm_t;

static mm_t init_mm __attribute__((unused));

typedef struct task_struct {
    list_t list;                 /* must be first — container_of(list) */
    volatile int64_t state;
    uint64_t flags;
    int64_t pid;
    int64_t pgrp;
    int64_t session;
    uint32_t cpu;
    int64_t priority;
    struct task_struct *parent;
    mm_t     *mm;
    uint64_t birth_id;
    uint64_t start_ns;
    uint64_t runtime_ticks;
    uint64_t utime_ticks;
    uint64_t stime_ticks;
    int64_t  signal;
    int64_t  blocked;
    struct procfs_test_sigaction sighand[NSIG];
    char comm[TASK_COMM_LEN];
    char cmdline[TASK_CMDLINE_LEN];
    uint16_t cmdline_len;
} task_t;

/* Task-identity surface (kernel/sched/identity.c) — mirrors the decls
 * in the skipped sched/task.h. */
uint64_t task_next_birth_id(void);
const char *task_basename(const char *path);
void task_identity_init(task_t *tsk, const char *name);
void task_comm_set(task_t *tsk, const char *name);
void task_comm_inherit(task_t *child, const task_t *parent);
int task_comm_apply_exec(task_t *tsk, const char *path);
void task_cmdline_apply_exec(task_t *tsk, const char *path,
                             const char *const *argv);

typedef union {
    task_t task;
    unsigned long long align_[8192];
} procfs_test_task_union_t;

extern procfs_test_task_union_t procfs_test_init_task_union;
#define init_task_union procfs_test_init_task_union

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


/* P3 §3.3.3: build_stat() sizes the /proc/stat snapshot and text
 * buffer by the published CPU count.  The test TU defines it. */
extern uint32_t num_cpus;

extern spinlock_T task_list_lock;

/* "current" — only used to resolve the /proc/self sentinel. */
extern task_t *procfs_test_current;
#define current procfs_test_current

/* Controlled monotonic clock (identity.c start_ns, snapshot times).
 * arch/clocksource.h is skipped (guard above); the test TU defines this
 * symbol on top of procfs_test_now_ns_storage. */
extern uint64_t procfs_test_now_ns_storage;
uint64_t arch_clocksource_read_ns(void);

/* Slab stubs (memory/slab.h is skipped; the test TU provides the
 * definitions — counting + fail-injection).  thermal.c sizes its
 * per-CPU cache with kzalloc (P3 §3.3.1). */
void *kmalloc(size_t size);
void *kzalloc(size_t size);
size_t kfree(void *ptr);

#endif /* OS01_PROCFS_TEST_RUNTIME_H */
