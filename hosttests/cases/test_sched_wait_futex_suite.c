/* @os01-test
 * id: test_sched_wait_futex_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: standalone
 * scenarios: [sched.init.restart_backoff]
 */
/* Aggregated wait_queue, completion, and exact-address futex host suite (12 cases). */
#include "test_framework.h"
#include <stdio.h>

#include <stdlib.h>
#include <string.h>

/* ── Minimal mock types (match kernel struct layouts exactly) ── */

typedef struct List {
    struct List *next, *prev;
} list_t;

static inline void list_init(list_t *e)  { e->next = e; e->prev = e; }
static inline int  list_is_empty(list_t *e) { return e->next == e && e->prev == e; }

static inline void __list_add(list_t *n, list_t *p, list_t *nx)
{ nx->prev = n; n->next = nx; n->prev = p; p->next = n; }

static inline void list_add_to_before(list_t *h, list_t *n)
{ __list_add(n, h->prev, h); }

static inline void list_del_init(list_t *e)
{ e->prev->next = e->next; e->next->prev = e->prev; e->next = e; e->prev = e; }

#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))

/* spinlock_T + init + lock/unlock + irqsave/irqrestore:
   already provided by test_platform.h (force-included). */

#define TASK_RUNNING       (1 << 0)
#define TASK_INTERRUPTIBLE (1 << 1)

typedef struct task_struct {
    list_t      list;
    volatile int64_t state;
    uint64_t    flags;
    void       *mm, *thread;
    uint64_t    addr_limit;
    int64_t     pid, counter, signal, priority;
    uint32_t    cpu;
    void       *stack_alloc_base;
    void       *files, *parent;
    int64_t     exit_code;
    list_t      wait_list;
    list_t      io_wait_node;
    void       *sighand;
    void       *fpu_save;
} task_t;

/* ── Copied from kernel/include/sync/wait.h ─────────────── */

typedef struct {
    list_t      head;
    spinlock_T  lock;
} wait_queue_t;

/* ── Copied from kernel/sync/wait.c (pure logic only) ─────── */

static void wait_queue_init(wait_queue_t *wq)
{
    list_init(&wq->head);
    spin_init(&wq->lock);
}

static void wait_queue_wake_one(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        t->state = TASK_RUNNING;
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}

