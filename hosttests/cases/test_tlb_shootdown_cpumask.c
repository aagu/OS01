/* @os01-test
 * id: test_tlb_shootdown_cpumask
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: tlb-shootdown-cpumask
 * scenarios: [memory.tlb.cpumask]
 */
#include "test_framework.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <lib/cpumask.h>
#include <memory/tlb.h>
#include <arch/aarch64/smp_boot_core.h>
#include "../mock/test_cpu_capacity.h"

/* ── Production environment doubles ── */
percpu_t percpu_data[TEST_MAX_CPUS];
uint32_t num_cpus = 1;
uint64_t tlb_mock_cycles = 0;
uint32_t tlb_mock_local_flushes = 0;

static uint32_t last_ipi_vector = 0;
static uint32_t ipi_calls = 0;
static uint64_t ipi_target_words[4];

void *kzalloc(size_t sz) { return calloc(1, sz); }
void *kmalloc(size_t sz) { return malloc(sz); }
void kfree(void *p) { free(p); }

void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask)
{
    ipi_calls++;
    last_ipi_vector = vector;
    memset(ipi_target_words, 0, sizeof(ipi_target_words));
    if (target_mask && target_mask->bits) {
        size_t nw = cpumask_word_count();
        if (nw > 4) nw = 4;
        for (size_t w = 0; w < nw; w++) {
            ipi_target_words[w] = target_mask->bits[w];
            /* Simulate immediate remote ACK on targeted CPUs */
            for (uint32_t b = 0; b < 64; b++) {
                uint32_t cpu = (uint32_t)(w * 64u + b);
                if (cpu < num_cpus && (target_mask->bits[w] & (1ULL << b))) {
                    __atomic_fetch_add(&percpu_data[cpu].tlb_ack_gen, 1,
                                       __ATOMIC_RELEASE);
                }
            }
        }
    }
}

void tlb_shootdown_panic(const char *reason)
{
    fprintf(stderr, "unexpected tlb_shootdown_panic: %s\n", reason ? reason : "");
    abort();
}

/* Mock PSCI ops for 65-CPU smp_boot_run */
struct mock_psci_ctx {
    uint64_t ticks;
    uint32_t ack[128];
};

static uint64_t mock_counter(void *ctx)
{
    return ((struct mock_psci_ctx *)ctx)->ticks;
}

static int32_t mock_cpu_on(void *ctx, uint64_t mpidr, uint64_t entry, uint64_t id)
{
    (void)mpidr;
    (void)entry;
    struct mock_psci_ctx *c = (struct mock_psci_ctx *)ctx;
    if (id < 128)
        c->ack[id] = 1;
    return 0;
}

static uint32_t mock_online_acquire(void *ctx, uint32_t id)
{
    return ((struct mock_psci_ctx *)ctx)->ack[id];
}

static void mock_command_release(void *ctx, uint32_t id, uint32_t cmd)
{
    (void)ctx; (void)id; (void)cmd;
}

static void mock_relax(void *ctx)
{
    ((struct mock_psci_ctx *)ctx)->ticks++;
}

static void reset_tlb_env(uint32_t ncpus)
{
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++)
        percpu_data[i].cpu_id = i;
    assert_eq(0, mock_set_num_cpus(ncpus));
    tlb_mock_cycles = 0;
    tlb_mock_local_flushes = 0;
    ipi_calls = 0;
    last_ipi_vector = 0;
    memset(ipi_target_words, 0, sizeof(ipi_target_words));
}

static void test_pre_init_tlb_shootdown_local_only(void)
{
    reset_tlb_env(65);
    percpu_data[0].online = 1;
    percpu_data[64].online = 1;
    percpu_data[64].ipi_ready = 1;

    /* Before tlb_shootdown_init(): must only flush local TLB + bump local ack_gen */
    tlb_shootdown();
    assert_eq(1, (long)tlb_mock_local_flushes);
    assert_eq(1, (long)percpu_data[0].tlb_ack_gen);
    assert_eq(0, (long)ipi_calls);
}

