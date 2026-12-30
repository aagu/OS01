/* @os01-test
 * id: test_aarch64_smmuv3
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: aarch64-smmuv3
 * scenarios: [driver.aarch64.smmuv3_bypass]
 */
#include "test_framework.h"
#include <arch/aarch64/acpi.h>
#include <arch/aarch64/smmuv3_check.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct fake_smmu {
    uint32_t cr0;
    uint32_t cr0ack;
    uint32_t gbpa;
    uint32_t irq_ctrl;
    uint32_t irq_ctrlack;
    uint32_t gerror;
    uint32_t gerrorn;
    bool     dead_mmio;
    bool     stuck_irq_ack;
    bool     stuck_cr0_ack;
    bool     stuck_gbpa_upd;
    uint32_t writes;
    uint32_t delays;
};

static uint32_t fake_smmu_read32(void *ctx, uint32_t off)
{
    struct fake_smmu *s = (struct fake_smmu *)ctx;
    if (s->dead_mmio) {
        return 0xFFFFFFFFU;
    }
    switch (off) {
    case SMMUV3_CR0:         return s->cr0;
    case SMMUV3_CR0ACK:      return s->cr0ack;
    case SMMUV3_GBPA:        return s->gbpa;
    case SMMUV3_IRQ_CTRL:    return s->irq_ctrl;
    case SMMUV3_IRQ_CTRLACK: return s->irq_ctrlack;
    case SMMUV3_GERROR:      return s->gerror;
    case SMMUV3_GERRORN:     return s->gerrorn;
    default:                 return 0U;
    }
}

static void fake_smmu_write32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_smmu *s = (struct fake_smmu *)ctx;
    s->writes++;
    if (s->dead_mmio) {
        return;
    }
    switch (off) {
    case SMMUV3_CR0:
        s->cr0 = val;
        if (!s->stuck_cr0_ack) {
            s->cr0ack = val;
        }
        break;
    case SMMUV3_GBPA:
        s->gbpa = val;
        if (!s->stuck_gbpa_upd) {
            s->gbpa &= ~SMMUV3_GBPA_UPDATE;
        }
        break;
    case SMMUV3_IRQ_CTRL:
        s->irq_ctrl = val;
        if (!s->stuck_irq_ack) {
            s->irq_ctrlack = val;
        }
        break;
    case SMMUV3_GERRORN:
        s->gerrorn = val;
        break;
    default:
        break;
    }
}

static void fake_smmu_udelay(void *ctx, uint32_t us)
{
    struct fake_smmu *s = (struct fake_smmu *)ctx;
    (void)us;
    s->delays++;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr32(p + 4, (uint32_t)(v >> 32));
}

static void set_acpi_checksum(uint8_t *t, uint32_t len, uint32_t csum_off)
{
    t[csum_off] = 0u;
    uint8_t sum = 0u;
    for (uint32_t i = 0u; i < len; i++) {
        sum = (uint8_t)(sum + t[i]);
    }
    t[csum_off] = (uint8_t)(0u - sum);
}

/* Build a minimal ACPI RSDP + XSDT + MADT + IORT mirroring Orange Pi 6 Plus
 * (2 SMMUv3 nodes: 0x0B010000 with RC->SMMU->ITS 2-hop map, and 0x0B1B0000
 * with 0 ID mappings). */
