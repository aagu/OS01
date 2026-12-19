/* @os01-test
 * id: test_boot_abi_suite
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: boot-abi-suite
 * scenarios: [boot.aarch64.ap_boot_desc, boot.ext.tlv_primitives]
 */
/* ── Aggregated from test_aarch64_boot_desc.c ── */
/* hosttests/cases/test_aarch64_boot_desc.c — remove-nr-cpus P4 Task 10.
 *
 * Behavioural coverage of the low-address AP boot contract
 * (spec §3.4.2), using the PRODUCTION helpers the BSP calls:
 *   - aarch64_ap_boot_desc field offsets/size (assembly ABI);
 *   - aarch64_ap_meta_fits() capacity bounds and the
 *     aarch64_ap_slot_pa()/mpidr-pa/stack-top formulas, with every
 *     derived PA checked against the TTBR0 identity-map bound;
 *   - the aarch64_smp_start_sequence() seam: reservation/publish failure
 *     returns before the runner, so the stubbed CPU_ON counter is zero;
 *   - a 65-core fixture: CPU 64's idle stack is STACK_SIZE aligned and
 *     independently owned, and is admitted only after the gate opens with
 *     the frozen accepted bit set.
 *
 * The parts that cannot be host-linked are the MMIO/asm redistributor
 * and secondary_entry.S paths; they are exercised by the AArch64 QEMU
 * SMP leg (descriptor PA/VA values recorded in the guest serial log).
 */
#include "test_framework.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_percpu.h>
#include <arch/aarch64/ap_sched.h>
#include <arch/aarch64/ap_idle_plan.h>
#include <arch/aarch64/ap_boot_plan.h>

/* aarch64_ap_sched_admitted() reads the runtime CPU count. */
uint32_t num_cpus = 65;
uint32_t percpu_table_capacity(void) { return 65; }

/* ── start-sequence stubs ──────────────────────────────────────── */
static unsigned g_storage_calls, g_publish_calls, g_boot_run_calls,
                g_cpu_on_calls;
static int g_storage_rc, g_publish_rc, g_boot_rc;

static void reset_stubs(void)
{
    g_storage_calls = g_publish_calls = g_boot_run_calls = g_cpu_on_calls = 0;
    g_storage_rc = g_publish_rc = g_boot_rc = 0;
}

static int stub_storage_prepare(uint32_t cpu_count)
{
    (void)cpu_count;
    g_storage_calls++;
    return g_storage_rc;
}

static int stub_publish(void *ctx, uint32_t cpu_count)
{
    (void)ctx;
    (void)cpu_count;
    g_publish_calls++;
    return g_publish_rc;
}

static int stub_boot_run(void *ctx)
{
    (void)ctx;
    g_boot_run_calls++;
    g_cpu_on_calls++;        /* the runner is the only CPU_ON issuer */
    return g_boot_rc;
}

static const struct aarch64_smp_start_ops g_ops = {
    .storage_prepare = stub_storage_prepare,
    .publish = stub_publish,
    .boot_run = stub_boot_run,
};

TEST_FUNC(test_descriptor_offsets_and_production_ranges)
{
    assert_eq(AARCH64_AP_DESC_CPU_COUNT_OFF,
              offsetof(aarch64_ap_boot_desc_t, cpu_count));
    assert_eq(AARCH64_AP_DESC_MPIDR_TABLE_OFF,
              offsetof(aarch64_ap_boot_desc_t, mpidr_table_pa));
    assert_eq(AARCH64_AP_DESC_BOOT_PERCPU_OFF,
              offsetof(aarch64_ap_boot_desc_t, boot_percpu_pa));
    assert_eq(AARCH64_AP_DESC_BOOT_STACKS_OFF,
              offsetof(aarch64_ap_boot_desc_t, boot_stacks_pa));
    assert_eq(AARCH64_AP_DESC_PERCPU_DATA_VA_OFF,
              offsetof(aarch64_ap_boot_desc_t, percpu_data_va));
    assert_eq(AARCH64_AP_DESC_RUNTIME_TTBR1_OFF,
              offsetof(aarch64_ap_boot_desc_t, runtime_ttbr1_pa));
    assert_eq(AARCH64_AP_DESC_SIZE, sizeof(aarch64_ap_boot_desc_t));
    assert_eq(AARCH64_BOOT_PERCPU_SIZE, sizeof(aarch64_boot_percpu_t));

    /* Frame capacity bounds come from the production predicate. */
    assert_true(aarch64_ap_meta_fits(1));
    assert_true(aarch64_ap_meta_fits(65));
    assert_false(aarch64_ap_meta_fits(0));
    assert_false(aarch64_ap_meta_fits(513));   /* 513 stacks > 2 MiB */

    /* Production address formulas. */
    const uint64_t slots_pa = 0x41000000u;
    const uint64_t stacks_pa = slots_pa + AARCH64_AP_META_FRAME_SIZE;
    uint64_t mpidr_pa = aarch64_ap_mpidr_pa(slots_pa, 65);
    uint64_t last_slot_pa = aarch64_ap_slot_pa(slots_pa, 64);
    uint64_t stack_top64 = aarch64_ap_stack_top_pa(stacks_pa, 64);

    assert_eq(slots_pa, aarch64_ap_slot_pa(slots_pa, 0));
    assert_eq(last_slot_pa + AARCH64_BOOT_PERCPU_SIZE, mpidr_pa);
    assert_eq(stacks_pa + 65u * AARCH64_BOOT_STACK_SIZE, stack_top64);
    assert_eq(0, stack_top64 & 0xfffu);

    assert_true(aarch64_ap_identity_range_ok(
        slots_pa, (uint64_t)65u * AARCH64_BOOT_PERCPU_SIZE));
    assert_true(aarch64_ap_identity_range_ok(
        mpidr_pa, (uint64_t)65u * sizeof(uint64_t)));
    assert_true(aarch64_ap_identity_range_ok(
        stacks_pa, (uint64_t)65u * AARCH64_BOOT_STACK_SIZE));

    /* A range crossing the map end is rejected. */
    assert_false(aarch64_ap_identity_range_ok(
        AARCH64_BOOT_MAP_END - 4096u, 8192u));
    assert_false(aarch64_ap_identity_range_ok(
        AARCH64_BOOT_MAP_END + 4096u, 4096u));
}

