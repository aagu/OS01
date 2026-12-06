/* kernel/core/boot_contract.c — BOOT-4 stage contract capability checks
 *
 * Implements arch_boot_validate across architectures, verifying common
 * percpu/subsystem/timer invariants at DEVICES, PRE_SMP, and RUNTIME, and
 * delegating register/controller checks to arch_boot_contract_check_base()
 * and arch_boot_contract_check_stage().
 */

#include <arch/boot.h>
#include <percpu/percpu.h>
#include <subsys/subsys.h>
#include <intr/softirq.h>
#include <time/timer.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

static int boot_contract_fail(const char **component, const char *name, int err)
{
    if (component)
        *component = name;
    return err;
}

int arch_boot_validate(enum arch_boot_checkpoint point, const char **component)
{
    if (point != ARCH_BOOT_CHECK_DEVICES &&
        point != ARCH_BOOT_CHECK_PRE_SMP &&
        point != ARCH_BOOT_CHECK_RUNTIME)
        return boot_contract_fail(component, "checkpoint", -EINVAL);

    /* 1. Base validation — arch register pre-check before dereferencing percpu */
    int rc = arch_boot_contract_check_base(component);
    if (rc != 0)
        return rc;

    if (percpu_data[0].self != (uint64_t)&percpu_data[0])
        return boot_contract_fail(component, "percpu_self", -EINVAL);
    if (percpu_data[0].cpu_id != 0)
        return boot_contract_fail(component, "cpu_id", -EINVAL);
    if (__atomic_load_n(&percpu_data[0].online, __ATOMIC_ACQUIRE) != 1)
        return boot_contract_fail(component, "bsp_online", -EINVAL);
    if (num_cpus < 1 || num_cpus > percpu_table_capacity())
        return boot_contract_fail(component, "num_cpus", -EINVAL);

    /* 2. Subsystems and time/softirq invariants */
    if (subsys_status("timer") != 1)
        return boot_contract_fail(component, "timer", -ENODEV);
    if (subsys_status("clocksource") != 1)
        return boot_contract_fail(component, "clocksource", -ENODEV);
    if (softirq_vector[0].action != do_timer)
        return boot_contract_fail(component, "timer_softirq", -EINVAL);

    rc = arch_boot_contract_check_stage(ARCH_BOOT_CHECK_DEVICES, component);
    if (rc != 0 || point == ARCH_BOOT_CHECK_DEVICES)
        return rc;

    /* 3. Pre-SMP invariants */
    rc = arch_boot_contract_check_stage(ARCH_BOOT_CHECK_PRE_SMP, component);
    if (rc != 0 || point == ARCH_BOOT_CHECK_PRE_SMP)
        return rc;

    /* 4. Runtime invariants */
    if (__atomic_load_n(&percpu_data[0].ipi_ready, __ATOMIC_ACQUIRE) != 1)
        return boot_contract_fail(component, "ipi_ready", -EBUSY);

    return arch_boot_contract_check_stage(ARCH_BOOT_CHECK_RUNTIME, component);
}
