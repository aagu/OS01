/* @os01-test
 * id: test_sched_aarch64_migration
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: sched-aarch64-migration
 * scenarios: [sched.aarch64_migration.unit]
 */

#define SCHED_NOTIFY_TEST_COMMON_SPIES 1
#include "test_framework.h"
#include "../mock/sched_notify_test_runtime.h"

static const struct task_struct *g_editing_task = NULL;

bool arch_task_migratable(const struct task_struct *task)
{
    return !(task && task == g_editing_task);
}

static void (*g_lock_hook)(spinlock_T *l) = NULL;

void mock_on_spin_lock(spinlock_T *l)
{
    if (g_lock_hook)
        g_lock_hook(l);
}

static void init_ready_cpus(uint32_t count)
{
    sched_notify_reset();
    /* P3 (remove-nr-cpus): sched_balance() consumes the per-CPU
     * preallocated candidate buffers; the reset above clears the
     * pointers, so re-provision for this case's topology (the
     * production boot calls this once before APs start). */
    assert_eq(0, sched_balance_init(65));
    num_cpus = count;
    user_init_pid = 1;
    g_editing_task = NULL;
    g_lock_hook = NULL;
    for (uint32_t i = 0; i < count; i++) {
        percpu_data[i].online = 1;
        percpu_data[i].ipi_ready = 1;
        percpu_data[i].scheduler_ok = 1;
        percpu_data[i].run_queue.rb_node = NULL;
        spin_init(&percpu_data[i].rq_lock);
    }
}

static task_t make_user_task(int64_t pid, uint32_t cpu, uint64_t allowed,
                             uint64_t vr, uint64_t dl)
{
    task_t t;
    memset(&t, 0, sizeof(t));
    t.state = TASK_RUNNING;
    t.flags = PF_PROCESS;
    t.pid = pid;
    t.cpu = cpu;
    uint64_t *w = malloc(sizeof(uint64_t));
    *w = allowed;
    t.allowed_cpus.bits = w;
    t.vruntime = vr;
    t.deadline = dl;
    t.irq_return_migratable = true;
    t.on_cpu = 0;
    return t;
}

TEST_FUNC(test_positive_pull_user_task)
{
    init_ready_cpus(2);
    percpu_data[0].min_vruntime = 77;
    percpu_data[1].min_vruntime = 12;

    task_t t = make_user_task(42, 0, 3ULL, 5, 25);
    enqueue_task(&t, &percpu_data[0]);

    sched_balance(&percpu_data[1]);

    assert_eq(1, (int)t.cpu);
    assert_eq(0, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
    assert_eq(12ULL, t.vruntime);
    assert_eq(12ULL + EEVDF_MIN_SLICE, t.deadline);
    assert_true(pick_eevdf(&percpu_data[1]) == &t);
    assert_eq(77ULL, percpu_data[0].min_vruntime);
}

TEST_FUNC(test_negative_gates)
{
    /* 1. Single CPU */
    init_ready_cpus(1);
    task_t t = make_user_task(42, 0, 1ULL, 5, 25);
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[0]);
    assert_eq(0, (int)t.cpu);
    assert_eq(1, (int)percpu_data[0].nr_running);

    /* 2. idle / init (pid == 1) */
    init_ready_cpus(2);
    task_t init_t = make_user_task(1, 0, 3ULL, 5, 25);
    enqueue_task(&init_t, &percpu_data[0]);
    enqueue_task(&init_task_union.task, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)init_t.cpu);
    assert_eq(0, (int)init_task_union.task.cpu);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* 3. Not ready (online=0, scheduler_ok=0, ipi_ready=0) */
    for (int gate = 0; gate < 3; gate++) {
        init_ready_cpus(2);
        task_t u = make_user_task(42, 0, 3ULL, 5, 25);
        enqueue_task(&u, &percpu_data[0]);
        if (gate == 0) percpu_data[0].online = 0;
        if (gate == 1) percpu_data[0].scheduler_ok = 0;
        if (gate == 2) percpu_data[0].ipi_ready = 0;
        sched_balance(&percpu_data[1]);
        assert_eq(0, (int)u.cpu);
        assert_eq(0, (int)percpu_data[1].nr_running);
    }

    /* 4. Narrow mask */
    init_ready_cpus(2);
    t = make_user_task(42, 0, 1ULL, 5, 25);
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)t.cpu);

    /* 5. Source ownership mismatch */
    init_ready_cpus(2);
    t = make_user_task(42, 1, 3ULL, 5, 25);
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* 6. Blocked / zombie */
    init_ready_cpus(2);
    t = make_user_task(42, 0, 3ULL, 5, 25);
    t.state = TASK_UNINTERRUPTIBLE;
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)percpu_data[1].nr_running);

    init_ready_cpus(2);
    t = make_user_task(42, 0, 3ULL, 5, 25);
    t.state = TASK_ZOMBIE;
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* 7. on_cpu == 1 */
    init_ready_cpus(2);
    t = make_user_task(42, 0, 3ULL, 5, 25);
    t.on_cpu = 1;
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* 8. irq_return_migratable == false */
    init_ready_cpus(2);
    t = make_user_task(42, 0, 3ULL, 5, 25);
    t.irq_return_migratable = false;
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* 9. VM editing active */
    init_ready_cpus(2);
    t = make_user_task(42, 0, 3ULL, 5, 25);
    g_editing_task = &t;
    enqueue_task(&t, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)percpu_data[1].nr_running);
}

