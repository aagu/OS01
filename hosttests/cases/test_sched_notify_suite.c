/* @os01-test
 * id: test_sched_notify_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: sched-notify-suite
 * scenarios: [sched.notify.contracts, sched.notify.x86_backend, sched.notify.aarch64_backend]
 */
/*
 * test_sched_notify_suite.c — aggregated sched_notify core + x86_64/aarch64
 * backend host test suite (3 -> 1).
 */

#include "test_framework.h"
#define SCHED_NOTIFY_TEST_COMMON_SPIES 1
#include "../mock/sched_notify_test_runtime.h"
#include <errno.h>
#include <setjmp.h>
#include "../mock/test_cpu_capacity.h"

#define HOSTTEST_SUITE_ID "hosttests"

/* Renamed production backend entry points (compiled with -D flavor prefixes). */
void x86_arch_sched_notify_remote(uint32_t cpu);
void x86_arch_kthread_default_mask(cpumask_t *out);
bool x86_arch_sched_scan_blockers(void);

void a64_arch_sched_notify_remote(uint32_t cpu);
void a64_arch_kthread_default_mask(cpumask_t *out);
bool a64_arch_sched_scan_blockers(void);

/* ==================== CORE ==================== */

static uint64_t _sn_words[16];
static int _sn_idx;
static inline cpumask_t _mk_mask(uint64_t v) {
    uint64_t *w = &_sn_words[(_sn_idx++) % 16];
    *w = v;
    return (cpumask_t){ .bits = w };
}


static int cb_calls;
static bool cb_return;
static bool cb_check_blocker_type;

static bool check_cb(task_t *waiter)
{
    cb_calls++;
    if (cb_check_blocker_type && waiter->blocker.type == BLOCKER_NONE)
        return false;   /* emulate "callback needs an installed blocker" */
    return cb_return;
}

/* Build a blocked task fixture and hang it on the global list. */
static task_t blocked_fixture;
static void install_blocked_task(int cpu)
{
    memset(&blocked_fixture, 0, sizeof(blocked_fixture));
    blocked_fixture.state = TASK_INTERRUPTIBLE;
    blocked_fixture.pid = 42;
    blocked_fixture.cpu = (uint32_t)cpu;
    blocked_fixture.allowed_cpus = _mk_mask(1ULL << cpu);
    blocked_fixture.blocker.type = BLOCKER_WAITPID;
    blocked_fixture.blocker.check = check_cb;
    blocked_fixture.blocker.signal_can_wake = false;
    list_init(&blocked_fixture.list);
    list_add_to_before(&init_task_union.task.list, &blocked_fixture.list);
}

/* ── 1-4. notify admission + publication order ─────────────────── */
static void suite_notify_local_no_hook(void)
{
    TEST_SUITE("local notify publishes nothing and never calls the hook");
    sched_notify_reset();
    percpu_data[0].need_resched = 0;
    sched_notify_remote_cpu(0);
    assert_eq(0, mock_arch_notify_calls);
    assert_eq(0, (int)percpu_data[0].need_resched);
    assert_eq(0, mock_log_err_calls);
}

static void suite_notify_remote_order(void)
{
    TEST_SUITE("remote notify publishes need_resched before the arch hook");
    sched_notify_reset();
    num_cpus = 2;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;
    sched_notify_remote_cpu(1);
    assert_eq(1, mock_arch_notify_calls);
    assert_eq(1, (int)mock_arch_notified_cpu);
    /* The spy snapshots percpu_data[1].need_resched at hook-entry time:
     * it must already read 1 — publication precedes notification. */
    assert_eq(1, (int)mock_arch_notify_need_at_hook);
    assert_eq(1, (int)percpu_data[1].need_resched);
}

static void suite_notify_invalid(void)
{
    TEST_SUITE("invalid notify target is refused without publication");
    sched_notify_reset();
    sched_notify_remote_cpu(num_cpus);
    sched_notify_remote_cpu(UINT32_MAX);
    assert_eq(0, mock_arch_notify_calls);
    assert_eq(0, (int)percpu_data[0].need_resched);
    assert_true(mock_log_err_calls >= 2);
}

