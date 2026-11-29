#ifndef KERNEL_SELFTEST_DYNAMIC_SMP_H
#define KERNEL_SELFTEST_DYNAMIC_SMP_H

/* Dynamic-SMP high-core late acceptance (remove-nr-cpus P4 Task 12b,
 * spec §4.1 rows 1-3 on x86_64).
 *
 * The case is registered only when the admitted topology has more than
 * the historical 8-core gate (num_cpus > 8), so it never perturbs the
 * low-core selftest manifests.  It binds a kernel task to the LAST
 * admitted CPU, proves the resched SGI handler ran there, runs one full
 * production TLB shootdown and proves the target's ACK generation
 * advanced, and reads /proc/stat through the real file interface. */

#ifdef __x86_64__
#ifdef OS01_SELFTEST
int test_dynamic_smp_last_cpu(void);
#endif
#endif

#endif /* KERNEL_SELFTEST_DYNAMIC_SMP_H */
