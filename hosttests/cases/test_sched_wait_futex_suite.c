/* @os01-test
 * id: test_sched_wait_futex_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: standalone
 * scenarios: [sched.init.restart_backoff, sched.double.state_publish]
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
    CHECK(!spin_is_locked(&wq.lock));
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

#include "../../user/init_inittab.h"

static void write_dropin_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "w");
    assert_true(fp != NULL);
    fputs(content, fp);
    fclose(fp);
}

static void test_init_inittab_dropin(void)
{
    char tmpdir[] = "/tmp/os01_inittab_d_XXXXXX";
    assert_true(mkdtemp(tmpdir) != NULL);

    char dpath[256], fpath[256], sub[256], p[320];
    snprintf(dpath, sizeof(dpath), "%s/inittab.d", tmpdir);
    snprintf(fpath, sizeof(fpath), "%s/inittab", tmpdir);
    assert_eq(0, mkdir(dpath, 0755));

    /* Hidden dotfile and subdirectory must be skipped */
    snprintf(p, sizeof(p), "%s/.ignored.conf", dpath);
    write_dropin_file(p, "hidden:once:/bin/bad\n");
    snprintf(sub, sizeof(sub), "%s/subdir", dpath);
    assert_eq(0, mkdir(sub, 0755));

    /* Drop-ins loaded in lexicographical order; 50-console overrides 10-tty1 */
    snprintf(p, sizeof(p), "%s/10-tty1.conf", dpath);
    write_dropin_file(p, "# base shell\ntty1:respawn:/bin/busybox ash\n");
    snprintf(p, sizeof(p), "%s/20-fand.conf", dpath);
    write_dropin_file(p, "fand:once:/bin/fand --wait-sec 5\n");
    snprintf(p, sizeof(p), "%s/30-dropbear.conf", dpath);
    write_dropin_file(p, "dropbear_dir:sysinit:/bin/mkdir /etc/dropbear\n"
                         "sshd:once:/bin/setsid /bin/dropbear -R -F\n");
    snprintf(p, sizeof(p), "%s/50-console.conf", dpath);
    write_dropin_file(p, "tty1:respawn:/bin/console\n");

    struct init_action acts[INIT_MAX_ACTIONS];
    int count = 0;
    init_load_inittab(dpath, fpath, acts, &count, INIT_MAX_ACTIONS);
    assert_eq(4, count);
    assert_eq(0, strcmp(acts[0].tty, "tty1"));
    assert_eq(ACT_RESPAWN, acts[0].action);
    assert_eq(0, strcmp(acts[0].process, "/bin/console"));
    assert_eq(0, strcmp(acts[1].tty, "fand"));
    assert_eq(ACT_ONCE, acts[1].action);
    assert_eq(0, strcmp(acts[1].process, "/bin/fand --wait-sec 5"));
    assert_eq(0, strcmp(acts[2].tty, "dropbear_dir"));
    assert_eq(ACT_SYSINIT, acts[2].action);
    assert_eq(0, strcmp(acts[3].tty, "sshd"));
    assert_eq(ACT_ONCE, acts[3].action);

    /* Explicit /etc/inittab overrides matching id and appends anonymous actions */
    write_dropin_file(fpath, "tty1:respawn:/bin/busybox ash\n:respawn:/bin/flap\n");
    count = 0;
    init_load_inittab(dpath, fpath, acts, &count, INIT_MAX_ACTIONS);
    assert_eq(5, count);
    assert_eq(0, strcmp(acts[0].tty, "tty1"));
    assert_eq(0, strcmp(acts[0].process, "/bin/busybox ash"));
    assert_eq(0, strcmp(acts[4].tty, ""));
    assert_eq(0, strcmp(acts[4].process, "/bin/flap"));

    /* Cleanup */
    snprintf(p, sizeof(p), "%s/.ignored.conf", dpath); unlink(p);
    snprintf(p, sizeof(p), "%s/10-tty1.conf", dpath); unlink(p);
    snprintf(p, sizeof(p), "%s/20-fand.conf", dpath); unlink(p);
    snprintf(p, sizeof(p), "%s/30-dropbear.conf", dpath); unlink(p);
    snprintf(p, sizeof(p), "%s/50-console.conf", dpath); unlink(p);
    rmdir(sub);
    rmdir(dpath);
    unlink(fpath);
    rmdir(tmpdir);
}

HOST_CASE(sched_wait_futex_suite, test_init_inittab_dropin, NULL, test_init_inittab_dropin, NULL);

/* ======================================================================
 * Folded from hosttests/cases/test_double_state_publish.c
 * ====================================================================== */