static void suite_notify_not_ready(void)
{
    TEST_SUITE("not-ready notify targets are refused without publication");
    sched_notify_reset();
    num_cpus = 2;

    /* beyond the live topology */
    percpu_data[3].online = 1;
    percpu_data[3].scheduler_ok = 1;
    sched_notify_remote_cpu(3);
    assert_eq(0, mock_arch_notify_calls);
    assert_eq(0, (int)percpu_data[3].need_resched);

    /* offline */
    percpu_data[1].online = 0;
    percpu_data[1].scheduler_ok = 1;
    sched_notify_remote_cpu(1);
    assert_eq(0, mock_arch_notify_calls);
    assert_eq(0, (int)percpu_data[1].need_resched);

    /* online but scheduler not started */
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 0;
    sched_notify_remote_cpu(1);
    assert_eq(0, mock_arch_notify_calls);
    assert_eq(0, (int)percpu_data[1].need_resched);
    assert_true(mock_log_err_calls >= 3);
}

/* ── 5. blocker_wait ignores the scan policy since P2 ──────────── */
static void suite_blocker_wait_policy_closed(void)
{
    TEST_SUITE("blocker_wait works even with the scan policy closed (P2)");
    sched_notify_reset();
    mock_arch_scan_blockers = 0;    /* policy closed (a former AP) */
    cb_calls = 0;
    cb_return = true;               /* already-true condition */
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 7;
    sleeper.cpu = 1;
    mock_sched_current = &sleeper;

    /* P2 (spec §5.2a): the SGI wakeup delivered the notification
     * cross-CPU, so the P1 refusal is gone — an already-true
     * condition returns 0 through the normal path. */
    int rc = blocker_wait(check_cb, BLOCKER_WAITPID, false);
    assert_eq(0, rc);
    assert_eq(1, cb_calls);                    /* callback consulted */
    assert_eq(TASK_RUNNING, sleeper.state);    /* state untouched */
    assert_eq(BLOCKER_NONE, sleeper.blocker.type);
    assert_true(sleeper.blocker.check == NULL);
}

/* ── 6-7. schedule()'s scan gate ───────────────────────────────── */
static void suite_schedule_scan_gate_closed(void)
{
    TEST_SUITE("schedule with the policy closed never runs the scanner");
    sched_notify_reset();
    mock_arch_scan_blockers = 0;
    cb_calls = 0;
    cb_return = true;
    install_blocked_task(1);
    /* current = idle on CPU0, scheduler started: schedule() self-paths. */
    mock_sched_current = &init_task_union.task;
    int list_ops = 0;
    for (int i = 0; i < mock_lock_log_count; i++)
        if (mock_lock_log_addr[i] == &task_list_lock)
            list_ops++;

    schedule();

    assert_eq(0, cb_calls);                       /* callback unread */
    assert_eq(TASK_INTERRUPTIBLE, blocked_fixture.state);
    assert_eq(BLOCKER_WAITPID, blocked_fixture.blocker.type);
    assert_eq(0, mock_enqueue_calls);
    for (int i = 0; i < mock_lock_log_count; i++)
        if (mock_lock_log_addr[i] == &task_list_lock)
            list_ops--;
    assert_eq(0, list_ops);                       /* scanner lock untaken */
}

static void suite_schedule_scan_gate_open(void)
{
    TEST_SUITE("schedule with the policy open wakes a blocked AP task");
    sched_notify_reset();
    num_cpus = 2;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;
    mock_arch_scan_blockers = 1;    /* policy open (x86 / aarch64 BSP) */
    cb_calls = 0;
    cb_return = true;
    install_blocked_task(1);
    mock_sched_current = &init_task_union.task;

    schedule();

    /* The scanner evaluates the callback twice per P1 production flow:
     * once in sched_unblock_blocked's pre-check and once inside
     * blocker_wake's condition verification (P2 Task 2 restructures
     * this protocol; P1 keeps it). */
    assert_eq(2, cb_calls);
    /* the production blocker_wake -> task_wake path enqueued it */
    assert_eq(1, mock_enqueue_calls);
    assert_true(mock_enqueue_last == &blocked_fixture);
    assert_true(mock_enqueue_rq == &percpu_data[1]);
    assert_true(blocked_fixture.on_rq);
    assert_eq(1, (int)percpu_data[1].need_resched);  /* remote publish */
    assert_eq(BLOCKER_NONE, blocked_fixture.blocker.type);
}

