#include <time/timer.h>
#include <time/itimer.h>
#include <arch/clocksource.h>
#include <core/debug.h>
#include <intr/softirq.h>
#include <kernel.h>
#include <core/printk.h>
#include <stdlib.h>
#include <errno.h>
#include <sched/task.h>
#include <arch/spinlock.h>
#include <arch/cpu.h>           // arch_cpu_pause()
#ifdef ITIMER_ACCEPTANCE_TRACE
#include <log/log.h>
#include <percpu/percpu.h>

/* One itimer-fire observation.  Captured under timer_lock, printed after
 * timer_lock is released (log_info takes log_lock — see the lock order in
 * docs/signal/signal.md: timer_lock → task_list_lock → rq_lock; log_lock
 * must never nest under timer_lock). */
#define ITIMER_TRACE_MAX 8
typedef struct {
    uint32_t handler_cpu;
    uint32_t owner_cpu;
    int      bsp_idle;
    int      pid;
    int64_t  pre_state;
} itimer_trace_rec_t;
#endif

uint64_t volatile jiffies;
timer_t timer_list_head;
static spinlock_T timer_lock = { .lock = 1L };

static void timer_insert_locked(timer_t *timer)
{
    timer_t *head = &timer_list_head;
    timer_t *tmp = container_of(list_next(&head->list), timer_t, list);

    /* Find first node with expire_jiffies >= timer->expire_jiffies and insert
     * before it (or before head at the tail). */
    while (tmp != head && tmp->expire_jiffies < timer->expire_jiffies)
        tmp = container_of(list_next(&tmp->list), timer_t, list);
    list_add_to_before(&tmp->list, &timer->list);
    timer->active = 1;
}

static void timer_remove_locked(timer_t *timer)
{
    if (timer->active) {
        list_del(&timer->list);
        list_init(&timer->list);
        timer->active = 0;
    }
}

void init_timer(timer_t * timer, void (* func)(void * data), void * data, uint64_t expire_jiffies)
{
    list_init(&timer->list);
    timer->func = func;
    timer->data = data;
    timer->expire_jiffies = jiffies + expire_jiffies;
    timer->active = 0;
    timer->running = 0;
    timer->type = TIMER_TYPE_GENERIC;
}

timer_t * create_timer(void (* func)(void * data), void * data, uint64_t expire_jiffies)
{
    timer_t * timer = (timer_t *)calloc(1, sizeof(timer_t));
    if (!timer)
        return NULL;
    init_timer(timer, func, data, expire_jiffies);
    return timer;
}

