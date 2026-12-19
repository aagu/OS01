/* @os01-test
 * id: test_itimer_accounting
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-accounting
 */
#include "test_framework.h"
#include "../mock/accounting_test_runtime.h"

#include <sched/accounting.h>
#include <time/itimer.h>
#include <uapi/time.h>
#include "../mock/test_cpu_capacity.h"

/* Host runtime globals required by accounting_test_runtime.h */
percpu_t percpu_data[TEST_MAX_CPUS];
uint32_t num_cpus = 1;
volatile uint32_t accounting_test_cpu = 0;
task_t *accounting_test_current = NULL;

/* Stubs for unused itimer.c symbols if not gc-collected */
void itimer_real_disarm(struct task_struct *t) { (void)t; }
int itimer_real_set(struct task_struct *t, uint64_t val_ns, uint64_t iv_ns,
                    uint64_t *old_val_ns, uint64_t *old_iv_ns)
{
    (void)t; (void)val_ns; (void)iv_ns; (void)old_val_ns; (void)old_iv_ns;
    return 0;
}
void itimer_real_get(struct task_struct *t, uint64_t *val_ns, uint64_t *iv_ns)
{
    (void)t;
    if (val_ns) *val_ns = 0;
    if (iv_ns) *iv_ns = 0;
}

static task_t fixture_idle;
static task_t fixture_user;
static task_t fixture_kthread;

/* P3 (remove-nr-cpus): sched_accounting_init() allocates the usage
 * table through kzalloc (once, at init — the tick path never
 * allocates). */
void *kzalloc(size_t size)
{
    return calloc(1, size ? size : 1);
}

static void reset_env(void)
{
    memset(percpu_data, 0, sizeof(percpu_data));
    percpu_data[0].cpu_id = 0;
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
    memset(&fixture_idle, 0, sizeof(fixture_idle));
    memset(&fixture_user, 0, sizeof(fixture_user));
    memset(&fixture_kthread, 0, sizeof(fixture_kthread));
    fixture_kthread.flags = PF_KTHREAD;
    percpu_data[0].idle = &fixture_idle;
    accounting_test_cpu = 0;
    accounting_test_current = &fixture_user;

    sched_accounting_init();
    sched_accounting_cpu_start(0, 100, true);
}

TEST_FUNC(kernel_tick_charges_stime_and_prof_only)
{
    reset_env();
    fixture_user.it_virt_expire_ticks = 2;
    fixture_user.it_prof_expire_ticks = 1;

    sched_account_tick(false);

    assert_eq((uint64_t)0, fixture_user.utime_ticks);
    assert_eq((uint64_t)1, fixture_user.stime_ticks);
    assert_eq((uint64_t)2, fixture_user.it_virt_expire_ticks);
    assert_eq((uint64_t)0, fixture_user.it_prof_expire_ticks);
    assert_true((fixture_user.signal & (1ULL << SIGPROF)) != 0);
    assert_true((fixture_user.signal & (1ULL << SIGVTALRM)) == 0);
}

TEST_FUNC(user_tick_charges_utime_and_both_timers)
{
    reset_env();
    fixture_user.it_virt_expire_ticks = 1;
    fixture_user.it_prof_expire_ticks = 1;

    sched_account_tick(true);

    assert_eq((uint64_t)1, fixture_user.utime_ticks);
    assert_eq((uint64_t)0, fixture_user.stime_ticks);
    assert_eq((uint64_t)0, fixture_user.it_virt_expire_ticks);
    assert_eq((uint64_t)0, fixture_user.it_prof_expire_ticks);
    assert_true((fixture_user.signal & (1ULL << SIGVTALRM)) != 0);
    assert_true((fixture_user.signal & (1ULL << SIGPROF)) != 0);
}

TEST_FUNC(idle_does_not_charge_original_task)
{
    reset_env();
    fixture_user.it_virt_expire_ticks = 3;
    fixture_user.it_prof_expire_ticks = 3;
    accounting_test_current = &fixture_idle;

    sched_account_tick(false);
    sched_account_tick(true);

    assert_eq((uint64_t)0, fixture_user.utime_ticks);
    assert_eq((uint64_t)0, fixture_user.stime_ticks);
    assert_eq((uint64_t)3, fixture_user.it_virt_expire_ticks);
    assert_eq((uint64_t)3, fixture_user.it_prof_expire_ticks);
    assert_eq((uint64_t)0, fixture_user.signal);
}

TEST_FUNC(kthread_charges_stime_only_and_never_itimer)
{
    reset_env();
    fixture_kthread.it_virt_expire_ticks = 1;
    fixture_kthread.it_prof_expire_ticks = 1;
    accounting_test_current = &fixture_kthread;

    sched_account_tick(false);
    sched_account_tick(true);

    assert_eq((uint64_t)0, fixture_kthread.utime_ticks);
    assert_eq((uint64_t)2, fixture_kthread.stime_ticks);
    assert_eq((uint64_t)1, fixture_kthread.it_virt_expire_ticks);
    assert_eq((uint64_t)1, fixture_kthread.it_prof_expire_ticks);
    assert_eq((uint64_t)0, fixture_kthread.signal);
}

TEST_FUNC(disarmed_timers_never_underflow)
{
    reset_env();
    fixture_user.it_virt_expire_ticks = 0;
    fixture_user.it_prof_expire_ticks = 0;

    sched_account_tick(true);
    sched_account_tick(false);

    assert_eq((uint64_t)0, fixture_user.it_virt_expire_ticks);
    assert_eq((uint64_t)0, fixture_user.it_prof_expire_ticks);
    assert_eq((uint64_t)0, fixture_user.signal);
}

TEST_FUNC(periodic_reload_works_for_virt_and_prof)
{
    reset_env();
    fixture_user.it_virt_expire_ticks = 2;
    fixture_user.it_virt_interval_ticks = 4;
    fixture_user.it_prof_expire_ticks = 1;
    fixture_user.it_prof_interval_ticks = 3;

    /* Tick 1 (user): virt=1, prof fires -> reload 3 */
    sched_account_tick(true);
    assert_eq((uint64_t)1, fixture_user.it_virt_expire_ticks);
    assert_eq((uint64_t)3, fixture_user.it_prof_expire_ticks);
    assert_true((fixture_user.signal & (1ULL << SIGPROF)) != 0);
    assert_true((fixture_user.signal & (1ULL << SIGVTALRM)) == 0);

    /* Tick 2 (user): virt fires -> reload 4, prof=2 */
    fixture_user.signal = 0;
    sched_account_tick(true);
    assert_eq((uint64_t)4, fixture_user.it_virt_expire_ticks);
    assert_eq((uint64_t)2, fixture_user.it_prof_expire_ticks);
    assert_true((fixture_user.signal & (1ULL << SIGVTALRM)) != 0);
    assert_true((fixture_user.signal & (1ULL << SIGPROF)) == 0);
}

TEST_LIST_BEGIN
    TEST_ENTRY(kernel_tick_charges_stime_and_prof_only),
    TEST_ENTRY(user_tick_charges_utime_and_both_timers),
    TEST_ENTRY(idle_does_not_charge_original_task),
    TEST_ENTRY(kthread_charges_stime_only_and_never_itimer),
    TEST_ENTRY(disarmed_timers_never_underflow),
    TEST_ENTRY(periodic_reload_works_for_virt_and_prof),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("itimer accounting & VIRT/PROF");
    RUN_ALL_TESTS();
    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