TEST_FUNC(test_start_sequence_failure_never_reaches_cpu_on)
{
    /* Storage reservation failure: no publication, no runner/CPU_ON. */
    reset_stubs();
    g_storage_rc = -ENOMEM;
    int rc = aarch64_smp_start_sequence(65, &g_ops, NULL);
    assert_eq(-ENOMEM, rc);
    assert_eq(1, g_storage_calls);
    assert_eq(0, g_publish_calls);
    assert_eq(0, g_boot_run_calls);
    assert_eq(0, g_cpu_on_calls);

    /* Publication failure: still no runner/CPU_ON. */
    reset_stubs();
    g_publish_rc = -EIO;
    rc = aarch64_smp_start_sequence(65, &g_ops, NULL);
    assert_eq(-EIO, rc);
    assert_eq(1, g_publish_calls);
    assert_eq(0, g_boot_run_calls);
    assert_eq(0, g_cpu_on_calls);

    /* Success: the runner (and only then CPU_ON) runs once. */
    reset_stubs();
    rc = aarch64_smp_start_sequence(65, &g_ops, NULL);
    assert_eq(0, rc);
    assert_eq(1, g_boot_run_calls);
    assert_eq(1, g_cpu_on_calls);

    /* Invalid input never calls anything. */
    reset_stubs();
    assert_eq(-EINVAL, aarch64_smp_start_sequence(0, &g_ops, NULL));
    assert_eq(-EINVAL, aarch64_smp_start_sequence(65, NULL, NULL));
    assert_eq(0, g_storage_calls + g_publish_calls + g_boot_run_calls);
}

TEST_FUNC(test_cpu64_idle_stack_alignment_and_ownership)
{
    enum { NCPUS = 65 };
    void *raw[NCPUS];
    uintptr_t base[NCPUS];
    memset(raw, 0, sizeof(raw));
    memset(base, 0, sizeof(base));

    for (uint32_t cpu = 65 - 8; cpu < NCPUS; cpu++) {
        /* Deliberately misalign the raw block to force real alignment;
         * one extra STACK_SIZE of slack is exactly what the BSP reserves. */
        raw[cpu] = malloc(2u * STACK_SIZE + 1u);
        assert_true(raw[cpu] != NULL);
        if (!raw[cpu]) continue;
        uintptr_t r = (uintptr_t)raw[cpu] + (cpu & 7u);
        base[cpu] = aarch64_ap_idle_base(r, 2u * STACK_SIZE);
        assert_true(aarch64_ap_idle_base_ok(base[cpu]));
        assert_true((base[cpu] & (uintptr_t)(STACK_SIZE - 1u)) == 0);
        assert_true(base[cpu] >= r);
        assert_true(base[cpu] + STACK_SIZE <= r + 2u * STACK_SIZE);
    }

    assert_true(base[64] != 0);
    assert_true(base[64] != base[63]);
    assert_true(base[64] + STACK_SIZE <= base[63] ||
                base[63] + STACK_SIZE <= base[64]);

    /* A truncated allocation cannot yield a valid STACK_SIZE-aligned
     * union: this is the shape a failed reservation takes. */
    void *small = malloc(STACK_SIZE / 2);
    assert_true(small != NULL);
    if (small) {
        assert_eq(0, aarch64_ap_idle_base((uintptr_t)small, STACK_SIZE / 2));
        free(small);
    }

    for (uint32_t cpu = 65 - 8; cpu < NCPUS; cpu++)
        free(raw[cpu]);
}

