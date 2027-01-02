/* @os01-test
 * id: test_thread_group
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: thread-group
 * framework: none
 * isolation: none
 * scenarios: [sched.thread.group]
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <setjmp.h>

#include "test_framework.h"

#include <sched/task.h>
#include <sched/thread.h>
#include <sched/internal.h>
#include <percpu/percpu.h>
#include <arch/spinlock.h>
#include <memory/mm.h>

/* ── Minimal host mocks for kernel/sched/thread.c ─────────────────────── */
union task_union init_task_union;
spinlock_T task_list_lock = SPINLOCK_INIT;
static percpu_t mock_cpus[2];
percpu_t *percpu_data = mock_cpus;
uint32_t num_cpus = 1;
task_t *user_init_task = NULL;
int64_t user_init_pid = 1;

task_t *host_test_current = NULL;

void *kmalloc(size_t sz) { return malloc(sz); }
size_t kfree(void *p) { free(p); return 0; }

static int g_wake_count = 0;
static task_t *g_last_woken = NULL;
void task_wake(task_t *t)
{
    g_wake_count++;
    g_last_woken = t;
    if (t)
        t->state = TASK_RUNNING;
}

void sched_signal_post_locked(task_t *t, int sig)
{
    if (!t || sig <= 0 || sig >= NSIG)
        return;
    t->signal |= (1LL << (sig - 1));
    if (t->state == TASK_INTERRUPTIBLE || t->state == TASK_STOPPED)
        task_wake(t);
}

static int g_futex_wake_count = 0;
static int *g_futex_wake_uaddr = NULL;
int do_futex_wake(int *uaddr, int max_wake)
{
    (void)max_wake;
    g_futex_wake_count++;
    g_futex_wake_uaddr = uaddr;
    return 1;
}

static ssize_t g_copy_to_user_rc = 4;
ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t len,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (g_copy_to_user_rc < 0)
        return g_copy_to_user_rc;
    memcpy(dst, src, len);
    return (ssize_t)len;
}

static int g_single_exit_called = 0;
static uint64_t g_single_exit_status = 0;
static int g_schedule_called = 0;
static int g_reparent_called = 0;
static int g_notify_parent_called = 0;

static jmp_buf g_exit_jmp;

_Noreturn void sched_process_exit_single(uint64_t status)
{
    g_single_exit_called++;
    g_single_exit_status = status;
    longjmp(g_exit_jmp, 1);
}

void schedule(void)
{
    g_schedule_called++;
    if (host_test_current && host_test_current->state == TASK_ZOMBIE)
        longjmp(g_exit_jmp, 2);
}

mm_t *arch_exit_detach_mm(task_t *self, void **retired)
{
    (void)retired;
    mm_t *m = self->mm;
    self->mm = NULL;
    return m;
}
void arch_exit_finish(task_t *self, void *retired, uint64_t status)
{
    (void)self; (void)retired; (void)status;
}
void files_unpin(files_t *fs) { (void)fs; }
mm_t init_mm;
void mm_get(mm_t *mm) { (void)mm; }
void mm_put(mm_t *mm) { (void)mm; }
void *fpu_area_alloc(void) { return calloc(1, 512); }
void itimer_task_exit(task_t *self) { (void)self; }
void sched_free_reaped_task(task_t *t) { (void)t; }
void task_publish_process_exit(task_t *self, uint64_t status, list_t *reap_head)
{
    (void)reap_head;
    self->exit_code = (int64_t)status;
    self->state = TASK_ZOMBIE;
}
bool sched_task_parent_waitable_locked(const task_t *self, const task_t *parent)
{
    (void)self;
    return parent != NULL;
}
void sched_notify_wait_parent_locked(task_t *parent)
{
    (void)parent;
    g_notify_parent_called++;
}
void sched_reparent_children_locked(task_t *self, list_t *reap_head)
{
    (void)self; (void)reap_head;
    g_reparent_called++;
}
void exec_retire_test_after_detach(task_t *self) { (void)self; }
void exec_retire_test_record(task_t *self, int ev, uintptr_t a, uintptr_t b)
{
    (void)self; (void)ev; (void)a; (void)b;
}
void kpanic(const char *fmt, ...) { (void)fmt; abort(); }
void task_nofile_inherit(task_t *dst, const task_t *src) { (void)dst; (void)src; }
void task_pledge_inherit(task_t *dst, const task_t *src) { if (dst && src) dst->pledge_deny_mask = src->pledge_deny_mask; }
void files_pin(files_t *fs) { (void)fs; }
void cpumask_free(cpumask_t *m) { (void)m; }
int arch_thread_pick_cpu(task_t *parent, cpumask_t *allowed_out)
{ (void)parent; (void)allowed_out; return 0; }
int arch_thread_prepare_child(task_t *tsk, task_t *parent, void *arch_frame,
                              const struct os01_thread_create_args *args)
{ (void)tsk; (void)parent; (void)arch_frame; (void)args; return 0; }
void arch_thread_discard_child(task_t *tsk) { (void)tsk; }
int sched_alloc_and_publish_task(unsigned cpu, const cpumask_t *allowed_cpus,
                                 uint64_t flags, const char *name,
                                 int (*prepare)(task_t *, void *),
                                 void (*commit)(task_t *, void *),
                                 void (*discard)(task_t *, void *),
                                 void *arg, task_t **out_task, int *out_pid)
{
    (void)cpu; (void)allowed_cpus; (void)flags; (void)name;
    (void)prepare; (void)commit; (void)discard; (void)arg;
    (void)out_task; (void)out_pid;
    return -ENOSYS;
}
list_t *task_list_next(list_t *pos) { return pos->next; }

