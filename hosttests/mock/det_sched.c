#define _XOPEN_SOURCE 700
#include "det_sched.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

typedef enum {
    DET_FIBER_UNUSED   = 0,
    DET_FIBER_RUNNABLE = 1,
    DET_FIBER_SLEEPING = 2,
    DET_FIBER_SPINNING = 3,
    DET_FIBER_DONE     = 4,
} det_fiber_state_t;

typedef struct det_fiber {
    _Alignas(16) uint8_t stack[DET_STACK_SIZE];
    ucontext_t           uctx;
    det_fiber_state_t    state;
    const void          *spin_target;
    bool                 irq_enabled;
    lockdep_ctx_t        lockdep_ctx;
    void                *task_obj;
    det_fiber_fn_t       entry;
    void                *arg;
    bool                 wake_pending;
} det_fiber_t;

typedef struct det_trace_ev {
    int         fiber;
    const char *tag;
} det_trace_ev_t;

typedef enum {
    DET_MODE_SCRIPT = 0,
    DET_MODE_DFS    = 1,
    DET_MODE_RANDOM = 2,
} det_mode_t;

#define DET_DFS_MAX_POINTS 64

typedef struct det_sched_state {
    ucontext_t         main_ctx;
    det_fiber_t        fibers[DET_MAX_FIBERS];
    int                num_fibers;
    int                cur_fiber;
    bool               in_fiber;

    det_mode_t         mode;
    det_script_rule_t *rules;
    size_t             num_rules;

    /* DFS replay decision prefix */
    int                dfs_point_idx;
    int                dfs_prefix_len;
    int                dfs_prefix_choice[DET_DFS_MAX_POINTS];
    int                dfs_discovered_choices[DET_DFS_MAX_POINTS];
    int                dfs_discovered_fiber[DET_DFS_MAX_POINTS];
    int                dfs_max_point_seen;

    /* Random PRNG */
    uint64_t           rng_state;

    /* Diagnostics & hooks */
    det_timer_poll_fn_t timer_poll;
    lockdep_ctx_t       timer_lockdep_ctx;
    void (*switch_hook)(void *task_obj);
    bool                allow_lockdep_violations;
    int                 steps;
    det_trace_ev_t      trace[DET_TRACE_MAX];
    int                 trace_len;
    int                 last_runs;
} det_sched_state_t;

static det_sched_state_t g_det;