TEST_FUNC(test_cpu64_admission_requires_gate_and_ack)
{
    cpumask_t accepted = { .bits = NULL };
    uint64_t bits[2] = { 0, 0 };
    accepted.bits = bits;

    /* CPU 64 ACKed, CPU 7 ACKed, CPU 63 not. */
    bits[0] = (UINT64_C(1) << 7);
    bits[1] = (UINT64_C(1) << 0);

    assert_true(!aarch64_ap_sched_admitted(0, &accepted, 7));
    assert_true(!aarch64_ap_sched_admitted(0, &accepted, 64));
    assert_true(aarch64_ap_sched_admitted(1, &accepted, 7));
    assert_true(aarch64_ap_sched_admitted(1, &accepted, 64));
    assert_true(!aarch64_ap_sched_admitted(1, &accepted, 63));
    assert_true(!aarch64_ap_sched_admitted(1, &accepted, 65));

    assert_true(!aarch64_ap_sched_admitted(1, NULL, 64));
    cpumask_t empty = { .bits = NULL };
    assert_true(!aarch64_ap_sched_admitted(1, &empty, 0));
}

/* ── Aggregated from test_boot_ext_tlv.c ── */
#include <core/boot_ext.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/x86_64/boot_ext.h>
#include "boot/uefi/arch/aarch64/ext_alloc.h"
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

static void test_empty_and_alignment_rejected(void)
{
    _Alignas(8) uint8_t buf[64];
    memset(buf, 0, sizeof(buf));

    assert_false(boot_ext_validate_stream(NULL, 16u));
    assert_false(boot_ext_validate_stream(buf, 0u));
    assert_false(boot_ext_validate_stream(buf, 8u));
    assert_false(boot_ext_validate_stream(buf, 20u));
    assert_false(boot_ext_validate_stream(buf + 4, 16u));
    assert_false(boot_ext_validate_stream(buf, BOOT_EXT_MAX_SIZE + 8u));
}

static void test_append_iterate_find_and_padding_zero(void)
{
    _Alignas(8) uint8_t buf[256];
    uint32_t size = 0u;
    const uint8_t p1[3] = { 0x11u, 0x22u, 0x33u };
    const uint64_t p2 = UINT64_C(0x1122334455667788);
    const uint8_t p3[5] = { 0xaau, 0xbbu, 0xccu, 0xddu, 0xeeu };
    const uint32_t t_a = BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 1u);
    const uint32_t t_b = BOOT_EXT_TYPE(BOOT_EXT_NS_COMMON, 2u);

    memset(buf, 0xcc, sizeof(buf));

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &size, t_a, 1u, 0u,
                                  p1, sizeof(p1)));
    assert_eq(24u, size);
    for (uint32_t i = 16u + 3u; i < 24u; i++)
        assert_eq(0u, buf[i]);

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &size, t_b, 2u,
                                  BOOT_EXT_FLAG_REQUIRED, &p2, sizeof(p2)));
    assert_eq(48u, size);

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &size, t_a, 3u, 0u,
                                  p3, sizeof(p3)));
    assert_eq(72u, size);
    for (uint32_t i = 48u + 16u + 5u; i < 72u; i++)
        assert_eq(0u, buf[i]);

    assert_true(boot_ext_validate_stream(buf, size));
    assert_eq(2u, boot_ext_count(buf, size, t_a));
    assert_eq(1u, boot_ext_count(buf, size, t_b));
    assert_eq(0u, boot_ext_count(buf, size, BOOT_EXT_TYPE(BOOT_EXT_NS_X86_64, 9u)));

    const struct boot_ext_header *h0 = boot_ext_find(buf, size, t_a, 0u);
    const struct boot_ext_header *h1 = boot_ext_find(buf, size, t_a, 1u);
    const struct boot_ext_header *h2 = boot_ext_find(buf, size, t_a, 2u);
    assert_true(h0 != NULL && h1 != NULL && h2 == NULL);
    assert_eq(1u, h0->rev);
    assert_eq(24u, h0->size);
    assert_eq(3u, h1->rev);
    assert_eq(24u, h1->size);

    const struct boot_ext_header *hb = boot_ext_find(buf, size, t_b, 0u);
    assert_true(hb != NULL);
    assert_eq(BOOT_EXT_FLAG_REQUIRED, hb->flags);
    assert_eq(2u, hb->rev);

    const struct boot_ext_header *cur = boot_ext_next(buf, size, NULL);
    assert_true(cur == h0);
    cur = boot_ext_next(buf, size, cur);
    assert_true(cur == hb);
    cur = boot_ext_next(buf, size, cur);
    assert_true(cur == h1);
    cur = boot_ext_next(buf, size, cur);
    assert_true(cur == NULL);
}

