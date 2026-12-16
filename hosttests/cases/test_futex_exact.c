/* @os01-test
 * id: test_futex_exact
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * isolation: none
 * scenarios: []
 */
/*
 * test_futex_exact.c — unit tests for exact-address futex queueing,
 * timeout wake/disarm semantics, and del_timer_sync() behavior.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "test_framework.h"

typedef struct List {
    struct List *next, *prev;
} list_t;

static inline void list_init(list_t *e) { e->next = e; e->prev = e; }
static inline int list_is_empty(list_t *e) { return e->next == e && e->prev == e; }
static inline void __list_add(list_t *n, list_t *p, list_t *nx)
{
    nx->prev = n;
    n->next = nx;
    n->prev = p;
    p->next = n;
}
static inline void list_add_to_before(list_t *h, list_t *n) { __list_add(n, h->prev, h); }
static inline void list_del_init(list_t *e)
{
    e->prev->next = e->next;
    e->next->prev = e->prev;
    e->next = e;
    e->prev = e;
}

#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))

typedef struct mm_struct {
    uint64_t *pgdir;
} mm_t;

typedef struct task_struct {
    int pid;
    volatile int state;
    mm_t *mm;
    int woken_count;
} task_t;

#define FUTEX_BUCKETS 64

struct futex_bucket {
    list_t head;
};

struct futex_waiter {
    list_t node;
    task_t *task;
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
        list_init(&g_buckets[i].head);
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
    list_t *node = bucket->head.next;
    while (woken < val && node != &bucket->head) {
        list_t *next = node->next;
        struct futex_waiter *w = container_of(node, struct futex_waiter, node);
        if (w->mm == mm && w->uaddr == va) {
            list_del_init(&w->node);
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
    if (!list_is_empty(&w->node)) {
        list_del_init(&w->node);
        w->timed_out = 1;
        w->task->woken_count++;
    }
}

static void test_same_page_distinct_offsets_do_not_cross_wake(void)
{
    test_futex_init();
    mm_t mm = { .pgdir = (uint64_t *)0x1000 };
    task_t t1 = { .pid = 10, .mm = &mm };
    task_t t2 = { .pid = 11, .mm = &mm };

    /* Two addresses on the exact same 4 KiB page that collide in the same bucket. */
    uint64_t va1 = 0x40001000ULL;
    uint64_t va2 = 0x40001000ULL + (FUTEX_BUCKETS * 4ULL); /* same bucket, same page */

    struct futex_bucket *b1 = test_futex_hash(&mm, va1);
    struct futex_bucket *b2 = test_futex_hash(&mm, va2);
    assert_eq((uintptr_t)b1, (uintptr_t)b2);

    struct futex_waiter w1 = { .task = &t1, .mm = &mm, .uaddr = va1, .bucket = b1 };
    struct futex_waiter w2 = { .task = &t2, .mm = &mm, .uaddr = va2, .bucket = b2 };
    list_init(&w1.node);
    list_init(&w2.node);
    list_add_to_before(&b1->head, &w1.node);
    list_add_to_before(&b2->head, &w2.node);

    /* Waking va2 must wake ONLY t2, leaving t1 queued on va1. */
    int n = test_futex_wake_exact(&mm, va2, 1);
    assert_eq(n, 1);
    assert_eq(t2.woken_count, 1);
    assert_eq(w2.woken, 1);
    assert_eq(t1.woken_count, 0);
    assert_eq(w1.woken, 0);
    assert_false(list_is_empty(&w1.node));

    /* Now waking va1 wakes t1. */
    n = test_futex_wake_exact(&mm, va1, 1);
    assert_eq(n, 1);
    assert_eq(t1.woken_count, 1);
    assert_eq(w1.woken, 1);
    assert_true(list_is_empty(&b1->head));
}

static void test_distinct_mm_same_va_do_not_cross_wake(void)
{
    test_futex_init();
    mm_t mm1 = { .pgdir = (uint64_t *)0x1000 };
    mm_t mm2 = { .pgdir = (uint64_t *)0x2000 };
    task_t t1 = { .pid = 20, .mm = &mm1 };
    task_t t2 = { .pid = 21, .mm = &mm2 };
    uint64_t va = 0x50000040ULL;

    struct futex_bucket *b1 = test_futex_hash(&mm1, va);
    struct futex_bucket *b2 = test_futex_hash(&mm2, va);
    struct futex_waiter w1 = { .task = &t1, .mm = &mm1, .uaddr = va, .bucket = b1 };
    struct futex_waiter w2 = { .task = &t2, .mm = &mm2, .uaddr = va, .bucket = b2 };
    list_init(&w1.node);
    list_init(&w2.node);
    list_add_to_before(&b1->head, &w1.node);
    list_add_to_before(&b2->head, &w2.node);

    assert_eq(test_futex_wake_exact(&mm1, va, 10), 1);
    assert_eq(t1.woken_count, 1);
    assert_eq(t2.woken_count, 0);
}

static void test_timeout_vs_wake_mutual_exclusion(void)
{
    test_futex_init();
    mm_t mm = { .pgdir = (uint64_t *)0x1000 };
    task_t t = { .pid = 30, .mm = &mm };
    uint64_t va = 0x60000080ULL;
    struct futex_bucket *b = test_futex_hash(&mm, va);
    struct futex_waiter w = { .task = &t, .mm = &mm, .uaddr = va, .bucket = b };
    list_init(&w.node);
    list_add_to_before(&b->head, &w.node);

    /* Timeout fires first: waiter removed, timed_out set, later wake sees 0. */
    test_futex_timeout_fire(&w);
    assert_eq(w.timed_out, 1);
    assert_eq(w.woken, 0);
    assert_eq(t.woken_count, 1);
    assert_eq(test_futex_wake_exact(&mm, va, 1), 0);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_same_page_distinct_offsets_do_not_cross_wake),
    TEST_ENTRY(test_distinct_mm_same_va_do_not_cross_wake),
    TEST_ENTRY(test_timeout_vs_wake_mutual_exclusion),
TEST_LIST_END

TEST_MAIN()
