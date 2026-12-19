#include <selftest/boot_contract_fixture.h>
#include <selftest/ktest.h>
#include <subsys/subsys.h>
#include <log/log.h>

static const char *const boot4_reverse_reqs[] = {"boot4-producer"};
static const char *const boot4_missing_reqs[] = {"boot4-absent"};
static const char *const boot4_cycle_cons_reqs[] = {"boot4-producer"};
static const char *const boot4_cycle_prod_reqs[] = {"boot4-consumer"};

static int boot4_reverse_consumer_init(void)
{
    int ready = (subsys_require_ready("boot4-producer") == 0) ? 1 : 0;
    log_info("[boot-4-test] callback=consumer dependency_status=%d\n", ready);
    return 0;
}

static int boot4_noop_producer_init(void)
{
    log_info("[boot-4-test] callback=producer\n");
    return 0;
}

static int boot4_noop_init(void)
{
    return 0;
}

void boot4_test_register(void)
{
    if (KTEST_FAILPOINT("boot.contract.reverse")
#if defined(BOOT_CONTRACT_CASE_REVERSE)
        || 1
#endif
    ) {
        log_info("[boot-4-test] variant=boot-contract-reverse\n");
        register_subsys_deps("boot4-consumer", boot4_reverse_consumer_init,
                             SUBSYS_PHASE_DEVICE_IRQ, 0,
                             boot4_reverse_reqs, 1);
        register_subsys("boot4-producer", boot4_noop_producer_init,
                        SUBSYS_PHASE_DEVICE_IRQ, 0);
        return;
    }

    if (KTEST_FAILPOINT("boot.contract.missing")
#if defined(BOOT_CONTRACT_CASE_MISSING)
        || 1
#endif
    ) {
        log_info("[boot-4-test] variant=boot-contract-missing\n");
        register_subsys_deps("boot4-consumer", boot4_noop_init,
                             SUBSYS_PHASE_DEVICE_IRQ, 0,
                             boot4_missing_reqs, 1);
        return;
    }

    if (KTEST_FAILPOINT("boot.contract.cycle")
#if defined(BOOT_CONTRACT_CASE_CYCLE)
        || 1
#endif
    ) {
        log_info("[boot-4-test] variant=boot-contract-cycle\n");
        register_subsys_deps("boot4-consumer", boot4_noop_init,
                             SUBSYS_PHASE_DEVICE_IRQ, 0,
                             boot4_cycle_cons_reqs, 1);
        register_subsys_deps("boot4-producer", boot4_noop_init,
                             SUBSYS_PHASE_DEVICE_IRQ, 0,
                             boot4_cycle_prod_reqs, 1);
        return;
    }
}