static void test_smp_boot_65_and_tlb_shootdown_cpu64(void)
{
    reset_tlb_env(65);
    assert_eq(0, tlb_shootdown_init(65));

    /* 1. 65-CPU smp_boot_run with explicit-length topology view */
    uint64_t mpidrs[65];
    for (uint32_t i = 0; i < 65; i++)
        mpidrs[i] = i;
    struct smp_boot_topology_view topo = { .mpidr = mpidrs, .cpu_count = 65 };

    int32_t psci_rc[65];
    enum smp_failure failure[65];
    struct smp_boot_result res = {0};
    assert_eq(0, cpumask_alloc_n(&res.online_mask, 65));
    res.psci_rc = psci_rc;
    res.failure = failure;

    struct mock_psci_ctx pctx;
    memset(&pctx, 0, sizeof(pctx));
    struct smp_boot_ops ops = {
        .ctx = &pctx,
        .counter = mock_counter,
        .cpu_on = mock_cpu_on,
        .online_acquire = mock_online_acquire,
        .command_release = mock_command_release,
        .relax = mock_relax,
    };

    int rc = smp_boot_run(&topo, 0x40080000ULL, 62500000ULL, &ops, &res);
    assert_eq(0, rc);
    assert_eq(65, (long)res.requested);
    assert_eq(65, (long)res.online);
    assert_true(cpumask_test(0, &res.online_mask));
    assert_true(cpumask_test(64, &res.online_mask));

    /* Simulate frozen accepted snapshot publish via cpumask_copy */
    cpumask_t frozen = {0};
    assert_eq(0, cpumask_alloc_n(&frozen, 65));
    cpumask_copy(&frozen, &res.online_mask);
    assert_true(cpumask_test(64, &frozen));

    /* 2. tlb_shootdown selects CPU 64 and waits on tlb_ack_gen */
    percpu_data[0].online = 1;
    percpu_data[0].ipi_ready = 1;
    percpu_data[64].online = 1;
    percpu_data[64].ipi_ready = 1;
    percpu_data[64].tlb_ack_gen = 41;

    tlb_shootdown();
    assert_eq(1, (long)ipi_calls);
    assert_eq(IPI_VECTOR_TLB, (long)last_ipi_vector);
    assert_true((ipi_target_words[1] & 1ULL) != 0ULL); /* bit 64 */
    assert_eq(42, (long)percpu_data[64].tlb_ack_gen);

    cpumask_free(&frozen);
    cpumask_free(&res.online_mask);
}

static void test_smp_boot_128_and_tlb_shootdown_cpu127(void)
{
    reset_tlb_env(128);
    assert_eq(0, tlb_shootdown_init(128));

    uint64_t mpidrs[128];
    for (uint32_t i = 0; i < 128; i++)
        mpidrs[i] = (uint64_t)i;
    struct smp_boot_topology_view topo = { .mpidr = mpidrs, .cpu_count = 128 };
    struct mock_psci_ctx pctx;
    memset(&pctx, 0, sizeof(pctx));
    struct smp_boot_ops ops = {
        .ctx = &pctx,
        .counter = mock_counter,
        .cpu_on = mock_cpu_on,
        .online_acquire = mock_online_acquire,
        .command_release = mock_command_release,
        .relax = mock_relax,
    };
    int32_t psci_rc[128];
    enum smp_failure failure[128];
    struct smp_boot_result res = {
        .psci_rc = psci_rc,
        .failure = failure,
    };
    assert_eq(0, cpumask_alloc_n(&res.online_mask, 128));

    int rc = smp_boot_run(&topo, 0x40080000ULL, 62500000ULL, &ops, &res);
    assert_eq(0, rc);
    assert_eq(128, (long)res.requested);
    assert_eq(128, (long)res.online);
    assert_true(cpumask_test(127, &res.online_mask));

    percpu_data[0].online = 1;
    percpu_data[0].ipi_ready = 1;
    percpu_data[127].online = 1;
    percpu_data[127].ipi_ready = 1;
    percpu_data[127].tlb_ack_gen = 99;

    tlb_shootdown();
    assert_eq(1, (long)ipi_calls);
    assert_eq(IPI_VECTOR_TLB, (long)last_ipi_vector);
    assert_true((ipi_target_words[1] & (1ULL << 63)) != 0ULL); /* bit 127 */
    assert_eq(100, (long)percpu_data[127].tlb_ack_gen);

    cpumask_free(&res.online_mask);
}

HOST_CASE(tlb_shootdown_cpumask, test_pre_init_tlb_shootdown_local_only, NULL, test_pre_init_tlb_shootdown_local_only, NULL);
HOST_CASE(tlb_shootdown_cpumask, test_smp_boot_65_and_tlb_shootdown_cpu64, NULL, test_smp_boot_65_and_tlb_shootdown_cpu64, NULL);
HOST_CASE(tlb_shootdown_cpumask, test_smp_boot_128_and_tlb_shootdown_cpu127, NULL, test_smp_boot_128_and_tlb_shootdown_cpu127, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
