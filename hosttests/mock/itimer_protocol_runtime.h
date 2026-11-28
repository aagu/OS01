#ifndef ITIMER_PROTOCOL_RUNTIME_H
#define ITIMER_PROTOCOL_RUNTIME_H

/* Override arch/percpu.h on host so tick.c does not read %gs:0. */
#define _ARCH_PERCPU_H
void *arch_this_cpu_ptr(void);

#endif