static void test_malformed_stream_and_limits(void)
{
    _Alignas(8) uint8_t buf[2048];
    uint32_t size = 0u;
    const uint32_t t = BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 5u);

    memset(buf, 0, sizeof(buf));

    assert_eq(BOOT_EXT_ERR_INVALID,
              boot_ext_append_raw(buf, sizeof(buf), &size, 0u, 1u, 0u, NULL, 0u));
    assert_eq(BOOT_EXT_ERR_INVALID,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0x2u, NULL, 0u));
    assert_eq(BOOT_EXT_ERR_INVALID,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, NULL, 4u));

    assert_eq(BOOT_EXT_ERR_NOSPC,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, buf,
                                  UINT32_MAX));
    assert_eq(BOOT_EXT_ERR_NOSPC,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, buf,
                                  BOOT_EXT_MAX_SIZE));
    assert_eq(BOOT_EXT_ERR_NOSPC,
              boot_ext_append_raw(buf, 16u, &size, t, 1u, 0u, buf, 8u));

    size = 0u;
    for (uint32_t i = 0u; i < BOOT_EXT_MAX_RECORDS; i++) {
        assert_eq(BOOT_EXT_OK,
                  boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u,
                                      NULL, 0u));
    }
    assert_true(boot_ext_validate_stream(buf, size));
    assert_eq(BOOT_EXT_ERR_LIMIT,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, NULL, 0u));

    struct boot_ext_header *hdr = (struct boot_ext_header *)(void *)buf;
    hdr->reserved = 1u;
    assert_false(boot_ext_validate_stream(buf, size));
    assert_true(boot_ext_find(buf, size, t, 0u) == NULL);
    hdr->reserved = 0u;

    hdr->flags = 0x4u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->flags = 0u;

    hdr->size = 8u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->size = 20u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->size = size + 8u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->size = 16u;

    hdr->type = 0u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->type = t;

    assert_true(boot_ext_validate_stream(buf, size));
    assert_false(boot_ext_validate_stream(buf, size + 8u));
}


static void test_aarch64_rp1_and_q8b_coexist_and_singleton(void)
{
    _Alignas(8) uint8_t buf[256];
    uint32_t sz = 0u;
    struct boot_context ctx;
    struct boot_rp1_pci_info rp1 = {
        .bar0_pci = UINT64_C(0x100000),
        .bar0_cpu = UINT64_C(0x1f00100000),
        .bar0_size = UINT64_C(0x4000),
        .entries = 64u,
    };
    struct boot_q8b_usb_info q8b = { .profile_id = 1u, .reserved = 0u };

    boot_context_init(&ctx);
    ctx.flags |= BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_BOOT_DEVICE;
    ctx.boot_device.partition_guid[0] = 0x42u;
    ctx.boot_device.partition_number = 1u;
    ctx.boot_device.partition_size_lba = 2048u;
    ctx.boot_device.signature_type = 2u;

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_RP1_PCI,
                                  1u, 0u, &rp1, sizeof(rp1)));
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_USB,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &q8b, sizeof(q8b)));
    ctx.ext.phys = (uint64_t)(uintptr_t)buf;
    ctx.ext.size = sz;
    ctx.flags |= BOOT_CONTEXT_HAS_EXT;

    const struct boot_rp1_pci_info *rp1_out = NULL;
    const struct boot_q8b_usb_info *q8b_out = NULL;
    uint32_t prof_id = 0u;
    assert_eq(BOOT_EXT_OK, aarch64_rp1_pci_handoff_get(&ctx, buf, &rp1_out));
    assert_true(rp1_out != NULL && rp1_out->bar0_cpu == UINT64_C(0x1f00100000));
    assert_eq(BOOT_EXT_OK, aarch64_q8b_usb_handoff_valid(&ctx, buf, &q8b_out));
    assert_true(q8b_out != NULL && q8b_out->profile_id == 1u);
    assert_eq(BOOT_EXT_OK, aarch64_boot_disk_profile_id_from_ctx(&ctx, buf, &prof_id));
    assert_eq(1u, prof_id);

    /* Duplicate Q8B record rejected */
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_USB,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &q8b, sizeof(q8b)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_usb_handoff_valid(&ctx, buf, &q8b_out));
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_disk_profile_id_from_ctx(&ctx, buf, &prof_id));

    /* Missing REQUIRED flag on Q8B rejected */
    sz = 0u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_USB,
                                  1u, 0u, &q8b, sizeof(q8b)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_usb_handoff_valid(&ctx, buf, &q8b_out));
}

