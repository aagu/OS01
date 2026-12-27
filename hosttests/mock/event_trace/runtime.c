/* Hardware CPU context replacement for the event-trace cases; the
 * production percpu layout is retained.  Compiled with the kernel include
 * paths, unlike the case TU (see runtime.h). */
#include <percpu/percpu.h>

#include "runtime.h"

static percpu_t evt_cpus[EVT_MAX_CPUS];
static _Thread_local percpu_t *evt_cur;
static uint32_t evt_calls;

uint32_t num_cpus = EVT_MAX_CPUS;

void *arch_this_cpu_ptr(void)
{
    evt_calls++;
    return evt_cur;
}

void evt_cpu_reset(void)
{
    for (uint32_t i = 0; i < EVT_MAX_CPUS; i++) {
        evt_cpus[i].cpu_id = i;
        evt_cpus[i].online = 1;
    }
    evt_cur = &evt_cpus[0];
    evt_calls = 0;
}

void evt_cpu_select(int id)
{
    evt_cur = (id < 0) ? NULL : &evt_cpus[id];
}

void evt_cpu_set(int id, uint32_t cpu_id, uint32_t online)
{
    evt_cpus[id].cpu_id = cpu_id;
    evt_cpus[id].online = online;
}

void evt_set_num_cpus(uint32_t n)
{
    num_cpus = n;
}

uint32_t evt_this_cpu_calls(void)
{
    return evt_calls;
}