static void test_iort_smmuv3_parsing(void)
{
    static uint8_t mem[4096];
    memset(mem, 0, sizeof(mem));

    uint8_t *rsdp = mem + 0x000;
    uint8_t *xsdt = mem + 0x100;
    uint8_t *madt = mem + 0x200;
    uint8_t *iort = mem + 0x400;

    /* Minimal MADT: 1 GICC (CPU 0, MPIDR=0xA00) + 1 GICD + 1 ITS (ID 0). */
    memcpy(madt, "APIC", 4);
    uint32_t madt_off = 44u;
    /* Type 0x0B GICC (80 bytes) */
    madt[madt_off + 0] = 0x0Bu;
    madt[madt_off + 1] = 80u;
    wr32(madt + madt_off + 12, 1u);       /* enabled */
    wr64(madt + madt_off + 68, 0xA00u);   /* MPIDR */
    madt_off += 80u;
    /* Type 0x0C GICD (24 bytes) */
    madt[madt_off + 0] = 0x0Cu;
    madt[madt_off + 1] = 24u;
    wr64(madt + madt_off + 8, 0x0E010000u);
    madt[madt_off + 20] = 4u; /* GICv4 */
    madt_off += 24u;
    /* Type 0x0F ITS (20 bytes) */
    madt[madt_off + 0] = 0x0Fu;
    madt[madt_off + 1] = 20u;
    wr32(madt + madt_off + 4, 0u);
    wr64(madt + madt_off + 8, 0x0E050000u);
    madt_off += 20u;
    wr32(madt + 4, madt_off);
    madt[8] = 5u;
    set_acpi_checksum(madt, madt_off, 9u);

    /* IORT: Header (48B) + ITS (24B @ 0x30) + SMMUv3 #0 (88B @ 0x48) +
     * RC (60B @ 0xA0) + SMMUv3 #1 (68B @ 0xDC). */
    memcpy(iort, "IORT", 4);
    wr32(iort + 36, 4u);    /* node_count */
    wr32(iort + 40, 0x30u); /* node_offset */

    /* Node 0 @ 0x30: ITS Group (len 24) */
    uint8_t *n_its = iort + 0x30;
    n_its[0] = 0u;
    wr16(n_its + 1, 24u);
    wr32(n_its + 16, 1u);
    wr32(n_its + 20, 0u); /* its_id = 0 */

    /* Node 1 @ 0x48: SMMUv3 #0 @ 0x0B010000 (len 88, 1 ID map @ 0x44) */
    uint8_t *n_smmu0 = iort + 0x48;
    n_smmu0[0] = 4u;
    wr16(n_smmu0 + 1, 88u);
    wr32(n_smmu0 + 8, 1u);
    wr32(n_smmu0 + 12, 0x44u);
    wr64(n_smmu0 + 16, 0x0B010000ULL);
    wr32(n_smmu0 + 24, 1u);    /* flags = COHACC */
    wr32(n_smmu0 + 44, 0x6Bu); /* event */
    wr32(n_smmu0 + 48, 0x74u); /* pri */
    wr32(n_smmu0 + 52, 0x70u); /* gerr */
    wr32(n_smmu0 + 56, 0x6Cu); /* sync */
    /* ID map [0] @ 0x44 */
    wr32(n_smmu0 + 0x44 + 0, 0u);
    wr32(n_smmu0 + 0x44 + 4, 0xFFFFu);
    wr32(n_smmu0 + 0x44 + 8, 0u);
    wr32(n_smmu0 + 0x44 + 12, 0x30u); /* -> ITS */

    /* Node 2 @ 0xA0: Root Complex Seg 0 (len 60, 1 ID map @ 0x28 -> SMMUv3 #0) */
    uint8_t *n_rc = iort + 0xA0;
    n_rc[0] = 2u;
    wr16(n_rc + 1, 60u);
    wr32(n_rc + 8, 1u);
    wr32(n_rc + 12, 0x28u);
    wr32(n_rc + 28, 0u); /* segment 0 */
    wr32(n_rc + 0x28 + 0, 0u);
    wr32(n_rc + 0x28 + 4, 0xFFFFu);
    wr32(n_rc + 0x28 + 8, 0u);
    wr32(n_rc + 0x28 + 12, 0x48u); /* -> SMMUv3 #0 */

    /* Node 3 @ 0xDC: SMMUv3 #1 @ 0x0B1B0000 (len 68, 0 ID maps) */
    uint8_t *n_smmu1 = iort + 0xDC;
    n_smmu1[0] = 4u;
    wr16(n_smmu1 + 1, 68u);
    wr64(n_smmu1 + 16, 0x0B1B0000ULL);
    wr32(n_smmu1 + 24, 1u);
    wr32(n_smmu1 + 44, 0x8Du);
    wr32(n_smmu1 + 48, 0x96u);
    wr32(n_smmu1 + 52, 0x92u);
    wr32(n_smmu1 + 56, 0x8Eu);

    uint32_t iort_len = 0xDCu + 68u;
    wr32(iort + 4, iort_len);
    iort[8] = 5u;
    set_acpi_checksum(iort, iort_len, 9u);

    /* XSDT */
    memcpy(xsdt, "XSDT", 4);
    uint32_t xsdt_len = 36u + 16u;
    wr32(xsdt + 4, xsdt_len);
    xsdt[8] = 1u;
    wr64(xsdt + 36, (uint64_t)(uintptr_t)madt);
    wr64(xsdt + 44, (uint64_t)(uintptr_t)iort);
    set_acpi_checksum(xsdt, xsdt_len, 9u);

    /* RSDP v2 */
    memcpy(rsdp, "RSD PTR ", 8);
    rsdp[15] = 2u;
    wr32(rsdp + 20, 36u);
    wr64(rsdp + 24, (uint64_t)(uintptr_t)xsdt);
    set_acpi_checksum(rsdp, 20u, 8u);
    set_acpi_checksum(rsdp, 36u, 32u);

    struct aarch64_acpi_info info;
    uint64_t mpidrs[4] = {0};
    int rc = aarch64_acpi_parse((uint64_t)(uintptr_t)rsdp, 0u, &info, mpidrs, 4u);
    assert_eq(0, rc);
    assert_eq(2u, info.smmuv3_count);
    assert_eq(0x0B010000ULL, info.smmuv3[0].base_addr);
    assert_eq(0x6Bu, info.smmuv3[0].event_gsiv);
    assert_eq(0x70u, info.smmuv3[0].gerr_gsiv);
    assert_eq(0x0B1B0000ULL, info.smmuv3[1].base_addr);
    assert_eq(0x8Du, info.smmuv3[1].event_gsiv);
    assert_eq(0x92u, info.smmuv3[1].gerr_gsiv);
    /* Verify 2-hop RC -> SMMUv3 #0 -> ITS map still resolves */
    assert_eq(1u, info.iort_map_count);
    assert_eq(0u, info.iort_maps[0].segment);
    assert_eq(0xFFFFu, info.iort_maps[0].id_count);
}

