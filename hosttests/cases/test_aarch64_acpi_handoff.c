/* @os01-test
 * id: test_aarch64_acpi_handoff
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: aarch64-acpi-handoff
 * scenarios: [acpi.aarch64.handoff]
 */

/*
 * Host unit tests for AML-3 AArch64 UEFI ACPI handoff packing
 * (boot/uefi/arch/aarch64/acpi_early.c + shared/src/acpi_parse.c):
 *   1. Full HW_REDUCED_ACPI packing: SPCR + APIC + GTDT + MCFG + FACP + DSDT +
 *      2x SSDT + PSDT -> verifies aml_packed=true, hw_reduced_acpi=true,
 *      DSDT relocated outside XSDT, X_DSDT/DSDT patched, FIRMWARE_CTRL zeroed,
 *      and all 3 checksum layers (RSDP v1+v2, XSDT, FACP) + DSDT/SSDT valid.
 *   2. Non-HW_REDUCED_ACPI FADT -> degrades cleanly to static-only handoff
 *      (aml_packed=false, hw_reduced_acpi=false) while keeping static tables.
 *   3. Short FADT (length < 148, missing X_DSDT) -> degrades cleanly without
 *      out-of-bounds reads (aml_packed=false).
 *   4. Overflow (>32 XSDT tables) -> packs up to 32 entries and sets
 *      tables_truncated=true without corrupting the buffer.
 */

#include "test_framework.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/acpi.h>

/* Declarations from boot/uefi/arch/aarch64/loader.h (host-test compatible). */
int aarch64_acpi_measure_handoff(uint64_t rsdp_phys, uint32_t *total_bytes_out,
                                 uint32_t *pages_out,
                                 struct aarch64_acpi_info *out);
int aarch64_acpi_pack_handoff(uint64_t rsdp_phys, void *dst_buf,
                              uint32_t dst_size, uint64_t dst_phys,
                              struct aarch64_acpi_info *out);

static uint8_t s_src[65536];
static uint8_t s_dst[65536];

static int pack_via_uefi_handoff(uint64_t rsdp_pa, void *dst_buf, size_t dst_cap,
                                 uint32_t *out_bytes, struct aarch64_acpi_info *info)
{
    uint32_t total_bytes = 0;
    uint32_t pages = 0;
    struct aarch64_acpi_info meas;
    memset(&meas, 0, sizeof(meas));

    int rc = aarch64_acpi_measure_handoff(rsdp_pa, &total_bytes, &pages, &meas);
    if (rc != 0)
        return rc;
    if (total_bytes == 0 || total_bytes > dst_cap || pages == 0)
        return -1;
    if (out_bytes)
        *out_bytes = total_bytes;

    return aarch64_acpi_pack_handoff(rsdp_pa, dst_buf, total_bytes,
                                     (uint64_t)(uintptr_t)dst_buf, info);
}

static uint8_t sum_bytes(const uint8_t *p, size_t len)
{
    uint8_t s = 0;
    for (size_t i = 0; i < len; ++i)
        s = (uint8_t)(s + p[i]);
    return s;
}

static void fix_csum(uint8_t *p, size_t len, size_t off)
{
    p[off] = 0;
    p[off] = (uint8_t)(0u - sum_bytes(p, len));
}

static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static size_t append_table(size_t *cursor, const char sig[4], uint8_t rev,
                           const uint8_t *body, size_t body_len)
{
    size_t off = (*cursor + 7u) & ~(size_t)7u;
    size_t total = 36u + body_len;
    uint8_t *t = s_src + off;
    memset(t, 0, total);
    memcpy(t + 0, sig, 4);
    put32(t + 4, (uint32_t)total);
    t[8] = rev;
    memcpy(t + 10, "OS01  ", 6);
    memcpy(t + 16, "A64TEST ", 8);
    if (body && body_len)
        memcpy(t + 36, body, body_len);
    fix_csum(t, total, 9u);
    *cursor = off + total;
    return off;
}

