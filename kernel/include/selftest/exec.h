#ifndef _SELFTEST_EXEC_H
#define _SELFTEST_EXEC_H

#include <stdint.h>
#include <stdbool.h>
#include <lib/cpumask.h>

struct task_struct;
typedef struct task_struct task_t;
struct mm_struct;
typedef struct mm_struct mm_t;

enum exec_retire_event {
    EXEC_SWITCH = 0,
    EXIT_SWITCH,
    OWNER_PUT,
    FINAL_RELEASE,
};

#ifdef OS01_SELFTEST

void exec_retire_test_record(task_t *tsk, enum exec_retire_event event,
                             uintptr_t old_root, uintptr_t active_root);
void exec_retire_test_after_detach(task_t *tsk);
void exec_retire_test_before_wait(task_t *waiter, int64_t pid);
void exec_retire_test_task_freed(int64_t pid, uint64_t birth_id);
int exec_retire_test_fork_cpu(task_t *parent, cpumask_t *allowed, int selected);
int test_exec_retire(void);

/* vma_free_all() 在真实 take/finish 之后登记该 root 的一次 4 KiB 栈叶
 * 归还（仅自测观测）。  owner 镜像 enum user_resident_owner。 */
void exec_retire_test_note_stack_reclaim(uintptr_t root, uint64_t va,
                                         uint64_t pa, int owner);

#if defined(__aarch64__) && AARCH64_EL0_TEST
void exec_retire_a64_on_prepare(task_t *tsk, const char *path);
void exec_retire_a64_on_exit_lock(task_t *tsk);
void exec_retire_a64_on_vm_edit_active(mm_t *mm);
void exec_retire_a64_on_vm_edit_done(mm_t *mm);
#else
static inline void exec_retire_a64_on_prepare(task_t *tsk, const char *path)
{
    (void)tsk;
    (void)path;
}
static inline void exec_retire_a64_on_exit_lock(task_t *tsk)
{
    (void)tsk;
}
static inline void exec_retire_a64_on_vm_edit_active(mm_t *mm)
{
    (void)mm;
}
static inline void exec_retire_a64_on_vm_edit_done(mm_t *mm)
{
    (void)mm;
}
#endif

#else /* !OS01_SELFTEST */

static inline void exec_retire_test_record(task_t *tsk,
                                           enum exec_retire_event event,
                                           uintptr_t old_root,
                                           uintptr_t active_root)
{
    (void)tsk;
    (void)event;
    (void)old_root;
    (void)active_root;
}

static inline void exec_retire_test_after_detach(task_t *tsk)
{
    (void)tsk;
}

static inline void exec_retire_test_before_wait(task_t *waiter, int64_t pid)
{
    (void)waiter;
    (void)pid;
}

static inline void exec_retire_test_task_freed(int64_t pid, uint64_t birth_id)
{
    (void)pid;
    (void)birth_id;
}

static inline int exec_retire_test_fork_cpu(task_t *parent, cpumask_t *allowed,
                                            int selected)
{
    (void)parent;
    (void)allowed;
    return selected;
}

static inline int test_exec_retire(void) { return 0; }

static inline void exec_retire_test_note_stack_reclaim(uintptr_t root,
                                                       uint64_t va,
                                                       uint64_t pa, int owner)
{
    (void)root;
    (void)va;
    (void)pa;
    (void)owner;
}
static inline void exec_retire_a64_on_prepare(task_t *tsk, const char *path)
{
    (void)tsk;
    (void)path;
}
static inline void exec_retire_a64_on_exit_lock(task_t *tsk) { (void)tsk; }
static inline void exec_retire_a64_on_vm_edit_active(mm_t *mm) { (void)mm; }
static inline void exec_retire_a64_on_vm_edit_done(mm_t *mm) { (void)mm; }

#endif /* OS01_SELFTEST */

#endif /* _SELFTEST_EXEC_H */