/* hosttests/cases/test_double_state_publish.c — M3 Task 11 BSP double-state
 * publish ordering source-scan.
 *
 * QEMU aarch64 boots real firmware, so the BSP-side publish ordering
 * (percpu_init / num_cpus / smp_starting_enter before the first possible
 * PSCI CPU_ON; ipi_ready published only after IRQs are unmasked) cannot be
 * observed from a host binary. Like test_gic_marker_lines.c, this test
 * reads the kernel sources into memory and asserts the ORDER constraints
 * directly on the source text using semantic scoped checks.
 *
 * Order constraints asserted (unified SMP boot, spec 2026-11-19):
 *
 *   kernel_main (kernel/core/main.c):
 *     1. arch_boot_percpu() BEFORE arch_boot_aps()
 *
 *   arch_boot_aps (kernel/core/smp.c — the unified orchestrator):
 *     2. arch_smp_boot_aps(num_cpus, smp_ap_common_entry, percpu_data)
 *        BEFORE the [boot-1] complete marker
 *     3. the complete marker BEFORE arch_smp_post_boot_hook(num_cpus)
 *     4. arch_smp_post_boot_hook(num_cpus) BEFORE subsys_prepare_cpus()
 *
 *   smp_ap_common_entry (kernel/core/smp.c — the unified AP state machine):
 *     5. arch_smp_ap_cpu_init BEFORE the online=1 release store
 *     6. online=1 release BEFORE arch_smp_ap_post_online
 *     7. arch_smp_ap_post_online BEFORE arch_local_irq_enable()
 *     8. arch_local_irq_enable() BEFORE arch_smp_ap_publish_ipi_ready
 *     9. arch_smp_ap_publish_ipi_ready BEFORE arch_smp_ap_enter_idle
 *
 *   arch_boot_percpu (kernel/arch/aarch64/boot/main.c):
 *    10. percpu_alloc_table() (which installs the BSP GS/TPIDR base)
 *        BEFORE percpu_init(0, mpidr_bsp)
 *    11. percpu_init(0, mpidr_bsp) BEFORE release store to percpu_data[0].online
 *    12. release store to percpu_data[0].online BEFORE release store to num_cpus
 *    13. release store to num_cpus BEFORE smp_starting_enter()
 *
 *   arch_boot_runtime (kernel/arch/aarch64/boot/main.c):
 *    14. arch_local_irq_enable() BEFORE ipi_ready_publish_and_count(0)
 *    15. ipi_ready_publish_and_count(0) BEFORE aarch64_shootdown_probe()
 *
 *   aarch64 smp.c hooks (kernel/arch/aarch64/smp/smp.c):
 *    16. cpu_init: page-table AP verify is the local-init tail
 *    17. post_online: boot ACK BEFORE the go wait's gic_target_bit_init
 *    18. publish_ipi_ready: ISB BEFORE ipi_ready_publish_and_count
 *
 *   x86_64_boot_percpu (kernel/arch/x86_64/smp/boot.c):
 *    19. percpu_init BEFORE the BSP online release publication
 *    20. BSP online release BEFORE num_cpus publication
 *
 *   x86 AP hooks (kernel/arch/x86_64/smp/smp.c):
 *    21. cpu_init: lgdt/lidt/selectors/TSS BEFORE lapic_configure_nmi
 *    22. post_online: tsc_boot written BEFORE tsc_sampled release
 *    23. enter_idle: scheduler_ok release is the idle-loop entry
 *
 *   x86 arch_smp_boot_aps (kernel/arch/x86_64/smp/smp.c):
 *    24. residual-state invariant check BEFORE INIT-SIPI-SIPI
 *    25. SIPI BEFORE bounded wait for online
 *    26. online wait BEFORE tsc_sync_go release
 *    27. sampled wait BEFORE bounded wait for scheduler_ok
 *    28. scheduler_ok wait BEFORE the ready marker; the trampoline
 *        data fill is a single site inside the loop, so filling for
 *        the NEXT CPU only happens after this CPU's scheduler_ok wait.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "test_framework.h"

#ifndef OS01_KERNEL_SRC
#error "OS01_KERNEL_SRC must be defined to the kernel source root"
#endif

/* fread-grow slurp — the libc stdio.h shim (force-included via
 * test_platform.h) exposes no fseek/ftell, so avoid them. */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (n + 1024 > cap) {
            char *nb = realloc(buf, cap * 2);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb; cap *= 2;
        }
        size_t got = fread(buf + n, 1, 1024, f);
        n += got;
        if (got < 1024) break;
    }
    fclose(f);
    buf[n] = '\0';
    return buf;
}