static size_t build_madt(size_t *cursor)
{
    /* MADT body: 8-byte header (local_apic_addr, flags) +
     * GICC (type 0x0b, len 80) + GICD (type 0x0c, len 24) + GICR (type 0x0e, len 16) */
    uint8_t body[8 + 80 + 24 + 16];
    memset(body, 0, sizeof(body));

    uint8_t *gicc = body + 8;
    gicc[0] = 0x0b;
    gicc[1] = 80;
    put32(gicc + 12, 1u);                   /* Enabled */
    put64(gicc + 68, UINT64_C(0x00000000)); /* MPIDR = 0 */

    uint8_t *gicd = gicc + 80;
    gicd[0] = 0x0c;
    gicd[1] = 24;
    put64(gicd + 8, UINT64_C(0x08000000));
    gicd[20] = 3u;                          /* GICv3 */

    uint8_t *gicr = gicd + 24;
    gicr[0] = 0x0e;
    gicr[1] = 16;
    put64(gicr + 4, UINT64_C(0x080a0000));
    put32(gicr + 12, 0x00f60000u);

    return append_table(cursor, "APIC", 4, body, sizeof(body));
}

static size_t build_spcr(size_t *cursor)
{
    uint8_t body[80 - 36];
    memset(body, 0, sizeof(body));
    body[0] = 0x03; /* ARM PL011 */
    /* GAS at table offset 40 -> body offset 4 */
    body[4] = 0;    /* System Memory */
    body[5] = 32;
    body[7] = 3;
    put64(body + 8, UINT64_C(0x09000000));
    return append_table(cursor, "SPCR", 2, body, sizeof(body));
}

static size_t build_gtdt(size_t *cursor)
{
    uint8_t body[96 - 36];
    memset(body, 0, sizeof(body));
    /* Non-secure EL1 timer GSIV at table offset 64 -> body offset 28 */
    put32(body + 28, 30u);
    return append_table(cursor, "GTDT", 2, body, sizeof(body));
}

static size_t build_mcfg(size_t *cursor)
{
    uint8_t body[8 + 16];
    memset(body, 0, sizeof(body));
    put64(body + 8, UINT64_C(0x4010000000));
    put16(body + 16, 0u);
    body[18] = 0u;
    body[19] = 255u;
    return append_table(cursor, "MCFG", 1, body, sizeof(body));
}

static uint64_t build_rsdp_xsdt(size_t *cursor, const uint64_t *entries, size_t count)
{
    size_t xsdt_off = (*cursor + 7u) & ~(size_t)7u;
    size_t xsdt_len = 36u + count * 8u;
    uint8_t *xsdt = s_src + xsdt_off;
    memset(xsdt, 0, xsdt_len);
    memcpy(xsdt + 0, "XSDT", 4);
    put32(xsdt + 4, (uint32_t)xsdt_len);
    xsdt[8] = 1;
    memcpy(xsdt + 10, "OS01  ", 6);
    memcpy(xsdt + 16, "A64XSDT ", 8);
    for (size_t i = 0; i < count; ++i)
        put64(xsdt + 36u + i * 8u, entries[i]);
    fix_csum(xsdt, xsdt_len, 9u);
    *cursor = xsdt_off + xsdt_len;

    size_t rsdp_off = (*cursor + 7u) & ~(size_t)7u;
    uint8_t *rsdp = s_src + rsdp_off;
    memset(rsdp, 0, 36);
    memcpy(rsdp + 0, "RSD PTR ", 8);
    memcpy(rsdp + 9, "OS01  ", 6);
    rsdp[15] = 2; /* rev 2 */
    put32(rsdp + 20, 36u);
    put64(rsdp + 24, (uint64_t)(uintptr_t)xsdt);
    fix_csum(rsdp, 20u, 8u);
    fix_csum(rsdp, 36u, 32u);
    *cursor = rsdp_off + 36u;

    return (uint64_t)(uintptr_t)rsdp;
}

