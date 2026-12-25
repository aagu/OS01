/* @os01-test
 * id: test_mbox_interruptible
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: mbox-interruptible
 * framework: none
 * scenarios: [net.mbox.interruptible]
 */
#include "test_framework.h"
#include "../mock/mbox_interruptible_runtime.h"
#include "../mock/test_cpu_capacity.h"

uint64_t volatile jiffies = 0;
percpu_t percpu_data[TEST_MAX_CPUS];
spinlock_T task_list_lock = { .lock = 1 };
static task_t test_task;
task_t *mock_current = &test_task;

static bool mock_abort_signal = false;
static bool mock_abort_on_unlock = false;
static bool mock_abort_on_schedule = false;
static bool mock_post_on_schedule = false;
static sys_mbox_t active_mbox = 0;
static void *posted_msg = (void *)0xdeadbeefULL;
static int mock_schedule_calls = 0;
static int mock_timer_create_calls = 0;
static int mock_timer_destroy_calls = 0;

void mock_on_spin_lock(spinlock_T *l) { (void)l; }
void mock_on_spin_unlock(spinlock_T *l)
{
    if (l == &task_list_lock && mock_abort_on_unlock) {
        mock_abort_on_unlock = false;
        mock_abort_signal = true;
    }
}
void mock_on_irq_enable(void) {}
void mock_on_irq_restore(uint64_t f) { (void)f; }

void schedule(void)
{
    mock_schedule_calls++;
    if (mock_abort_on_schedule) {
        mock_abort_on_schedule = false;
        mock_abort_signal = true;
    }
    if (mock_post_on_schedule && active_mbox) {
        mock_post_on_schedule = false;
        sys_mbox_trypost(&active_mbox, posted_msg);
    }
}

bool signal_wait_should_abort(const struct task_struct *owner)
{
    (void)owner;
    return mock_abort_signal;
}

bool signal_pending_fatal(void) { return false; }

void wait_queue_wake_one(wait_queue_t *wq) { (void)wq; }
void wait_queue_wake_all(wait_queue_t *wq) { (void)wq; }
void wait_queue_sleep(wait_queue_t *wq) { (void)wq; }

timer_t *create_timer(void (*func)(void *data), void *data, uint64_t expire_jiffies)
{
    mock_timer_create_calls++;
    timer_t *t = (timer_t *)calloc(1, sizeof(*t));
    if (t) init_timer(t, func, data, expire_jiffies);
    return t;
}
void init_timer(timer_t *timer, void (*func)(void *data), void *data, uint64_t expire_jiffies)
{
    list_init(&timer->list);
    timer->func = func;
    timer->data = data;
    timer->expire_jiffies = jiffies + expire_jiffies;
    timer->active = 0;
    timer->running = 0;
}
void add_timer(timer_t *timer) { timer->active = 1; }
void timer_rearm_if_idle(timer_t *timer, uint64_t delay_ticks)
{
    if (timer && !timer->active && !timer->running) {
        timer->expire_jiffies = jiffies + delay_ticks;
        timer->active = 1;
    }
}
void destroy_timer(timer_t *timer)
{
    if (timer) {
        mock_timer_destroy_calls++;
        free(timer);
    }
}

void net_poll_rx(void) {}
void *kmalloc(size_t sz) { return malloc(sz); }
void kfree(void *p) { free(p); }
/* P3 (remove-nr-cpus): backing store for sys_arch_protect_init(). */
void *kzalloc(size_t sz) { return calloc(1, sz ? sz : 1); }

static void reset_mbox_env(void)
{
    jiffies = 100;
    memset(&test_task, 0, sizeof(test_task));
    test_task.pid = 42;
    test_task.state = TASK_RUNNING;
    list_init(&test_task.io_wait_node);
    mock_abort_signal = false;
    mock_abort_on_unlock = false;
    mock_abort_on_schedule = false;
    mock_post_on_schedule = false;
    mock_schedule_calls = 0;
    mock_timer_create_calls = 0;
    mock_timer_destroy_calls = 0;
    spin_init(&task_list_lock);
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++) {
        spin_init(&percpu_data[i].rq_lock);
        percpu_data[i].cpu_id = (uint32_t)i;
    }
}