static void test_smmuv3_already_bypass(void)
{
    struct fake_smmu s;
    memset(&s, 0, sizeof(s));
    struct smmuv3_mmio_ops ops = {
        .ctx = &s,
        .read32 = fake_smmu_read32,
        .write32 = fake_smmu_write32,
        .udelay = fake_smmu_udelay,
    };
    struct smmuv3_check_status st;
    assert_eq(0, smmuv3_quiesce_and_verify(&ops, &st));
    assert_true(st.bypass_ok);
    assert_false(st.quiesced_irqs);
    assert_false(st.disabled_smmu);
    assert_false(st.cleared_gbpa_abort);
    assert_eq(0u, s.writes);
}

static void test_smmuv3_quiesce_active_storm_and_abort(void)
{
    struct fake_smmu s;
    memset(&s, 0, sizeof(s));
    s.cr0 = SMMUV3_CR0_ACTIVE_MASK;
    s.cr0ack = SMMUV3_CR0_ACTIVE_MASK;
    s.gbpa = SMMUV3_GBPA_ABORT;
    s.irq_ctrl = SMMUV3_IRQ_CTRL_ALL;
    s.irq_ctrlack = SMMUV3_IRQ_CTRL_ALL;
    s.gerror = 0x5U;
    s.gerrorn = 0x0U;

    struct smmuv3_mmio_ops ops = {
        .ctx = &s,
        .read32 = fake_smmu_read32,
        .write32 = fake_smmu_write32,
        .udelay = fake_smmu_udelay,
    };
    struct smmuv3_check_status st;
    assert_eq(0, smmuv3_quiesce_and_verify(&ops, &st));
    assert_true(st.bypass_ok);
    assert_true(st.quiesced_irqs);
    assert_true(st.disabled_smmu);
    assert_true(st.cleared_gbpa_abort);
    assert_eq(0x5U, st.initial_gerror_active);
    assert_eq(0x0U, st.final_gerror_active);
    assert_eq(0U, s.cr0 & SMMUV3_CR0_ACTIVE_MASK);
    assert_eq(0U, s.irq_ctrl & SMMUV3_IRQ_CTRL_ALL);
    assert_eq(0U, s.gbpa & SMMUV3_GBPA_ABORT);
}

static void test_smmuv3_error_paths(void)
{
    struct fake_smmu s;
    struct smmuv3_mmio_ops ops = {
        .ctx = &s,
        .read32 = fake_smmu_read32,
        .write32 = fake_smmu_write32,
        .udelay = fake_smmu_udelay,
    };
    struct smmuv3_check_status st;

    assert_eq(-EINVAL, smmuv3_quiesce_and_verify(NULL, &st));

    /* Dead MMIO */
    memset(&s, 0, sizeof(s));
    s.dead_mmio = true;
    assert_eq(-EIO, smmuv3_quiesce_and_verify(&ops, &st));
    assert_false(st.bypass_ok);

    /* Stuck IRQ_CTRLACK timeout */
    memset(&s, 0, sizeof(s));
    s.irq_ctrl = SMMUV3_IRQ_CTRL_EVTQ;
    s.irq_ctrlack = SMMUV3_IRQ_CTRL_EVTQ;
    s.stuck_irq_ack = true;
    assert_eq(-ETIMEDOUT, smmuv3_quiesce_and_verify(&ops, &st));
    assert_false(st.bypass_ok);

    /* Stuck CR0ACK timeout */
    memset(&s, 0, sizeof(s));
    s.cr0 = SMMUV3_CR0_SMMUEN;
    s.cr0ack = SMMUV3_CR0_SMMUEN;
    s.stuck_cr0_ack = true;
    assert_eq(-ETIMEDOUT, smmuv3_quiesce_and_verify(&ops, &st));
    assert_false(st.bypass_ok);

    /* Stuck GBPA UPDATE timeout */
    memset(&s, 0, sizeof(s));
    s.gbpa = SMMUV3_GBPA_ABORT;
    s.stuck_gbpa_upd = true;
    assert_eq(-ETIMEDOUT, smmuv3_quiesce_and_verify(&ops, &st));
    assert_false(st.bypass_ok);
}

HOST_CASE(aarch64_smmuv3, test_iort_smmuv3_parsing, NULL, test_iort_smmuv3_parsing, NULL);
HOST_CASE(aarch64_smmuv3, test_smmuv3_already_bypass, NULL, test_smmuv3_already_bypass, NULL);
HOST_CASE(aarch64_smmuv3, test_smmuv3_quiesce_active_storm_and_abort, NULL, test_smmuv3_quiesce_active_storm_and_abort, NULL);
HOST_CASE(aarch64_smmuv3, test_smmuv3_error_paths, NULL, test_smmuv3_error_paths, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