static void test_full_hw_reduced_aml_pack(void)
{
    memset(s_src, 0, sizeof(s_src));
    memset(s_dst, 0, sizeof(s_dst));
    size_t cur = 0x100;
    uint64_t base = (uint64_t)(uintptr_t)s_src;

    size_t madt_off = build_madt(&cur);
    size_t spcr_off = build_spcr(&cur);
    size_t gtdt_off = build_gtdt(&cur);
    size_t mcfg_off = build_mcfg(&cur);

    const uint8_t aml_stub[16] = { 0x10, 0x0e, '_', 'S', 'B', '_', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    size_t dsdt_off  = append_table(&cur, "DSDT", 2, aml_stub, sizeof(aml_stub));
    size_t ssdt1_off = append_table(&cur, "SSDT", 2, aml_stub, sizeof(aml_stub));
    size_t ssdt2_off = append_table(&cur, "SSDT", 2, aml_stub, sizeof(aml_stub));
    size_t psdt_off  = append_table(&cur, "PSDT", 2, aml_stub, sizeof(aml_stub));

    /* FACP rev 6, 276 bytes, HW_REDUCED_ACPI=1, non-zero FIRMWARE_CTRL to verify zeroing */
    uint8_t fadt_body[276 - 36];
    memset(fadt_body, 0, sizeof(fadt_body));
    put32(fadt_body + (36 - 36), 0xDEADBEEFu);                    /* FIRMWARE_CTRL */
    put32(fadt_body + (40 - 36), 0x11223344u);                    /* legacy DSDT */
    put32(fadt_body + (112 - 36), (1u << 20));                    /* HW_REDUCED_ACPI */
    put16(fadt_body + (129 - 36), 0x0003u);                       /* ARM_BOOT_ARCH: PSCI_COMPLIANT|PSCI_USE_HVC */
    put64(fadt_body + (132 - 36), UINT64_C(0xCAFEBABE00001000));  /* X_FIRMWARE_CTRL */
    put64(fadt_body + (140 - 36), base + dsdt_off);               /* X_DSDT */
    size_t facp_off = append_table(&cur, "FACP", 6, fadt_body, sizeof(fadt_body));

    uint64_t xsdt_entries[] = {
        base + madt_off,
        base + spcr_off,
        base + gtdt_off,
        base + mcfg_off,
        base + facp_off,
        base + ssdt1_off,
        base + ssdt2_off,
        base + psdt_off,
    };
    uint64_t rsdp_pa = build_rsdp_xsdt(&cur, xsdt_entries, 8);

    uint32_t out_size = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));

    int rc = pack_via_uefi_handoff(rsdp_pa, s_dst, sizeof(s_dst), &out_size, &info);
    assert_eq(rc, 0);
    assert_true(out_size > 36u && out_size <= sizeof(s_dst));
    assert_true(info.hw_reduced_acpi);
    assert_true(info.aml_packed);
    assert_true(!info.tables_truncated);
    assert_eq(info.packed_table_count, 8u);
    assert_eq(info.cpu_count, 1u);
    assert_eq(info.gicd_base, UINT64_C(0x08000000));
    assert_eq(info.spcr_base, UINT64_C(0x09000000));

    /* Verify RSDP v1 + v2 checksums */
    assert_eq(sum_bytes(s_dst, 20u), 0u);
    assert_eq(sum_bytes(s_dst, 36u), 0u);

    /* Verify New XSDT checksum and that DSDT is NOT an XSDT entry */
    uint64_t dst_base = (uint64_t)(uintptr_t)s_dst;
    uint64_t new_xsdt_pa = get64(s_dst + 24);
    assert_true(new_xsdt_pa >= dst_base && new_xsdt_pa < dst_base + out_size);
    const uint8_t *new_xsdt = (const uint8_t *)(uintptr_t)new_xsdt_pa;
    uint32_t new_xsdt_len = get32(new_xsdt + 4);
    assert_eq(sum_bytes(new_xsdt, new_xsdt_len), 0u);

    size_t n_entries = (new_xsdt_len - 36u) / 8u;
    assert_eq(n_entries, 8u);

    const uint8_t *new_facp = NULL;
    size_t ssdt_seen = 0;
    size_t psdt_seen = 0;
    for (size_t i = 0; i < n_entries; ++i) {
        uint64_t pa = get64(new_xsdt + 36u + i * 8u);
        assert_true(pa >= dst_base && pa < dst_base + out_size);
        const uint8_t *tbl = (const uint8_t *)(uintptr_t)pa;
        uint32_t tlen = get32(tbl + 4);
        assert_eq(sum_bytes(tbl, tlen), 0u);
        assert_true(memcmp(tbl, "DSDT", 4) != 0); /* DSDT must NOT be in XSDT */
        if (memcmp(tbl, "FACP", 4) == 0)
            new_facp = tbl;
        else if (memcmp(tbl, "SSDT", 4) == 0)
            ssdt_seen++;
        else if (memcmp(tbl, "PSDT", 4) == 0)
            psdt_seen++;
    }
    assert_true(new_facp != NULL);
    assert_eq(ssdt_seen, 2u);
    assert_eq(psdt_seen, 1u);

    /* Verify FACP FIRMWARE_CTRL / X_FIRMWARE_CTRL zeroed and X_DSDT relocated */
    assert_eq(get32(new_facp + 36), 0u);
    assert_eq(get64(new_facp + 132), 0ULL);
    uint64_t new_dsdt_pa = get64(new_facp + 140);
    assert_true(new_dsdt_pa >= dst_base && new_dsdt_pa < dst_base + out_size);
    const uint8_t *new_dsdt = (const uint8_t *)(uintptr_t)new_dsdt_pa;
    assert_true(memcmp(new_dsdt, "DSDT", 4) == 0);
    assert_eq(sum_bytes(new_dsdt, get32(new_dsdt + 4)), 0u);

    /* Legacy 32-bit DSDT field matches low 32 bits if below 4 GiB, else 0 */
    uint32_t legacy_dsdt = get32(new_facp + 40);
    if (new_dsdt_pa <= UINT32_MAX)
        assert_eq(legacy_dsdt, (uint32_t)new_dsdt_pa);
    else
        assert_eq(legacy_dsdt, 0u);

    /* Verify shared aarch64_acpi_parse() accepts the packed RSDP */
    struct aarch64_acpi_info parsed;
    uint64_t mpidrs[4] = { 0 };
    assert_eq(aarch64_acpi_parse(dst_base, 0u, &parsed, mpidrs, 4u), 0);
    assert_eq(parsed.cpu_count, 1u);
    assert_eq(parsed.gicd_base, UINT64_C(0x08000000));
    assert_eq(parsed.mcfg_count, 1u);
    assert_true(parsed.psci_use_hvc);
}

