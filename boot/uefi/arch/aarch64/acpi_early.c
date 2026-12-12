#include "loader.h"
#include <stddef.h>
#include <string.h>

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

static uint32_t acpi_align8(uint32_t v)
{
    return (v + 7u) & ~7u;
}

static void acpi_fix_checksum(uint8_t *buf, uint32_t len, uint32_t csum_off)
{
    uint8_t sum = 0;

    buf[csum_off] = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + buf[i]);
    buf[csum_off] = (uint8_t)(0u - sum);
}

#define ACPI_PACK_MAX_TABLES 5u

struct acpi_pack_plan {
    const uint8_t *rsdp;
    const uint8_t *xsdt;
    const uint8_t *tbls[ACPI_PACK_MAX_TABLES];
    uint32_t lens[ACPI_PACK_MAX_TABLES];
    uint32_t n_tbl;
    uint32_t new_xsdt_len;
    uint32_t total_bytes;
};

static int acpi_plan_handoff(uint64_t rsdp_phys, struct aarch64_acpi_info *out,
                             struct acpi_pack_plan *plan)
{
    if (!rsdp_phys || !out || !plan)
        return -1;
    if (aarch64_acpi_parse(rsdp_phys, 0u, out, NULL, 0u) != 0)
        return -1;

    memset(plan, 0, sizeof(*plan));
    plan->rsdp = (const uint8_t *)(__UINTPTR_TYPE__)rsdp_phys;
    plan->xsdt = (const uint8_t *)(__UINTPTR_TYPE__)rd64(plan->rsdp + 24);
    uint32_t xsdt_len = rd32(plan->xsdt + 4);
    if (xsdt_len < 36u)
        return -1;

    const uint8_t *spcr = NULL, *madt = NULL, *gtdt = NULL, *mcfg = NULL, *iort = NULL;
    uint32_t spcr_len = 0, madt_len = 0, gtdt_len = 0, mcfg_len = 0, iort_len = 0;
    for (uint32_t off = 36u; off + 8u <= xsdt_len; off += 8u) {
        uint64_t tp = rd64(plan->xsdt + off);
        if (!tp)
            continue;
        const uint8_t *t = (const uint8_t *)(__UINTPTR_TYPE__)tp;
        uint32_t tl = rd32(t + 4);
        if (tl < 36u)
            continue;
        if (memcmp(t, "SPCR", 4) == 0 && !spcr) { spcr = t; spcr_len = tl; }
        else if (memcmp(t, "APIC", 4) == 0 && !madt) { madt = t; madt_len = tl; }
        else if (memcmp(t, "GTDT", 4) == 0 && !gtdt) { gtdt = t; gtdt_len = tl; }
        else if (memcmp(t, "MCFG", 4) == 0 && tl >= 44u && !mcfg) { mcfg = t; mcfg_len = tl; }
        else if (memcmp(t, "IORT", 4) == 0 && tl >= 48u && !iort) { iort = t; iort_len = tl; }
    }

    plan->tbls[0] = spcr; plan->lens[0] = spcr_len;
    plan->tbls[1] = madt; plan->lens[1] = madt_len;
    plan->tbls[2] = gtdt; plan->lens[2] = gtdt_len;
    plan->tbls[3] = mcfg; plan->lens[3] = mcfg_len;
    plan->tbls[4] = iort; plan->lens[4] = iort_len;
    plan->n_tbl = (spcr ? 1u : 0u) + (madt ? 1u : 0u) +
                  (gtdt ? 1u : 0u) + (mcfg ? 1u : 0u) + (iort ? 1u : 0u);
    plan->new_xsdt_len = 36u + plan->n_tbl * 8u;

    uint32_t total = 64u + acpi_align8(plan->new_xsdt_len);
    for (uint32_t i = 0; i < ACPI_PACK_MAX_TABLES; i++) {
        if (!plan->tbls[i])
            continue;
        uint32_t aligned_len = acpi_align8(plan->lens[i]);
        if (aligned_len < plan->lens[i] || total > UINT32_MAX - aligned_len)
            return -1;
        total += aligned_len;
    }
    plan->total_bytes = total;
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
    if (plan.total_bytes > UINT32_MAX - 4095u)
        return -1;
    *total_bytes_out = plan.total_bytes;
    *pages_out = (plan.total_bytes + 4095u) / 4096u;
    return 0;
}

int aarch64_acpi_pack_handoff(uint64_t rsdp_phys, void *dst_buf,
                              uint32_t dst_size, uint64_t dst_phys,
                              struct aarch64_acpi_info *out)
{
    struct acpi_pack_plan plan;
    uint8_t *dst = (uint8_t *)dst_buf;
    uint32_t cursor = 0;

    if (!dst_buf || !dst_phys || !out)
        return -1;
    if (acpi_plan_handoff(rsdp_phys, out, &plan) != 0)
        return -1;
    if (plan.total_bytes > dst_size)
        return -1;

    memset(dst, 0, dst_size);
    memcpy(dst, plan.rsdp, 36u);
    cursor = 64u;

    uint64_t new_xsdt_phys = dst_phys + cursor;
    memcpy(dst + cursor, plan.xsdt, 36u);
    memcpy(dst + cursor + 4, &plan.new_xsdt_len, 4u);
    uint32_t xsdt_off = cursor;
    cursor += acpi_align8(plan.new_xsdt_len);

    memcpy(dst + 24, &new_xsdt_phys, 8u);

    uint32_t idx = 0u;
    for (uint32_t i = 0; i < ACPI_PACK_MAX_TABLES; i++) {
        if (!plan.tbls[i])
            continue;
        uint64_t tphys = dst_phys + cursor;
        memcpy(dst + cursor, plan.tbls[i], plan.lens[i]);
        memcpy(dst + xsdt_off + 36u + idx * 8u, &tphys, 8u);
        cursor += acpi_align8(plan.lens[i]);
        idx++;
    }

    acpi_fix_checksum(dst + xsdt_off, plan.new_xsdt_len, 9u);
    acpi_fix_checksum(dst, 20u, 8u);
    acpi_fix_checksum(dst, 36u, 32u);
    return 0;
}
