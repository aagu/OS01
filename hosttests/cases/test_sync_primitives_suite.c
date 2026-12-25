/* @os01-test
 * id: test_sync_primitives_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: sync-primitives-suite
 * framework: none
 * scenarios: [sched.mutex.handshake, sched.sync.primitives]
 */
/* Aggregated rwlock, seqlock & mutex/waitqueue handshake host suite
 * (consolidates test_sync_primitives and test_mutex_handshake). */
#include "test_framework.h"
#include <sync/rwlock.h>
#include <sync/seqlock.h>
#include <pthread.h>
#include <sched.h>

static rwlock_t contention_lock;
static pthread_mutex_t control_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t control_changed = PTHREAD_COND_INITIALIZER;
static int writer_count;
static int writer_order[2];
static int writer_release[2];

static void reset_writer_control(void)
{
    pthread_mutex_lock(&control_lock);
    writer_count = 0;
    writer_release[0] = 0;
    writer_release[1] = 0;
    pthread_mutex_unlock(&control_lock);
}

static void wait_for_writers(int expected)
{
    pthread_mutex_lock(&control_lock);
    while (writer_count < expected)
        pthread_cond_wait(&control_changed, &control_lock);
    pthread_mutex_unlock(&control_lock);
}

static int acquired_writer(int order)
{
    int index;
    pthread_mutex_lock(&control_lock);
    index = writer_order[order];
    pthread_mutex_unlock(&control_lock);
    return index;
}

static int current_writer_count(void)
{
    int count;
    pthread_mutex_lock(&control_lock);
    count = writer_count;
    pthread_mutex_unlock(&control_lock);
    return count;
}

static int queued_writer_count(void)
{
    uint64_t state = __atomic_load_n(&contention_lock.state, __ATOMIC_ACQUIRE);
    return (int)((state >> 32) & 0x7fffffffU);
}

static void release_writer(int index)
{
    pthread_mutex_lock(&control_lock);
    writer_release[index] = 1;
    pthread_cond_broadcast(&control_changed);
    pthread_mutex_unlock(&control_lock);
}

static void *contending_writer(void *arg)
{
    int index = (int)(uintptr_t)arg;
    rwlock_write_lock(&contention_lock);
    pthread_mutex_lock(&control_lock);
    writer_order[writer_count++] = index;
    pthread_cond_broadcast(&control_changed);
    while (!writer_release[index])
        pthread_cond_wait(&control_changed, &control_lock);
    pthread_mutex_unlock(&control_lock);
    rwlock_write_unlock(&contention_lock);
    return NULL;
}

TEST_FUNC(test_rwlock_excludes_conflicting_holder)
{
    rwlock_t lock;
    rwlock_init(&lock);

    assert_true(rwlock_try_read_lock(&lock));
    assert_false(rwlock_try_write_lock(&lock));
    rwlock_read_unlock(&lock);

    assert_true(rwlock_try_write_lock(&lock));
    assert_false(rwlock_try_read_lock(&lock));
    rwlock_write_unlock(&lock);
}

TEST_FUNC(test_seqlock_retries_only_after_a_write)
{
    seqlock_t lock;
    seqlock_init(&lock);

    uint64_t sequence = seqlock_read_begin(&lock);
    assert_false(seqlock_read_retry(&lock, sequence));

    seqlock_write_lock(&lock);
    seqlock_write_unlock(&lock);

    assert_true(seqlock_read_retry(&lock, sequence));
    sequence = seqlock_read_begin(&lock);
    assert_false(seqlock_read_retry(&lock, sequence));
}

TEST_FUNC(test_pending_writer_blocks_new_readers)
{
    pthread_t writers[2];
    rwlock_init(&contention_lock);
    reset_writer_control();

    rwlock_read_lock(&contention_lock);
    assert_eq(0, pthread_create(&writers[0], NULL, contending_writer,
                                (void *)(uintptr_t)0));
    assert_eq(0, pthread_create(&writers[1], NULL, contending_writer,
                                (void *)(uintptr_t)1));

    for (int i = 0; i < 1000000 && queued_writer_count() < 2; i++)
        sched_yield();
    assert_eq(2, queued_writer_count());

    int reader_blocked = 0;
    for (int i = 0; i < 1000000; i++) {
        if (!rwlock_try_read_lock(&contention_lock)) {
            reader_blocked = 1;
            break;
        }
        rwlock_read_unlock(&contention_lock);
        sched_yield();
    }
    assert_true(reader_blocked);

    rwlock_read_unlock(&contention_lock);
    wait_for_writers(1);
    assert_false(rwlock_try_read_lock(&contention_lock));

    release_writer(acquired_writer(0));
    int reader_barged = 0;
    while (current_writer_count() < 2) {
        if (rwlock_try_read_lock(&contention_lock)) {
            reader_barged = 1;
            rwlock_read_unlock(&contention_lock);
            break;
        }
        sched_yield();
    }
    assert_false(reader_barged);
    wait_for_writers(2);
    assert_false(rwlock_try_read_lock(&contention_lock));

    release_writer(acquired_writer(1));
    assert_eq(0, pthread_join(writers[0], NULL));
    assert_eq(0, pthread_join(writers[1], NULL));
    assert_true(rwlock_try_read_lock(&contention_lock));
    rwlock_read_unlock(&contention_lock);
}

