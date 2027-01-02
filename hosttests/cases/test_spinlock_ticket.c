/* @os01-test
 * id: test_spinlock_ticket
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: spinlock-ticket
 * scenarios: [sched.spinlock_ticket.unit]
 */

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sched.h>
#include <unistd.h>

#include "test_framework.h"
#include <arch/x86_64/spinlock.h>

/* BSS zero-initialized lock must be naturally unlocked. */
static spinlock_T g_bss_lock;

static void test_layout_and_zero_init(void)
{
    assert_eq(8, (int)sizeof(spinlock_T));
    assert_eq(8, (int)_Alignof(spinlock_T));
    assert_false(raw_spin_is_locked(&g_bss_lock));
    assert_eq(0u, g_bss_lock.ticket.owner);
    assert_eq(0u, g_bss_lock.ticket.next);

    spinlock_T init_lock = SPINLOCK_INIT;
    assert_false(raw_spin_is_locked(&init_lock));
    assert_eq(0ULL, init_lock.raw);
}

static void test_basic_lock_trylock_is_locked(void)
{
    spinlock_T lock = SPINLOCK_INIT;

    assert_false(raw_spin_is_locked(&lock));
    assert_eq(1L, raw_spin_trylock(&lock));
    assert_true(raw_spin_is_locked(&lock));
    assert_eq(0L, raw_spin_trylock(&lock));

    raw_spin_unlock(&lock);
    assert_false(raw_spin_is_locked(&lock));
    assert_eq(1u, lock.ticket.owner);
    assert_eq(1u, lock.ticket.next);

    raw_spin_lock(&lock);
    assert_true(raw_spin_is_locked(&lock));
    assert_eq(0L, raw_spin_trylock(&lock));
    raw_spin_unlock(&lock);
    assert_false(raw_spin_is_locked(&lock));

    /* raw_spin_init resets both owner and next to 0 (unlocked). */
    raw_spin_lock(&lock);
    assert_true(raw_spin_is_locked(&lock));
    raw_spin_init(&lock);
    assert_false(raw_spin_is_locked(&lock));
    assert_eq(0ULL, lock.raw);
}

static void test_ticket_32bit_wraparound(void)
{
    spinlock_T lock = SPINLOCK_INIT;
    lock.ticket.owner = UINT32_MAX;
    lock.ticket.next  = UINT32_MAX;

    assert_false(raw_spin_is_locked(&lock));
    assert_eq(1L, raw_spin_trylock(&lock));
    assert_true(raw_spin_is_locked(&lock));
    assert_eq(UINT32_MAX, lock.ticket.owner);
    assert_eq(0u, lock.ticket.next);
    assert_eq(0L, raw_spin_trylock(&lock));

    raw_spin_unlock(&lock);
    assert_false(raw_spin_is_locked(&lock));
    assert_eq(0u, lock.ticket.owner);
    assert_eq(0u, lock.ticket.next);

    /* Repeat across boundary with raw_spin_lock/unlock. */
    lock.ticket.owner = UINT32_MAX - 1u;
    lock.ticket.next  = UINT32_MAX - 1u;
    for (int i = 0; i < 4; i++) {
        raw_spin_lock(&lock);
        assert_true(raw_spin_is_locked(&lock));
        raw_spin_unlock(&lock);
        assert_false(raw_spin_is_locked(&lock));
    }
    assert_eq(2u, lock.ticket.owner);
    assert_eq(2u, lock.ticket.next);
}

/* ── Strict FIFO ordering test ───────────────────────────────────── */

struct fifo_ctx {
    spinlock_T *lock;
    int         id;
    int        *order;
    int        *pos;
};

static void *fifo_waiter_fn(void *arg)
{
    struct fifo_ctx *c = (struct fifo_ctx *)arg;
    raw_spin_lock(c->lock);
    int idx = (*c->pos)++;
    c->order[idx] = c->id;
    raw_spin_unlock(c->lock);
    return NULL;
}