/* First-occurrence index helpers; -1 when the needle is absent. */
static long find_idx(const char *hay, const char *needle)
{
    const char *p = strstr(hay, needle);
    return p ? (long)(p - hay) : -1L;
}

/* Extract a substring slice between start_needle and end_needle. */
static char *extract_scope(const char *buf, const char *start_needle, const char *end_needle)
{
    const char *start = strstr(buf, start_needle);
    if (!start) return NULL;
    const char *end = strstr(start + strlen(start_needle), end_needle);
    if (!end) return NULL;
    size_t len = (size_t)(end - start) + strlen(end_needle);
    char *slice = malloc(len + 1);
    if (!slice) return NULL;
    memcpy(slice, start, len);
    slice[len] = '\0';
    return slice;
}

typedef struct {
    const char *label;
    const char *before;   /* this must appear ... */
    const char *after;    /* ... before this does */
} order_check_t;

static const order_check_t k_kernel_main_checks[] = {
    {
        "kernel_main: arch_boot_percpu() before arch_boot_aps()",
        "arch_boot_percpu()",
        "arch_boot_aps()",
    },
};

/* kernel/core/smp.c::arch_boot_aps — the unified BSP orchestrator. */
static const order_check_t k_core_aps_checks[] = {
    {
        "core smp.c: arch_smp_boot_aps before the complete marker",
        "arch_smp_boot_aps(num_cpus, smp_ap_common_entry, percpu_data)",
        "[boot-1] complete discovered=%s ready=%s",
    },
    {
        "core smp.c: complete marker before arch_smp_post_boot_hook",
        "[boot-1] complete discovered=%s ready=%s",
        "arch_smp_post_boot_hook(num_cpus)",
    },
    {
        "core smp.c: arch_smp_post_boot_hook before subsys_prepare_cpus",
        "arch_smp_post_boot_hook(num_cpus)",
        "subsys_prepare_cpus()",
    },
};

/* kernel/core/smp.c::smp_ap_common_entry — the unified AP state machine. */
static const order_check_t k_ap_common_checks[] = {
    {
        "common entry: arch_smp_ap_cpu_init before online=1 release",
        "arch_smp_ap_cpu_init(cpu_id, cpu);",
        "&cpu->online, 1u, __ATOMIC_RELEASE",
    },
    {
        "common entry: online=1 release before arch_smp_ap_post_online",
        "&cpu->online, 1u, __ATOMIC_RELEASE",
        "arch_smp_ap_post_online(cpu_id, cpu)",
    },
    {
        "common entry: arch_smp_ap_post_online before arch_local_irq_enable",
        "arch_smp_ap_post_online(cpu_id, cpu)",
        "arch_local_irq_enable();",
    },
    {
        "common entry: arch_local_irq_enable before arch_smp_ap_publish_ipi_ready",
        "arch_local_irq_enable();",
        "arch_smp_ap_publish_ipi_ready(cpu_id, cpu)",
    },
    {
        "common entry: arch_smp_ap_publish_ipi_ready before arch_smp_ap_enter_idle",
        "arch_smp_ap_publish_ipi_ready(cpu_id, cpu)",
        "arch_smp_ap_enter_idle(cpu_id, cpu)",
    },
};

static const order_check_t k_percpu_checks[] = {
    {
        "arch_boot_percpu: percpu_alloc_table before percpu_init",
        "percpu_alloc_table(dtb_cpu_count())",
        "percpu_init(0, mpidr_bsp)",
    },
    {
        "arch_boot_percpu: percpu_init before online=1 release store",
        "percpu_init(0, mpidr_bsp)",
        "&percpu_data[0].online, 1, __ATOMIC_RELEASE",
    },
    {
        "arch_boot_percpu: online=1 before num_cpus release store",
        "&percpu_data[0].online, 1, __ATOMIC_RELEASE",
        "&num_cpus, dtb_cpu_count(), __ATOMIC_RELEASE",
    },
    {
        "arch_boot_percpu: num_cpus release store before smp_starting_enter",
        "&num_cpus, dtb_cpu_count(), __ATOMIC_RELEASE",
        "smp_starting_enter()",
    },
};

/* kernel/arch/aarch64/boot/main.c::arch_boot_runtime keeps the IRQ ->
 * IPI-ACK -> shootdown-probe ordering (stage 8.2 boundary). */
static const order_check_t k_a64_runtime_checks[] = {
    {
        "arch_boot_runtime: arch_local_irq_enable before ipi_ready_publish_and_count(0)",
        "arch_local_irq_enable();",
        "ipi_ready_publish_and_count(0)",
    },
    {
        "arch_boot_runtime: ipi_ready_publish_and_count(0) before aarch64_shootdown_probe",
        "ipi_ready_publish_and_count(0)",
        "aarch64_shootdown_probe()",
    },
};