static seqlock_t seqlock_contention;
static int seqlock_writer_count;
static int seqlock_writer_started;
static int seqlock_writer_order[2];
static int seqlock_writer_release[2];

static void *contending_seqlock_writer(void *arg)
{
    int index = (int)(uintptr_t)arg;
    pthread_mutex_lock(&control_lock);
    seqlock_writer_started++;
    pthread_cond_broadcast(&control_changed);
    pthread_mutex_unlock(&control_lock);
    seqlock_write_lock(&seqlock_contention);
    pthread_mutex_lock(&control_lock);
    seqlock_writer_order[seqlock_writer_count++] = index;
    pthread_cond_broadcast(&control_changed);
    while (!seqlock_writer_release[index])
        pthread_cond_wait(&control_changed, &control_lock);
    pthread_mutex_unlock(&control_lock);
    seqlock_write_unlock(&seqlock_contention);
    return NULL;
}

TEST_FUNC(test_seqlock_writer_is_exclusive_and_invalidates_reader)
{
    pthread_t writers[2];
    seqlock_init(&seqlock_contention);
    pthread_mutex_lock(&control_lock);
    seqlock_writer_count = 0;
    seqlock_writer_started = 0;
    seqlock_writer_release[0] = 0;
    seqlock_writer_release[1] = 0;
    pthread_mutex_unlock(&control_lock);

    uint64_t sequence = seqlock_read_begin(&seqlock_contention);
    assert_eq(0, pthread_create(&writers[0], NULL, contending_seqlock_writer,
                                (void *)(uintptr_t)0));
    assert_eq(0, pthread_create(&writers[1], NULL, contending_seqlock_writer,
                                (void *)(uintptr_t)1));

    pthread_mutex_lock(&control_lock);
    while (seqlock_writer_started < 2)
        pthread_cond_wait(&control_changed, &control_lock);
    while (seqlock_writer_count < 1)
        pthread_cond_wait(&control_changed, &control_lock);
    assert_eq(1, seqlock_writer_count);
    pthread_mutex_unlock(&control_lock);
    assert_true(seqlock_read_retry(&seqlock_contention, sequence));

    pthread_mutex_lock(&control_lock);
    seqlock_writer_release[seqlock_writer_order[0]] = 1;
    pthread_cond_broadcast(&control_changed);
    while (seqlock_writer_count < 2)
        pthread_cond_wait(&control_changed, &control_lock);
    seqlock_writer_release[seqlock_writer_order[1]] = 1;
    pthread_cond_broadcast(&control_changed);
    pthread_mutex_unlock(&control_lock);

    assert_eq(0, pthread_join(writers[0], NULL));
    assert_eq(0, pthread_join(writers[1], NULL));
}

/* ── Aggregated from test_mutex_handshake.c ── */
#include <sync/mutex.h>
#include <setjmp.h>
#include <errno.h>

int mutex_test_irq_enabled;
task_t mutex_test_task;
static mutex_t lock;
static task_t next_waiter;
static int hook, schedules;
static jmp_buf unexpected_sleep;

void task_wake(task_t *t) { t->state = TASK_RUNNING; }
void __real_wait_queue_arm(wait_queue_t *wq);
void __real_wait_queue_sleep(wait_queue_t *wq);