struct mock_ext_pool {
    uint32_t alloc_calls;
    uint32_t free_calls;
    uint64_t last_freed_phys;
    void *ptrs[8];
    uint64_t phys[8];
    uint32_t count;
};

static int mock_alloc_pages(void *opaque, uint32_t pages,
                            uint64_t *phys_out, void **ptr_out)
{
    struct mock_ext_pool *p = (struct mock_ext_pool *)opaque;
    if (p->count >= 8u || pages > 16u)
        return -1;
    void *mem = calloc(pages, 4096u);
    if (!mem)
        return -1;
    uint64_t pa = UINT64_C(0x20000000) + (uint64_t)p->count * UINT64_C(0x100000);
    p->ptrs[p->count] = mem;
    p->phys[p->count] = pa;
    p->count++;
    p->alloc_calls++;
    *phys_out = pa;
    *ptr_out = mem;
    return 0;
}

static void mock_free_pages(void *opaque, uint64_t phys, uint32_t pages)
{
    struct mock_ext_pool *p = (struct mock_ext_pool *)opaque;
    (void)pages;
    p->free_calls++;
    p->last_freed_phys = phys;
    for (uint32_t i = 0u; i < p->count; i++) {
        if (p->phys[i] == phys && p->ptrs[i]) {
            free(p->ptrs[i]);
            p->ptrs[i] = NULL;
            break;
        }
    }
}

static void test_ext_alloc_two_tier_and_release(void)
{
    static _Alignas(4096) uint8_t ctx_page[4096];
    struct boot_context *ctx = (struct boot_context *)(void *)ctx_page;
    struct aarch64_ext_alloc_state st;
    struct mock_ext_pool pool;
    const struct aarch64_ext_alloc_ops ops = {
        .alloc_pages = mock_alloc_pages,
        .free_pages  = mock_free_pages,
    };
    uint8_t big[2000];

    memset(ctx_page, 0, sizeof(ctx_page));
    memset(&pool, 0, sizeof(pool));
    memset(big, 0x5a, sizeof(big));

    boot_context_init(ctx);
    aarch64_ext_alloc_init(&st, UINT64_C(0x10000000), ctx_page, 4096u);

    /* Tier 1: fits in 3840B in-page tail -> zero external allocs */
    assert_eq(BOOT_EXT_OK,
              aarch64_ext_alloc_append(&st, ctx, &ops, &pool,
                                       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 10u),
                                       1u, 0u, big, sizeof(big)));
    assert_eq(0u, pool.alloc_calls);
    assert_eq(0u, st.ext_phys);
    assert_eq(0u, st.ext_pages);
    assert_eq(UINT64_C(0x10000100), ctx->ext.phys);
    assert_eq(2016u, ctx->ext.size);

    /* Release while in-page must NOT free ctx_phys */
    aarch64_ext_alloc_release(&st, &ops, &pool);
    assert_eq(0u, pool.free_calls);

    /* Re-init and overflow 3840B -> Tier 2 external 2-page allocation */
    memset(ctx_page, 0, sizeof(ctx_page));
    boot_context_init(ctx);
    aarch64_ext_alloc_init(&st, UINT64_C(0x10000000), ctx_page, 4096u);
    assert_eq(BOOT_EXT_OK,
              aarch64_ext_alloc_append(&st, ctx, &ops, &pool,
                                       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 10u),
                                       1u, 0u, big, sizeof(big)));
    assert_eq(BOOT_EXT_OK,
              aarch64_ext_alloc_append(&st, ctx, &ops, &pool,
                                       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 11u),
                                       1u, 0u, big, sizeof(big)));
    assert_eq(1u, pool.alloc_calls);
    assert_eq(1u, st.ext_pages); /* 4032B fits in 1 full 4KiB external page */
    assert_true(st.ext_phys != 0u && ctx->ext.phys == st.ext_phys);
    assert_eq(4032u, ctx->ext.size);
    assert_true(boot_ext_validate_stream(st.ext_ptr, ctx->ext.size));

    /* Overflow 1 external page (4096B) -> realloc to 2 pages and free old 1-page ext */
    uint64_t first_ext_pa = st.ext_phys;
    assert_eq(BOOT_EXT_OK,
              aarch64_ext_alloc_append(&st, ctx, &ops, &pool,
                                       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 12u),
                                       1u, 0u, big, sizeof(big)));
    assert_eq(2u, pool.alloc_calls);
    assert_eq(1u, pool.free_calls);
    assert_eq(first_ext_pa, pool.last_freed_phys);
    assert_eq(2u, st.ext_pages);
    assert_eq(6048u, ctx->ext.size);
    assert_true(boot_ext_validate_stream(st.ext_ptr, ctx->ext.size));

    /* Exceeding 64 KiB cap returns BOOT_EXT_ERR_NOSPC */
    assert_eq(BOOT_EXT_ERR_NOSPC,
              aarch64_ext_alloc_append(&st, ctx, &ops, &pool,
                                       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 12u),
                                       1u, 0u, big, BOOT_EXT_MAX_SIZE));

    /* Release frees external page once */
    uint64_t saved_pa = st.ext_phys;
    aarch64_ext_alloc_release(&st, &ops, &pool);
    assert_eq(2u, pool.free_calls);
    assert_eq(saved_pa, pool.last_freed_phys);
    assert_eq(0u, st.ext_phys);
    assert_eq(0u, st.ext_pages);
}


