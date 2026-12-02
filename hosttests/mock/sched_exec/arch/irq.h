#ifndef _ARCH_IRQ_H
#define _ARCH_IRQ_H

/*
 * Recording <arch/irq.h> mock for test_sched_exec.
 * Tracks the simulated local IRQ enable state across save / enable / restore.
 */
#include <stdbool.h>
#include <stdint.h>

typedef uint64_t arch_irq_state_t;

extern bool g_sched_exec_irq_enabled;

static inline bool mock_irq_state(void)
{
    return g_sched_exec_irq_enabled;
}

static inline void mock_set_irq_state(bool enabled)
{
    g_sched_exec_irq_enabled = enabled;
}

static inline void arch_local_irq_enable(void)
{
    g_sched_exec_irq_enabled = true;
}

static inline void arch_local_irq_disable(void)
{
    g_sched_exec_irq_enabled = false;
}

static inline arch_irq_state_t arch_local_irq_save(void)
{
    arch_irq_state_t prev = g_sched_exec_irq_enabled ? 1ULL : 0ULL;
    g_sched_exec_irq_enabled = false;
    return prev;
}

static inline void arch_local_irq_restore(arch_irq_state_t flags)
{
    g_sched_exec_irq_enabled = (flags != 0ULL);
}

#endif /* _ARCH_IRQ_H */