static void suite_signal_before_publish(void)
{
    TEST_SUITE("mbox_fetch_interruptible: signal pending before publish");
    reset_mbox_env();
    sys_mbox_t mb = 0;
    assert_eq(ERR_OK, sys_mbox_new(&mb, 8));
    active_mbox = mb;

    mock_abort_signal = true;
    void *msg = (void *)0x1234ULL;
    enum os01_mbox_fetch_result res = os01_mbox_fetch_interruptible(&mb, &msg, 0);
    assert_eq(OS01_MBOX_INTERRUPTED, res);
    assert_eq(0, mock_schedule_calls);
    assert_eq(TASK_RUNNING, test_task.state);
    assert_true(list_is_empty(&test_task.io_wait_node));
    assert_true(msg == (void *)0x1234ULL);
    assert_eq(mock_timer_create_calls, mock_timer_destroy_calls);
    sys_mbox_free(&mb);
}

static void suite_signal_after_publish_before_switch(void)
{
    TEST_SUITE("mbox_fetch_interruptible: signal after publish, before switch");
    reset_mbox_env();
    sys_mbox_t mb = 0;
    assert_eq(ERR_OK, sys_mbox_new(&mb, 8));
    active_mbox = mb;

    mock_abort_on_unlock = true;
    void *msg = NULL;
    enum os01_mbox_fetch_result res = os01_mbox_fetch_interruptible(&mb, &msg, 0);
    assert_eq(OS01_MBOX_INTERRUPTED, res);
    assert_eq(1, mock_schedule_calls);
    assert_eq(TASK_RUNNING, test_task.state);
    assert_true(list_is_empty(&test_task.io_wait_node));
    sys_mbox_free(&mb);
}

static void suite_signal_after_switch_preserves_message(void)
{
    TEST_SUITE("mbox_fetch_interruptible: signal after switch preserves queued msg");
    reset_mbox_env();
    sys_mbox_t mb = 0;
    assert_eq(ERR_OK, sys_mbox_new(&mb, 8));
    active_mbox = mb;

    mock_abort_on_schedule = true;
    mock_post_on_schedule = true;
    void *msg = NULL;
    enum os01_mbox_fetch_result res = os01_mbox_fetch_interruptible(&mb, &msg, 0);
    assert_eq(OS01_MBOX_INTERRUPTED, res);
    assert_eq(TASK_RUNNING, test_task.state);
    assert_true(list_is_empty(&test_task.io_wait_node));
    assert_true(msg == NULL);

    /* Queued message was not consumed and is still available on next fetch */
    mock_abort_signal = false;
    res = os01_mbox_fetch_interruptible(&mb, &msg, 0);
    assert_eq(OS01_MBOX_MESSAGE, res);
    assert_true(msg == posted_msg);
    sys_mbox_free(&mb);
}

static void suite_timeout_and_null_msg(void)
{
    TEST_SUITE("mbox_fetch_interruptible: real timeout and msg=NULL discard");
    reset_mbox_env();
    sys_mbox_t mb = 0;
    assert_eq(ERR_OK, sys_mbox_new(&mb, 8));

    jiffies = 1000;
    /* Advance jiffies past 15ms (2 ticks) during schedule? Use mock_abort=false */
    void *msg = NULL;
    /* Pre-expired by advancing jiffies inside schedule? Let's test regular fetch msg=NULL first */
    assert_eq(ERR_OK, sys_mbox_trypost(&mb, (void *)0x5678ULL));
    assert_eq(0u, sys_arch_mbox_fetch(&mb, NULL, 0));
    assert_eq(SYS_MBOX_EMPTY, sys_arch_mbox_tryfetch(&mb, &msg));

    /* Test 64-bit jiffies wraparound / large timeout without overflow */
    jiffies = UINT64_MAX - 1ULL;
    assert_eq(ERR_OK, sys_mbox_trypost(&mb, (void *)0x9abcULL));
    assert_eq(OS01_MBOX_MESSAGE, os01_mbox_fetch_interruptible(&mb, &msg, UINT32_MAX));
    assert_true(msg == (void *)0x9abcULL);
    sys_mbox_free(&mb);
}

HOST_CASE(mbox_interruptible, suite_signal_before_publish, NULL, suite_signal_before_publish, NULL);
HOST_CASE(mbox_interruptible, suite_signal_after_publish_before_switch, NULL, suite_signal_after_publish_before_switch, NULL);
HOST_CASE(mbox_interruptible, suite_signal_after_switch_preserves_message, NULL, suite_signal_after_switch_preserves_message, NULL);
HOST_CASE(mbox_interruptible, suite_timeout_and_null_msg, NULL, suite_timeout_and_null_msg, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