static void test_non_hw_reduced_degrades_to_static(void)
{
    memset(s_src, 0, sizeof(s_src));
    memset(s_dst, 0, sizeof(s_dst));
    size_t cur = 0x100;
    uint64_t base = (uint64_t)(uintptr_t)s_src;

    size_t madt_off = build_madt(&cur);
    size_t spcr_off = build_spcr(&cur);
    size_t gtdt_off = build_gtdt(&cur);
    const uint8_t aml_stub[8] = { 0 };
    size_t dsdt_off = append_table(&cur, "DSDT", 2, aml_stub, sizeof(aml_stub));

    /* FACP without HW_REDUCED_ACPI bit */
    uint8_t fadt_body[276 - 36];
    memset(fadt_body, 0, sizeof(fadt_body));
    put64(fadt_body + (140 - 36), base + dsdt_off);
    size_t facp_off = append_table(&cur, "FACP", 6, fadt_body, sizeof(fadt_body));

    uint64_t xsdt_entries[] = {
        base + madt_off,
        base + spcr_off,
        base + gtdt_off,
        base + facp_off,
    };
    uint64_t rsdp_pa = build_rsdp_xsdt(&cur, xsdt_entries, 4);

    uint32_t out_size = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));

    int rc = pack_via_uefi_handoff(rsdp_pa, s_dst, sizeof(s_dst), &out_size, &info);
    assert_eq(rc, 0);
    assert_true(!info.hw_reduced_acpi);
    assert_true(!info.aml_packed);
    assert_eq(info.cpu_count, 1u);
    assert_eq(info.gicd_base, UINT64_C(0x08000000));
}