/* ── 8. policy derivation when the arch does not pin it ────────── */
static void suite_policy_derives_from_cpu_id(void)
{
    TEST_SUITE("scan policy derives from cpu_id when unpinned");
    sched_notify_reset();
    mock_arch_scan_blockers = -1;   /* derive from cpu_id() */
    assert_eq(0, mock_scan_blockers_calls);
    assert_true(arch_sched_scan_blockers() == true);   /* BSP (cpu 0) */
    assert_eq(1, mock_scan_blockers_calls);
    mock_sched_this_cpu = &percpu_data[2];
    assert_true(arch_sched_scan_blockers() == false);  /* AP (cpu 2) */
    assert_eq(2, mock_scan_blockers_calls);
}

/* ── 9. task_wake publication ──────────────────────────────────── */
static void suite_task_wake_publication(void)
{
    TEST_SUITE("task_wake enqueues once and publishes remote need_resched");
    sched_notify_reset();
    num_cpus = 2;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;
    task_t w;
    memset(&w, 0, sizeof(w));
    w.state = TASK_UNINTERRUPTIBLE;
    w.pid = 9;
    w.cpu = 1;
    w.allowed_cpus = _mk_mask(2ULL);

    task_wake(&w);
    assert_eq(1, mock_enqueue_calls);
    assert_true(mock_enqueue_last == &w);
    assert_eq(1, (int)percpu_data[1].need_resched);
    assert_eq(TASK_RUNNING, w.state);
    assert_eq(1, (int)w.cpu);

    /* local target: enqueue, no need_resched write */
    sched_notify_reset();
    w.cpu = 0;
    w.allowed_cpus = _mk_mask(1ULL);
    w.on_rq = false;
    w.state = TASK_UNINTERRUPTIBLE;
    task_wake(&w);
    assert_eq(1, mock_enqueue_calls);
    assert_eq(0, (int)percpu_data[0].need_resched);
}

/* ── 10. finish-switch re-enqueue of a wake-during-switch prev ─── */
static void suite_finish_switch_reenqueue(void)
{
    TEST_SUITE("task_finish_switch re-enqueues prev and publishes need");
    sched_notify_reset();
    num_cpus = 2;
    percpu_data[1].online = 1;
    percpu_data[1].scheduler_ok = 1;
    task_t prev;
    memset(&prev, 0, sizeof(prev));
    prev.state = TASK_RUNNING;    /* woken while switching out */
    prev.pid = 11;
    prev.cpu = 1;
    prev.allowed_cpus = _mk_mask(2ULL);
    prev.on_rq = false;
    prev.on_cpu = 1;              /* its stack is still in use */

    task_finish_switch(&prev);
    assert_eq(1, mock_enqueue_calls);
    assert_true(mock_enqueue_last == &prev);
    assert_eq(1, (int)percpu_data[1].need_resched);
    assert_eq(0, (int)prev.on_cpu);

    /* a prev already re-enqueued (on_rq) is not double-enqueued */
    sched_notify_reset();
    prev.on_rq = true;
    prev.on_cpu = 1;
    task_finish_switch(&prev);
    assert_eq(0, mock_enqueue_calls);
    assert_eq(0, (int)percpu_data[0].need_resched);
}

