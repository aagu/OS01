#include "loader.h"
#include <stddef.h>
#include <string.h>

#define ACPI_PACK_MAX_TABLES       32u
#define ACPI_FADT_FLAG_HW_REDUCED  (1u << 20)

static uint32_t rd32(const void *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint64_t rd64(const void *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void wr32(void *p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static void wr64(void *p, uint64_t v)
{
    memcpy(p, &v, sizeof(v));
}

static bool acpi_align8_u64(uint64_t v, uint64_t *out)
{
    if (v > UINT64_MAX - UINT64_C(7))
        return false;
    *out = (v + UINT64_C(7)) & ~UINT64_C(7);
    return true;
}

static void acpi_fix_checksum(uint8_t *buf, uint32_t len, uint32_t csum_off)
{
    uint8_t sum = 0;

    buf[csum_off] = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + buf[i]);
    buf[csum_off] = (uint8_t)(0u - sum);
}

struct acpi_pack_plan {
    const uint8_t *rsdp;
    const uint8_t *xsdt;
    const uint8_t *tbls[ACPI_PACK_MAX_TABLES];
    uint32_t       lens[ACPI_PACK_MAX_TABLES];
    uint32_t       n_tbl;
    uint32_t       facp_idx;
    bool           has_facp;
    bool           hw_reduced_acpi;
    bool           aml_packed;
    bool           tables_truncated;
    const uint8_t *dsdt;
    uint32_t       dsdt_len;
    uint64_t       new_xsdt_len;
    uint64_t       total_bytes;
};

static bool acpi_plan_append(struct acpi_pack_plan *plan,
                             const uint8_t *tbl, uint32_t len)
{
    if (!tbl || len < 36u)
        return true;
    if (plan->n_tbl >= ACPI_PACK_MAX_TABLES) {
        plan->tables_truncated = true;
        return false;
    }
    plan->tbls[plan->n_tbl] = tbl;
    plan->lens[plan->n_tbl] = len;
    plan->n_tbl++;
    return true;
}

static int acpi_plan_handoff(uint64_t rsdp_phys, struct aarch64_acpi_info *out,
                             struct acpi_pack_plan *plan)
{
    if (!rsdp_phys || !out || !plan)
        return -1;
    if (aarch64_acpi_parse(rsdp_phys, 0u, out, NULL, 0u) != 0)
        return -1;

    memset(plan, 0, sizeof(*plan));
    plan->rsdp = (const uint8_t *)(__UINTPTR_TYPE__)rsdp_phys;
    uint64_t xsdt_phys = rd64(plan->rsdp + 24u);
    if (!xsdt_phys)
        return -1;
    plan->xsdt = (const uint8_t *)(__UINTPTR_TYPE__)xsdt_phys;
    uint32_t xsdt_len = rd32(plan->xsdt + 4u);
    if (xsdt_len < 36u)
        return -1;

    const uint8_t *spcr = NULL, *dbg2 = NULL, *madt = NULL, *gtdt = NULL;
    const uint8_t *mcfg = NULL, *iort = NULL, *facp = NULL;
    uint32_t spcr_len = 0u, dbg2_len = 0u, madt_len = 0u, gtdt_len = 0u;
    uint32_t mcfg_len = 0u, iort_len = 0u, facp_len = 0u;

    const uint8_t *ssdt_tbls[ACPI_PACK_MAX_TABLES];
    uint32_t       ssdt_lens[ACPI_PACK_MAX_TABLES];
    uint32_t       ssdt_count = 0u;
    bool           ssdt_overflow = false;

    for (uint64_t off = 36u; off + 8u <= (uint64_t)xsdt_len; off += 8u) {
        uint64_t tp = rd64(plan->xsdt + off);
        if (!tp)
            continue;
        const uint8_t *t = (const uint8_t *)(__UINTPTR_TYPE__)tp;
        uint32_t tl = rd32(t + 4u);
        if (tl < 36u)
            continue;
        if (memcmp(t, "SPCR", 4) == 0 && !spcr) {
            spcr = t; spcr_len = tl;
        } else if (memcmp(t, "DBG2", 4) == 0 && tl >= 44u && !dbg2) {
            dbg2 = t; dbg2_len = tl;
        } else if (memcmp(t, "APIC", 4) == 0 && !madt) {
            madt = t; madt_len = tl;
        } else if (memcmp(t, "GTDT", 4) == 0 && !gtdt) {
            gtdt = t; gtdt_len = tl;
        } else if (memcmp(t, "MCFG", 4) == 0 && tl >= 44u && !mcfg) {
            mcfg = t; mcfg_len = tl;
        } else if (memcmp(t, "IORT", 4) == 0 && tl >= 48u && !iort) {
            iort = t; iort_len = tl;
        } else if (memcmp(t, "FACP", 4) == 0 && !facp) {
            facp = t; facp_len = tl;
        } else if (memcmp(t, "SSDT", 4) == 0 || memcmp(t, "PSDT", 4) == 0) {
            if (ssdt_count < ACPI_PACK_MAX_TABLES) {
                ssdt_tbls[ssdt_count] = t;
                ssdt_lens[ssdt_count] = tl;
                ssdt_count++;
            } else {
                ssdt_overflow = true;
            }
        }
    }

    /* Validate FACP per-field bounds and HW_REDUCED_ACPI before relocating DSDT/SSDT. */
    if (facp != NULL && facp_len >= 116u) {
        uint32_t flags = rd32(facp + 112u);
        if ((flags & ACPI_FADT_FLAG_HW_REDUCED) != 0u) {
            plan->hw_reduced_acpi = true;
            uint64_t dsdt_phys = 0u;
            if (facp_len >= 148u)
                dsdt_phys = rd64(facp + 140u);
            if (dsdt_phys == 0u && facp_len >= 44u)
                dsdt_phys = (uint64_t)rd32(facp + 40u);

            if (dsdt_phys != 0u) {
                const uint8_t *dsdt = (const uint8_t *)(__UINTPTR_TYPE__)dsdt_phys;
                uint32_t dsdt_len = rd32(dsdt + 4u);
                if (memcmp(dsdt, "DSDT", 4) == 0 && dsdt_len >= 36u) {
                    plan->dsdt = dsdt;
                    plan->dsdt_len = dsdt_len;
                    plan->aml_packed = true;
                }
            }
        }
    }

    /* Always pack core static tables first in deterministic priority order. */
    (void)acpi_plan_append(plan, spcr, spcr_len);
    (void)acpi_plan_append(plan, dbg2, dbg2_len);
    (void)acpi_plan_append(plan, madt, madt_len);
    (void)acpi_plan_append(plan, gtdt, gtdt_len);
    (void)acpi_plan_append(plan, mcfg, mcfg_len);
    (void)acpi_plan_append(plan, iort, iort_len);

    /* Pack FACP + SSDT/PSDT only when HW_REDUCED_ACPI + valid DSDT are present. */
    if (plan->aml_packed) {
        plan->facp_idx = plan->n_tbl;
        plan->has_facp = acpi_plan_append(plan, facp, facp_len);
        for (uint32_t i = 0u; i < ssdt_count; i++)
            (void)acpi_plan_append(plan, ssdt_tbls[i], ssdt_lens[i]);
        if (ssdt_overflow)
            plan->tables_truncated = true;
    }

    plan->new_xsdt_len = UINT64_C(36) + (uint64_t)plan->n_tbl * UINT64_C(8);
    if (plan->new_xsdt_len > (uint64_t)UINT32_MAX)
        return -1;

    uint64_t aligned_xsdt = 0u;
    if (!acpi_align8_u64(plan->new_xsdt_len, &aligned_xsdt))
        return -1;
    if (aligned_xsdt > UINT64_MAX - UINT64_C(64))
        return -1;
    uint64_t total = UINT64_C(64) + aligned_xsdt;

    for (uint32_t i = 0u; i < plan->n_tbl; i++) {
        uint64_t aligned_len = 0u;
        if (!acpi_align8_u64((uint64_t)plan->lens[i], &aligned_len))
            return -1;
        if (total > UINT64_MAX - aligned_len)
            return -1;
        total += aligned_len;
    }

    if (plan->dsdt != NULL) {
        uint64_t aligned_dsdt = 0u;
        if (!acpi_align8_u64((uint64_t)plan->dsdt_len, &aligned_dsdt))
            return -1;
        if (total > UINT64_MAX - aligned_dsdt)
            return -1;
        total += aligned_dsdt;
    }

    if (total > (uint64_t)(UINT32_MAX - 4095u))
        return -1;

    plan->total_bytes = total;
    out->hw_reduced_acpi = plan->hw_reduced_acpi;
    out->aml_packed = plan->aml_packed;
    out->tables_truncated = plan->tables_truncated;
    out->packed_table_count = plan->n_tbl;
    return 0;
}

int aarch64_acpi_measure_handoff(uint64_t rsdp_phys, uint32_t *total_bytes_out,
                                 uint32_t *pages_out,
                                 struct aarch64_acpi_info *out)
{
    struct acpi_pack_plan plan;
    if (!total_bytes_out || !pages_out)
        return -1;
    if (acpi_plan_handoff(rsdp_phys, out, &plan) != 0)
        return -1;

    *total_bytes_out = (uint32_t)plan.total_bytes;
    *pages_out = (uint32_t)((plan.total_bytes + UINT64_C(4095)) / UINT64_C(4096));
    return 0;
}

int aarch64_acpi_pack_handoff(uint64_t rsdp_phys, void *dst_buf,
                              uint32_t dst_size, uint64_t dst_phys,
                              struct aarch64_acpi_info *out)
{
    struct acpi_pack_plan plan;
    uint8_t *dst = (uint8_t *)dst_buf;
    uint64_t cursor = 0u;

    if (!dst_buf || !dst_phys || !out)
        return -1;
    if (acpi_plan_handoff(rsdp_phys, out, &plan) != 0)
        return -1;
    if (plan.total_bytes > (uint64_t)dst_size)
        return -1;
    if (dst_phys > UINT64_MAX - plan.total_bytes)
        return -1;

    memset(dst, 0, dst_size);
    memcpy(dst, plan.rsdp, 36u);
    cursor = UINT64_C(64);

    uint64_t new_xsdt_phys = dst_phys + cursor;
    uint64_t xsdt_off = cursor;
    uint32_t new_xsdt_len32 = (uint32_t)plan.new_xsdt_len;
    memcpy(dst + xsdt_off, plan.xsdt, 36u);
    wr32(dst + xsdt_off + 4u, new_xsdt_len32);

    uint64_t aligned_xsdt = 0u;
    if (!acpi_align8_u64(plan.new_xsdt_len, &aligned_xsdt))
        return -1;
    cursor += aligned_xsdt;

    wr64(dst + 24u, new_xsdt_phys);

    uint64_t facp_off = 0u;
    uint32_t facp_len = 0u;
    for (uint32_t i = 0u; i < plan.n_tbl; i++) {
        uint64_t tphys = dst_phys + cursor;
        memcpy(dst + cursor, plan.tbls[i], plan.lens[i]);
        wr64(dst + xsdt_off + UINT64_C(36) + (uint64_t)i * UINT64_C(8), tphys);
        if (plan.has_facp && i == plan.facp_idx) {
            facp_off = cursor;
            facp_len = plan.lens[i];
        }
        uint64_t aligned_len = 0u;
        if (!acpi_align8_u64((uint64_t)plan.lens[i], &aligned_len))
            return -1;
        cursor += aligned_len;
    }

    if (plan.aml_packed && plan.has_facp && plan.dsdt != NULL) {
        uint64_t dsdt_dst_phys = dst_phys + cursor;
        memcpy(dst + cursor, plan.dsdt, plan.dsdt_len);

        uint8_t *facp_dst = dst + facp_off;
        /* HW_REDUCED_ACPI: clear FACS pointers so no dangling UEFI PA remains. */
        if (facp_len >= 40u)
            wr32(facp_dst + 36u, 0u);
        if (facp_len >= 140u)
            wr64(facp_dst + 132u, UINT64_C(0));
        /* Relocate X_DSDT and 32-bit DSDT (when representable in 32 bits). */
        if (facp_len >= 148u)
            wr64(facp_dst + 140u, dsdt_dst_phys);
        if (facp_len >= 44u)
            wr32(facp_dst + 40u,
                 (dsdt_dst_phys <= (uint64_t)UINT32_MAX) ? (uint32_t)dsdt_dst_phys : 0u);

        acpi_fix_checksum(facp_dst, facp_len, 9u);
    }

    acpi_fix_checksum(dst + xsdt_off, new_xsdt_len32, 9u);
    acpi_fix_checksum(dst, 20u, 8u);
    acpi_fix_checksum(dst, 36u, 32u);
    return 0;
}
