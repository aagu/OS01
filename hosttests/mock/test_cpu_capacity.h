/* hosttests/mock/test_cpu_capacity.h — host-fixture CPU capacity.
 *
 * The production kernel no longer has a compile-time CPU-count macro:
 * percpu_data and every cpumask are sized from the firmware topology
 * (num_cpus) during boot.  Host fixtures still need a bounded static
 * arena for per-CPU state, so they use a test-owned capacity named
 * TEST_MAX_CPUS — never the retired NR_CPUS macro (the ARCH-10 audit
 * rejects #define NR_CPUS anywhere in production or mock code).
 *
 * 128 covers the 65-core and 128-core dynamic-SMP host cases.  Fixtures
 * that need a different bound may predefine TEST_MAX_CPUS before
 * including this header.
 */
#ifndef OS01_HOSTTEST_CPU_CAPACITY_H
#define OS01_HOSTTEST_CPU_CAPACITY_H

#include <errno.h>
#include <stdint.h>

#ifndef TEST_MAX_CPUS
#define TEST_MAX_CPUS 128u
#endif

/* Publish the fixture's CPU count to the code under test.
 *
 * n == 0 models the pre-publication / empty-topology state and is valid.
 * Fails closed (no state change) when n exceeds the fixture arena, so a
 * test can never advertise a topology larger than the storage it owns.
 * Callers reset their own percpu/cpumask fixtures; this helper only owns
 * the num_cpus publication point. */
static inline int mock_set_num_cpus(uint32_t n)
{
    extern uint32_t num_cpus;

    if (n > TEST_MAX_CPUS)
        return -EINVAL;
    num_cpus = n;
    return 0;
}

#endif /* OS01_HOSTTEST_CPU_CAPACITY_H */
