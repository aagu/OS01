/* @os01-test
 * id: test_uacpi_barebones
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: uacpi-barebones
 * scenarios: [acpi.uacpi.barebones]
 */
#include "test_framework.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <acpi/acpi_iova.h>
#include <uacpi/acpi.h>
#include <uacpi/kernel_api.h>
#include <uacpi/status.h>
#include <uacpi/tables.h>
#include <uacpi/uacpi.h>

/* ── Synthetic in-memory ACPI table fixture (RSDP v2 + XSDT + MADT + FADT) ── */
static uint8_t s_mem[16384];
static uint64_t s_rsdp_phys;
static int s_map_count;
static int s_unmap_count;
static int s_log_count;

static void fix_checksum(uint8_t *buf, size_t len, size_t csum_off)
{
    uint8_t sum = 0;
    buf[csum_off] = 0;
    for (size_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + buf[i]);
    buf[csum_off] = (uint8_t)(0u - sum);
}

static void write_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static void write_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof(v)); }

static void build_synthetic_tables(bool corrupt_madt_csum)
{
    memset(s_mem, 0, sizeof(s_mem));

    /* Deliberately use misaligned physical offsets to test map/unmap rounding. */
    size_t rsdp_off = 0x120;
    size_t xsdt_off = 0x410;
    size_t madt_off = 0x1080;
    size_t fadt_off = 0x2040;

    uint64_t base_pa = (uint64_t)(uintptr_t)s_mem;
    s_rsdp_phys = base_pa + rsdp_off;

    /* MADT ("APIC", 44 bytes minimal header + local APIC addr + flags) */
    uint8_t *madt = s_mem + madt_off;
    memcpy(madt + 0, "APIC", 4);
    write_u32(madt + 4, 44u);
    madt[8] = 4u;
    memcpy(madt + 10, "OS01  ", 6);
    memcpy(madt + 16, "TESTMADT", 8);
    write_u32(madt + 36, 0xFEE00000u);
    write_u32(madt + 40, 1u);
    fix_checksum(madt, 44u, 9u);
    if (corrupt_madt_csum)
        madt[9] ^= 0x5Au;

    /* FADT ("FACP", 276 bytes ACPI 6.x HW_REDUCED_ACPI) */
    uint8_t *fadt = s_mem + fadt_off;
    memcpy(fadt + 0, "FACP", 4);
    write_u32(fadt + 4, 276u);
    fadt[8] = 6u;
    memcpy(fadt + 10, "OS01  ", 6);
    memcpy(fadt + 16, "TESTFADT", 8);
    write_u32(fadt + 64, 0x0604u);            /* PM1a_CNT_BLK */
    write_u32(fadt + 112, (1u << 20));        /* HW_REDUCED_ACPI */
    fix_checksum(fadt, 276u, 9u);

    /* XSDT (36 + 2 * 8 = 52 bytes) */
    uint8_t *xsdt = s_mem + xsdt_off;
    memcpy(xsdt + 0, "XSDT", 4);
    write_u32(xsdt + 4, 52u);
    xsdt[8] = 1u;
    memcpy(xsdt + 10, "OS01  ", 6);
    memcpy(xsdt + 16, "TESTXSDT", 8);
    write_u64(xsdt + 36, base_pa + madt_off);
    write_u64(xsdt + 44, base_pa + fadt_off);
    fix_checksum(xsdt, 52u, 9u);

    /* RSDP v2 (36 bytes) */
    uint8_t *rsdp = s_mem + rsdp_off;
    memcpy(rsdp + 0, "RSD PTR ", 8);
    memcpy(rsdp + 9, "OS01  ", 6);
    rsdp[15] = 2u;                            /* revision 2 */
    write_u32(rsdp + 20, 36u);                /* length */
    write_u64(rsdp + 24, base_pa + xsdt_off); /* XsdtAddress */
    fix_checksum(rsdp, 20u, 8u);
    fix_checksum(rsdp, 36u, 32u);
}

/* ── Minimal 4-callback host OSL for UACPI_BAREBONES_MODE ── */
uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out_rsdp_address)
{
    if (!out_rsdp_address)
        return UACPI_STATUS_INVALID_ARGUMENT;
    if (!s_rsdp_phys)
        return UACPI_STATUS_NOT_FOUND;
    *out_rsdp_address = (uacpi_phys_addr)s_rsdp_phys;
    return UACPI_STATUS_OK;
}

void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    uint64_t base = 0;
    size_t off = 0, pages = 0;
    if (!acpi_iova_align_range((uint64_t)addr, (size_t)len, &base, &off, &pages))
        return UACPI_MAP_FAILED;
    s_map_count++;
    return (void *)(uintptr_t)addr;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len)
{
    if (!addr || addr == UACPI_MAP_FAILED || len == 0)
        return;
    s_unmap_count++;
}

void uacpi_kernel_log(uacpi_log_level level, const uacpi_char *msg)
{
    (void)level;
    (void)msg;
    s_log_count++;
}