static void test_arch_required_boot_ext_gates(void)
{
    _Alignas(8) uint8_t buf[256];
    uint32_t sz = 0u;
    struct boot_context ctx;
    const uint32_t unknown_opt = BOOT_EXT_TYPE(BOOT_EXT_NS_COMMON, 0x77u);
    const uint32_t unknown_req = BOOT_EXT_TYPE(BOOT_EXT_NS_COMMON, 0x78u);
    uint64_t dummy = UINT64_C(0xdeadbeef);

    boot_context_init(&ctx);
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, unknown_opt, 1u, 0u,
                                  &dummy, sizeof(dummy)));
    ctx.flags |= BOOT_CONTEXT_HAS_EXT;
    ctx.ext.phys = UINT64_C(0x00060100);
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_OK,
              x86_64_boot_ext_check_required_at(&ctx, buf, X86_64_EARLY_DIRECT_MAP_LIMIT));
    assert_eq(BOOT_EXT_OK, aarch64_boot_ext_check_required_at(&ctx, buf));

    ctx.ext.phys = X86_64_EARLY_DIRECT_MAP_LIMIT - 8u;
    assert_eq(BOOT_EXT_ERR_INVALID,
              x86_64_boot_ext_check_required_at(&ctx, buf, X86_64_EARLY_DIRECT_MAP_LIMIT));
    ctx.ext.phys = UINT64_C(0x00060100);

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, unknown_req, 1u,
                                  BOOT_EXT_FLAG_REQUIRED, &dummy, sizeof(dummy)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_UNSUPPORTED,
              x86_64_boot_ext_check_required_at(&ctx, buf, X86_64_EARLY_DIRECT_MAP_LIMIT));
    assert_eq(BOOT_EXT_ERR_UNSUPPORTED,
              aarch64_boot_ext_check_required_at(&ctx, buf));

    sz = 0u;
    struct boot_q8b_usb_info q8b = { .profile_id = 1u, .reserved = 0u };
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_USB, 1u,
                                  BOOT_EXT_FLAG_REQUIRED, &q8b, sizeof(q8b)));
    ctx.flags |= BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_BOOT_DEVICE;
    ctx.boot_device.partition_guid[0] = 0x99u;
    ctx.boot_device.partition_number = 1u;
    ctx.boot_device.partition_size_lba = 2048u;
    ctx.boot_device.signature_type = 2u;
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_OK, aarch64_boot_ext_check_required_at(&ctx, buf));
    assert_eq(BOOT_EXT_ERR_UNSUPPORTED,
              x86_64_boot_ext_check_required_at(&ctx, buf, X86_64_EARLY_DIRECT_MAP_LIMIT));
}