/* ── 11. blocker_wait normal flow with the policy open ─────────── */
static void suite_blocker_wait_open_flow(void)
{
    TEST_SUITE("blocker_wait with the policy open blocks and resumes");
    sched_notify_reset();
    mock_arch_scan_blockers = 1;
    cb_calls = 0;
    cb_return = true;
    task_t sleeper;
    memset(&sleeper, 0, sizeof(sleeper));
    sleeper.state = TASK_RUNNING;
    sleeper.pid = 13;
    sleeper.cpu = 0;
    sleeper.allowed_cpus = _mk_mask(1ULL);
    sleeper.thread = &init_thread;
    mock_sched_current = &sleeper;

    /* condition already true: returns 0 without ever calling schedule() */
    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    assert_eq(1, cb_calls);
    assert_eq(TASK_RUNNING, sleeper.state);
    assert_eq(BLOCKER_NONE, sleeper.blocker.type);

    /* condition false: installs the blocker, schedules, resumes clean.
     * The real schedule() self-paths (current is a plain RUNNING task;
     * the scanner never finds a matching entry because the fixture list
     * holds only the idle task). */
    cb_return = false;
    assert_eq(0, blocker_wait(check_cb, BLOCKER_WAITPID, false));
    assert_eq(3, cb_calls);   /* initial + double-check + resume re-check */
    assert_eq(TASK_RUNNING, sleeper.state);
    assert_eq(BLOCKER_NONE, sleeper.blocker.type);
    assert_true(sleeper.in_schedule == 0);
}

/* ==================== X86 BACKEND ==================== */

int mock_ipi_send_calls;
uint32_t mock_ipi_dest_apic_id;
uint8_t mock_ipi_vector;
static void reset_ipi_spy(void)
{
    mock_ipi_send_calls = 0;
    mock_ipi_dest_apic_id = 0;
    mock_ipi_vector = 0;
}

static void suite_x86_backend(void)
{
    TEST_SUITE("x86 notify backend targets arch_processor_id on 0x41");
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++)
        percpu_data[i].cpu_id = i;
    num_cpus = 3;
    percpu_data[2].arch_processor_id = 9;   /* APIC id != logical id */

    reset_ipi_spy();
    x86_arch_sched_notify_remote(2);
    assert_eq(1, mock_ipi_send_calls);
    assert_eq(9, (int)mock_ipi_dest_apic_id);
    assert_eq(IPI_VECTOR_RESCHED, mock_ipi_vector);
    assert_eq(0x41, (int)mock_ipi_vector);

    TEST_SUITE("x86 default mask covers the whole live topology");
    {
        uint64_t word = 0;
        cpumask_t out = { .bits = &word };
        num_cpus = 4;
        x86_arch_kthread_default_mask(&out);
        assert_eq(0xFULL, word);
        num_cpus = 8;
        x86_arch_kthread_default_mask(&out);
        assert_eq(0xFFULL, word);
    }

    TEST_SUITE("x86 scan policy is BSP-only");
    mock_sched_this_cpu = &percpu_data[0];
    assert_true(x86_arch_sched_scan_blockers() == true);
    mock_sched_this_cpu = &percpu_data[1];
    assert_true(x86_arch_sched_scan_blockers() == false);
    mock_sched_this_cpu = &percpu_data[2];
    assert_true(x86_arch_sched_scan_blockers() == false);

}

/* ==================== AARCH64 BACKEND ==================== */

/* The kick fail-stop: the production loop never returns, so the test
 * escapes through a longjmp from the mock halt. */
extern int mock_halt_armed;
extern void (*mock_halt_escape)(void);
static jmp_buf halt_jb;
static void halt_escape(void) { longjmp(halt_jb, 1); }