/* ── Helpers ──────────────────────────────────────────────────────────── */
static void reset_env(void)
{
    memset(&init_task_union, 0, sizeof(init_task_union));
    list_init(&init_task_union.task.list);
    memset(mock_cpus, 0, sizeof(mock_cpus));
    spin_init(&mock_cpus[0].rq_lock);
    spin_init(&task_list_lock);
    host_test_current = NULL;
    g_wake_count = 0;
    g_last_woken = NULL;
    g_futex_wake_count = 0;
    g_futex_wake_uaddr = NULL;
    g_copy_to_user_rc = 4;
    g_single_exit_called = 0;
    g_single_exit_status = 0;
    g_schedule_called = 0;
    g_reparent_called = 0;
    g_notify_parent_called = 0;
}

static void init_mock_task(task_t *t, int64_t pid, uint64_t flags)
{
    memset(t, 0, sizeof(*t));
    t->pid = pid;
    t->tgid = pid;
    t->flags = flags;
    t->state = TASK_RUNNING;
    list_init(&t->list);
    list_init(&t->tg_node);
    list_add_to_before(&init_task_union.task.list, &t->list);
}

/* ── Test cases ───────────────────────────────────────────────────────── */
static void test_group_ensure_and_identity(void)
{
    reset_env();
    task_t leader;
    init_mock_task(&leader, 42, PF_PROCESS);

    assert_eq(task_tgid(&leader), 42);
    assert_true(task_group_leader(&leader) == &leader);

    thread_group_t *tg = thread_group_ensure(&leader);
    assert_true(tg != NULL);
    assert_true(thread_group_ensure(&leader) == tg);
    assert_eq(tg->tgid, 42);
    assert_eq(tg->live_threads, 1);
    assert_eq(tg->refcount, 1);
    assert_eq(task_tgid(&leader), 42);

    thread_group_put(tg);
}

static void test_tgkill_targeting(void)
{
    reset_env();
    task_t leader, worker;
    init_mock_task(&leader, 100, PF_PROCESS);
    init_mock_task(&worker, 101, PF_PROCESS | PF_THREAD);

    thread_group_t *tg = thread_group_ensure(&leader);
    worker.tg = tg;
    worker.tgid = tg->tgid;
    worker.state = TASK_INTERRUPTIBLE;
    thread_group_get(tg);
    list_add_to_before(&tg->members, &worker.tg_node);
    tg->live_threads = 2;

    assert_eq(sched_tgkill(999, 101, SIGUSR1), -ESRCH);
    assert_eq(sched_tgkill(100, 101, SIGUSR1), 0);
    assert_true((worker.signal & (1ULL << (SIGUSR1 - 1))) != 0);
    assert_eq(g_wake_count, 1);
    assert_true(g_last_woken == &worker);
    assert_eq(leader.signal, 0);

    thread_group_put(tg);
    thread_group_put(tg);
}