static void test_aarch64_pci_bars_tlv(void)
{
    _Alignas(8) uint8_t buf[4352];
    uint32_t sz = 0u;
    struct boot_context ctx;
    struct boot_pci_bars_info info;
    const struct boot_pci_bars_info *got = NULL;

    boot_context_init(&ctx);
    ctx.flags |= BOOT_CONTEXT_HAS_EXT;
    ctx.ext.phys = UINT64_C(0x100000);

    /* Valid round-trip with MMIO32 BAR0 + MMIO64 BAR4 */
    memset(&info, 0, sizeof(info));
    info.count = 2u;
    info.entries[0].pci_addr = UINT64_C(0x34300000);
    info.entries[0].cpu_addr = UINT64_C(0x34300000);
    info.entries[0].size     = UINT64_C(0x00010000);
    info.entries[0].domain   = 0u;
    info.entries[0].bus      = 5u;
    info.entries[0].slot     = 0u;
    info.entries[0].fn       = 0u;
    info.entries[0].bar_idx  = 0u;
    info.entries[0].space    = BOOT_PCI_BAR_SPACE_MMIO32;
    info.entries[0].flags    = 0u;

    info.entries[1].pci_addr = UINT64_C(0x480000000);
    info.entries[1].cpu_addr = UINT64_C(0x480000000);
    info.entries[1].size     = UINT64_C(0x00100000);
    info.entries[1].domain   = 0u;
    info.entries[1].bus      = 5u;
    info.entries[1].slot     = 0u;
    info.entries[1].fn       = 0u;
    info.entries[1].bar_idx  = 4u;
    info.entries[1].space    = BOOT_PCI_BAR_SPACE_MMIO64;
    info.entries[1].flags    = BOOT_PCI_BAR_FLAG_PREFETCH;

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_OK, aarch64_pci_bars_get(&ctx, buf, &got));
    assert_true(got != NULL);
    assert_eq(2u, got->count);
    assert_eq(UINT64_C(0x480000000), got->entries[1].cpu_addr);
    assert_eq(BOOT_EXT_OK, aarch64_boot_ext_check_required_at(&ctx, buf));

    /* Duplicate TLV rejected */
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_pci_bars_get(&ctx, buf, &got));
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_ext_check_required_at(&ctx, buf));

    /* Count > BOOT_PCI_BARS_MAX rejected */
    sz = 0u;
    info.count = BOOT_PCI_BARS_MAX + 1u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_pci_bars_get(&ctx, buf, &got));

    /* Invalid bar_idx rejected */
    sz = 0u;
    info.count = 1u;
    info.entries[0].bar_idx = 6u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_pci_bars_get(&ctx, buf, &got));
    info.entries[0].bar_idx = 0u;

    /* Invalid space rejected */
    sz = 0u;
    info.entries[0].space = 3u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_pci_bars_get(&ctx, buf, &got));
    info.entries[0].space = BOOT_PCI_BAR_SPACE_MMIO32;

    /* Zero size rejected */
    sz = 0u;
    info.entries[0].size = 0u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_pci_bars_get(&ctx, buf, &got));

    /* 64-bit addition overflow rejected */
    sz = 0u;
    info.entries[0].pci_addr = (~UINT64_C(0)) - UINT64_C(0x100);
    info.entries[0].cpu_addr = UINT64_C(0x1000);
    info.entries[0].size     = UINT64_C(0x1000);
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_PCI_BARS,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_pci_bars_get(&ctx, buf, &got));
}


static void test_aarch64_boot_time_tlv(void)
{
    _Alignas(8) uint8_t buf[256];
    uint32_t sz = 0u;
    struct boot_context ctx;
    struct boot_time_info info;
    const struct boot_time_info *got = NULL;

    boot_context_init(&ctx);
    ctx.flags |= BOOT_CONTEXT_HAS_EXT;
    ctx.ext.phys = UINT64_C(0x100000);

    /* Valid UTC timestamp with CNTPCT_EL0 anchor */
    memset(&info, 0, sizeof(info));
    info.year = 2026u;
    info.month = 12u;
    info.day = 11u;
    info.hour = 14u;
    info.minute = 30u;
    info.second = 45u;
    info.flags = BOOT_TIME_FLAG_HAS_CNTPCT;
    info.reserved = 0u;
    info.nanosecond = 123456789u;
    info.cntpct = UINT64_C(0x123456789abcdef0);

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_OK, aarch64_boot_time_get(&ctx, buf, &got));
    assert_true(got != NULL);
    assert_eq(2026u, got->year);
    assert_eq(12u, got->month);
    assert_eq(11u, got->day);
    assert_eq(14u, got->hour);
    assert_eq(30u, got->minute);
    assert_eq(45u, got->second);
    assert_eq(123456789u, got->nanosecond);
    assert_eq(UINT64_C(0x123456789abcdef0), got->cntpct);
    assert_eq(BOOT_EXT_OK, aarch64_boot_ext_check_required_at(&ctx, buf));

    /* Duplicate BOOT_TIME record rejected */
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_ext_check_required_at(&ctx, buf));

    /* Bad revision rejected */
    sz = 0u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  2u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));

    /* Pre-epoch year rejected */
    sz = 0u;
    info.year = 1969u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));
    info.year = 2026u;

    /* Invalid month/day/hour/minute/second/nanosecond rejected */
    sz = 0u;
    info.month = 13u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));
    info.month = 12u;

    sz = 0u;
    info.nanosecond = UINT32_C(1000000000);
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));
    info.nanosecond = 0u;

    /* Unknown flags or non-zero reserved rejected */
    sz = 0u;
    info.flags = 0x02u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));
    info.flags = 0u;

    sz = 0u;
    info.reserved = 1u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_BOOT_TIME,
                                  1u, 0u, &info, sizeof(info)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_time_get(&ctx, buf, &got));
}

