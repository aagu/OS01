#ifndef TEST_PMM_BOOT_PERCPU_H
#define TEST_PMM_BOOT_PERCPU_H
#include <stdint.h>
/* Boot-only test: runtime slab locking/per-CPU paths are discarded at link.
 * P3 (remove-nr-cpus): slab.c's recursive lock depth lives in percpu_t
 * (slab_lock_depth), so the shadow struct must carry it to compile. */
#define NR_CPUS 1
extern struct test_percpu {
    int online;
    uint32_t slab_lock_depth;
} percpu_data[NR_CPUS];
static inline uint32_t cpu_id(void) { return 0; }
#endif