/* aarch64 hook bodies (kernel/arch/aarch64/smp/smp.c). */
static const order_check_t k_a64_cpu_init_checks[] = {
    {
        "aarch64 cpu_init: gic_cpu_init_for(cpu_id) before gic_target_bit_init",
        "gic_cpu_init_for(cpu_id);",
        "gic_target_bit_init(cpu_id);",
    },
    {
        "aarch64 cpu_init: percpu_init before the page-table AP verify",
        "percpu_init(cpu_id, mpidr_ap)",
        "aarch64_page_table_ap_verify(cpu_id)",
    },
};

static const order_check_t k_a64_post_online_checks[] = {
    {
        "aarch64 post_online: boot ACK before go wait",
        "boot_online_set(cpu_id)",
        "boot_go_get(cpu_id)",
    },
};

static const order_check_t k_a64_publish_checks[] = {
    {
        "aarch64 publish_ipi_ready: ISB before ipi_ready_publish_and_count",
        "__asm__ __volatile__(\"isb\" ::: \"memory\")",
        "ipi_ready_publish_and_count(cpu_id)",
    },
};

/* BOOT-1: x86 BSP construction/launch ordering (boot.c). */
static const order_check_t k_x86_boot_percpu_checks[] = {
    {
        "x86 boot.c: percpu_init before BSP online release",
        "percpu_init(0, apic_info.lapics[bsp_idx].apic_id)",
        "&percpu_data[0].online, 1, __ATOMIC_RELEASE",
    },
    {
        "x86 boot.c: BSP online release before num_cpus publication",
        "&percpu_data[0].online, 1, __ATOMIC_RELEASE",
        "num_cpus = cpu_idx",
    },
};

/* BOOT-1: x86 AP hook bodies (smp.c). */
static const order_check_t k_x86_cpu_init_checks[] = {
    {
        "x86 cpu_init: lapic_configure_nmi after AP TSS install/load_TR",
        "x86_ap_tss_install(",
        "lapic_configure_nmi();",
    },
    {
        "x86 cpu_init: load_TR before lapic_configure_nmi",
        "load_TR(",
        "lapic_configure_nmi();",
    },
    {
        "x86 cpu_init: fault injection ends cpu_init (before online)",
        "lapic_configure_nmi();",
        "boot1_fault_before_online(cpu_id)",
    },
};

static const order_check_t k_x86_post_online_checks[] = {
    {
        "x86 post_online: tsc_boot written before tsc_sampled release",
        "cpu->tsc_boot = rdtsc()",
        "&cpu->tsc_sampled, 1, __ATOMIC_RELEASE",
    },
};

static const order_check_t k_x86_publish_checks[] = {
    {
        "x86 publish_ipi_ready: ipi_ready_publish_ap call site",
        "ipi_ready_publish_ap(cpu_id)",
        "boot1_fault_after_ipi_ready(cpu_id)",
    },
};

static const order_check_t k_x86_enter_idle_checks[] = {
    {
        "x86 enter_idle: scheduler_ok release before the hlt loop",
        "&cpu->scheduler_ok, 1, __ATOMIC_RELEASE",
        "sched_idle_loop()",
    },
};

/* BOOT-1: x86 BSP two-stage wait ordering (smp.c arch_smp_boot_aps). */
static const order_check_t k_x86_bsp_checks[] = {
    {
        "x86 arch_smp_boot_aps: residual-state invariant check before SIPI",
        "__atomic_load_n(&per_cpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE",
        "ICR_DELIVERY_INIT",
    },
    {
        "x86 arch_smp_boot_aps: SIPI before bounded online wait",
        "ICR_DELIVERY_STARTUP",
        "x86_smp_wait_u32_acquire(&per_cpu_data[i].online",
    },
    {
        "x86 arch_smp_boot_aps: online wait before tsc_sync_go release",
        "x86_smp_wait_u32_acquire(&per_cpu_data[i].online",
        "&per_cpu_data[i].tsc_sync_go, 1, __ATOMIC_RELEASE",
    },
    {
        "x86 arch_smp_boot_aps: sampled wait before scheduler_ok wait",
        "&per_cpu_data[i].tsc_sampled",
        "x86_smp_wait_u32_acquire(&per_cpu_data[i].scheduler_ok",
    },
    {
        "x86 arch_smp_boot_aps: scheduler_ok wait before ready marker",
        "x86_smp_wait_u32_acquire(&per_cpu_data[i].scheduler_ok",
        "[boot-1] ready cpu=",
    },
};

