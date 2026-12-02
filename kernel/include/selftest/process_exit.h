#ifndef KERNEL_SELFTEST_PROCESS_EXIT_H
#define KERNEL_SELFTEST_PROCESS_EXIT_H

#include <stdint.h>

/* Spawn a user test task parented to BSP idle with PF_PROCESS | PF_KERNEL_WAIT
 * so BSP idle selftest drivers can poll/reap it with do_waitpid(..., WNOHANG).
 * Callable only when current == percpu_data[0].idle; cpu == -1 selects a CPU
 * via normal spawn rules, whereas cpu >= 0 requires a ready CPU and pins both
 * initial placement and pre-publish allowed_cpus to that CPU. */
int64_t x86_spawn_waitable_selftest(const char *path, const char *const *argv,
                                    int cpu);

#endif /* KERNEL_SELFTEST_PROCESS_EXIT_H */
