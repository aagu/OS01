#include "itimer_protocol_sync.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

/* Weak cpufreq hook default (kernel/driver/cpufreq.c is not linked here;
 * tick.c / lapic_timer.c call it from the per-CPU tick path). */
__attribute__((weak)) void arch_cpufreq_tick(uint32_t cpu) { (void)cpu; }

struct itimer_sync_thread {
    pthread_t tid;
    itimer_sync_fn fn;
    void *arg;
};

static void *thread_trampoline(void *p)
{
    struct itimer_sync_thread *thr = (struct itimer_sync_thread *)p;
    thr->fn(thr->arg);
    return NULL;
}

struct itimer_sync_thread *itimer_sync_spawn(itimer_sync_fn fn, void *arg)
{
    struct itimer_sync_thread *thr =
        (struct itimer_sync_thread *)calloc(1, sizeof(*thr));
    if (!thr)
        return NULL;
    thr->fn = fn;
    thr->arg = arg;
    if (pthread_create(&thr->tid, NULL, thread_trampoline, thr) != 0) {
        free(thr);
        return NULL;
    }
    return thr;
}

void itimer_sync_join(struct itimer_sync_thread *thr)
{
    if (!thr)
        return;
    pthread_join(thr->tid, NULL);
    free(thr);
}

void itimer_sync_yield_ms(unsigned ms)
{
    usleep(ms * 1000U);
}
