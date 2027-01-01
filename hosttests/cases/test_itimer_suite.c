/* @os01-test
 * id: test_itimer_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-suite
 * scenarios: [sched.itimer.math, sched.itimer.protocol]
 */
/* ── Aggregated from test_itimer_math.c ── */
#include "test_framework.h"
#include <stdint.h>
#include <time/itimer.h>

static void test_ns_to_ticks_ceil(void)
{
    assert_eq(0ULL, itimer_ns_to_ticks_ceil(0ULL));
    assert_eq(1ULL, itimer_ns_to_ticks_ceil(1ULL));
    assert_eq(1ULL, itimer_ns_to_ticks_ceil(9999999ULL));
    assert_eq(1ULL, itimer_ns_to_ticks_ceil(10000000ULL));
    assert_eq(2ULL, itimer_ns_to_ticks_ceil(10000001ULL));

    uint64_t half_max = UINT64_MAX / 2ULL;
    uint64_t expected = (half_max / ITIMER_TICK_PERIOD_NS) +
                        ((half_max % ITIMER_TICK_PERIOD_NS) ? 1ULL : 0ULL);
    assert_true(itimer_ns_to_ticks_ceil(half_max) == expected);
}

static void test_alarm_round_sec(void)
{
    assert_eq(0ULL, itimer_alarm_round_sec(0ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(999999999ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1000000000ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1400000000ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1499999999ULL));
    assert_eq(2ULL, itimer_alarm_round_sec(1500000000ULL));
    assert_eq(2ULL, itimer_alarm_round_sec(2000000000ULL));
}

static void test_timeval_valid_and_to_ns(void)
{
    struct timeval tv_zero = { 0, 0 };
    struct timeval tv_max_usec = { 0, 999999ULL };
    struct timeval tv_bad_usec = { 0, 1000000ULL };
    struct timeval tv_neg_usec = { 0, UINT64_MAX };
    struct timeval tv_neg_sec = { UINT64_MAX, 0 };
    struct timeval tv_over_int64 = { (uint64_t)INT64_MAX + 1ULL, 0 };

    assert_true(itimer_timeval_valid(&tv_zero));
    assert_true(itimer_timeval_valid(&tv_max_usec));
    assert_false(itimer_timeval_valid(&tv_bad_usec));
    assert_false(itimer_timeval_valid(&tv_neg_usec));
    assert_false(itimer_timeval_valid(&tv_neg_sec));
    assert_false(itimer_timeval_valid(&tv_over_int64));

    uint64_t out = 12345ULL;
    struct timeval tv_1us = { 0, 1 };
    assert_true(itimer_timeval_to_ns(&tv_1us, &out));
    assert_eq(1000ULL, out);

    struct timeval tv_1s = { 1, 0 };
    assert_true(itimer_timeval_to_ns(&tv_1s, &out));
    assert_eq(1000000000ULL, out);

    struct timeval tv_overflow = { UINT64_MAX / 1000000000ULL + 1ULL, 0 };
    assert_false(itimer_timeval_to_ns(&tv_overflow, &out));

    struct timeval tv_over_half = { (UINT64_MAX / 2ULL) / 1000000000ULL + 1ULL, 0 };
    assert_false(itimer_timeval_to_ns(&tv_over_half, &out));

    assert_false(itimer_timeval_to_ns(&tv_neg_usec, &out));
}

static void test_delay_representable(void)
{
    assert_true(itimer_delay_representable(100ULL, UINT64_MAX / 2ULL));
    assert_false(itimer_delay_representable(UINT64_MAX - 10ULL, 100ULL));
    assert_false(itimer_delay_representable(0ULL, UINT64_MAX / 2ULL + 1ULL));
}

static void test_next_anchor(void)
{
    const uint64_t ns = 1000000000ULL;
    assert_eq(1700000000ULL,
              itimer_next_anchor(1500000000ULL, 1500000000ULL, 200000000ULL));
    assert_eq(3300000000ULL,
              itimer_next_anchor(3100000000ULL, 1500000000ULL, 200000000ULL));
    assert_eq(1500000000ULL,
              itimer_next_anchor(1400000000ULL, 1500000000ULL, 200000000ULL));
    assert_eq(0ULL, itimer_next_anchor(1 * ns, 1 * ns, 0ULL));
    assert_eq(0ULL, itimer_next_anchor(UINT64_MAX - 5ULL, UINT64_MAX - 10ULL, 100ULL));
}

static void test_remaining(void)
{
    assert_eq(0ULL, itimer_remaining_ns(false, 1000ULL, 5000ULL));
    assert_eq(0ULL, itimer_remaining_us(false, 1000ULL, 5000ULL));

    assert_eq(1000ULL, itimer_remaining_ns(true, 5000ULL, 5000ULL));
    assert_eq(1ULL, itimer_remaining_us(true, 5000ULL, 5000ULL));
    assert_eq(1ULL, itimer_remaining_us(true, 6000ULL, 5000ULL));

    assert_eq(1500000ULL, itimer_remaining_us(true, 1000000000ULL, 2500000000ULL));
    assert_eq(1500001ULL, itimer_remaining_us(true, 1000000000ULL, 2500000001ULL));
}

/* ── Aggregated from test_itimer_protocol.c ── */
#include "itimer_protocol_sync.h"

#include <errno.h>
#include <intr/softirq.h>
#include <list.h>
#define rdtsc kernel_rdtsc_unused
#include <percpu/percpu.h>
#include <sched/task.h>
#undef rdtsc
#include <stdint.h>
#include <string.h>
#include <time/itimer.h>
#include <time/timer.h>
#include <time/clockevent.h>
#include <uapi/time.h>

/* ── Host stubs for timer.c & tick.c machine boundaries ────────── */
struct task_struct *host_test_current = NULL;
static uint64_t mock_now_ns;
static int sig_count;
static int sig_last_pid;
static int sig_last_num;

static uint64_t mock_softirq_bits;
static int mock_account_calls;
static uint64_t mock_account_seen_jiffies;
static int mock_poll_calls;
static uint64_t mock_poll_seen_jiffies;

static percpu_t mock_cpu0;

/* Overlap test state */
static int overlap_mode; /* 0 = off, 1 = replace, 2 = exit */
static struct task_struct *overlap_target;
static struct itimer_sync_thread *overlap_thr;
static int overlap_t2_about_to_lock;
static int overlap_t2_finished;
static int overlap_t2_rc;

uint64_t arch_clocksource_read_ns(void)
{
    return __atomic_load_n(&mock_now_ns, __ATOMIC_ACQUIRE);
}

static void overlap_worker(void *arg)
{
    struct task_struct *t = (struct task_struct *)arg;
    __atomic_store_n(&overlap_t2_about_to_lock, 1, __ATOMIC_RELEASE);
    if (overlap_mode == 1) {
        uint64_t old_ns = 999, old_iv = 999;
        overlap_t2_rc = itimer_real_set(t, 50000000ULL, 0, &old_ns, &old_iv);
    } else if (overlap_mode == 2) {
        itimer_task_exit(t);
        overlap_t2_rc = 0;
    }
    __atomic_store_n(&overlap_t2_finished, 1, __ATOMIC_RELEASE);
}

int task_send_signal(int pid, int sig)
{
    sig_count++;
    sig_last_pid = pid;
    sig_last_num = sig;

    if (overlap_mode != 0 && overlap_target != NULL) {
        overlap_thr = itimer_sync_spawn(overlap_worker, overlap_target);
        while (!__atomic_load_n(&overlap_t2_about_to_lock, __ATOMIC_ACQUIRE))
            itimer_sync_yield_ms(1);
        /* Give Thread 2 time to hit timer_lock and block on it */
        itimer_sync_yield_ms(10);
        /* Thread 2 MUST NOT have finished while do_timer holds timer_lock */
        if (__atomic_load_n(&overlap_t2_finished, __ATOMIC_ACQUIRE) != 0)
            overlap_t2_rc = -999;
    }
    return 0;
}

void register_softirq(int32_t nr, void (*action)(void *data), void *data)
{
    (void)nr; (void)action; (void)data;
}

void set_softirq_status(uint64_t status)
{
    mock_softirq_bits |= status;
}

int register_subsys(const char *name, int (*init)(void), int phase, int flags)
{
    (void)name; (void)init; (void)phase; (void)flags;
    return 0;
}

void sched_account_tick(bool in_user)
{
    (void)in_user;
    mock_account_calls++;
    mock_account_seen_jiffies = jiffies;
}

void poll_timeout_tick(void)
{
    mock_poll_calls++;
    mock_poll_seen_jiffies = jiffies;
}

bool arch_tick_start(void) { return true; }

void *arch_this_cpu_ptr(void)
{
    return &mock_cpu0;
}

/* ── Helpers ────────────────────────────────────────────────────── */
static int count_timer_list(void)
{
    int n = 0;
    list_t *head = &timer_list_head.list;
    for (list_t *p = head->next; p != head; p = p->next)
        n++;
    return n;
}

static void reset_env(void)
{
    mock_now_ns = 1000000000ULL; /* 1s */
    sig_count = 0;
    sig_last_pid = -1;
    sig_last_num = 0;
    mock_softirq_bits = 0;
    mock_account_calls = 0;
    mock_account_seen_jiffies = 0;
    mock_poll_calls = 0;
    mock_poll_seen_jiffies = 0;
    memset(&mock_cpu0, 0, sizeof(mock_cpu0));
    overlap_mode = 0;
    overlap_target = NULL;
    overlap_thr = NULL;
    overlap_t2_about_to_lock = 0;
    overlap_t2_finished = 0;
    overlap_t2_rc = 0;
    timer_init();
}

static void init_fake_task(struct task_struct *t, int pid)
{
    memset(t, 0, sizeof(*t));
    t->pid = pid;
    itimer_task_init(t);
}

/* ── Test cases ─────────────────────────────────────────────────── */
static void test_fire_and_cancel_orders(void)
{
    struct task_struct t;
    uint64_t old_ns = 0, old_iv = 0;

    /* Order A: expiry takes lock first */
    reset_env();
    init_fake_task(&t, 101);
    assert_eq(0, itimer_real_set(&t, 20000000ULL, 0, &old_ns, &old_iv));
    assert_eq(0ULL, old_ns);
    assert_eq(0ULL, old_iv);
    assert_eq(1, count_timer_list());
    assert_eq(1, t.it_real.active);

    mock_now_ns += 25000000ULL;
    jiffies += 3;
    do_timer(NULL);

    assert_eq(1, sig_count);
    assert_eq(101, sig_last_pid);
    assert_eq(SIGALRM, sig_last_num);
    assert_eq(0, count_timer_list());
    assert_eq(0, t.it_real.active);

    /* Subsequent cancel sees 0 remaining and does not re-trigger */
    assert_eq(0, itimer_real_set(&t, 0, 0, &old_ns, &old_iv));
    assert_eq(0ULL, old_ns);
    do_timer(NULL);
    assert_eq(1, sig_count);

    /* Order B: cancel takes lock before expiry */
    reset_env();
    init_fake_task(&t, 102);
    assert_eq(0, itimer_real_set(&t, 20000000ULL, 10000000ULL, NULL, NULL));
    assert_eq(1, count_timer_list());

    mock_now_ns += 5000000ULL;
    assert_eq(0, itimer_real_set(&t, 0, 0, &old_ns, &old_iv));
    assert_eq(15000000ULL, old_ns);
    assert_eq(10000000ULL, old_iv);
    assert_eq(0, count_timer_list());
    assert_eq(0, t.it_real.active);

    mock_now_ns += 50000000ULL;
    jiffies += 10;
    do_timer(NULL);
    assert_eq(0, sig_count);
}

static void test_replace_and_exit_orders(void)
{
    struct task_struct t;
    uint64_t old_ns = 0, old_iv = 0;

    /* Replace before expiry: only 1 node, fires at new deadline */
    reset_env();
    init_fake_task(&t, 201);
    assert_eq(0, itimer_real_set(&t, 20000000ULL, 0, NULL, NULL));
    mock_now_ns += 5000000ULL;
    assert_eq(0, itimer_real_set(&t, 40000000ULL, 0, &old_ns, &old_iv));
    assert_eq(15000000ULL, old_ns);
    assert_eq(1, count_timer_list());

    /* Old deadline passes: must NOT fire */
    mock_now_ns += 20000000ULL;
    jiffies += 2;
    do_timer(NULL);
    assert_eq(0, sig_count);
    assert_eq(1, count_timer_list());

    /* New deadline passes: fires once */
    mock_now_ns += 25000000ULL;
    jiffies += 3;
    do_timer(NULL);
    assert_eq(1, sig_count);
    assert_eq(0, count_timer_list());

    /* Exit before expiry: disarms cleanly, never fires */
    reset_env();
    init_fake_task(&t, 202);
    assert_eq(0, itimer_real_set(&t, 20000000ULL, 10000000ULL, NULL, NULL));
    itimer_task_exit(&t);
    assert_eq(0, count_timer_list());
    assert_eq(0, t.it_real.active);
    mock_now_ns += 50000000ULL;
    jiffies += 5;
    do_timer(NULL);
    assert_eq(0, sig_count);
}

static void test_invalid_replace_preserves_old(void)
{
    struct task_struct t;
    uint64_t rem = 0, iv = 0;

    reset_env();
    init_fake_task(&t, 301);
    assert_eq(0, itimer_real_set(&t, 30000000ULL, 10000000ULL, NULL, NULL));

    /* Delay > UINT64_MAX / 2 -> -EINVAL, old node preserved */
    assert_eq(-EINVAL, itimer_real_set(&t, (UINT64_MAX / 2ULL) + 1ULL, 0, NULL, NULL));
    assert_eq(1, count_timer_list());
    assert_eq(1, t.it_real.active);
    itimer_real_get(&t, &rem, &iv);
    assert_eq(30000000ULL, rem);
    assert_eq(10000000ULL, iv);

    /* jiffies + ticks overflow -> -EINVAL, old node preserved */
    jiffies = UINT64_MAX - 1ULL;
    assert_eq(-EINVAL, itimer_real_set(&t, 30000000ULL, 0, NULL, NULL));
    assert_eq(1, count_timer_list());
    assert_eq(1, t.it_real.active);
}

static void test_early_rearm_and_periodic_coalesce(void)
{
    struct task_struct t;
    uint64_t rem = 0, iv = 0;

    /* Early wakeup: jiffies reached expire_jiffies, but ns < deadline */
    reset_env();
    init_fake_task(&t, 401);
    assert_eq(0, itimer_real_set(&t, 50000000ULL, 0, NULL, NULL));
    jiffies += 5;
    mock_now_ns += 20000000ULL; /* only 20ms elapsed, 30ms left */
    do_timer(NULL);
    assert_eq(0, sig_count);
    assert_eq(1, count_timer_list());
    assert_eq(1, t.it_real.active);
    itimer_real_get(&t, &rem, &iv);
    assert_eq(30000000ULL, rem);

    /* Queued + expired snapshot before do_timer reports 1000 ns */
    mock_now_ns += 35000000ULL; /* now past 50ms deadline */
    itimer_real_get(&t, &rem, &iv);
    assert_eq(1000ULL, rem);

    /* Periodic coalescing: jump past 3.5 intervals -> 1 SIGALRM, anchor > now */
    reset_env();
    init_fake_task(&t, 402);
    assert_eq(0, itimer_real_set(&t, 10000000ULL, 10000000ULL, NULL, NULL));
    uint64_t d0 = t.it_real_deadline_ns;
    mock_now_ns = d0 + 35000000ULL; /* 3.5 intervals late */
    jiffies += 5;
    do_timer(NULL);
    assert_eq(1, sig_count);
    assert_eq(1, count_timer_list());
    assert_eq(1, t.it_real.active);
    assert_true(t.it_real_deadline_ns == d0 + 40000000ULL);
}

static int generic_cb_calls;
static int generic_cb_saw_running;
static timer_t *generic_cb_node;

static void generic_cb(void *data)
{
    (void)data;
    generic_cb_calls++;
    generic_cb_saw_running = generic_cb_node->running;
}

static void test_generic_timer_and_tick(void)
{
    timer_t g;

    reset_env();
    generic_cb_calls = 0;
    generic_cb_saw_running = 0;
    generic_cb_node = &g;

    /* Empty queue tick_handler must be safe and not set TIMER_SIRQ */
    uint64_t j0 = jiffies;
    tick_handler(false);
    assert_eq(j0 + 1, jiffies);
    assert_eq(1, mock_poll_calls);
    assert_eq(j0 + 1, mock_poll_seen_jiffies);
#ifdef __x86_64__
    assert_eq(1, mock_account_calls);
    assert_eq(j0 + 1, mock_account_seen_jiffies);
#endif
    assert_eq(0ULL, mock_softirq_bits);

    /* Generic timer runs unlocked with running==1, then running==0 */
    init_timer(&g, generic_cb, NULL, 2);
    add_timer(&g);
    tick_handler(false);
    assert_eq(0ULL, mock_softirq_bits);
    tick_handler(false);
    assert_true((mock_softirq_bits & TIMER_SIRQ) != 0);
    do_timer(NULL);
    assert_eq(1, generic_cb_calls);
    assert_eq(1, generic_cb_saw_running);
    assert_eq(0, g.running);
    assert_eq(0, g.active);
}

static void test_threaded_overlap(void)
{
    struct task_struct t;

    /* Overlap 1: expiry in task_send_signal vs concurrent replace */
    reset_env();
    init_fake_task(&t, 501);
    assert_eq(0, itimer_real_set(&t, 20000000ULL, 0, NULL, NULL));
    mock_now_ns += 25000000ULL;
    jiffies += 3;

    overlap_mode = 1;
    overlap_target = &t;
    do_timer(NULL);
    itimer_sync_join(overlap_thr);
    overlap_mode = 0;

    assert_eq(1, sig_count);
    assert_eq(1, overlap_t2_finished);
    assert_eq(0, overlap_t2_rc);
    assert_eq(1, count_timer_list());
    assert_eq(1, t.it_real.active);

    /* Overlap 2: expiry in task_send_signal vs concurrent exit */
    reset_env();
    init_fake_task(&t, 502);
    assert_eq(0, itimer_real_set(&t, 20000000ULL, 10000000ULL, NULL, NULL));
    mock_now_ns += 25000000ULL;
    jiffies += 3;

    overlap_mode = 2;
    overlap_target = &t;
    do_timer(NULL);
    itimer_sync_join(overlap_thr);
    overlap_mode = 0;

    assert_eq(1, sig_count);
    assert_eq(1, overlap_t2_finished);
    assert_eq(0, overlap_t2_rc);
    assert_eq(0, count_timer_list());
    assert_eq(0, t.it_real.active);
}

static timer_t *rearm_target = NULL;
static void rearm_worker_fn(void *arg)
{
    (void)arg;
    timer_rearm_if_idle(rearm_target, 7);
}

static struct itimer_sync_thread *rearm_thr;
static void rearm_running_cb2(void *data)
{
    int *fired = (int *)data;
    (*fired)++;
    rearm_thr = itimer_sync_spawn(rearm_worker_fn, NULL);
    for (volatile int i = 0; i < 10000; i++) {}
}

static void test_timer_rearm_if_idle(void)
{
    int fired = 0;
    timer_t tm;

    /* 1. Idle (active=0, running=0) -> rearms */
    reset_env();
    init_timer(&tm, rearm_running_cb2, &fired, 5);
    assert_eq(0, tm.active);
    timer_rearm_if_idle(&tm, 5);
    assert_eq(1, tm.active);
    assert_eq(1, count_timer_list());
    assert_eq(jiffies + 5, tm.expire_jiffies);

    /* 2. Already active (active=1) -> keeps existing schedule */
    timer_rearm_if_idle(&tm, 20);
    assert_eq(jiffies + 5, tm.expire_jiffies);
    assert_eq(1, count_timer_list());

    /* 3. Callback in flight (active=0, running=1) -> waits and rearms */
    rearm_target = &tm;
    jiffies += 5;
    do_timer(NULL);
    itimer_sync_join(rearm_thr);
    assert_eq(1, fired);
    assert_eq(1, tm.active);
    assert_eq(0, tm.running);
    assert_eq(1, count_timer_list());
    assert_eq(jiffies + 7, tm.expire_jiffies);

    del_timer(&tm);
}

HOST_CASE(itimer_suite, test_ns_to_ticks_ceil, NULL, test_ns_to_ticks_ceil, NULL)
HOST_CASE(itimer_suite, test_alarm_round_sec, NULL, test_alarm_round_sec, NULL)
HOST_CASE(itimer_suite, test_timeval_valid_and_to_ns, NULL, test_timeval_valid_and_to_ns, NULL)
HOST_CASE(itimer_suite, test_delay_representable, NULL, test_delay_representable, NULL)
HOST_CASE(itimer_suite, test_next_anchor, NULL, test_next_anchor, NULL)
HOST_CASE(itimer_suite, test_remaining, NULL, test_remaining, NULL)
HOST_CASE(itimer_suite, test_fire_and_cancel_orders, NULL, test_fire_and_cancel_orders, NULL)
HOST_CASE(itimer_suite, test_replace_and_exit_orders, NULL, test_replace_and_exit_orders, NULL)
HOST_CASE(itimer_suite, test_invalid_replace_preserves_old, NULL, test_invalid_replace_preserves_old, NULL)
HOST_CASE(itimer_suite, test_early_rearm_and_periodic_coalesce, NULL, test_early_rearm_and_periodic_coalesce, NULL)
HOST_CASE(itimer_suite, test_generic_timer_and_tick, NULL, test_generic_timer_and_tick, NULL)
HOST_CASE(itimer_suite, test_threaded_overlap, NULL, test_threaded_overlap, NULL)
static int timer_mod_cb_calls;
static int timer_mod_self_rearm_left;
static struct timer *timer_mod_self_node;

static void timer_mod_cb(void *data)
{
    (void)data;
    timer_mod_cb_calls++;
    if (timer_mod_self_rearm_left > 0) {
        timer_mod_self_rearm_left--;
        timer_mod(timer_mod_self_node, 4);
    }
}

static void test_timer_mod(void)
{
    struct timer tm;

    reset_env();
    timer_mod_cb_calls = 0;
    timer_mod_self_rearm_left = 0;
    timer_mod_self_node = &tm;

    /* 0. NULL is a safe no-op */
    timer_mod(NULL, 5);
    assert_eq(0, count_timer_list());

    /* 1. Arm from idle */
    init_timer(&tm, timer_mod_cb, NULL, 0);
    assert_eq(0, tm.active);
    timer_mod(&tm, 10);
    assert_eq(1, tm.active);
    assert_eq(1, count_timer_list());
    assert_eq(jiffies + 10, tm.expire_jiffies);

    /* 2. Reschedule while already active: no duplicate node, old deadline ignored */
    timer_mod(&tm, 25);
    assert_eq(1, tm.active);
    assert_eq(1, count_timer_list());
    assert_eq(jiffies + 25, tm.expire_jiffies);

    jiffies += 15;
    do_timer(NULL);
    assert_eq(0, timer_mod_cb_calls);
    assert_eq(1, tm.active);

    /* 3. Self-rearm inside callback (running==1, active==0): zero deadlock */
    timer_mod_self_rearm_left = 1;
    jiffies += 10; /* now at +25 */
    do_timer(NULL);
    assert_eq(1, timer_mod_cb_calls);
    assert_eq(1, tm.active);
    assert_eq(0, tm.running);
    assert_eq(1, count_timer_list());
    assert_eq(jiffies + 4, tm.expire_jiffies);

    /* Self-rearmed timer fires on +4 and does not rearm again */
    jiffies += 4;
    do_timer(NULL);
    assert_eq(2, timer_mod_cb_calls);
    assert_eq(0, tm.active);
    assert_eq(0, count_timer_list());

    /* 4. Overflow clamp to UINT64_MAX */
    jiffies = UINT64_MAX - 2ULL;
    timer_mod(&tm, 10);
    assert_eq(1, tm.active);
    assert_eq(UINT64_MAX, tm.expire_jiffies);
    del_timer(&tm);
    assert_eq(0, count_timer_list());
}

HOST_CASE(itimer_suite, test_timer_rearm_if_idle, NULL, test_timer_rearm_if_idle, NULL)
HOST_CASE(itimer_suite, test_timer_mod, NULL, test_timer_mod, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