static void test_aarch64_q8b_sdhci_tlv(void)
{
    _Alignas(8) uint8_t buf[256];
    uint32_t sz = 0u;
    struct boot_context ctx;
    struct boot_q8b_sdhci_info sd = { .profile_id = 1u, .reserved = 0u };
    const struct boot_q8b_sdhci_info *out = NULL;
    uint32_t prof_id = 0u;

    assert_eq(8u, (uint32_t)sizeof(struct boot_q8b_sdhci_info));
    assert_eq(24u, (uint32_t)sizeof(struct boot_ext_q8b_sdhci));

    boot_context_init(&ctx);
    ctx.flags |= BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_BOOT_DEVICE;
    ctx.boot_device.partition_guid[0] = 0x55u;
    ctx.boot_device.partition_number = 1u;
    ctx.boot_device.partition_size_lba = 4096u;
    ctx.boot_device.signature_type = 2u;

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_SDHCI,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &sd, sizeof(sd)));
    ctx.ext.phys = (uint64_t)(uintptr_t)buf;
    ctx.ext.size = sz;
    ctx.flags |= BOOT_CONTEXT_HAS_EXT;

    assert_eq(BOOT_EXT_OK, aarch64_boot_ext_check_required_at(&ctx, buf));
    assert_eq(BOOT_EXT_OK, aarch64_q8b_sdhci_handoff_valid(&ctx, buf, &out));
    assert_true(out != NULL && out->profile_id == 1u);
    assert_eq(BOOT_EXT_OK, aarch64_boot_disk_profile_id_from_ctx(&ctx, buf, &prof_id));
    assert_eq(0x101u, prof_id);

    /* Duplicate rejected */
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_SDHCI,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &sd, sizeof(sd)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_sdhci_handoff_valid(&ctx, buf, &out));
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_boot_ext_check_required_at(&ctx, buf));

    /* Missing REQUIRED flag rejected */
    sz = 0u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_SDHCI,
                                  1u, 0u, &sd, sizeof(sd)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_sdhci_handoff_valid(&ctx, buf, &out));

    /* Out-of-range profile_id (0 or 256) and non-zero reserved rejected */
    sz = 0u;
    sd.profile_id = 0u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_SDHCI,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &sd, sizeof(sd)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_sdhci_handoff_valid(&ctx, buf, &out));

    sz = 0u;
    sd.profile_id = 256u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_SDHCI,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &sd, sizeof(sd)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_sdhci_handoff_valid(&ctx, buf, &out));

    sz = 0u;
    sd.profile_id = 1u;
    sd.reserved = 1u;
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &sz, BOOT_EXT_A64_Q8B_SDHCI,
                                  1u, BOOT_EXT_FLAG_REQUIRED, &sd, sizeof(sd)));
    ctx.ext.size = sz;
    assert_eq(BOOT_EXT_ERR_INVALID, aarch64_q8b_sdhci_handoff_valid(&ctx, buf, &out));
}

HOST_CASE(boot_abi_suite, test_descriptor_offsets_and_production_ranges, NULL, test_descriptor_offsets_and_production_ranges, NULL)
HOST_CASE(boot_abi_suite, test_start_sequence_failure_never_reaches_cpu_on, NULL, test_start_sequence_failure_never_reaches_cpu_on, NULL)
HOST_CASE(boot_abi_suite, test_cpu64_idle_stack_alignment_and_ownership, NULL, test_cpu64_idle_stack_alignment_and_ownership, NULL)
HOST_CASE(boot_abi_suite, test_cpu64_admission_requires_gate_and_ack, NULL, test_cpu64_admission_requires_gate_and_ack, NULL)
HOST_CASE(boot_abi_suite, test_empty_and_alignment_rejected, NULL, test_empty_and_alignment_rejected, NULL)
HOST_CASE(boot_abi_suite, test_append_iterate_find_and_padding_zero, NULL, test_append_iterate_find_and_padding_zero, NULL)
HOST_CASE(boot_abi_suite, test_malformed_stream_and_limits, NULL, test_malformed_stream_and_limits, NULL)
HOST_CASE(boot_abi_suite, test_aarch64_rp1_and_q8b_coexist_and_singleton, NULL, test_aarch64_rp1_and_q8b_coexist_and_singleton, NULL)
HOST_CASE(boot_abi_suite, test_ext_alloc_two_tier_and_release, NULL, test_ext_alloc_two_tier_and_release, NULL)
HOST_CASE(boot_abi_suite, test_arch_required_boot_ext_gates, NULL, test_arch_required_boot_ext_gates, NULL)
HOST_CASE(boot_abi_suite, test_aarch64_pci_bars_tlv, NULL, test_aarch64_pci_bars_tlv, NULL)
HOST_CASE(boot_abi_suite, test_aarch64_boot_time_tlv, NULL, test_aarch64_boot_time_tlv, NULL)
HOST_CASE(boot_abi_suite, test_aarch64_q8b_sdhci_tlv, NULL, test_aarch64_q8b_sdhci_tlv, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
