#ifndef _HOSTTESTS_DET_SCHED_H
#define _HOSTTESTS_DET_SCHED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sync/lockdep.h>

#define DET_MAX_FIBERS     8
#define DET_STACK_SIZE     65536
#define DET_TRACE_MAX      256
#define DET_MAX_STEPS      4096

typedef enum {
    DET_OK                      = 0,
    DET_ERR_DEADLOCK            = 1,
    DET_ERR_LOST_WAKEUP         = 2,
    DET_ERR_LOCKDEP_VIOLATION   = 3,
    DET_ERR_STEP_LIMIT          = 4,
    DET_ERR_POST_CHECK_FAILED   = 5,
} det_err_t;

typedef struct det_script_rule {
    int         from_fiber;  /* -1 = any fiber */
    const char *tag;         /* NULL = any tag */
    int         hit_count;   /* 1-based hit index to fire (0 = every hit) */
    int         to_fiber;    /* target fiber index */
    int         _hits;       /* internal counter, reset per run */
} det_script_rule_t;

typedef void (*det_fiber_fn_t)(void *arg);
typedef void (*det_setup_fn_t)(void *ctx);
typedef bool (*det_post_check_fn_t)(void *ctx);
typedef bool (*det_timer_poll_fn_t)(void);

/* Fiber & lifecycle registration (called inside setup_fn). */
int  det_sched_add_fiber(det_fiber_fn_t fn, void *arg, void *task_obj);
void det_sched_set_timer_poll(det_timer_poll_fn_t fn);
void det_sched_set_switch_hook(void (*fn)(void *task_obj));
void det_sched_set_allow_lockdep_violations(bool allow);

/* Runtime hooks invoked by production kernel TUs under OS01_CONC_TEST. */
void *det_sched_current_task(void);
int   det_sched_current_id(void);
void  det_sched_sleep(void);
void  det_sched_yield(void);
void  det_sched_wake(void *task_obj);
void  det_sched_spin_yield(const void *lock);
void  conc_sched_point(const char *tag, const char *file, int line);

/* Simulated per-fiber IRQ state (used by arch/irq.h and spinlock.h). */
bool     det_sched_irqs_disabled(void);
void     det_sched_irq_enable(void);
void     det_sched_irq_disable(void);
uint64_t det_sched_irq_save(void);
void     det_sched_irq_restore(uint64_t flags);

/* Exploration runners. */
det_err_t det_sched_run_script(det_setup_fn_t setup_fn, void *ctx,
                               det_script_rule_t *rules, size_t num_rules,
                               det_post_check_fn_t post_check_fn);

det_err_t det_sched_run_dfs(det_setup_fn_t setup_fn, void *ctx,
                            int max_switches, int max_runs,
                            det_post_check_fn_t post_check_fn);

det_err_t det_sched_run_random(det_setup_fn_t setup_fn, void *ctx,
                               uint64_t seed, int iters,
                               det_post_check_fn_t post_check_fn);

/* Diagnostics. */
const char *det_err_str(det_err_t err);
void        det_sched_dump_trace(void);
int         det_sched_last_runs(void);

#endif /* _HOSTTESTS_DET_SCHED_H */