static void suite_aarch64_backend(void)
{
    TEST_SUITE("aarch64 kick delivers SGI4 to an IPI-ready remote target");
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++)
        percpu_data[i].cpu_id = i;
    num_cpus = 4;
    mock_sched_this_cpu = &percpu_data[0];
    percpu_data[2].ipi_ready = 1;
    percpu_data[2].need_resched = 1;   /* published by the common layer */

    a64_arch_sched_notify_remote(2);
    assert_eq(1, mock_ipi_broadcast_calls);
    assert_eq(IPI_VECTOR_RESCHED, mock_broadcast_vector);
    assert_eq(0x41, (int)mock_broadcast_vector);
    assert_eq(1ULL << 2, mock_broadcast_mask);
    /* the common layer's need_resched publication precedes the send */
    assert_eq(1, (int)mock_broadcast_need_at_call);
    assert_eq(0, mock_ipi_send_calls);   /* the x86 backend is untouched */

    TEST_SUITE("kick requires ipi_ready, NOT scheduler_ok");
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++)
        percpu_data[i].cpu_id = i;
    num_cpus = 4;
    percpu_data[1].ipi_ready = 1;
    percpu_data[1].scheduler_ok = 0;   /* old work loop, takes SGIs */
    mock_ipi_broadcast_calls = 0;
    a64_arch_sched_notify_remote(1);
    assert_eq(1, mock_ipi_broadcast_calls);
    assert_eq(1ULL << 1, mock_broadcast_mask);

    TEST_SUITE("kick to a not-IPI-ready target fail-stops without sending");
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++)
        percpu_data[i].cpu_id = i;
    num_cpus = 4;
    percpu_data[3].ipi_ready = 0;
    mock_ipi_broadcast_calls = 0;
    mock_halt_armed = 1;
    mock_halt_escape = halt_escape;
    if (setjmp(halt_jb) == 0) {
        a64_arch_sched_notify_remote(3);
        assert_true(0);                   /* must not return */
    }
    mock_halt_escape = NULL;
    assert_eq(-1, mock_halt_armed);       /* the stop was reached */
    assert_eq(0, mock_ipi_broadcast_calls);

    TEST_SUITE("local kick returns without an SGI");
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++)
        percpu_data[i].cpu_id = i;
    num_cpus = 4;
    percpu_data[0].ipi_ready = 1;
    mock_ipi_broadcast_calls = 0;
    a64_arch_sched_notify_remote(0);
    assert_eq(0, mock_ipi_broadcast_calls);

    TEST_SUITE("aarch64 default mask is CPU 0 only");
    {
        uint64_t word = ~0ULL;
        cpumask_t out = { .bits = &word };
        a64_arch_kthread_default_mask(&out);
        assert_eq(1ULL, word);
    }

    TEST_SUITE("aarch64 scan policy is BSP-only");
    mock_sched_this_cpu = &percpu_data[0];
    assert_true(a64_arch_sched_scan_blockers() == true);
    mock_sched_this_cpu = &percpu_data[3];
    assert_true(a64_arch_sched_scan_blockers() == false);

}

static void setup_backend_reset(void)
{
    reset_ipi_spy();
    mock_ipi_broadcast_calls = 0;
    mock_broadcast_vector = 0;
    mock_broadcast_mask = 0;
    mock_broadcast_need_at_call = 0;
    mock_halt_armed = 0;
    mock_halt_escape = NULL;
}

HOST_CASE(HOSTTEST_SUITE_ID, suite_notify_local_no_hook, NULL, suite_notify_local_no_hook, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_notify_remote_order, NULL, suite_notify_remote_order, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_notify_invalid, NULL, suite_notify_invalid, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_notify_not_ready, NULL, suite_notify_not_ready, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_blocker_wait_policy_closed, NULL, suite_blocker_wait_policy_closed, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_schedule_scan_gate_closed, NULL, suite_schedule_scan_gate_closed, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_schedule_scan_gate_open, NULL, suite_schedule_scan_gate_open, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_policy_derives_from_cpu_id, NULL, suite_policy_derives_from_cpu_id, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_task_wake_publication, NULL, suite_task_wake_publication, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_finish_switch_reenqueue, NULL, suite_finish_switch_reenqueue, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_blocker_wait_open_flow, NULL, suite_blocker_wait_open_flow, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_x86_backend, setup_backend_reset, suite_x86_backend, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_aarch64_backend, setup_backend_reset, suite_aarch64_backend, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
