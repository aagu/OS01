/* Host override of arch/percpu.h for the event-trace cases: the kernel
 * accessor reads %gs:0 / TPIDR_EL1, the host test answers from a
 * thread-local pointer it controls (arch_this_cpu_ptr in test_event_trace.c). */
#pragma once
void *arch_this_cpu_ptr(void);