void do_timer(void * data __attribute__((unused)))
{
    uint64_t flags = spin_lock_irqsave(&timer_lock);
#ifdef ITIMER_ACCEPTANCE_TRACE
    itimer_trace_rec_t traces[ITIMER_TRACE_MAX];
    uint32_t trace_count = 0;
#endif
    while (!list_is_empty(&timer_list_head.list)) {
        timer_t *timer = container_of(list_next(&timer_list_head.list), timer_t, list);
        if (timer->expire_jiffies > jiffies)
            break;

        timer_remove_locked(timer);

        if (timer->type == TIMER_TYPE_ITIMER_REAL) {
            struct task_struct *t = (struct task_struct *)timer->data;
            uint64_t now_ns = arch_clocksource_read_ns();

            if (now_ns < t->it_real_deadline_ns) {
                uint64_t rem_ns = t->it_real_deadline_ns - now_ns;
                uint64_t ticks = itimer_ns_to_ticks_ceil(rem_ns);
                uint64_t cur_jiffies = jiffies;
                if (ticks <= UINT64_MAX - cur_jiffies) {
                    timer->expire_jiffies = cur_jiffies + ticks;
                    timer_insert_locked(timer);
                } else {
                    t->it_real_deadline_ns = 0;
                    t->it_real_interval_ns = 0;
                }
            } else {
#ifdef ITIMER_ACCEPTANCE_TRACE
                {
                    itimer_trace_rec_t rec;
                    rec.handler_cpu = cpu_id();
                    rec.bsp_idle = (rec.handler_cpu == 0 &&
                                    current == percpu_data[0].idle) ? 1 : 0;
                    rec.pid = (int)t->pid;
                    /* Owner CPU and pre-fire state are read under the
                     * owner's rq_lock with the migration recheck — the task
                     * may have moved to another CPU since the timer was
                     * armed, and the pair must come from one runqueue. */
                    task_cpu_state_snapshot(t, &rec.owner_cpu, &rec.pre_state);
                    if (trace_count < ITIMER_TRACE_MAX)
                        traces[trace_count++] = rec;
                }
#endif
                task_send_signal((int)t->pid, SIGALRM);

                if (t->it_real_interval_ns == 0) {
                    t->it_real_deadline_ns = 0;
                } else {
                    uint64_t next_ns = itimer_next_anchor(
                        now_ns, t->it_real_deadline_ns, t->it_real_interval_ns);
                    if (next_ns == 0) {
                        t->it_real_deadline_ns = 0;
                        t->it_real_interval_ns = 0;
                    } else {
                        uint64_t ticks = itimer_ns_to_ticks_ceil(next_ns - now_ns);
                        uint64_t cur_jiffies = jiffies;
                        if (ticks <= UINT64_MAX - cur_jiffies) {
                            t->it_real_deadline_ns = next_ns;
                            timer->expire_jiffies = cur_jiffies + ticks;
                            timer_insert_locked(timer);
                        } else {
                            t->it_real_deadline_ns = 0;
                            t->it_real_interval_ns = 0;
                        }
                    }
                }
            }
            continue;
        }

        timer->running = 1;
        spin_unlock_irqrestore(&timer_lock, flags); // release before callback

        timer->func(timer->data);                   // callback runs unlocked

        flags = spin_lock_irqsave(&timer_lock);      // re-acquire
        timer->running = 0;
    }
    spin_unlock_irqrestore(&timer_lock, flags);
#ifdef ITIMER_ACCEPTANCE_TRACE
    /* Printed outside timer_lock: log_info takes log_lock, and a
     * formatted log under a spinlock nests two locks and formats under
     * the spinlock. */
    for (uint32_t i = 0; i < trace_count; i++) {
        log_info("itimer-trace: fire cpu=%u bsp_idle=%d pid=%d owner_cpu=%u pre_state=%d\n",
                 traces[i].handler_cpu, traces[i].bsp_idle, traces[i].pid,
                 traces[i].owner_cpu, (int)traces[i].pre_state);
    }
#endif
}

void timer_init()
{
    jiffies = 0;
    init_timer(&timer_list_head, NULL, NULL, -1UL);
    register_softirq(0, &do_timer, NULL);
}

void add_timer(timer_t * timer)
{
    uint64_t flags = spin_lock_irqsave(&timer_lock);
    timer_insert_locked(timer);
    spin_unlock_irqrestore(&timer_lock, flags);
}

void timer_rearm_if_idle(timer_t *timer, uint64_t delay_ticks)
{
    if (!timer)
        return;

    for (;;) {
        uint64_t flags = spin_lock_irqsave(&timer_lock);
        if (timer->active) {
            spin_unlock_irqrestore(&timer_lock, flags);
            return;
        }
        if (timer->running) {
            spin_unlock_irqrestore(&timer_lock, flags);
            arch_cpu_pause();
            continue;
        }
        timer->expire_jiffies = jiffies + delay_ticks;
        timer_insert_locked(timer);
        spin_unlock_irqrestore(&timer_lock, flags);
        return;
    }
}

void timer_mod(struct timer *timer, uint64_t delay_ticks)
{
    if (!timer)
        return;

    uint64_t flags = spin_lock_irqsave(&timer_lock);
    timer_remove_locked(timer);
    uint64_t cur = jiffies;
    timer->expire_jiffies = (delay_ticks <= UINT64_MAX - cur)
        ? (cur + delay_ticks)
        : UINT64_MAX;
    timer_insert_locked(timer);
    spin_unlock_irqrestore(&timer_lock, flags);
}

void del_timer(timer_t * timer)
{
    uint64_t flags = spin_lock_irqsave(&timer_lock);
    // Guard against double-removal: do_timer() removes the entry via
    // timer_remove_locked() before invoking the callback, so a later del_timer()
    // on an already-fired timer would corrupt the list.
    timer_remove_locked(timer);
    spin_unlock_irqrestore(&timer_lock, flags);
}

void del_timer_sync(timer_t *timer)
{
    if (!timer) return;

    del_timer(timer);
    for (;;) {
        uint64_t flags = spin_lock_irqsave(&timer_lock);
        int running = timer->running;
        spin_unlock_irqrestore(&timer_lock, flags);
        if (!running)
            break;
        /* x86_64 `pause` instruction: power-saving + inter-thread
         * politeness hint in spin loops. aarch64 maps to `yield`
         * (a v8.0-A hint; same semantic family — give up the
         * current execution slice in a spin). arch_cpu_pause() is
         * declared in <arch/cpu.h> with the right asm hint per
         * architecture (see kernel/include/arch/cpu.h). */
        arch_cpu_pause();
    }
}