static void test_strict_fifo_order(void)
{
    spinlock_T lock = SPINLOCK_INIT;
    int order[4] = { -1, -1, -1, -1 };
    int pos = 0;
    pthread_t th[4];
    struct fifo_ctx ctx[4];

    raw_spin_lock(&lock);
    for (int i = 0; i < 4; i++) {
        ctx[i].lock  = &lock;
        ctx[i].id    = i;
        ctx[i].order = order;
        ctx[i].pos   = &pos;
        uint32_t expected_next = (uint32_t)(i + 2);
        assert_eq(0, pthread_create(&th[i], NULL, fifo_waiter_fn, &ctx[i]));
        /* Wait until waiter i has atomically claimed its ticket before spawning i+1. */
        while (__atomic_load_n(&lock.ticket.next, __ATOMIC_ACQUIRE) < expected_next) {
            sched_yield();
        }
    }
    raw_spin_unlock(&lock);

    for (int i = 0; i < 4; i++)
        assert_eq(0, pthread_join(th[i], NULL));

    assert_eq(4, pos);
    for (int i = 0; i < 4; i++)
        assert_eq(i, order[i]);
    assert_false(raw_spin_is_locked(&lock));
}

/* ── Multi-threaded mutual exclusion + fairness stress ───────────── */

#define STRESS_MAX_THREADS 4
#define STRESS_ITERS       4000

struct stress_ctx {
    spinlock_T *lock;
    uint64_t   *shared_counter;
    uint64_t    local_count;
};

static void *stress_worker_fn(void *arg)
{
    struct stress_ctx *c = (struct stress_ctx *)arg;
    for (int i = 0; i < STRESS_ITERS; i++) {
        raw_spin_lock(c->lock);
        (*c->shared_counter)++;
        c->local_count++;
        raw_spin_unlock(c->lock);
    }
    return NULL;
}

static void test_multithread_fairness_stress(void)
{
    spinlock_T lock = SPINLOCK_INIT;
    uint64_t shared = 0;
    long online = sysconf(_SC_NPROCESSORS_ONLN);
    int nthreads = (online > 0) ? (int)online : 2;
    if (nthreads < 2)
        nthreads = 2;
    if (nthreads > STRESS_MAX_THREADS)
        nthreads = STRESS_MAX_THREADS;

    pthread_t th[STRESS_MAX_THREADS];
    struct stress_ctx ctx[STRESS_MAX_THREADS];

    for (int i = 0; i < nthreads; i++) {
        ctx[i].lock = &lock;
        ctx[i].shared_counter = &shared;
        ctx[i].local_count = 0;
        assert_eq(0, pthread_create(&th[i], NULL, stress_worker_fn, &ctx[i]));
    }
    for (int i = 0; i < nthreads; i++)
        assert_eq(0, pthread_join(th[i], NULL));

    assert_eq((uint64_t)nthreads * (uint64_t)STRESS_ITERS, shared);
    for (int i = 0; i < nthreads; i++)
        assert_eq((uint64_t)STRESS_ITERS, ctx[i].local_count);
    assert_false(raw_spin_is_locked(&lock));
    assert_eq((uint32_t)(nthreads * STRESS_ITERS), lock.ticket.owner);
    assert_eq((uint32_t)(nthreads * STRESS_ITERS), lock.ticket.next);
}

#define HOSTTEST_SUITE_ID "hosttests"
HOST_CASE(HOSTTEST_SUITE_ID, layout_and_zero_init, NULL, test_layout_and_zero_init, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, basic_lock_trylock_is_locked, NULL, test_basic_lock_trylock_is_locked, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ticket_32bit_wraparound, NULL, test_ticket_32bit_wraparound, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, strict_fifo_order, NULL, test_strict_fifo_order, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, multithread_fairness_stress, NULL, test_multithread_fairness_stress, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
