/* @os01-test
 * id: test_wm_control
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-control
 * scenarios: [gui.wm.control]
 */

#include "test_framework.h"
#include <errno.h>
#include <list.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/wm_control.h>
#include <driver/wm_control.h>
#include <sync/wait.h>
#include <time/timer.h>
#include <time/clocksource.h>
#include <fs/poll.h>

/* ---------- Controllable host runtime ---------- */

static task_t g_tasks[16];
task_t *wm_ctl_test_current = &g_tasks[0];

uint64_t volatile jiffies = 0;
bool clocksource_active = true;
uint32_t clocksource_mult = 1;
uint32_t clocksource_shift = 0;

static uint64_t g_now_ns = 0;
static int g_abort_signal = 0;
static int g_copy_to_fail = 0;
static int g_copy_from_fail = 0;
static int g_wake_count = 0;

static void (*g_sched_hook)(void) = NULL;
static void (*g_copy_to_hook)(void *dst, const void *src, size_t n) = NULL;

static timer_t *g_active_timer = NULL;
static int g_timer_del_sync_calls = 0;

static void reset_runtime(void)
{
    memset(g_tasks, 0, sizeof(g_tasks));
    for (int i = 0; i < 16; i++) {
        g_tasks[i].pid = 100 + i;
        g_tasks[i].tgid = 200 + i;
        g_tasks[i].state = TASK_RUNNING;
        list_init(&g_tasks[i].io_wait_node);
    }
    wm_ctl_test_current = &g_tasks[0];
    jiffies = 0;
    g_now_ns = 0;
    g_abort_signal = 0;
    g_copy_to_fail = 0;
    g_copy_from_fail = 0;
    g_wake_count = 0;
    g_sched_hook = NULL;
    g_copy_to_hook = NULL;
    g_active_timer = NULL;
    g_timer_del_sync_calls = 0;
}

uint64_t clocksource_read_ns(void)
{
    return g_now_ns;
}

void init_timer(struct timer *timer, void (*func)(void *data), void *data,
                uint64_t expire_jiffies)
{
    memset(timer, 0, sizeof(*timer));
    list_init(&timer->list);
    timer->func = func;
    timer->data = data;
    timer->expire_jiffies = expire_jiffies;
}

void add_timer(struct timer *timer)
{
    timer->active = 1;
    g_active_timer = timer;
}

void del_timer_sync(struct timer *timer)
{
    g_timer_del_sync_calls++;
    timer->active = 0;
    if (g_active_timer == timer)
        g_active_timer = NULL;
}

void wait_queue_init(wait_queue_t *wq)
{
    list_init(&wq->head);
    spin_init(&wq->lock);
}