static void wait_queue_wake_all(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    while (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        t->state = TASK_RUNNING;
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}

/* ── Copied from kernel/include/sync/completion.h ────────── */

typedef struct {
    volatile int done;
    wait_queue_t wq;
} completion_t;

/* ── Copied from kernel/sync/completion.c (pure logic only) ─────── */

static void completion_init(completion_t *c)
{
    c->done = 0;
    wait_queue_init(&c->wq);
}

static void complete(completion_t *c)
{
    __sync_fetch_and_add(&c->done, 1);
    wait_queue_wake_one(&c->wq);
}

/* ═══════════════════════════════════════════════════════════
 *  Test framework
 * ═══════════════════════════════════════════════════════════ */

static int tests_run  = 0;
static int tests_pass = 0;
static int tests_fail = 0;
static const char *test_name;
static int failed;

#define TEST(name) do { tests_run++; test_name = name; failed = 0; } while(0)
#define CHECK(cond) do { if (!(cond)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failed = 1; } } while(0)
#define CHECK_EQ(a, b) do { int64_t _a=(int64_t)(a), _b=(int64_t)(b); if (_a!=_b) { printf("  FAIL %s:%d: %s == %s  (%ld != %ld)\n", __FILE__, __LINE__, #a, #b, (long)_a, (long)_b); failed = 1; } } while(0)
#define END_TEST() do { if (failed) tests_fail++; else tests_pass++; } while(0)

/* ═══════════════════════════════════════════════════════════
 *  Tests
 * ═══════════════════════════════════════════════════════════ */

static void test_wq_init(void)
{
    TEST("wait_queue_init sets up empty list + unlocked lock");
    wait_queue_t wq;
    wait_queue_init(&wq);
    CHECK(list_is_empty(&wq.head));
    CHECK(wq.lock.lock == 1);
    END_TEST();
}

static void test_wq_wake_one_empty(void)
{
    TEST("wait_queue_wake_one on empty queue is safe no-op");
    wait_queue_t wq;
    wait_queue_init(&wq);
    wait_queue_wake_one(&wq);
    CHECK(list_is_empty(&wq.head));
    END_TEST();
}

static void test_wq_wake_one_fifo(void)
{
    TEST("wait_queue_wake_one wakes exactly one waiter in FIFO order");
    wait_queue_t wq;
    wait_queue_init(&wq);

    task_t t1, t2;
    memset(&t1, 0, sizeof(t1)); list_init(&t1.io_wait_node);
    memset(&t2, 0, sizeof(t2)); list_init(&t2.io_wait_node);
    t1.state = TASK_INTERRUPTIBLE;
    t2.state = TASK_INTERRUPTIBLE;

    list_add_to_before(&wq.head, &t1.io_wait_node); // t1 enqueued first
    list_add_to_before(&wq.head, &t2.io_wait_node); // t2 enqueued second

    // head → t1 → t2 → head
    wait_queue_wake_one(&wq);
    CHECK_EQ(t1.state, TASK_RUNNING);       // t1 was first in
    CHECK_EQ(t2.state, TASK_INTERRUPTIBLE); // t2 still asleep
    CHECK(!list_is_empty(&wq.head));

    wait_queue_wake_one(&wq);
    CHECK_EQ(t2.state, TASK_RUNNING);       // t2 now woken
    CHECK(list_is_empty(&wq.head));
    END_TEST();
}

static void test_wq_wake_all(void)
{
    TEST("wait_queue_wake_all wakes every waiter and empties queue");
    wait_queue_t wq;
    wait_queue_init(&wq);

    task_t tasks[3];
    for (int i = 0; i < 3; i++) {
        memset(&tasks[i], 0, sizeof(task_t));
        list_init(&tasks[i].io_wait_node);
        tasks[i].state = TASK_INTERRUPTIBLE;
        list_add_to_before(&wq.head, &tasks[i].io_wait_node);
    }

    wait_queue_wake_all(&wq);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(tasks[i].state, TASK_RUNNING);
    CHECK(list_is_empty(&wq.head));
    END_TEST();
}

static void test_wq_wake_all_no_waiters(void)
{
    TEST("wait_queue_wake_all on empty queue is safe no-op");
    wait_queue_t wq;
    wait_queue_init(&wq);
    wait_queue_wake_all(&wq);
    CHECK(list_is_empty(&wq.head));
    END_TEST();
}

static void test_completion_init(void)
{
    TEST("completion_init: done=0, wq empty");
    completion_t c;
    completion_init(&c);
    CHECK_EQ(c.done, 0);
    CHECK(list_is_empty(&c.wq.head));
    END_TEST();
}

static void test_complete_no_waiter(void)
{
    TEST("complete without waiter increments done counter");
    completion_t c;
    completion_init(&c);
    complete(&c);
    CHECK_EQ(c.done, 1);
    complete(&c);
    CHECK_EQ(c.done, 2);
    complete(&c);
    CHECK_EQ(c.done, 3);
    END_TEST();
}

static void test_complete_wakes_waiter(void)
{
    TEST("complete increments done and wakes one waiter");
    completion_t c;
    completion_init(&c);

    // Enqueue a "sleeping" task directly on the completion wq
    task_t t;
    memset(&t, 0, sizeof(t));
    list_init(&t.io_wait_node);
    t.state = TASK_INTERRUPTIBLE;
    list_add_to_before(&c.wq.head, &t.io_wait_node);

    complete(&c);
    CHECK_EQ(c.done, 1);
    CHECK_EQ(t.state, TASK_RUNNING);
    CHECK(list_is_empty(&c.wq.head));
    END_TEST();
}

static void test_complete_wakes_only_one(void)
{
    TEST("complete wakes exactly one waiter, leaves others");
    completion_t c;
    completion_init(&c);

    task_t t1, t2;
    memset(&t1, 0, sizeof(t1)); list_init(&t1.io_wait_node);
    memset(&t2, 0, sizeof(t2)); list_init(&t2.io_wait_node);
    t1.state = TASK_INTERRUPTIBLE;
    t2.state = TASK_INTERRUPTIBLE;
    list_add_to_before(&c.wq.head, &t1.io_wait_node);
    list_add_to_before(&c.wq.head, &t2.io_wait_node);

    complete(&c);
    CHECK_EQ(c.done, 1);
    CHECK_EQ(t1.state, TASK_RUNNING);       // only first waiter woken
    CHECK_EQ(t2.state, TASK_INTERRUPTIBLE); // still asleep
    CHECK(!list_is_empty(&c.wq.head));
    END_TEST();
}

/* ═══════════════════════════════════════════════════════════
 *  Runner
 * ═══════════════════════════════════════════════════════════ */


/* ── futex_exact cases ── */
#define FUTEX_BUCKETS 64
#define FX_TASK_RUNNING 0
#define FX_TASK_INTERRUPTIBLE 1
#define FX_TASK_UNINTERRUPTIBLE 2
#define fx_container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
typedef struct fx_list {
    struct fx_list *next, *prev;
} fx_list_t;

static inline void fx_list_init(fx_list_t *e) { e->next = e; e->prev = e; }
static inline int fx_list_is_empty(fx_list_t *e) { return e->next == e && e->prev == e; }
static inline void __fx_list_add(fx_list_t *n, fx_list_t *p, fx_list_t *nx)
{
    nx->prev = n;
    n->next = nx;
    n->prev = p;
    p->next = n;
}
static inline void fx_list_add_to_before(fx_list_t *h, fx_list_t *n) { __fx_list_add(n, h->prev, h); }
static inline void fx_list_del_init(fx_list_t *e)
{
    e->prev->next = e->next;
    e->next->prev = e->prev;
    e->next = e;
    e->prev = e;
}

#define fx_container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))

typedef struct mm_struct {
    uint64_t *pgdir;
} mm_t;

typedef struct fx_task_struct {
    int pid;
    volatile int state;
    mm_t *mm;
    int woken_count;
} fx_task_t;

#define FUTEX_BUCKETS 64

struct futex_bucket {
    fx_list_t head;
};

struct futex_waiter {
    fx_list_t node;
    fx_task_t *task;
    mm_t *mm;
    uint64_t uaddr;
    struct futex_bucket *bucket;
    int woken;
    int timed_out;
};

static struct futex_bucket g_buckets[FUTEX_BUCKETS];

static void test_futex_init(void)
{
    for (int i = 0; i < FUTEX_BUCKETS; i++)
        fx_list_init(&g_buckets[i].head);
}

static struct futex_bucket *test_futex_hash(mm_t *mm, uint64_t va)
{
    uint64_t key = (uint64_t)(uintptr_t)mm ^ (va >> 2) ^ (va >> 12);
    return &g_buckets[key & (FUTEX_BUCKETS - 1)];
}

static int test_futex_wake_exact(mm_t *mm, uint64_t va, int val)
{
    if (val <= 0)
        return 0;
    struct futex_bucket *bucket = test_futex_hash(mm, va);
    int woken = 0;
    fx_list_t *node = bucket->head.next;
    while (woken < val && node != &bucket->head) {
        fx_list_t *next = node->next;
        struct futex_waiter *w = fx_container_of(node, struct futex_waiter, node);
        if (w->mm == mm && w->uaddr == va) {
            fx_list_del_init(&w->node);
            w->woken = 1;
            w->task->woken_count++;
            woken++;
        }
        node = next;
    }
    return woken;
}

static void test_futex_timeout_fire(struct futex_waiter *w)
{
    if (!fx_list_is_empty(&w->node)) {
        fx_list_del_init(&w->node);
        w->timed_out = 1;
        w->task->woken_count++;
    }
}

static void test_same_page_distinct_offsets_do_not_cross_wake(void)
{
    test_futex_init();
    mm_t mm = { .pgdir = (uint64_t *)0x1000 };
    fx_task_t t1 = { .pid = 10, .mm = &mm };
    fx_task_t t2 = { .pid = 11, .mm = &mm };

    /* Two addresses on the exact same 4 KiB page that collide in the same bucket. */
    uint64_t va1 = 0x40001000ULL;
    uint64_t va2 = 0x40001000ULL + (FUTEX_BUCKETS * 4ULL); /* same bucket, same page */

    struct futex_bucket *b1 = test_futex_hash(&mm, va1);
    struct futex_bucket *b2 = test_futex_hash(&mm, va2);
    assert_eq((uintptr_t)b1, (uintptr_t)b2);

    struct futex_waiter w1 = { .task = &t1, .mm = &mm, .uaddr = va1, .bucket = b1 };
    struct futex_waiter w2 = { .task = &t2, .mm = &mm, .uaddr = va2, .bucket = b2 };
    fx_list_init(&w1.node);
    fx_list_init(&w2.node);
    fx_list_add_to_before(&b1->head, &w1.node);
    fx_list_add_to_before(&b2->head, &w2.node);

    /* Waking va2 must wake ONLY t2, leaving t1 queued on va1. */
    int n = test_futex_wake_exact(&mm, va2, 1);
    assert_eq(n, 1);
    assert_eq(t2.woken_count, 1);
    assert_eq(w2.woken, 1);
    assert_eq(t1.woken_count, 0);
    assert_eq(w1.woken, 0);
    assert_false(fx_list_is_empty(&w1.node));

    /* Now waking va1 wakes t1. */
    n = test_futex_wake_exact(&mm, va1, 1);
    assert_eq(n, 1);
    assert_eq(t1.woken_count, 1);
    assert_eq(w1.woken, 1);
    assert_true(fx_list_is_empty(&b1->head));
}

static void test_distinct_mm_same_va_do_not_cross_wake(void)
{
    test_futex_init();
    mm_t mm1 = { .pgdir = (uint64_t *)0x1000 };
    mm_t mm2 = { .pgdir = (uint64_t *)0x2000 };
    fx_task_t t1 = { .pid = 20, .mm = &mm1 };
    fx_task_t t2 = { .pid = 21, .mm = &mm2 };
    uint64_t va = 0x50000040ULL;

    struct futex_bucket *b1 = test_futex_hash(&mm1, va);
    struct futex_bucket *b2 = test_futex_hash(&mm2, va);
    struct futex_waiter w1 = { .task = &t1, .mm = &mm1, .uaddr = va, .bucket = b1 };
    struct futex_waiter w2 = { .task = &t2, .mm = &mm2, .uaddr = va, .bucket = b2 };
    fx_list_init(&w1.node);
    fx_list_init(&w2.node);
    fx_list_add_to_before(&b1->head, &w1.node);
    fx_list_add_to_before(&b2->head, &w2.node);

    assert_eq(test_futex_wake_exact(&mm1, va, 10), 1);
    assert_eq(t1.woken_count, 1);
    assert_eq(t2.woken_count, 0);
}

static void test_timeout_vs_wake_mutual_exclusion(void)
{
    test_futex_init();
    mm_t mm = { .pgdir = (uint64_t *)0x1000 };
    fx_task_t t = { .pid = 30, .mm = &mm };
    uint64_t va = 0x60000080ULL;
    struct futex_bucket *b = test_futex_hash(&mm, va);
    struct futex_waiter w = { .task = &t, .mm = &mm, .uaddr = va, .bucket = b };
    fx_list_init(&w.node);
    fx_list_add_to_before(&b->head, &w.node);

    /* Timeout fires first: waiter removed, timed_out set, later wake sees 0. */
    test_futex_timeout_fire(&w);
    assert_eq(w.timed_out, 1);
    assert_eq(w.woken, 0);
    assert_eq(t.woken_count, 1);
    assert_eq(test_futex_wake_exact(&mm, va, 1), 0);
}


HOST_CASE(sched_wait_futex_suite, test_wq_init, NULL, test_wq_init, NULL);
HOST_CASE(sched_wait_futex_suite, test_wq_wake_one_empty, NULL, test_wq_wake_one_empty, NULL);
HOST_CASE(sched_wait_futex_suite, test_wq_wake_one_fifo, NULL, test_wq_wake_one_fifo, NULL);
HOST_CASE(sched_wait_futex_suite, test_wq_wake_all, NULL, test_wq_wake_all, NULL);
HOST_CASE(sched_wait_futex_suite, test_wq_wake_all_no_waiters, NULL, test_wq_wake_all_no_waiters, NULL);
HOST_CASE(sched_wait_futex_suite, test_completion_init, NULL, test_completion_init, NULL);
HOST_CASE(sched_wait_futex_suite, test_complete_no_waiter, NULL, test_complete_no_waiter, NULL);
HOST_CASE(sched_wait_futex_suite, test_complete_wakes_waiter, NULL, test_complete_wakes_waiter, NULL);
HOST_CASE(sched_wait_futex_suite, test_complete_wakes_only_one, NULL, test_complete_wakes_only_one, NULL);
HOST_CASE(sched_wait_futex_suite, test_same_page_distinct_offsets_do_not_cross_wake, NULL, test_same_page_distinct_offsets_do_not_cross_wake, NULL);
HOST_CASE(sched_wait_futex_suite, test_distinct_mm_same_va_do_not_cross_wake, NULL, test_distinct_mm_same_va_do_not_cross_wake, NULL);
HOST_CASE(sched_wait_futex_suite, test_timeout_vs_wake_mutual_exclusion, NULL, test_timeout_vs_wake_mutual_exclusion, NULL);


/* =========================================================================
 * Folded from test_init_backoff.c: init restart exponential backoff
 * ========================================================================= */
#include "../../user/init_backoff.h"

static void test_exponential_backoff_and_cap(void)
{
    struct init_backoff b;
    memset(&b, 0, sizeof(b));

    assert_true(init_backoff_can_start(&b, 0));

    /* 1st short-lived exit: 200 ms */
    init_backoff_on_start(&b, 1000);
    assert_eq(200u, init_backoff_on_exit(&b, 1010));
    assert_eq(1u, b.short_exits);
    assert_false(init_backoff_can_start(&b, 1209));
    assert_true(init_backoff_can_start(&b, 1210));

    /* 2nd short-lived exit: 400 ms */
    init_backoff_on_start(&b, 1210);
    assert_eq(400u, init_backoff_on_exit(&b, 1220));
    assert_eq(2u, b.short_exits);
    assert_false(init_backoff_can_start(&b, 1619));
    assert_true(init_backoff_can_start(&b, 1620));

    /* 3rd short-lived exit: 800 ms */
    init_backoff_on_start(&b, 1620);
    assert_eq(800u, init_backoff_on_exit(&b, 1630));

    /* 4th short-lived exit: 1600 ms (max) */
    init_backoff_on_start(&b, 2430);
    assert_eq(1600u, init_backoff_on_exit(&b, 2440));

    /* 5th short-lived exit: capped at 1600 ms */
    init_backoff_on_start(&b, 4040);
    assert_eq(1600u, init_backoff_on_exit(&b, 4050));
    assert_eq(5u, b.short_exits);
}

static void test_stable_run_resets_backoff(void)
{
    struct init_backoff b;
    memset(&b, 0, sizeof(b));

    init_backoff_on_start(&b, 1000);
    assert_eq(200u, init_backoff_on_exit(&b, 1050));
    init_backoff_on_start(&b, 1250);
    assert_eq(400u, init_backoff_on_exit(&b, 1300));
    assert_eq(2u, b.short_exits);

    /* Stable run >= INIT_STABLE_UPTIME_MS resets backoff and allows immediate restart */
    init_backoff_on_start(&b, 1700);
    assert_eq(0u, init_backoff_on_exit(&b, 1700 + INIT_STABLE_UPTIME_MS));
    assert_eq(0u, b.short_exits);
    assert_eq(0u, b.backoff_ms);
    assert_true(init_backoff_can_start(&b, 1700 + INIT_STABLE_UPTIME_MS));

    /* Subsequent short exit starts back at INIT_BACKOFF_BASE_MS */
    init_backoff_on_start(&b, 5000);
    assert_eq(INIT_BACKOFF_BASE_MS, init_backoff_on_exit(&b, 5010));
    assert_eq(1u, b.short_exits);
}

HOST_CASE(sched_wait_futex_suite, test_exponential_backoff_and_cap, NULL, test_exponential_backoff_and_cap, NULL);
HOST_CASE(sched_wait_futex_suite, test_stable_run_resets_backoff, NULL, test_stable_run_resets_backoff, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
