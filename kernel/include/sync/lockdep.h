#ifndef _KERNEL_SYNC_LOCKDEP_H
#define _KERNEL_SYNC_LOCKDEP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOCKDEP_MAX_DEPTH     16
#define LOCKDEP_MAX_CLASSES   256
#define LOCKDEP_MAX_SUBCLASS  4
#define LOCKDEP_MAX_CPUS      64
#define LOCKDEP_MAX_TASKS     256
#define LOCKDEP_MAX_EDGES     1024
#define LOCKDEP_MAX_RANGES    16

#ifndef LOCKDEP_INST_BUCKETS
#define LOCKDEP_INST_BUCKETS  32768
#endif

typedef enum {
    LOCKDEP_KIND_SPIN   = 0,
    LOCKDEP_KIND_MUTEX  = 1,
    LOCKDEP_KIND_RWLOCK = 2,
} lockdep_kind_t;

typedef enum {
    LOCKDEP_ERR_NONE            = 0,
    LOCKDEP_ERR_SELF_DEADLOCK   = 1,
    LOCKDEP_ERR_ABBA            = 2,
    LOCKDEP_ERR_SLEEP_IN_ATOMIC = 3,
    LOCKDEP_ERR_UNLOCK_MISMATCH = 4,
    LOCKDEP_ERR_IRQ_INVERSION   = 5,
    LOCKDEP_ERR_STACK_OVERFLOW  = 6,
    LOCKDEP_ERR_SCHEDULE_IN_ATOMIC = 7,
} lockdep_err_t;

/* Overflow diagnostic bitmask returned by lockdep_overflow_flags(). */
#define LOCKDEP_OVF_CLASSES  (1u << 0)
#define LOCKDEP_OVF_INST     (1u << 1)
#define LOCKDEP_OVF_EDGES    (1u << 2)
#define LOCKDEP_OVF_TASKS    (1u << 3)
#define LOCKDEP_OVF_RANGES   (1u << 4)
#define LOCKDEP_OVF_CPUS     (1u << 5)

typedef struct lockdep_class_key {
    const char *name;
    const char *file;
    uint32_t    line;
    uint16_t    class_id; /* 0 = unregistered, 1..LOCKDEP_MAX_CLASSES-1 */
    uint8_t     kind;     /* lockdep_kind_t */
    uint8_t     reserved;
} lockdep_class_key_t;

typedef struct lockdep_held_entry {
    const void *lock_ptr;
    const char *file;
    uint32_t    line;
    uint16_t    class_id;
    uint8_t     subclass;
    uint8_t     kind;
    uint8_t     irq_saved;
} lockdep_held_entry_t;

typedef struct lockdep_ctx {
    uint64_t             ctx_key;
    uint8_t              depth;
    uint8_t              spin_depth;
    uint8_t              in_use;
    uint8_t              reentrant_guard;
#ifdef OS01_HOST_TEST
    uint32_t             host_preempt_count;
#endif
    lockdep_held_entry_t stack[LOCKDEP_MAX_DEPTH];
} lockdep_ctx_t;

typedef struct lockdep_violation {
    lockdep_err_t err;
    const void   *lock_ptr;
    uint16_t      held_class;
    uint16_t      new_class;
    uint8_t       held_subclass;
    uint8_t       new_subclass;
    const char   *held_name;
    const char   *new_name;
    const char   *file;
    uint32_t      line;
    uint16_t      cycle_len;
    uint16_t      cycle_classes[LOCKDEP_MAX_DEPTH];
} lockdep_violation_t;

typedef void (*lockdep_violation_cb_t)(const lockdep_violation_t *v);

#ifdef CONFIG_KERNEL_LOCKDEP

void lockdep_init_lock(const void *lock, lockdep_class_key_t *key);
void lockdep_destroy_lock(const void *lock);
void lockdep_register_range(const void *base, size_t len, lockdep_class_key_t *key);

void lockdep_pre_acquire(const void *lock, lockdep_kind_t kind,
                         uint8_t subclass, uint8_t irq_saved,
                         const char *name, const char *file, uint32_t line);
void lockdep_post_acquire(const void *lock, lockdep_kind_t kind,
                          uint8_t subclass, uint8_t irq_saved,
                          const char *name, const char *file, uint32_t line);
void lockdep_release(const void *lock, lockdep_kind_t kind,
                     const char *file, uint32_t line);

void lockdep_check_schedule(const char *file, uint32_t line);
void lockdep_check_may_sleep(const char *file, uint32_t line);
void lockdep_assert_no_locks(const void *task_ptr, const char *file, uint32_t line);
void lockdep_task_free(const void *task_ptr);

void lockdep_irq_enter(void);
void lockdep_irq_exit(void);

void lockdep_set_violation_cb(lockdep_violation_cb_t cb);
uint64_t lockdep_violation_count(void);
uint32_t lockdep_overflow_flags(void);
void lockdep_reset(void);
int lockdep_run_boot_selftest(void);

#ifdef OS01_HOST_TEST
void lockdep_host_set_ctx(lockdep_ctx_t *ctx);
void lockdep_host_set_in_irq(bool in_irq);
lockdep_ctx_t *lockdep_host_get_ctx(void);
#endif

#define ASSERT_CAN_SLEEP()                                               \
    lockdep_check_may_sleep(__FILE__, (uint32_t)__LINE__)

#define LOCKDEP_INIT_LOCK(lock, kind_val, name_str)                      \
    do {                                                                 \
        static lockdep_class_key_t __lockdep_key = {                     \
            (name_str), __FILE__, (uint32_t)__LINE__, 0,                 \
            (uint8_t)(kind_val), 0                                       \
        };                                                               \
        lockdep_init_lock((lock), &__lockdep_key);                       \
    } while (0)

#else /* !CONFIG_KERNEL_LOCKDEP */

#define lockdep_init_lock(lock, key)                         ((void)0)
#define lockdep_destroy_lock(lock)                           ((void)0)
#define lockdep_register_range(base, len, key)               ((void)0)
#define lockdep_pre_acquire(l, k, sc, is, nm, f, ln)         ((void)0)
#define lockdep_post_acquire(l, k, sc, is, nm, f, ln)        ((void)0)
#define lockdep_release(l, k, f, ln)                         ((void)0)
#define lockdep_check_schedule(f, ln)                        ((void)0)
#define lockdep_check_may_sleep(f, ln)                       ((void)0)
#define lockdep_assert_no_locks(t, f, ln)                    ((void)0)
#define lockdep_task_free(t)                                 ((void)0)
#define lockdep_irq_enter()                                  ((void)0)
#define lockdep_irq_exit()                                   ((void)0)
#define lockdep_set_violation_cb(cb)                         ((void)0)
#define lockdep_violation_count()                            (0ULL)
#define lockdep_overflow_flags()                             (0U)
#define lockdep_reset()                                      ((void)0)
#define lockdep_run_boot_selftest()                          (0)
#define ASSERT_CAN_SLEEP()                                   ((void)0)
#define LOCKDEP_INIT_LOCK(lock, kind_val, name_str)          ((void)0)

#endif /* CONFIG_KERNEL_LOCKDEP */

#endif /* _KERNEL_SYNC_LOCKDEP_H */