static void test_worker_exit_clears_tid_and_wakes_futex(void)
{
    reset_env();
    task_t leader, worker;
    mm_t mm;
    uint64_t dummy_pgd = 0x1000;
    memset(&mm, 0, sizeof(mm));
    mm.pgdir = &dummy_pgd;

    init_mock_task(&leader, 200, PF_PROCESS);
    init_mock_task(&worker, 201, PF_PROCESS | PF_THREAD);
    worker.mm = &mm;

    int ctid = 201;
    worker.clear_child_tid = &ctid;

    thread_group_t *tg = thread_group_ensure(&leader);
    worker.tg = tg;
    worker.tgid = tg->tgid;
    thread_group_get(tg);
    list_add_to_before(&tg->members, &worker.tg_node);
    tg->live_threads = 2;

    host_test_current = &worker;
    g_copy_to_user_rc = 4;
    if (setjmp(g_exit_jmp) == 0) {
        sched_thread_exit(0, 0);
    }

    assert_eq(ctid, 0);
    assert_eq(g_futex_wake_count, 1);
    assert_true(g_futex_wake_uaddr == &ctid);
    assert_eq(tg->live_threads, 1);
    assert_true((worker.flags & PF_SELF_REAP) != 0);
    assert_eq(worker.state, TASK_ZOMBIE);

    thread_group_put(tg);
    thread_group_put(tg);
}

static void test_group_exit_under_execing_does_not_kill_leader(void)
{
    reset_env();
    task_t leader, worker;
    init_mock_task(&leader, 300, PF_PROCESS);
    init_mock_task(&worker, 301, PF_PROCESS | PF_THREAD);

    thread_group_t *tg = thread_group_ensure(&leader);
    worker.tg = tg;
    worker.tgid = tg->tgid;
    thread_group_get(tg);
    list_add_to_before(&tg->members, &worker.tg_node);
    tg->live_threads = 2;
    tg->execing = true;
    tg->exec_waiter = &leader;
    leader.state = TASK_UNINTERRUPTIBLE;

    host_test_current = &worker;
    if (setjmp(g_exit_jmp) == 0) {
        sched_group_exit(SIGKILL);
    }

    assert_false(tg->exiting);
    assert_eq(leader.signal, 0);
    assert_eq(tg->live_threads, 1);
    assert_eq(g_wake_count, 1);
    assert_true(g_last_woken == &leader);

    thread_group_put(tg);
    thread_group_put(tg);
}

static void test_leader_exits_before_worker_defers_parent_notify(void)
{
    reset_env();
    task_t parent, leader, worker;
    init_mock_task(&parent, 10, PF_PROCESS);
    init_mock_task(&leader, 400, PF_PROCESS);
    init_mock_task(&worker, 401, PF_PROCESS | PF_THREAD);
    leader.parent = &parent;
    worker.parent = &parent;

    thread_group_t *tg = thread_group_ensure(&leader);
    worker.tg = tg;
    worker.tgid = tg->tgid;
    thread_group_get(tg);
    list_add_to_before(&tg->members, &worker.tg_node);
    tg->live_threads = 2;

    host_test_current = &leader;
    if (setjmp(g_exit_jmp) == 0) {
        sched_thread_exit(7, 0);
    }
    assert_true(tg->leader_exited);
    assert_eq(tg->live_threads, 1);
    assert_eq(leader.state, TASK_ZOMBIE);
    assert_eq(g_notify_parent_called, 0);

    leader.on_cpu = 0;

    host_test_current = &worker;
    if (setjmp(g_exit_jmp) == 0) {
        sched_thread_exit(0, 0);
    }
    assert_eq(tg->live_threads, 0);
    assert_eq(g_reparent_called, 1);
    assert_eq(g_notify_parent_called, 1);
    assert_eq(leader.exit_code, 7);

    thread_group_put(tg);
    thread_group_put(tg);
}

HOST_CASE(thread_group, test_group_ensure_and_identity, NULL, test_group_ensure_and_identity, NULL);
HOST_CASE(thread_group, test_tgkill_targeting, NULL, test_tgkill_targeting, NULL);
HOST_CASE(thread_group, test_worker_exit_clears_tid_and_wakes_futex, NULL, test_worker_exit_clears_tid_and_wakes_futex, NULL);
HOST_CASE(thread_group, test_group_exit_under_execing_does_not_kill_leader, NULL, test_group_exit_under_execing_does_not_kill_leader, NULL);
HOST_CASE(thread_group, test_leader_exits_before_worker_defers_parent_notify, NULL, test_leader_exits_before_worker_defers_parent_notify, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)