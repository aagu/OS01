#ifndef _KERNEL_LIB_CPUMASK_H
#define _KERNEL_LIB_CPUMASK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern uint32_t num_cpus;

typedef struct cpumask {
    uint64_t *bits;
    /* Allocated CPU capacity set by cpumask_alloc_n()/cpumask_alloc().
     * 0 preserves compatibility with static/stack-backed masks initialized
     * with only `.bits`, which fall back to global `num_cpus`. */
    uint32_t capacity;
} cpumask_t;

static inline uint32_t cpumask_capacity(const cpumask_t *m)
{
    if (!m) {
        return 0U;
    }
    return (m->capacity != 0U) ? m->capacity : num_cpus;
}

size_t cpumask_word_count_n(uint32_t ncpus);
size_t cpumask_word_count(void);

int cpumask_alloc_n(cpumask_t *m, uint32_t ncpus);
int cpumask_alloc(cpumask_t *m);
void cpumask_free(cpumask_t *m);

void cpumask_zero(cpumask_t *m);
void cpumask_set_all(cpumask_t *m);
void cpumask_copy(cpumask_t *dst, const cpumask_t *src);
bool cpumask_equal(const cpumask_t *a, const cpumask_t *b);

void cpumask_set(uint32_t cpu, cpumask_t *m);
void cpumask_clear(uint32_t cpu, cpumask_t *m);
bool cpumask_test(uint32_t cpu, const cpumask_t *m);

uint32_t cpumask_first(const cpumask_t *m);
uint32_t cpumask_next(uint32_t cpu, const cpumask_t *m);
bool cpumask_empty(const cpumask_t *m);

#define for_each_cpu(cpu, mask)                                             \
    for ((cpu) = cpumask_first((mask)); (cpu) < cpumask_capacity((mask));   \
         (cpu) = cpumask_next((cpu), (mask)))

#endif /* _KERNEL_LIB_CPUMASK_H */