static bool run_order_checks(const char *buf, const order_check_t *checks,
                             size_t n, const char *file_desc)
{
    bool ok = true;
    for (size_t i = 0; i < n; ++i) {
        long b = find_idx(buf, checks[i].before);
        long a = find_idx(buf, checks[i].after);
        if (b < 0) {
            printf("  [MISS] %s: missing needle \"%s\" in %s\n",
                   checks[i].label, checks[i].before, file_desc);
            ok = false;
        } else if (a < 0) {
            printf("  [MISS] %s: missing needle \"%s\" in %s\n",
                   checks[i].label, checks[i].after, file_desc);
            ok = false;
        } else if (b > a) {
            printf("  [ORD ] %s: \"%s\" at %ld after \"%s\" at %ld\n",
                   checks[i].label, checks[i].before, b,
                   checks[i].after, a);
            ok = false;
        }
    }
    return ok;
}

static void suite_kernel_main_order(void)
{
    TEST_SUITE("double_state_publish kernel_main ordering");
    char path[512];
    snprintf(path, sizeof(path), "%s/kernel/core/main.c", OS01_KERNEL_SRC);
    char *buf = read_file(path);
    assert_true(buf != NULL);
    if (!buf) return;

    char *scope = extract_scope(buf, "int kernel_main(", "while (1) arch_cpu_halt();");
    assert_true(scope != NULL);
    if (scope) {
        assert_true(run_order_checks(scope, k_kernel_main_checks,
                                     sizeof(k_kernel_main_checks) / sizeof(k_kernel_main_checks[0]),
                                     "kernel_main"));
        free(scope);
    }
    free(buf);
}

static void suite_core_smp_order(void)
{
    TEST_SUITE("double_state_publish core/smp.c orchestrator + common entry");
    char path[512];
    snprintf(path, sizeof(path), "%s/kernel/core/smp.c", OS01_KERNEL_SRC);
    char *buf = read_file(path);
    assert_true(buf != NULL);
    if (!buf) return;

    /* 1. the BSP orchestrator scope */
    char *scope_aps = extract_scope(buf, "void arch_boot_aps(void)",
                                    "subsys_prepare_cpus();");
    assert_true(scope_aps != NULL);
    if (scope_aps) {
        assert_true(run_order_checks(scope_aps, k_core_aps_checks,
                                     sizeof(k_core_aps_checks) / sizeof(k_core_aps_checks[0]),
                                     "arch_boot_aps (core)"));
        free(scope_aps);
    }

    /* 2. the unified AP state machine scope */
    char *scope_entry = extract_scope(buf, "void smp_ap_common_entry(",
                                      "arch_smp_ap_enter_idle(cpu_id, cpu);");
    assert_true(scope_entry != NULL);
    if (scope_entry) {
        assert_true(run_order_checks(scope_entry, k_ap_common_checks,
                                     sizeof(k_ap_common_checks) / sizeof(k_ap_common_checks[0]),
                                     "smp_ap_common_entry"));
        free(scope_entry);
    }

    /* Substring sanity: the unified facade symbols live here. */
    assert_true(find_idx(buf, "smp_ap_common_entry") >= 0);
    assert_true(find_idx(buf, "[boot-1] FATAL cpu=%s stage=%s") >= 0);
    free(buf);
}

static void suite_aarch64_boot_order(void)
{
    TEST_SUITE("double_state_publish aarch64 boot scoped ordering");
    char path[512];
    snprintf(path, sizeof(path), "%s/kernel/arch/aarch64/boot/main.c", OS01_KERNEL_SRC);
    char *buf = read_file(path);
    assert_true(buf != NULL);
    if (!buf) return;

    /* 1. arch_boot_percpu scope */
    char *scope_percpu = extract_scope(buf, "void arch_boot_percpu(void)", "smp_starting_enter();\n}");
    assert_true(scope_percpu != NULL);
    if (scope_percpu) {
        assert_true(run_order_checks(scope_percpu, k_percpu_checks,
                                     sizeof(k_percpu_checks) / sizeof(k_percpu_checks[0]),
                                     "arch_boot_percpu"));
        free(scope_percpu);
    }

    /* 2. arch_boot_runtime scope (the retired arch_boot_aps is gone:
     * its ordering moved to kernel/core/smp.c, asserted in
     * suite_core_smp_order). */
    char *scope_runtime = extract_scope(buf, "void arch_boot_runtime(void)",
                                        "aarch64_shootdown_probe();\n    }");
    assert_true(scope_runtime != NULL);
    if (scope_runtime) {
        assert_true(run_order_checks(scope_runtime, k_a64_runtime_checks,
                                     sizeof(k_a64_runtime_checks) / sizeof(k_a64_runtime_checks[0]),
                                     "arch_boot_runtime"));
        free(scope_runtime);
    }

    /* Substring sanity */
    assert_true(find_idx(buf, "ipi_ready_publish_and_count(0)") >= 0);
    assert_true(find_idx(buf, "smp_starting_enter()") >= 0);
    free(buf);
}

