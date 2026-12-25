/* kernel/selftest/boot_late.c — late boot selftests for x86_64.
 *
 * Part of BOOT-5 scheduler and services decoupling; TEST-3 M7 migrates
 * late case dispatch to .ktest_cases (KTEST_PHASE_POST_SMP).
 */

#include <selftest/boot_late.h>

#ifdef OS01_SELFTEST
#include <core/printk.h>
#include <selftest/ktest.h>
#include <selftest/result.h>

extern void sched_boot_probe_create(void);

void selftest_boot_creation_probe(void)
{
    sched_boot_probe_create();
}

void selftest_boot_run_late(void)
{
    const struct ktest_case *cases[32];
    int n = ktest_collect_phase(KTEST_PHASE_POST_SMP, cases, 32);
    for (int i = 0; i < n; i++) {
        if (cases[i]->fn && !(cases[i]->flags & KTEST_FLAG_LATE_HOOK))
            selftest_record_late(cases[i]->id, cases[i]->fn());
    }

    selftest_end_run();
    serial_printk("[selftest] task tests done\n");
}
#endif /* OS01_SELFTEST */