// Fire the producer precisely in the failed-CAS -> enqueue window.
static void before_arm(void) {
    if (hook == 1) { hook = 0; mutex_unlock(&lock); }
}
void __wrap_wait_queue_arm(wait_queue_t *wq) {
    before_arm();
    __real_wait_queue_arm(wq);
    if (hook == 2) { hook = 0; mutex_unlock(&lock); }
    if (hook == 3) { hook = 0; current->signal = 1; task_wake(current); }
    if (hook == 4) {
        next_waiter = (task_t){.pid = 3, .state = TASK_INTERRUPTIBLE};
        list_init(&next_waiter.io_wait_node);
        list_add_to_before(&wq->head, &next_waiter.io_wait_node);
    }
}
void __wrap_wait_queue_sleep(wait_queue_t *wq) {
    before_arm();
    __real_wait_queue_sleep(wq);
}
void schedule(void) {
    schedules++;
    assert_eq(0, mutex_test_irq_enabled);
    // There can be no future wake once the only producer has unlocked.
    if (!lock.owner && current->state == TASK_INTERRUPTIBLE)
        longjmp(unexpected_sleep, 1);
    if (lock.owner) mutex_unlock(&lock);
    if (hook == 4) { hook = 0; current->signal = 1; }
}
static void reset(int mode) {
    mutex_test_irq_enabled = 1;
    mutex_test_task = (task_t){.pid = 2, .state = TASK_RUNNING};
    list_init(&current->io_wait_node);
    mutex_init(&lock);
    lock.owner = 1;
    hook = mode; schedules = 0;
}
static void run_gap(bool interruptible) {
    reset(1);
    int slept_forever = setjmp(unexpected_sleep);
    if (!slept_forever) {
        if (interruptible) assert_eq(0, mutex_lock_interruptible(&lock));
        else mutex_lock(&lock);
    }
    assert_eq(0, slept_forever);
    assert_eq(2, lock.owner);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&lock.wq.head));
    assert_true(list_is_empty(&current->io_wait_node));
    assert_eq(1, mutex_test_irq_enabled);
}
TEST_FUNC(unlock_before_enqueue_is_not_lost) { run_gap(false); }
TEST_FUNC(interruptible_unlock_before_enqueue_is_not_lost) { run_gap(true); }
TEST_FUNC(wake_after_enqueue_is_not_overwritten) {
    reset(2); mutex_lock(&lock);
    assert_eq(2, lock.owner);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&lock.wq.head));
}
TEST_FUNC(contended_lock_waits_then_acquires) {
    reset(0); mutex_lock(&lock);
    assert_eq(1, schedules);
    assert_eq(2, lock.owner);
    assert_true(list_is_empty(&lock.wq.head));
    assert_eq(1, mutex_test_irq_enabled);
}
TEST_FUNC(signal_after_arm_returns_eintr_without_residue) {
    reset(3);
    assert_eq(-EINTR, mutex_lock_interruptible(&lock));
    assert_eq(0, schedules);
    assert_eq(1, lock.owner);
    assert_eq(TASK_RUNNING, current->state);
    assert_true(list_is_empty(&lock.wq.head));
}
TEST_FUNC(pending_signal_returns_eintr_without_sleep) {
    reset(0); current->signal = 1;
    assert_eq(-EINTR, mutex_lock_interruptible(&lock));
    assert_eq(0, schedules);
    assert_true(list_is_empty(&lock.wq.head));
}
TEST_FUNC(cancelled_waiter_does_not_consume_next_waiters_wake) {
    reset(4);
    assert_eq(-EINTR, mutex_lock_interruptible(&lock));
    assert_eq(0, lock.owner);
    assert_eq(TASK_RUNNING, next_waiter.state);
    assert_true(list_is_empty(&lock.wq.head));
}
TEST_FUNC(contended_lock_preserves_disabled_irqs) {
    reset(0);
    mutex_test_irq_enabled = 0;
    mutex_lock(&lock);
    assert_eq(2, lock.owner);
    assert_eq(0, mutex_test_irq_enabled);
    assert_true(list_is_empty(&lock.wq.head));
}

HOST_CASE(sync_primitives_suite, test_rwlock_excludes_conflicting_holder, NULL, test_rwlock_excludes_conflicting_holder, NULL);
HOST_CASE(sync_primitives_suite, test_seqlock_retries_only_after_a_write, NULL, test_seqlock_retries_only_after_a_write, NULL);
HOST_CASE(sync_primitives_suite, test_pending_writer_blocks_new_readers, NULL, test_pending_writer_blocks_new_readers, NULL);
HOST_CASE(sync_primitives_suite, test_seqlock_writer_is_exclusive_and_invalidates_reader, NULL, test_seqlock_writer_is_exclusive_and_invalidates_reader, NULL);
HOST_CASE(sync_primitives_suite, unlock_before_enqueue_is_not_lost, NULL, unlock_before_enqueue_is_not_lost, NULL);
HOST_CASE(sync_primitives_suite, interruptible_unlock_before_enqueue_is_not_lost, NULL, interruptible_unlock_before_enqueue_is_not_lost, NULL);
HOST_CASE(sync_primitives_suite, wake_after_enqueue_is_not_overwritten, NULL, wake_after_enqueue_is_not_overwritten, NULL);
HOST_CASE(sync_primitives_suite, contended_lock_waits_then_acquires, NULL, contended_lock_waits_then_acquires, NULL);
HOST_CASE(sync_primitives_suite, signal_after_arm_returns_eintr_without_residue, NULL, signal_after_arm_returns_eintr_without_residue, NULL);
HOST_CASE(sync_primitives_suite, pending_signal_returns_eintr_without_sleep, NULL, pending_signal_returns_eintr_without_sleep, NULL);
HOST_CASE(sync_primitives_suite, cancelled_waiter_does_not_consume_next_waiters_wake, NULL, cancelled_waiter_does_not_consume_next_waiters_wake, NULL);
HOST_CASE(sync_primitives_suite, contended_lock_preserves_disabled_irqs, NULL, contended_lock_preserves_disabled_irqs, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