void destroy_timer(timer_t *timer)
{
    if (!timer) return;

    del_timer_sync(timer);
    free(timer);
}

int timer_has_expired(uint64_t now)
{
    if (list_is_empty(&timer_list_head.list)) return 0;
    timer_t *first = container_of(list_next(&timer_list_head.list), timer_t, list);
    return first->expire_jiffies <= now;
}

void timer_tick_advance_jiffies(void)
{
    uint64_t flags = spin_lock_irqsave(&timer_lock);
    jiffies++;
    spin_unlock_irqrestore(&timer_lock, flags);
}

void timer_tick_check_sirq(void)
{
    uint64_t flags = spin_lock_irqsave(&timer_lock);
    int expired = timer_has_expired(jiffies);
    spin_unlock_irqrestore(&timer_lock, flags);
    if (expired)
        set_softirq_status(TIMER_SIRQ);
}

int itimer_real_set(struct task_struct *t, uint64_t delay_ns, uint64_t interval_ns,
                    uint64_t *old_ns, uint64_t *old_interval_ns)
{
    if (!t)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&timer_lock);
    uint64_t now_ns = arch_clocksource_read_ns();
    uint64_t ticks = 0;
    uint64_t cur_jiffies = jiffies;

    if (delay_ns > 0) {
        if (!itimer_delay_representable(now_ns, delay_ns)) {
            spin_unlock_irqrestore(&timer_lock, flags);
            return -EINVAL;
        }
        ticks = itimer_ns_to_ticks_ceil(delay_ns);
        if (ticks > UINT64_MAX - cur_jiffies) {
            spin_unlock_irqrestore(&timer_lock, flags);
            return -EINVAL;
        }
    }

    if (old_ns)
        *old_ns = itimer_remaining_ns(t->it_real.active != 0, now_ns,
                                      t->it_real_deadline_ns);
    if (old_interval_ns)
        *old_interval_ns = t->it_real_interval_ns;

    timer_remove_locked(&t->it_real);

    if (delay_ns == 0) {
        t->it_real_deadline_ns = 0;
        t->it_real_interval_ns = 0;
    } else {
        t->it_real_deadline_ns = now_ns + delay_ns;
        t->it_real_interval_ns = interval_ns;
        t->it_real.type = TIMER_TYPE_ITIMER_REAL;
        t->it_real.data = t;
        t->it_real.func = NULL;
        t->it_real.running = 0;
        t->it_real.expire_jiffies = cur_jiffies + ticks;
        timer_insert_locked(&t->it_real);
    }

    spin_unlock_irqrestore(&timer_lock, flags);
    return 0;
}

void itimer_real_get(struct task_struct *t, uint64_t *remaining_ns,
                     uint64_t *interval_ns)
{
    if (!t) {
        if (remaining_ns)
            *remaining_ns = 0;
        if (interval_ns)
            *interval_ns = 0;
        return;
    }

    uint64_t flags = spin_lock_irqsave(&timer_lock);
    uint64_t now_ns = arch_clocksource_read_ns();
    if (remaining_ns)
        *remaining_ns = itimer_remaining_ns(t->it_real.active != 0, now_ns,
                                            t->it_real_deadline_ns);
    if (interval_ns)
        *interval_ns = t->it_real_interval_ns;
    spin_unlock_irqrestore(&timer_lock, flags);
}

void itimer_real_disarm(struct task_struct *t)
{
    if (!t)
        return;
    uint64_t flags = spin_lock_irqsave(&timer_lock);
    timer_remove_locked(&t->it_real);
    t->it_real_deadline_ns = 0;
    t->it_real_interval_ns = 0;
    spin_unlock_irqrestore(&timer_lock, flags);
}

#include <subsys/subsys.h>
// Register this driver into the platform's subsystem table. The
// _register function is collected by arch_register_subsys() at boot via
// the .subsys_init linker section; it calls register_subsys() to queue
// the init wrapper for subsys_init_phase() to run later. The split
// (register vs init) ensures each driver's init runs ONCE — at the
// right phase — and never during the .subsys_init pass (which would
// race init order with sibling drivers).
static int _timer_init_wrapper(void)
{
    timer_init();
    return 0;
}
static int _timer_register(void)
{
    return register_subsys("timer", _timer_init_wrapper,
                           SUBSYS_PHASE_4, 0);
}
SUBSYS_INITCALL(_timer_register);
