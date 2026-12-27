#ifndef OS01_EVENT_TRACE_RUNTIME_H
#define OS01_EVENT_TRACE_RUNTIME_H

/* Host replacement of the per-CPU hardware context for the event-trace
 * cases (runtime.c keeps the production percpu layout; the case TU is a
 * plain glibc/pthread program and must not include kernel/percpu.h). */

#include <stdint.h>

#define EVT_MAX_CPUS 4u

/* All CPUs online with cpu_id == index, current CPU = 0, counters cleared. */
void evt_cpu_reset(void);
/* Make CPU id the running one; a negative id means "no per-CPU pointer". */
void evt_cpu_select(int id);
void evt_cpu_set(int id, uint32_t cpu_id, uint32_t online);
void evt_set_num_cpus(uint32_t n);
/* Number of arch_this_cpu_ptr() calls since the reset. */
uint32_t evt_this_cpu_calls(void);

#endif