static uint64_t splitmix64_next(uint64_t *state)
{
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static void trace_push(int fiber, const char *tag)
{
    if (g_det.trace_len < DET_TRACE_MAX) {
        g_det.trace[g_det.trace_len].fiber = fiber;
        g_det.trace[g_det.trace_len].tag = tag ? tag : "";
        g_det.trace_len++;
    }
}

static void fiber_trampoline(void)
{
    int id = g_det.cur_fiber;
    det_fiber_t *f = &g_det.fibers[id];
    f->entry(f->arg);
    f->state = DET_FIBER_DONE;
    g_det.in_fiber = false;
    swapcontext(&f->uctx, &g_det.main_ctx);
}

int det_sched_add_fiber(det_fiber_fn_t fn, void *arg, void *task_obj)
{
    if (g_det.num_fibers >= DET_MAX_FIBERS) {
        return -1;
    }
    int id = g_det.num_fibers++;
    det_fiber_t *f = &g_det.fibers[id];
    memset(&f->lockdep_ctx, 0, sizeof(f->lockdep_ctx));
    f->lockdep_ctx.in_use = 1;
    f->lockdep_ctx.ctx_key = (uint64_t)(id + 1);
    f->state = DET_FIBER_RUNNABLE;
    f->spin_target = NULL;
    f->irq_enabled = true;
    f->wake_pending = false; /* slot reuse must not inherit a stale wake */
    f->task_obj = task_obj;
    f->entry = fn;
    f->arg = arg;

    getcontext(&f->uctx);
    f->uctx.uc_stack.ss_sp = f->stack;
    f->uctx.uc_stack.ss_size = DET_STACK_SIZE;
    f->uctx.uc_link = &g_det.main_ctx;
    makecontext(&f->uctx, fiber_trampoline, 0);
    return id;
}

void det_sched_set_timer_poll(det_timer_poll_fn_t fn)
{
    g_det.timer_poll = fn;
}

void det_sched_set_switch_hook(void (*fn)(void *task_obj))
{
    g_det.switch_hook = fn;
}

void det_sched_set_allow_lockdep_violations(bool allow)
{
    g_det.allow_lockdep_violations = allow;
}

void *det_sched_current_task(void)
{
    if (g_det.cur_fiber >= 0 && g_det.cur_fiber < g_det.num_fibers) {
        return g_det.fibers[g_det.cur_fiber].task_obj;
    }
    return NULL;
}

int det_sched_current_id(void)
{
    return g_det.cur_fiber;
}

static void yield_to_scheduler(const char *tag)
{
    if (!g_det.in_fiber) {
        return;
    }
    int id = g_det.cur_fiber;
    trace_push(id, tag);
    g_det.in_fiber = false;
    swapcontext(&g_det.fibers[id].uctx, &g_det.main_ctx);
}

void det_sched_sleep(void)
{
    if (!g_det.in_fiber) {
        return;
    }
    if (g_det.fibers[g_det.cur_fiber].wake_pending) {
        g_det.fibers[g_det.cur_fiber].wake_pending = false;
        return;
    }
    g_det.fibers[g_det.cur_fiber].state = DET_FIBER_SLEEPING;
    yield_to_scheduler("sleep");
}

void det_sched_yield(void)
{
    yield_to_scheduler("yield");
}

void det_sched_wake(void *task_obj)
{
    if (!task_obj) {
        return;
    }
    for (int i = 0; i < g_det.num_fibers; i++) {
        if (g_det.fibers[i].task_obj == task_obj) {
            if (g_det.fibers[i].state == DET_FIBER_SLEEPING) {
                g_det.fibers[i].state = DET_FIBER_RUNNABLE;
            } else if (g_det.fibers[i].state == DET_FIBER_RUNNABLE) {
                g_det.fibers[i].wake_pending = true;
            }
            return;
        }
    }
}

void det_sched_spin_yield(const void *lock)
{
    if (!g_det.in_fiber) {
        return;
    }
    det_fiber_t *f = &g_det.fibers[g_det.cur_fiber];
    f->state = DET_FIBER_SPINNING;
    f->spin_target = lock;
    yield_to_scheduler("spin_yield");
}

bool det_sched_irqs_disabled(void)
{
    if (g_det.cur_fiber >= 0 && g_det.cur_fiber < g_det.num_fibers) {
        return !g_det.fibers[g_det.cur_fiber].irq_enabled;
    }
    return false;
}

void det_sched_irq_enable(void)
{
    if (g_det.cur_fiber >= 0 && g_det.cur_fiber < g_det.num_fibers) {
        g_det.fibers[g_det.cur_fiber].irq_enabled = true;
    }
}

void det_sched_irq_disable(void)
{
    if (g_det.cur_fiber >= 0 && g_det.cur_fiber < g_det.num_fibers) {
        g_det.fibers[g_det.cur_fiber].irq_enabled = false;
    }
}

uint64_t det_sched_irq_save(void)
{
    if (g_det.cur_fiber >= 0 && g_det.cur_fiber < g_det.num_fibers) {
        uint64_t prev = g_det.fibers[g_det.cur_fiber].irq_enabled ? 1ULL : 0ULL;
        g_det.fibers[g_det.cur_fiber].irq_enabled = false;
        return prev;
    }
    return 1ULL;
}

void det_sched_irq_restore(uint64_t flags)
{
    if (g_det.cur_fiber >= 0 && g_det.cur_fiber < g_det.num_fibers) {
        g_det.fibers[g_det.cur_fiber].irq_enabled = (flags != 0);
    }
}

static void refresh_spinning_fibers(void)
{
    for (int i = 0; i < g_det.num_fibers; i++) {
        det_fiber_t *f = &g_det.fibers[i];
        if (f->state == DET_FIBER_SPINNING && f->spin_target != NULL) {
            /* Ticket spinlock_T is unlocked when owner == next (low32 == high32). */
            uint64_t v = __atomic_load_n(
                (const uint64_t *)f->spin_target,
                __ATOMIC_ACQUIRE);
            if ((uint32_t)v == (uint32_t)(v >> 32)) {
                f->state = DET_FIBER_RUNNABLE;
                f->spin_target = NULL;
            }
        }
    }
}

static int find_next_runnable(int preferred)
{
    if (preferred >= 0 && preferred < g_det.num_fibers &&
        g_det.fibers[preferred].state == DET_FIBER_RUNNABLE) {
        return preferred;
    }
    for (int off = 1; off <= g_det.num_fibers; off++) {
        int idx = (g_det.cur_fiber + off) % g_det.num_fibers;
        if (g_det.fibers[idx].state == DET_FIBER_RUNNABLE) {
            return idx;
        }
    }
    return -1;
}

static int g_pending_next_fiber = -1;

void conc_sched_point(const char *tag, const char *file, int line)
{
    (void)file;
    (void)line;
    if (!g_det.in_fiber) {
        return;
    }
    refresh_spinning_fibers();
    int cur = g_det.cur_fiber;
    int target = cur;

    if (g_det.mode == DET_MODE_SCRIPT) {
        for (size_t i = 0; i < g_det.num_rules; i++) {
            det_script_rule_t *r = &g_det.rules[i];
            if ((r->from_fiber < 0 || r->from_fiber == cur) &&
                (r->tag == NULL || (tag && strcmp(r->tag, tag) == 0))) {
                r->_hits++;
                if (r->hit_count == 0 || r->_hits == r->hit_count) {
                    if (r->to_fiber >= 0 && r->to_fiber < g_det.num_fibers &&
                        g_det.fibers[r->to_fiber].state == DET_FIBER_RUNNABLE) {
                        target = r->to_fiber;
                        break;
                    }
                }
            }
        }
    } else if (g_det.mode == DET_MODE_RANDOM) {
        int runnables[DET_MAX_FIBERS];
        int nrun = 0;
        for (int i = 0; i < g_det.num_fibers; i++) {
            if (g_det.fibers[i].state == DET_FIBER_RUNNABLE) {
                runnables[nrun++] = i;
            }
        }
        if (nrun > 1) {
            uint64_t r = splitmix64_next(&g_det.rng_state);
            if ((r & 1ULL) != 0) {
                target = runnables[(r >> 1) % (uint64_t)nrun];
            }
        }
        /* Occasionally tick simulated timers in random mode (only when no fiber holds a spinlock) */
        if (g_det.timer_poll && (splitmix64_next(&g_det.rng_state) & 7ULL) == 0) {
            bool any_lock = false;
            for (int fi = 0; fi < g_det.num_fibers; fi++) {
                if (g_det.fibers[fi].lockdep_ctx.depth > 0) {
                    any_lock = true;
                    break;
                }
            }
            if (!any_lock) {
                memset(&g_det.timer_lockdep_ctx, 0, sizeof(g_det.timer_lockdep_ctx));
                lockdep_host_set_ctx(&g_det.timer_lockdep_ctx);
                g_det.timer_poll();
            }
        }
    } else if (g_det.mode == DET_MODE_DFS) {
        int pt = g_det.dfs_point_idx++;
        if (pt < DET_DFS_MAX_POINTS) {
            if (pt >= g_det.dfs_max_point_seen) {
                g_det.dfs_max_point_seen = pt + 1;
            }
            g_det.dfs_discovered_fiber[pt] = cur;
            int mask = 0;
            for (int i = 0; i < g_det.num_fibers; i++) {
                if (i != cur && g_det.fibers[i].state == DET_FIBER_RUNNABLE) {
                    mask |= (1 << i);
                }
            }
            g_det.dfs_discovered_choices[pt] = mask;
            if (pt < g_det.dfs_prefix_len && g_det.dfs_prefix_choice[pt] >= 0) {
                int cand = g_det.dfs_prefix_choice[pt];
                if (cand < g_det.num_fibers &&
                    g_det.fibers[cand].state == DET_FIBER_RUNNABLE) {
                    target = cand;
                }
            }
        }
    }

    if (target != cur) {
        g_pending_next_fiber = target;
        yield_to_scheduler(tag);
    } else {
        trace_push(cur, tag);
    }
}

static det_err_t run_single_execution(det_setup_fn_t setup_fn, void *ctx,
                                      det_post_check_fn_t post_check_fn)
{
    lockdep_reset();
    g_det.num_fibers = 0;
    g_det.cur_fiber = 0;
    g_det.in_fiber = false;
    g_det.steps = 0;
    g_det.trace_len = 0;
    g_det.dfs_point_idx = 0;
    g_det.dfs_max_point_seen = 0;
    memset(g_det.dfs_discovered_choices, 0, sizeof(g_det.dfs_discovered_choices));
    g_pending_next_fiber = -1;

    if (g_det.mode == DET_MODE_SCRIPT) {
        for (size_t i = 0; i < g_det.num_rules; i++) {
            g_det.rules[i]._hits = 0;
        }
    }

    setup_fn(ctx);

    int next = find_next_runnable(0);
    while (g_det.steps < DET_MAX_STEPS) {
        refresh_spinning_fibers();
        if (g_pending_next_fiber >= 0) {
            next = find_next_runnable(g_pending_next_fiber);
            g_pending_next_fiber = -1;
        } else {
            next = find_next_runnable(g_det.cur_fiber);
        }

        if (next < 0) {
            /* Check if all fibers completed */
            int spinning = 0, sleeping = 0, alive = 0;
            for (int i = 0; i < g_det.num_fibers; i++) {
                if (g_det.fibers[i].state != DET_FIBER_DONE &&
                    g_det.fibers[i].state != DET_FIBER_UNUSED) {
                    alive++;
                    if (g_det.fibers[i].state == DET_FIBER_SPINNING) spinning++;
                    if (g_det.fibers[i].state == DET_FIBER_SLEEPING) sleeping++;
                }
            }
            if (alive == 0) {
                break;
            }
            /* Poll simulated timers once before declaring lost wakeup */
            if (g_det.timer_poll) {
                memset(&g_det.timer_lockdep_ctx, 0, sizeof(g_det.timer_lockdep_ctx));
                lockdep_host_set_ctx(&g_det.timer_lockdep_ctx);
            }
            if (g_det.timer_poll && g_det.timer_poll()) {
                refresh_spinning_fibers();
                next = find_next_runnable(0);
                if (next >= 0) {
                    continue;
                }
            }
            return (spinning > 0) ? DET_ERR_DEADLOCK : DET_ERR_LOST_WAKEUP;
        }

        g_det.steps++;
        g_det.cur_fiber = next;
        g_det.in_fiber = true;
        lockdep_host_set_ctx(&g_det.fibers[next].lockdep_ctx);
        if (g_det.switch_hook) {
            g_det.switch_hook(g_det.fibers[next].task_obj);
        }
        swapcontext(&g_det.main_ctx, &g_det.fibers[next].uctx);
        g_det.in_fiber = false;

        if (!g_det.allow_lockdep_violations && lockdep_violation_count() > 0) {
            return DET_ERR_LOCKDEP_VIOLATION;
        }
    }

    if (g_det.steps >= DET_MAX_STEPS) {
        return DET_ERR_STEP_LIMIT;
    }
    if (!g_det.allow_lockdep_violations && lockdep_violation_count() > 0) {
        return DET_ERR_LOCKDEP_VIOLATION;
    }
    if (post_check_fn && !post_check_fn(ctx)) {
        return DET_ERR_POST_CHECK_FAILED;
    }
    return DET_OK;
}

det_err_t det_sched_run_script(det_setup_fn_t setup_fn, void *ctx,
                               det_script_rule_t *rules, size_t num_rules,
                               det_post_check_fn_t post_check_fn)
{
    g_det.mode = DET_MODE_SCRIPT;
    g_det.rules = rules;
    g_det.num_rules = num_rules;
    g_det.last_runs = 1;
    return run_single_execution(setup_fn, ctx, post_check_fn);
}

static det_err_t dfs_explore(det_setup_fn_t setup_fn, void *ctx,
                             int start_pt, int rem_switches,
                             int *runs_used, int max_runs,
                             det_post_check_fn_t post_check_fn)
{
    if (*runs_used >= max_runs) {
        return DET_OK;
    }
    (*runs_used)++;
    det_err_t err = run_single_execution(setup_fn, ctx, post_check_fn);
    if (err != DET_OK) {
        return err;
    }
    if (rem_switches <= 0) {
        return DET_OK;
    }

    int max_pt = g_det.dfs_max_point_seen;
    int saved_choices[DET_DFS_MAX_POINTS];
    memcpy(saved_choices, g_det.dfs_discovered_choices,
           (size_t)max_pt * sizeof(int));

    for (int pt = start_pt; pt < max_pt && *runs_used < max_runs; pt++) {
        int mask = saved_choices[pt];
        for (int f = 0; f < DET_MAX_FIBERS && *runs_used < max_runs; f++) {
            if (!(mask & (1 << f))) {
                continue;
            }
            int prev_len = g_det.dfs_prefix_len;
            for (int k = prev_len; k < pt; k++) {
                g_det.dfs_prefix_choice[k] = -1;
            }
            g_det.dfs_prefix_choice[pt] = f;
            g_det.dfs_prefix_len = pt + 1;

            err = dfs_explore(setup_fn, ctx, pt + 1, rem_switches - 1,
                              runs_used, max_runs, post_check_fn);
            g_det.dfs_prefix_len = prev_len;
            if (err != DET_OK) {
                return err;
            }
        }
    }
    return DET_OK;
}

det_err_t det_sched_run_dfs(det_setup_fn_t setup_fn, void *ctx,
                            int max_switches, int max_runs,
                            det_post_check_fn_t post_check_fn)
{
    g_det.mode = DET_MODE_DFS;
    g_det.dfs_prefix_len = 0;
    for (int i = 0; i < DET_DFS_MAX_POINTS; i++) {
        g_det.dfs_prefix_choice[i] = -1;
    }
    int runs = 0;
    det_err_t err = dfs_explore(setup_fn, ctx, 0, max_switches,
                                &runs, max_runs > 0 ? max_runs : 256,
                                post_check_fn);
    g_det.last_runs = runs;
    return err;
}

det_err_t det_sched_run_random(det_setup_fn_t setup_fn, void *ctx,
                               uint64_t seed, int iters,
                               det_post_check_fn_t post_check_fn)
{
    g_det.mode = DET_MODE_RANDOM;
    g_det.last_runs = 0;
    for (int i = 0; i < iters; i++) {
        g_det.rng_state = seed ^ ((uint64_t)(i + 1) * 0x9e3779b97f4a7c15ULL);
        g_det.last_runs = i + 1;
        det_err_t err = run_single_execution(setup_fn, ctx, post_check_fn);
        if (err != DET_OK) {
            fprintf(stderr, "[det_sched] random failure: %s seed=0x%llx iter=%d\n",
                    det_err_str(err), (unsigned long long)seed, i);
            det_sched_dump_trace();
            return err;
        }
    }
    return DET_OK;
}

const char *det_err_str(det_err_t err)
{
    switch (err) {
    case DET_OK:                    return "OK";
    case DET_ERR_DEADLOCK:          return "DEADLOCK";
    case DET_ERR_LOST_WAKEUP:       return "LOST_WAKEUP";
    case DET_ERR_LOCKDEP_VIOLATION: return "LOCKDEP_VIOLATION";
    case DET_ERR_STEP_LIMIT:        return "STEP_LIMIT";
    case DET_ERR_POST_CHECK_FAILED: return "POST_CHECK_FAILED";
    default:                        return "UNKNOWN";
    }
}

void det_sched_dump_trace(void)
{
    fprintf(stderr, "[det_sched] trace (%d events):", g_det.trace_len);
    for (int i = 0; i < g_det.trace_len; i++) {
        fprintf(stderr, " [F%d:%s]", g_det.trace[i].fiber, g_det.trace[i].tag);
    }
    fprintf(stderr, "\n");
}

int det_sched_last_runs(void)
{
    return g_det.last_runs;
}