static void test_short_facp_bounds_degrades_safely(void)
{
    memset(s_src, 0, sizeof(s_src));
    memset(s_dst, 0, sizeof(s_dst));
    size_t cur = 0x100;
    uint64_t base = (uint64_t)(uintptr_t)s_src;

    size_t madt_off = build_madt(&cur);
    size_t spcr_off = build_spcr(&cur);
    size_t gtdt_off = build_gtdt(&cur);

    /* Short FACP: only 120 bytes (has flags at 112 with HW_REDUCED_ACPI, no X_DSDT at 140) */
    uint8_t short_fadt[120 - 36];
    memset(short_fadt, 0, sizeof(short_fadt));
    put32(short_fadt + (112 - 36), (1u << 20));
    size_t facp_off = append_table(&cur, "FACP", 1, short_fadt, sizeof(short_fadt));

    uint64_t xsdt_entries[] = {
        base + madt_off,
        base + spcr_off,
        base + gtdt_off,
        base + facp_off,
    };
    uint64_t rsdp_pa = build_rsdp_xsdt(&cur, xsdt_entries, 4);

    uint32_t out_size = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));

    int rc = pack_via_uefi_handoff(rsdp_pa, s_dst, sizeof(s_dst), &out_size, &info);
    assert_eq(rc, 0);
    assert_true(info.hw_reduced_acpi);
    assert_true(!info.aml_packed);
    assert_eq(info.cpu_count, 1u);
}

static void test_table_overflow_sets_truncated_flag(void)
{
    memset(s_src, 0, sizeof(s_src));
    memset(s_dst, 0, sizeof(s_dst));
    size_t cur = 0x100;
    uint64_t base = (uint64_t)(uintptr_t)s_src;

    uint64_t xsdt_entries[40];
    size_t n = 0;
    xsdt_entries[n++] = base + build_madt(&cur);
    xsdt_entries[n++] = base + build_spcr(&cur);
    xsdt_entries[n++] = base + build_gtdt(&cur);

    const uint8_t aml_stub[8] = { 0 };
    size_t dsdt_off = append_table(&cur, "DSDT", 2, aml_stub, sizeof(aml_stub));
    uint8_t fadt_body[276 - 36];
    memset(fadt_body, 0, sizeof(fadt_body));
    put32(fadt_body + (112 - 36), (1u << 20)); /* HW_REDUCED_ACPI */
    put64(fadt_body + (140 - 36), base + dsdt_off);
    xsdt_entries[n++] = base + append_table(&cur, "FACP", 6, fadt_body, sizeof(fadt_body));

    for (size_t i = 0; i < 34; ++i)
        xsdt_entries[n++] = base + append_table(&cur, "SSDT", 2, aml_stub, sizeof(aml_stub));

    uint64_t rsdp_pa = build_rsdp_xsdt(&cur, xsdt_entries, n);

    uint32_t out_size = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));

    int rc = pack_via_uefi_handoff(rsdp_pa, s_dst, sizeof(s_dst), &out_size, &info);
    assert_eq(rc, 0);
    assert_true(info.tables_truncated);
    assert_eq(info.packed_table_count, 32u);
}

