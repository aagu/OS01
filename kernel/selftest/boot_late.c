/* kernel/selftest/boot_late.c — late boot selftests for x86_64.
 *
 * Part of BOOT-5 scheduler and services decoupling.
 */

#include <selftest/boot_late.h>

#ifdef OS01_SELFTEST
#include <core/printk.h>
#include <lib/cpumask.h>          /* num_cpus: conditional late registration */
#include <selftest/dynamic_smp.h>
#include <selftest/result.h>

extern void sched_boot_probe_create(void);
extern int test_kernel_mutex(void);
extern int test_kthread_self_reap(void);
extern int test_sched_boot_probe(void);
extern int test_init_pid(void);
extern int test_fd_refcount(void);
extern int test_bcache_smp_coherence(void);
extern int test_sched_accounting(void);
extern int test_pgrp_signal(void);
extern int test_tty_vintr(void);
extern int test_x86_intr(void);
extern int test_x86_fork_rollback(void);
extern int test_x86_fork_truncate(void);
extern int test_sched_scan_wake(void);
extern int test_exec_retire(void);

void selftest_boot_creation_probe(void)
{
    sched_boot_probe_create();
}

void selftest_boot_run_late(void)
{
    selftest_record_late("kernel_mutex", test_kernel_mutex());
    selftest_record_late("kthread_self_reap", test_kthread_self_reap());
    selftest_record_late("sched_boot_probe", test_sched_boot_probe());
    selftest_record_late("init_pid", test_init_pid());
    selftest_record_late("fd_refcount", test_fd_refcount());
    selftest_record_late("bcache_smp_coherence", test_bcache_smp_coherence());
    selftest_record_late("sched_accounting", test_sched_accounting());
    selftest_record_late("pgrp_signal", test_pgrp_signal());
    selftest_record_late("tty_vintr", test_tty_vintr());
    selftest_record_late("x86_intr", test_x86_intr());
    selftest_record_late("x86_fork_rollback", test_x86_fork_rollback());
    selftest_record_late("exec_retire", test_exec_retire());
    if (num_cpus >= 2U) {
        selftest_record_late("x86_fork_truncate", test_x86_fork_truncate());
        selftest_record_late("sched_scan_wake", test_sched_scan_wake());
    }
    /* P4 Task 12b: registered by selftest_register_builtin_tests() only
     * when the admitted topology exceeds 8 CPUs; record it under the
     * same condition so the declared selection is exact. */
    if (num_cpus > 8U)
        selftest_record_late("dynamic_smp_last_cpu",
                             test_dynamic_smp_last_cpu());

    selftest_end_run();
    serial_printk("[selftest] task tests done\n");
}
#endif /* OS01_SELFTEST */