static void suite_ap_tail_order(void)
{
    TEST_SUITE("double_state_publish smp.c AP hook ordering");
    char path[512];
    snprintf(path, sizeof(path), "%s/kernel/arch/aarch64/smp/smp.c", OS01_KERNEL_SRC);
    char *buf = read_file(path);
    assert_true(buf != NULL);
    if (!buf) return;

    char *cpu_init = extract_scope(buf, "void arch_smp_ap_cpu_init(",
                                   "aarch64_page_table_ap_verify(cpu_id)");
    assert_true(cpu_init != NULL);
    if (cpu_init) {
        assert_true(run_order_checks(cpu_init, k_a64_cpu_init_checks,
                                     sizeof(k_a64_cpu_init_checks) / sizeof(k_a64_cpu_init_checks[0]),
                                     "arch_smp_ap_cpu_init (aarch64)"));
        free(cpu_init);
    }

    char *post_online = extract_scope(buf, "void arch_smp_ap_post_online(",
                                      "boot_go_get(cpu_id)");
    assert_true(post_online != NULL);
    if (post_online) {
        assert_true(run_order_checks(post_online, k_a64_post_online_checks,
                                     sizeof(k_a64_post_online_checks) / sizeof(k_a64_post_online_checks[0]),
                                     "arch_smp_ap_post_online (aarch64)"));
        free(post_online);
    }

    char *publish = extract_scope(buf, "void arch_smp_ap_publish_ipi_ready(",
                                  "ipi_ready_publish_and_count(cpu_id)");
    assert_true(publish != NULL);
    if (publish) {
        assert_true(run_order_checks(publish, k_a64_publish_checks,
                                     sizeof(k_a64_publish_checks) / sizeof(k_a64_publish_checks[0]),
                                     "arch_smp_ap_publish_ipi_ready (aarch64)"));
        free(publish);
    }

    /* The retired shapes must stay retired. */
    assert_true(find_idx(buf, "void secondary_idle") < 0);
    assert_true(find_idx(buf, "uint32_t smp_boot_aps(void)") < 0);
    assert_true(find_idx(buf, "status=DEGRADED") < 0);
    free(buf);
}