TEST_FUNC(test_load_fixtures)
{
    /* Busy gap 1: no pull */
    init_ready_cpus(2);
    task_t d0 = make_user_task(10, 1, 3ULL, 10, 30);
    task_t s0 = make_user_task(20, 0, 3ULL, 10, 30);
    task_t s1 = make_user_task(21, 0, 3ULL, 11, 31);
    enqueue_task(&d0, &percpu_data[1]);
    enqueue_task(&s0, &percpu_data[0]);
    enqueue_task(&s1, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(2, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);

    /* Busy gap 2: pulls 1 */
    task_t s2 = make_user_task(22, 0, 3ULL, 12, 32);
    enqueue_task(&s2, &percpu_data[0]);
    sched_balance(&percpu_data[1]);
    assert_eq(2, (int)percpu_data[0].nr_running);
    assert_eq(2, (int)percpu_data[1].nr_running);

    /* Heaviest (CPU1) non-migratable, second heaviest (CPU2) donates to CPU0 */
    init_ready_cpus(3);
    task_t h0 = make_user_task(30, 1, 7ULL, 10, 30);
    task_t h1 = make_user_task(31, 1, 7ULL, 11, 31);
    h0.irq_return_migratable = false;
    h1.irq_return_migratable = false;
    enqueue_task(&h0, &percpu_data[1]);
    enqueue_task(&h1, &percpu_data[1]);

    task_t m0 = make_user_task(32, 2, 7ULL, 10, 30);
    enqueue_task(&m0, &percpu_data[2]);

    sched_balance(&percpu_data[0]);
    assert_eq(0, (int)m0.cpu);
    assert_eq(1, (int)percpu_data[0].nr_running);
    assert_eq(2, (int)percpu_data[1].nr_running);
    assert_eq(0, (int)percpu_data[2].nr_running);

    /* Tie in nr_running: lower CPU ID wins (CPU0 beats CPU2 for dst CPU1) */
    init_ready_cpus(3);
    task_t c0 = make_user_task(40, 0, 7ULL, 10, 30);
    task_t c2 = make_user_task(41, 2, 7ULL, 10, 30);
    enqueue_task(&c0, &percpu_data[0]);
    enqueue_task(&c2, &percpu_data[2]);
    sched_balance(&percpu_data[1]);
    assert_eq(1, (int)c0.cpu);
    assert_eq(2, (int)c2.cpu);
    assert_eq(0, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
    assert_eq(1, (int)percpu_data[2].nr_running);
}

static task_t *g_drop_task = NULL;
static int g_drop_hook_armed = 0;

static void hook_drop_src_load(spinlock_T *l)
{
    if (!g_drop_hook_armed || l != &percpu_data[0].rq_lock)
        return;
    g_drop_hook_armed = 0;
    /* Only drop when neither lock is held (before first lock of pair). */
    dequeue_task(g_drop_task, &percpu_data[0]);
}

TEST_FUNC(test_interleave_load_drops_before_lock)
{
    init_ready_cpus(2);
    task_t d0 = make_user_task(10, 1, 3ULL, 10, 30);
    task_t s0 = make_user_task(20, 0, 3ULL, 10, 30);
    task_t s1 = make_user_task(21, 0, 3ULL, 11, 31);
    task_t s2 = make_user_task(22, 0, 3ULL, 12, 32);
    enqueue_task(&d0, &percpu_data[1]);
    enqueue_task(&s0, &percpu_data[0]);
    enqueue_task(&s1, &percpu_data[0]);
    enqueue_task(&s2, &percpu_data[0]);

    g_drop_task = &s2;
    g_drop_hook_armed = 1;
    g_lock_hook = hook_drop_src_load;
    sched_balance(&percpu_data[1]);
    g_lock_hook = NULL;

    /* Gap dropped from 2 to 1 before lock: no migration. */
    assert_eq(2, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
}

static int g_wake_migrate_armed = 0;

static void hook_migrate_before_wake_lock(spinlock_T *l)
{
    if (!g_wake_migrate_armed || l != &percpu_data[0].rq_lock)
        return;
    g_wake_migrate_armed = 0;
    /* Run a real migration from CPU0 to CPU1 before task_wake locks CPU0. */
    sched_balance(&percpu_data[1]);
}

TEST_FUNC(test_interleave_wake_retries_after_migration)
{
    init_ready_cpus(2);
    task_t t = make_user_task(42, 0, 3ULL, 5, 25);
    enqueue_task(&t, &percpu_data[0]);

    g_wake_migrate_armed = 1;
    g_lock_hook = hook_migrate_before_wake_lock;
    task_wake(&t);
    g_lock_hook = NULL;

    assert_eq(1, (int)t.cpu);
    assert_true(t.on_rq);
    assert_eq(0, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
    assert_true(pick_eevdf(&percpu_data[1]) == &t);
    /* Verify t appears only once in CPU1's rbtree. */
    dequeue_task(&t, &percpu_data[1]);
    assert_true(pick_eevdf(&percpu_data[1]) == NULL);
}

TEST_FUNC(test_high_cpu_pull_to_cpu64)
{
    /* P3 (remove-nr-cpus §3.3.1): sched_balance() consumes a
     * preallocated per-CPU candidate buffer; on a 65-CPU topology the
     * high CPU (64, the second mask word) must still pull work — the
     * the pre-P3 stack candidate array bounded the topology at 8. */
    init_ready_cpus(65);

    task_t t = make_user_task(50, 0, 1ULL, 10, 30);
    /* Widen the affinity to the dynamic 2-word mask: bit 0 lets the
     * task sit on its source CPU, bit 64 (word 1, bit 0) is the only
     * legal destination for the pull. */
    uint64_t *w = malloc(2 * sizeof(uint64_t));
    assert_true(w != NULL);
    w[0] = 1ULL;
    w[1] = 1ULL;
    free(t.allowed_cpus.bits);
    t.allowed_cpus.bits = w;

    enqueue_task(&t, &percpu_data[0]);
    percpu_data[0].min_vruntime = 3;

    sched_balance(&percpu_data[64]);

    assert_eq(64, (int)t.cpu);
    assert_eq(0, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[64].nr_running);
    assert_true(cpumask_test(64, &t.allowed_cpus));
}

HOST_CASE(sched_aarch64_migration, test_positive_pull_user_task, NULL, test_positive_pull_user_task, NULL);
HOST_CASE(sched_aarch64_migration, test_high_cpu_pull_to_cpu64, NULL, test_high_cpu_pull_to_cpu64, NULL);
HOST_CASE(sched_aarch64_migration, test_negative_gates, NULL, test_negative_gates, NULL);
HOST_CASE(sched_aarch64_migration, test_load_fixtures, NULL, test_load_fixtures, NULL);
HOST_CASE(sched_aarch64_migration, test_interleave_load_drops_before_lock, NULL, test_interleave_load_drops_before_lock, NULL);
TEST_FUNC(test_hetero_big_pulls_from_little)
{
    /* 2-CPU asymmetric pair: CPU0 = big (1024), CPU1 = little (386). */
    init_ready_cpus(2);
    percpu_data[0].cpu_capacity = 1024u;
    percpu_data[1].cpu_capacity = 386u;

    /* Case 1: Idle big core rescues sole queued user task from little core. */
    task_t t1 = make_user_task(60, 1, 0x3ULL, 10, 20);
    enqueue_task(&t1, &percpu_data[1]);

    sched_balance(&percpu_data[0]);
    assert_eq(0, (int)t1.cpu);
    assert_eq(1, (int)percpu_data[0].nr_running);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* Case 2: Busy big core (nr=1) pulls from overloaded little core (nr=2):
     * 2/386 > 2/1024 -> pulls 1 task, leaving big=2, little=1. */
    task_t t2 = make_user_task(61, 1, 0x3ULL, 10, 25);
    task_t t3 = make_user_task(62, 1, 0x3ULL, 10, 30);
    enqueue_task(&t2, &percpu_data[1]);
    enqueue_task(&t3, &percpu_data[1]);

    sched_balance(&percpu_data[0]);
    assert_eq(2, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
    /* Re-running balance from little (nr=1) against big (nr=2) must NOT bounce back. */
    sched_balance(&percpu_data[1]);
    assert_eq(2, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
}

TEST_FUNC(test_hetero_little_respects_big_sole_task)
{
    /* CPU0 = big (1024), CPU1 = little (386). */
    init_ready_cpus(2);
    percpu_data[0].cpu_capacity = 1024u;
    percpu_data[1].cpu_capacity = 386u;

    /* Idle little core must NOT steal sole queued task off a big core. */
    task_t t1 = make_user_task(70, 0, 0x3ULL, 10, 20);
    enqueue_task(&t1, &percpu_data[0]);

    sched_balance(&percpu_data[1]);
    assert_eq(0, (int)t1.cpu);
    assert_eq(1, (int)percpu_data[0].nr_running);
    assert_eq(0, (int)percpu_data[1].nr_running);

    /* Once big core has 2 queued tasks, idle little core pulls 1. */
    task_t t2 = make_user_task(71, 0, 0x3ULL, 10, 30);
    enqueue_task(&t2, &percpu_data[0]);

    sched_balance(&percpu_data[1]);
    assert_eq(1, (int)percpu_data[0].nr_running);
    assert_eq(1, (int)percpu_data[1].nr_running);
}

TEST_FUNC(test_hetero_candidate_sort_load_per_cap)
{
    /* 3 CPUs: CPU0 = idle big (1024), CPU1 = big (1024) with 3 tasks (3/1024 = 3072),
     * CPU2 = little (386) with 2 tasks (2/386 = 5433).
     * Candidate sort by load_per_cap must pull from CPU2 (little) first. */
    init_ready_cpus(3);
    percpu_data[0].cpu_capacity = 1024u;
    percpu_data[1].cpu_capacity = 1024u;
    percpu_data[2].cpu_capacity = 386u;

    task_t b1 = make_user_task(80, 1, 0x7ULL, 10, 10);
    task_t b2 = make_user_task(81, 1, 0x7ULL, 10, 20);
    task_t b3 = make_user_task(82, 1, 0x7ULL, 10, 30);
    enqueue_task(&b1, &percpu_data[1]);
    enqueue_task(&b2, &percpu_data[1]);
    enqueue_task(&b3, &percpu_data[1]);

    task_t l1 = make_user_task(83, 2, 0x7ULL, 10, 15);
    task_t l2 = make_user_task(84, 2, 0x7ULL, 10, 25);
    enqueue_task(&l1, &percpu_data[2]);
    enqueue_task(&l2, &percpu_data[2]);

    sched_balance(&percpu_data[0]);
    assert_eq(1, (int)percpu_data[0].nr_running);
    assert_eq(3, (int)percpu_data[1].nr_running);
    assert_eq(1, (int)percpu_data[2].nr_running);
}

HOST_CASE(sched_aarch64_migration, test_interleave_wake_retries_after_migration, NULL, test_interleave_wake_retries_after_migration, NULL);
HOST_CASE(sched_aarch64_migration, test_hetero_big_pulls_from_little, NULL, test_hetero_big_pulls_from_little, NULL);
HOST_CASE(sched_aarch64_migration, test_hetero_little_respects_big_sole_task, NULL, test_hetero_little_respects_big_sole_task, NULL);
HOST_CASE(sched_aarch64_migration, test_hetero_candidate_sort_load_per_cap, NULL, test_hetero_candidate_sort_load_per_cap, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