/* ── Tests ── */
static void test_iova_alignment_and_overflow(void)
{
    uint64_t base = 0;
    size_t off = 0, pages = 0;

    /* Example directly from uacpi/kernel_api.h: (0x1ABC, 0xF00) -> base 0x1000, off 0xABC, 2 pages */
    assert_true(acpi_iova_align_range(0x1ABCULL, 0xF00u, &base, &off, &pages));
    assert_eq(0x1000ULL, base);
    assert_eq(0xABCu, off);
    assert_eq(2u, pages);

    /* Reject zero length and overflow */
    assert_false(acpi_iova_align_range(0x1000ULL, 0u, &base, &off, &pages));
    assert_false(acpi_iova_align_range(0x1001ULL, SIZE_MAX, &base, &off, &pages));
    assert_false(acpi_iova_align_range(0x1000ULL, SIZE_MAX - 10u, &base, &off, &pages));
}

static void test_iova_alloc_free_and_isolation(void)
{
    const uint64_t win = UINT64_C(0xffff920000000000);
    acpi_iova_init(win);

    uint64_t a = acpi_iova_alloc_pages(2);
    uint64_t b = acpi_iova_alloc_pages(3);
    assert_eq(win, a);
    assert_eq(win + 2 * ACPI_IOVA_PAGE_SIZE, b);
    assert_true(acpi_iova_contains(a, 2));
    assert_true(acpi_iova_contains(b, 3));

    /* Outside window (e.g. HHDM) must be rejected */
    assert_false(acpi_iova_contains(UINT64_C(0xffff800000000000), 1));
    assert_false(acpi_iova_free_pages(UINT64_C(0xffff800000000000), 1));

    /* Freeing A must not disturb B, and next 2-page alloc reuses A */
    assert_true(acpi_iova_free_pages(a, 2));
    uint64_t c = acpi_iova_alloc_pages(2);
    assert_eq(a, c);
    assert_true(acpi_iova_free_pages(b, 3));
    assert_true(acpi_iova_free_pages(c, 2));
}

static void test_uacpi_early_tables_happy_path(void)
{
    static uint8_t early_buf[4096];
    s_map_count = 0;
    s_unmap_count = 0;
    s_log_count = 0;

    build_synthetic_tables(false);
    uacpi_status st = uacpi_setup_early_table_access(early_buf, sizeof(early_buf));
    assert_eq((int)UACPI_STATUS_OK, (int)st);
    assert_true(uacpi_table_subsystem_available());

    uacpi_table madt_tbl;
    st = uacpi_table_find_by_signature("APIC", &madt_tbl);
    assert_eq((int)UACPI_STATUS_OK, (int)st);
    assert_eq(44u, madt_tbl.hdr->length);
    uacpi_table_unref(&madt_tbl);

    uacpi_table fadt_tbl;
    st = uacpi_table_find_by_signature("FACP", &fadt_tbl);
    assert_eq((int)UACPI_STATUS_OK, (int)st);
    assert_eq(276u, fadt_tbl.hdr->length);
    uacpi_table_unref(&fadt_tbl);

    /* Non-existent table returns NOT_FOUND */
    uacpi_table missing;
    st = uacpi_table_find_by_signature("HPET", &missing);
    assert_eq((int)UACPI_STATUS_NOT_FOUND, (int)st);

    /* Verify unmap edge cases are safe no-ops */
    int before = s_unmap_count;
    uacpi_kernel_unmap(NULL, 64);
    uacpi_kernel_unmap(UACPI_MAP_FAILED, 64);
    uacpi_kernel_unmap((void *)s_mem, 0);
    assert_eq(before, s_unmap_count);

    uacpi_state_reset();
    assert_true(s_map_count > 0);
    assert_true(s_unmap_count > 0);
}

static void test_uacpi_early_tables_bad_checksum_warns_cleanly(void)
{
    static uint8_t early_buf[4096];
    build_synthetic_tables(true);

    uacpi_status st = uacpi_setup_early_table_access(early_buf, sizeof(early_buf));
    assert_eq((int)UACPI_STATUS_OK, (int)st);

    /* uACPI warns on bad checksum by default and still tears down cleanly */
    uacpi_table madt_tbl;
    st = uacpi_table_find_by_signature("APIC", &madt_tbl);
    if (st == UACPI_STATUS_OK)
        uacpi_table_unref(&madt_tbl);

    uacpi_state_reset();
}

HOST_CASE(uacpi_barebones, test_iova_alignment_and_overflow, NULL, test_iova_alignment_and_overflow, NULL);
HOST_CASE(uacpi_barebones, test_iova_alloc_free_and_isolation, NULL, test_iova_alloc_free_and_isolation, NULL);
HOST_CASE(uacpi_barebones, test_uacpi_early_tables_happy_path, NULL, test_uacpi_early_tables_happy_path, NULL);
HOST_CASE(uacpi_barebones, test_uacpi_early_tables_bad_checksum_warns_cleanly, NULL, test_uacpi_early_tables_bad_checksum_warns_cleanly, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