static void suite_negative_scope_checks(void)
{
    TEST_SUITE("double_state_publish negative & swap test fixtures");

    /* 1. Swapped caller order in kernel_main must FAIL */
    const char *bad_caller = "int kernel_main(void) { arch_boot_aps(); arch_boot_percpu(); }";
    assert_false(run_order_checks(bad_caller, k_kernel_main_checks,
                                  sizeof(k_kernel_main_checks) / sizeof(k_kernel_main_checks[0]),
                                  "bad_caller"));

    /* 2. Swapped definition order in file must still PASS with scoped checks */
    const char *swapped_defs =
        "void arch_boot_aps(void) {\n"
        "    int rc = arch_smp_boot_aps(num_cpus, smp_ap_common_entry, percpu_data);\n"
        "    log_info(\"[boot-1] complete discovered=%s ready=%s\\n\", \"1\", \"1\");\n"
        "    arch_smp_post_boot_hook(num_cpus);\n"
        "    subsys_prepare_cpus();\n"
        "}\n"
        "void smp_ap_common_entry(uint32_t cpu_id, struct percpu *cpu) {\n"
        "    arch_smp_ap_cpu_init(cpu_id, cpu);\n"
        "    __atomic_store_n(&cpu->online, 1u, __ATOMIC_RELEASE);\n"
        "    arch_smp_ap_post_online(cpu_id, cpu);\n"
        "    arch_local_irq_enable();\n"
        "    arch_mb();\n"
        "    arch_smp_ap_publish_ipi_ready(cpu_id, cpu);\n"
        "    arch_smp_ap_enter_idle(cpu_id, cpu);\n"
        "}\n"
        "void arch_boot_percpu(void) {\n"
        "    percpu_alloc_table(dtb_cpu_count());\n"
        "    percpu_init(0, mpidr_bsp);\n"
        "    __atomic_store_n(&percpu_data[0].online, 1, __ATOMIC_RELEASE);\n"
        "    __atomic_store_n(&num_cpus, dtb_cpu_count(), __ATOMIC_RELEASE);\n"
        "    smp_starting_enter();\n"
        "}\n"
        "int kernel_main(void) {\n"
        "    arch_boot_percpu();\n"
        "    arch_boot_aps();\n"
        "    while (1) arch_cpu_halt();\n"
        "}\n";

    char *scope_main = extract_scope(swapped_defs, "int kernel_main(", "while (1) arch_cpu_halt();");
    assert_true(scope_main != NULL);
    assert_true(run_order_checks(scope_main, k_kernel_main_checks, 1, "swapped_main"));
    free(scope_main);

    char *scope_aps = extract_scope(swapped_defs, "void arch_boot_aps(void)",
                                    "subsys_prepare_cpus();");
    assert_true(scope_aps != NULL);
    assert_true(run_order_checks(scope_aps, k_core_aps_checks,
                                 sizeof(k_core_aps_checks) / sizeof(k_core_aps_checks[0]), "swapped_aps"));
    free(scope_aps);

    char *scope_entry = extract_scope(swapped_defs, "void smp_ap_common_entry(",
                                      "arch_smp_ap_enter_idle(cpu_id, cpu);");
    assert_true(scope_entry != NULL);
    assert_true(run_order_checks(scope_entry, k_ap_common_checks,
                                 sizeof(k_ap_common_checks) / sizeof(k_ap_common_checks[0]), "swapped_entry"));
    free(scope_entry);

    char *scope_percpu = extract_scope(swapped_defs, "void arch_boot_percpu(void)", "smp_starting_enter();\n}");
    assert_true(scope_percpu != NULL);
    assert_true(run_order_checks(scope_percpu, k_percpu_checks,
                                 sizeof(k_percpu_checks) / sizeof(k_percpu_checks[0]), "swapped_percpu"));
    free(scope_percpu);
}

static void suite_x86_boot_order(void)
{
    TEST_SUITE("double_state_publish x86 boot.c BSP publication order");
    char path[512];
    snprintf(path, sizeof(path), "%s/kernel/arch/x86_64/smp/boot.c", OS01_KERNEL_SRC);
    char *buf = read_file(path);
    assert_true(buf != NULL);
    if (!buf) return;

    char *scope = extract_scope(buf, "void x86_64_boot_percpu(void)",
                                "num_cpus = cpu_idx;");
    assert_true(scope != NULL);
    if (scope) {
        assert_true(run_order_checks(scope, k_x86_boot_percpu_checks,
                                     sizeof(k_x86_boot_percpu_checks) / sizeof(k_x86_boot_percpu_checks[0]),
                                     "x86_64_boot_percpu"));
        free(scope);
    }
    free(buf);
}