void wait_queue_arm(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    wm_ctl_test_current->state = TASK_INTERRUPTIBLE;
    if (list_is_empty(&wm_ctl_test_current->io_wait_node))
        list_add_to_before(&wq->head, &wm_ctl_test_current->io_wait_node);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_disarm_wq(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    if (!list_is_empty(&wm_ctl_test_current->io_wait_node))
        list_del_init(&wm_ctl_test_current->io_wait_node);
    wm_ctl_test_current->state = TASK_RUNNING;
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_all(wait_queue_t *wq)
{
    uint64_t flags = spin_lock_irqsave(&wq->lock);
    while (!list_is_empty(&wq->head)) {
        list_t *node = wq->head.next;
        list_del_init(node);
        task_t *t = container_of(node, task_t, io_wait_node);
        t->state = TASK_RUNNING;
        g_wake_count++;
    }
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_one(wait_queue_t *wq)
{
    wait_queue_wake_all(wq);
}

bool signal_wait_should_abort(const struct task_struct *owner)
{
    (void)owner;
    return g_abort_signal != 0;
}

void schedule(void)
{
    if (g_sched_hook)
        g_sched_hook();
}

void *kmalloc(size_t size)
{
    return malloc(size ? size : 1);
}

size_t kfree(void *ptr)
{
    if (ptr)
        free(ptr);
    return 0;
}

int user_access_ok_read(const void *ptr, size_t len)
{
    return ptr != NULL && len <= 0x100000;
}

int user_access_ok_write(const void *ptr, size_t len)
{
    return ptr != NULL && len <= 0x100000;
}

int prefault_user_read(const void *ptr, size_t len)
{
    (void)ptr;
    (void)len;
    return 0;
}

int prefault_user_write(void *ptr, size_t len)
{
    (void)ptr;
    (void)len;
    return 0;
}

int copy_from_user_ft(void *dst, const void *src, size_t n)
{
    if (g_copy_from_fail || !src)
        return -EFAULT;
    memcpy(dst, src, n);
    return 0;
}

int copy_to_user_ft(void *dst, const void *src, size_t n)
{
    if (g_copy_to_hook)
        g_copy_to_hook(dst, src, n);
    if (g_copy_to_fail || !dst)
        return -EFAULT;
    memcpy(dst, src, n);
    return 0;
}

/* ---------- Test cases ---------- */

static void test_control_abi(void)
{
    assert_eq(3872, sizeof(wm_ctl_msg_t));
    assert_eq(0, offsetof(wm_ctl_msg_t, epoch));
    assert_eq(8, offsetof(wm_ctl_msg_t, id));
    assert_eq(16, offsetof(wm_ctl_msg_t, op));
    assert_eq(20, offsetof(wm_ctl_msg_t, status));
    assert_eq(24, offsetof(wm_ctl_msg_t, len));
    assert_eq(28, offsetof(wm_ctl_msg_t, reserved));
    assert_eq(32, offsetof(wm_ctl_msg_t, data));

    assert_eq(3840, WM_CTL_CLIP_MAX);
    assert_eq(32, WM_CTL_SIZE_MAX);

    assert_eq(1, WM_CTL_GET_SIZE);
    assert_eq(2, WM_CTL_SET_SIZE);
    assert_eq(3, WM_CTL_GET_CLIP);
    assert_eq(4, WM_CTL_SET_CLIP);
    assert_eq(5, WM_CTL_CLEAR_CLIP);

    assert_eq(0x5701, WM_CTL_CLEAR);
    assert_eq(0x470F, GFX_WM_BIND);
    assert_eq(0x4710, GFX_WM_TAKE);
    assert_eq(0x4711, GFX_WM_REPLY);
    assert_eq(0x4712, GFX_WM_UNBIND);
}

/* Context for driving schedule hook during synchronous wm_ctl_submit. */
static const void *g_view1 = (const void *)0x1111;
static uint64_t g_epoch1 = 0;

static void hook_timeout_5s(void)
{
    g_now_ns += 5000000000ULL;
    if (g_active_timer && g_active_timer->func)
        g_active_timer->func(g_active_timer->data);
}

static void hook_signal_abort(void)
{
    g_abort_signal = 1;
}

static void hook_revoke(void)
{
    wm_ctl_revoke(g_view1);
}

static void hook_take_and_reply_ok(void)
{
    task_t *saved = wm_ctl_test_current;
    wm_ctl_test_current = &g_tasks[0];

    wm_ctl_msg_t taken;
    memset(&taken, 0, sizeof(taken));
    assert_eq(0, wm_ctl_take(g_view1, &taken));

    /* Second TAKE while first is still in flight returns -EAGAIN. */
    wm_ctl_msg_t taken2;
    assert_eq(-EAGAIN, wm_ctl_take(g_view1, &taken2));

    /* Malformed replies must be rejected and must not complete the slot. */
    wm_ctl_msg_t bad = taken;
    bad.len = 1;
    bad.data[0] = '1';
    bad.id = taken.id + 1;
    assert_eq(-ESTALE, wm_ctl_reply(g_view1, &bad));

    bad = taken;
    bad.len = 1;
    bad.data[0] = '1';
    bad.epoch = taken.epoch + 1;
    assert_eq(-ESTALE, wm_ctl_reply(g_view1, &bad));

    bad = taken;
    bad.op = WM_CTL_SET_CLIP;
    assert_eq(-EINVAL, wm_ctl_reply(g_view1, &bad));

    bad = taken;
    bad.reserved = 1;
    assert_eq(-EINVAL, wm_ctl_reply(g_view1, &bad));

    bad = taken;
    bad.status = -999;
    assert_eq(-EINVAL, wm_ctl_reply(g_view1, &bad));

    bad = taken;
    bad.status = -ENOENT;
    bad.len = 1;
    assert_eq(-EINVAL, wm_ctl_reply(g_view1, &bad));

    bad = taken;
    bad.status = 0;
    bad.len = WM_CTL_SIZE_MAX + 1;
    assert_eq(-EINVAL, wm_ctl_reply(g_view1, &bad));

    /* Valid reply completes the slot. */
    wm_ctl_msg_t ok;
    memset(&ok, 0, sizeof(ok));
    ok.epoch = taken.epoch;
    ok.id = taken.id;
    ok.op = taken.op;
    ok.status = 0;
    memcpy(ok.data, "640 400\n", 8);
    ok.len = 8;
    assert_eq(0, wm_ctl_reply(g_view1, &ok));

    /* Duplicate reply after completion is stale. */
    assert_eq(-ESTALE, wm_ctl_reply(g_view1, &ok));

    wm_ctl_test_current = saved;
}

static void test_control_fifo(void)
{
    reset_runtime();
    wm_ctl_init();
    assert_eq(0, (int)wm_ctl_epoch());

    /* Bind on task 0 (pid 100, tgid 200). */
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    g_epoch1 = wm_ctl_epoch();
    assert_true(g_epoch1 != 0);

    /* Same thread and same tgid sibling submitting return -EDEADLK. */
    wm_ctl_msg_t req;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_SIZE;
    assert_eq(-EDEADLK, wm_ctl_submit(&req));

    g_tasks[1].tgid = g_tasks[0].tgid;
    wm_ctl_test_current = &g_tasks[1];
    assert_eq(-EDEADLK, wm_ctl_submit(&req));

    /* Non-bound thread cannot TAKE or REPLY. */
    wm_ctl_msg_t tmp;
    assert_eq(-EACCES, wm_ctl_take(g_view1, &tmp));
    assert_eq(-EACCES, wm_ctl_reply(g_view1, &tmp));

    /* Normal submit -> TAKE -> bad replies -> valid REPLY. */
    wm_ctl_test_current = &g_tasks[2];
    g_sched_hook = hook_take_and_reply_ok;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_SIZE;
    assert_eq(0, wm_ctl_submit(&req));
    assert_eq(0, req.status);
    assert_eq(8, req.len);
    assert_true(memcmp(req.data, "640 400\n", 8) == 0);
    assert_eq(1, g_timer_del_sync_calls);
    assert_eq(1, g_wake_count);
}

static void test_control_cancel(void)
{
    /* Timeout after 5s. */
    reset_runtime();
    wm_ctl_init();
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    g_epoch1 = wm_ctl_epoch();

    wm_ctl_test_current = &g_tasks[2];
    g_sched_hook = hook_timeout_5s;
    wm_ctl_msg_t req;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_CLIP;
    assert_eq(-ETIMEDOUT, wm_ctl_submit(&req));
    assert_true(g_timer_del_sync_calls >= 1);

    /* After timeout, slot must be drained so TAKE sees -EAGAIN. */
    wm_ctl_test_current = &g_tasks[0];
    wm_ctl_msg_t taken;
    assert_eq(-EAGAIN, wm_ctl_take(g_view1, &taken));

    /* Signal abort. */
    reset_runtime();
    wm_ctl_init();
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    g_epoch1 = wm_ctl_epoch();
    wm_ctl_test_current = &g_tasks[2];
    g_sched_hook = hook_signal_abort;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_CLIP;
    assert_eq(-EINTR, wm_ctl_submit(&req));

    /* Revoke cancels unfinished waiter with -ENODEV. */
    reset_runtime();
    wm_ctl_init();
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    g_epoch1 = wm_ctl_epoch();
    wm_ctl_test_current = &g_tasks[2];
    g_sched_hook = hook_revoke;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_CLIP;
    assert_eq(-ENODEV, wm_ctl_submit(&req));
    assert_eq(0, (int)wm_ctl_epoch());
}

/* Simulate TAKE copy_to_user pausing, slot revoked/reused, then copy finishing. */
static int g_race_fired = 0;
static int g_race_stage = 0;

static void race_copy_hook(void *dst, const void *src, size_t n)
{
    (void)dst;
    (void)src;
    (void)n;
    if (g_race_stage == 1 && !g_race_fired) {
        g_race_fired = 1;
        /* Revoke old epoch while TAKE is outside the lock copying to user. */
        wm_ctl_revoke(g_view1);
        /* Rebind with a new epoch. */
        assert_eq(0, wm_ctl_bind(g_view1));
    }
}

static void hook_take_copy_fault(void)
{
    task_t *saved = wm_ctl_test_current;
    wm_ctl_test_current = &g_tasks[0];
    wm_ctl_msg_t taken;
    g_copy_to_fail = 1;
    assert_eq(-EFAULT, wm_ctl_take(g_view1, &taken));
    g_copy_to_fail = 0;
    wm_ctl_test_current = saved;
}

static void hook_take_copy_race(void)
{
    task_t *saved = wm_ctl_test_current;
    wm_ctl_test_current = &g_tasks[0];
    wm_ctl_msg_t taken;
    g_race_fired = 0;
    g_race_stage = 1;
    g_copy_to_hook = race_copy_hook;
    assert_eq(-ESTALE, wm_ctl_take(g_view1, &taken));
    g_copy_to_hook = NULL;
    g_race_stage = 0;
    wm_ctl_test_current = saved;
}

static void test_control_copy_race(void)
{
    /* EFAULT during TAKE copy_to_user cancels the matching request. */
    reset_runtime();
    wm_ctl_init();
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    g_epoch1 = wm_ctl_epoch();

    wm_ctl_test_current = &g_tasks[2];
    g_sched_hook = hook_take_copy_fault;
    wm_ctl_msg_t req;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_CLIP;
    assert_eq(-EFAULT, wm_ctl_submit(&req));

    /* TAKE copy race across revoke+rebind returns -ESTALE and leaves new epoch clean. */
    reset_runtime();
    wm_ctl_init();
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    g_epoch1 = wm_ctl_epoch();

    wm_ctl_test_current = &g_tasks[2];
    g_sched_hook = hook_take_copy_race;
    memset(&req, 0, sizeof(req));
    req.epoch = g_epoch1;
    req.op = WM_CTL_GET_CLIP;
    assert_eq(-ENODEV, wm_ctl_submit(&req));
    assert_true(wm_ctl_epoch() > g_epoch1);
}

static int g_poll_wait_calls = 0;
void poll_wait(poll_table_t *pt, list_t *poll_list, spinlock_T *fd_lock)
{
    (void)pt;
    (void)poll_list;
    (void)fd_lock;
    g_poll_wait_calls++;
}

static void test_control_poll(void)
{
    reset_runtime();
    wm_ctl_init();

    poll_table_t pt;
    memset(&pt, 0, sizeof(pt));
    list_init(&pt.wq.head);
    spin_init(&pt.wq.lock);

    /* Never-bound view returns 0 (caller keeps default mask). */
    assert_eq(0, (int)wm_ctl_poll(g_view1, POLLIN | POLLRDNORM, &pt));

    /* Bind and verify empty queue is not readable, and unbind revokes. */
    g_poll_wait_calls = 0;
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_bind(g_view1));
    assert_eq(0, (int)wm_ctl_poll(g_view1, POLLIN | POLLRDNORM, &pt));
    assert_eq(1, g_poll_wait_calls);

    /* Non-owner unbind fails with -EACCES. */
    wm_ctl_test_current = &g_tasks[1];
    assert_eq(-EACCES, wm_ctl_unbind(g_view1));

    /* Owner unbind succeeds and poll reports POLLHUP. */
    wm_ctl_test_current = &g_tasks[0];
    assert_eq(0, wm_ctl_unbind(g_view1));
    assert_true((wm_ctl_poll(g_view1, POLLIN | POLLRDNORM, &pt) & POLLHUP) != 0);
}

HOST_CASE(wm_control, test_control_abi, NULL, test_control_abi, NULL);
HOST_CASE(wm_control, test_control_fifo, NULL, test_control_fifo, NULL);
HOST_CASE(wm_control, test_control_cancel, NULL, test_control_cancel, NULL);
HOST_CASE(wm_control, test_control_copy_race, NULL, test_control_copy_race, NULL);
HOST_CASE(wm_control, test_control_poll, NULL, test_control_poll, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