static size_t build_opi6p_dbg2(size_t *cursor)
{
    /* Exact Orange Pi 6 Plus DBG2 layout (Length=92):
     * Header (36) + OffsetDbgDeviceInfo (4) + NumberDbgDeviceInfo (4) = 44
     * Debug Device Info (48 bytes):
     *   [0]=rev(0), [1..2]=len(48), [3]=num_regs(1), [4..5]=ns_len(10),
     *   [6..7]=ns_off(38), [8..9]=oem_len(0), [10..11]=oem_off(0),
     *   [12..13]=port_type(0x8000), [14..15]=port_subtype(0x0003 PL011),
     *   [16..17]=reserved(0), [18..19]=base_off(22), [20..21]=size_off(34),
     *   [22..33]=GAS(space=0, bw=32, bo=0, as=3, addr=0x040D0000),
     *   [34..37]=AddressSize(0x1000),
     *   [38..47]="\\_SB.COM2\0"
     */
    uint8_t body[92 - 36];
    memset(body, 0, sizeof(body));
    put32(body + 0, 44u);  /* OffsetDbgDeviceInfo */
    put32(body + 4, 1u);   /* NumberDbgDeviceInfo */
    uint8_t *dev = body + 8;
    dev[0] = 0u;
    put16(dev + 1, 48u);
    dev[3] = 1u;
    put16(dev + 4, 10u);
    put16(dev + 6, 38u);
    put16(dev + 12, 0x8000u);
    put16(dev + 14, 0x0003u);
    put16(dev + 18, 22u);
    put16(dev + 20, 34u);
    dev[22] = 0u;  /* System Memory */
    dev[23] = 32u;
    dev[24] = 0u;
    dev[25] = 3u;
    put64(dev + 26, UINT64_C(0x040D0000));
    put32(dev + 34, 0x1000u);
    memcpy(dev + 38, "\\_SB.COM2", 10);
    return append_table(cursor, "DBG2", 0, body, sizeof(body));
}

static void test_dbg2_packed_without_spcr_fallback(void)
{
    memset(s_src, 0, sizeof(s_src));
    memset(s_dst, 0, sizeof(s_dst));
    size_t cur = 0x100;
    uint64_t base = (uint64_t)(uintptr_t)s_src;

    size_t madt_off = build_madt(&cur);
    size_t dbg2_off = build_opi6p_dbg2(&cur);
    size_t gtdt_off = build_gtdt(&cur);

    /* XSDT has MADT + DBG2 + GTDT (no SPCR, matching Orange Pi 6 Plus UEFI) */
    uint64_t xsdt_entries[] = {
        base + madt_off,
        base + dbg2_off,
        base + gtdt_off,
    };
    uint64_t rsdp_pa = build_rsdp_xsdt(&cur, xsdt_entries, 3);

    uint32_t out_size = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));

    int rc = pack_via_uefi_handoff(rsdp_pa, s_dst, sizeof(s_dst), &out_size, &info);
    assert_eq(rc, 0);
    assert_eq(info.dbg2_base, UINT64_C(0x040D0000));
    assert_eq(info.dbg2_iface, AARCH64_ACPI_SPCR_IFACE_PL011);
    assert_eq(info.spcr_base, UINT64_C(0x040D0000));
    assert_eq(info.spcr_iface, AARCH64_ACPI_SPCR_IFACE_PL011);

    /* Re-parse packed handoff RSDP and confirm DBG2 survived relocation */
    struct aarch64_acpi_info parsed;
    uint64_t mpidrs[4] = { 0 };
    assert_eq(aarch64_acpi_parse((uint64_t)(uintptr_t)s_dst, 0u, &parsed, mpidrs, 4u), 0);
    assert_eq(parsed.dbg2_base, UINT64_C(0x040D0000));
    assert_eq(parsed.spcr_base, UINT64_C(0x040D0000));
    assert_eq(parsed.spcr_iface, AARCH64_ACPI_SPCR_IFACE_PL011);
}

HOST_CASE(aarch64_acpi_handoff, test_full_hw_reduced_aml_pack, NULL, test_full_hw_reduced_aml_pack, NULL);
HOST_CASE(aarch64_acpi_handoff, test_non_hw_reduced_degrades_to_static, NULL, test_non_hw_reduced_degrades_to_static, NULL);
HOST_CASE(aarch64_acpi_handoff, test_short_facp_bounds_degrades_safely, NULL, test_short_facp_bounds_degrades_safely, NULL);
HOST_CASE(aarch64_acpi_handoff, test_table_overflow_sets_truncated_flag, NULL, test_table_overflow_sets_truncated_flag, NULL);
HOST_CASE(aarch64_acpi_handoff, test_dbg2_packed_without_spcr_fallback, NULL, test_dbg2_packed_without_spcr_fallback, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