static void suite_x86_smp_order(void)
{
    TEST_SUITE("double_state_publish x86 smp.c AP hooks + BSP two-stage order");
    char path[512];
    snprintf(path, sizeof(path), "%s/kernel/arch/x86_64/smp/smp.c", OS01_KERNEL_SRC);
    char *buf = read_file(path);
    assert_true(buf != NULL);
    if (!buf) return;

    /* AP hook bodies. */
    char *cpu_init = extract_scope(buf, "void arch_smp_ap_cpu_init(",
                                   "boot1_fault_before_online(cpu_id)");
    assert_true(cpu_init != NULL);
    if (cpu_init) {
        assert_true(run_order_checks(cpu_init, k_x86_cpu_init_checks,
                                     sizeof(k_x86_cpu_init_checks) / sizeof(k_x86_cpu_init_checks[0]),
                                     "arch_smp_ap_cpu_init (x86)"));
        free(cpu_init);
    }

    char *post_online = extract_scope(buf, "void arch_smp_ap_post_online(",
                                      "&cpu->tsc_sampled, 1, __ATOMIC_RELEASE");
    assert_true(post_online != NULL);
    if (post_online) {
        assert_true(run_order_checks(post_online, k_x86_post_online_checks,
                                     sizeof(k_x86_post_online_checks) / sizeof(k_x86_post_online_checks[0]),
                                     "arch_smp_ap_post_online (x86)"));
        free(post_online);
    }

    char *publish = extract_scope(buf, "void arch_smp_ap_publish_ipi_ready(",
                                  "boot1_fault_after_ipi_ready(cpu_id)");
    assert_true(publish != NULL);
    if (publish) {
        assert_true(run_order_checks(publish, k_x86_publish_checks,
                                     sizeof(k_x86_publish_checks) / sizeof(k_x86_publish_checks[0]),
                                     "arch_smp_ap_publish_ipi_ready (x86)"));
        free(publish);
    }

    char *enter_idle = extract_scope(buf, "void arch_smp_ap_enter_idle(",
                                     "sched_idle_loop()");
    assert_true(enter_idle != NULL);
    if (enter_idle) {
        assert_true(run_order_checks(enter_idle, k_x86_enter_idle_checks,
                                     sizeof(k_x86_enter_idle_checks) / sizeof(k_x86_enter_idle_checks[0]),
                                     "arch_smp_ap_enter_idle (x86)"));
        free(enter_idle);
    }

    /* BSP: invariant check → SIPI → online wait → go/sample →
     * scheduler wait → ready marker.  The trampoline fill is a single
     * site inside the loop ahead of the SIPI sequence, so the NEXT
     * CPU's fill happens only after this CPU's scheduler_ok wait. */
    char *scope_bsp = extract_scope(buf, "int arch_smp_boot_aps(",
                                    "[boot-1] ready cpu=");
    assert_true(scope_bsp != NULL);
    if (scope_bsp) {
        size_t n = sizeof(k_x86_bsp_checks) / sizeof(k_x86_bsp_checks[0]);
        assert_true(run_order_checks(scope_bsp, k_x86_bsp_checks, n,
                                     "arch_smp_boot_aps"));
        /* Single trampoline fill site, inside the loop before SIPI. */
        long fill = find_idx(scope_bsp, "tdata->gs_base");
        long sipi = find_idx(scope_bsp, "ICR_DELIVERY_STARTUP");
        long next_fill = -1;
        if (fill >= 0) {
            const char *rest = scope_bsp + fill + 1;
            const char *p2 = strstr(rest, "tdata->gs_base");
            next_fill = p2 ? (long)(p2 - scope_bsp) : -1;
        }
        assert_true(fill >= 0);
        assert_true(next_fill < 0);   /* exactly one fill site */
        assert_true(sipi > fill);
        free(scope_bsp);
    }

    /* The retired x86 orchestrator shapes must stay retired. */
    assert_true(find_idx(buf, "void ap_entry(void)") < 0);
    assert_true(find_idx(buf, "void smp_boot_aps(void)") < 0);
    assert_true(find_idx(buf, "[boot-1] complete") < 0);
    free(buf);
}

/* BOOT-1 Task 2 consumer-acquire contract (final-review finding): the
 * sched consumers the plan names must read runtime online with acquire
 * — pointer-based accesses (dst->online / rq->online) included.  The
 * Task 2 grep audit missed exactly these, so the contract is pinned in
 * source text, not in a grep. */
static void suite_sched_consumer_acquire_contract(void)
{
    TEST_SUITE("double_state_publish sched consumer acquire contract");
    const char *checks[][3] = {
        /* file, function scope start, needle that must appear after it */
        { "kernel/sched/balance.c", "void sched_notify_remote_cpu(",
          "__atomic_load_n(&dst->online, __ATOMIC_ACQUIRE)" },
        { "kernel/sched/kthread.c", "int sched_alloc_and_publish_task(",
          "__atomic_load_n(&rq->online, __ATOMIC_ACQUIRE)" },
    };
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", OS01_KERNEL_SRC, checks[i][0]);
        char *buf = read_file(path);
        assert_true(buf != NULL);
        if (!buf) continue;
        long scope = find_idx(buf, checks[i][1]);
        long needle = find_idx(buf, checks[i][2]);
        assert_true(scope >= 0);
        assert_true(needle >= 0);
        if (scope >= 0 && needle >= 0)
            assert_true(needle > scope);
        free(buf);
    }
}

HOST_CASE(double_state_publish, suite_kernel_main_order, NULL, suite_kernel_main_order, NULL);
HOST_CASE(double_state_publish, suite_core_smp_order, NULL, suite_core_smp_order, NULL);
HOST_CASE(double_state_publish, suite_aarch64_boot_order, NULL, suite_aarch64_boot_order, NULL);
HOST_CASE(double_state_publish, suite_ap_tail_order, NULL, suite_ap_tail_order, NULL);
HOST_CASE(double_state_publish, suite_sched_consumer_acquire_contract, NULL, suite_sched_consumer_acquire_contract, NULL);
HOST_CASE(double_state_publish, suite_x86_boot_order, NULL, suite_x86_boot_order, NULL);
HOST_CASE(double_state_publish, suite_x86_smp_order, NULL, suite_x86_smp_order, NULL);
HOST_CASE(double_state_publish, suite_negative_scope_checks, NULL, suite_negative_scope_checks, NULL);


HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
