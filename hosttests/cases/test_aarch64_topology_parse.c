/* @os01-test
 * id: test_aarch64_topology_parse
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: aarch64-topology-parse
 * scenarios: [boot.aarch64.topology_parse]
 */
#include "test_framework.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/acpi.h>
#include <arch/aarch64/dtb.h>
#include <core/bootinfo.h>
#include <memory/pmm.h>

/* ── Production environment doubles for dtb.c ── */
uint64_t host_test_mpidr_el1 = 0;

uint64_t aarch64_host_read_mpidr_el1(void)
{
    return host_test_mpidr_el1;
}

uint64_t alloc_4k_page(void)
{
    void *p = calloc(1, 4096U);
    return (uint64_t)(uintptr_t)p;
}

struct Page *alloc_pages(int32_t zone_select, uint64_t number, uint64_t page_flags)
{
    (void)zone_select; (void)page_flags;
    static struct Page pg;
    void *p = calloc(1, (size_t)number * 4096U);
    pg.phy_address = (uint64_t)(uintptr_t)p;
    return p ? &pg : NULL;
}

/* The production dtb.c allocates the ACPI parse result on the heap (the
 * 512 B stack-frame budget forbids the 568 B stack temporary), so the
 * host link needs the slab allocator's entry points. */
void *kmalloc(size_t size)
{
    return malloc(size ? size : 1U);
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 1U;
}

void kputs(const char *s) { (void)s; }
void kputu(uint64_t v) { (void)v; }
void kputx(uint64_t v) { (void)v; }
uint64_t aarch64_boot_early_console_pa(void) { return 0; }
bool aarch64_boot_console_firmware_configured(void) { return false; }

int aarch64_dtb_parse_pcie(const void *b, uint32_t s, void *out)
{
    (void)b; (void)s; (void)out;
    return -1;
}
int aarch64_dtb_parse_rp1_xhci(const void *b, uint32_t s, void *out)
{
    (void)b; (void)s; (void)out;
    return -1;
}
int aarch64_dtb_parse_rp1_irq(const void *b, uint32_t s, uint64_t g, uint64_t c, void *out)
{
    (void)b; (void)s; (void)g; (void)c; (void)out;
    return -1;
}

int aarch64_acpi_measure_handoff(uint64_t rsdp_phys, uint32_t *total_bytes_out,
                                 uint32_t *pages_out,
                                 struct aarch64_acpi_info *out);
int aarch64_acpi_pack_handoff(uint64_t rsdp_phys, void *dst_buf,
                              uint32_t dst_size, uint64_t dst_phys,
                              struct aarch64_acpi_info *out);

/* ── ACPI fixture builder ── */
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

struct acpi_fixture {
    uint8_t rsdp[36];
    uint8_t xsdt[64];
    uint8_t spcr[80];
    uint8_t gtdt[96];
    uint8_t madt[8192];
};

static uint64_t build_acpi_fixture(struct acpi_fixture *fx,
                                   const uint64_t *mpidrs, uint32_t n_cpus)
{
    memset(fx, 0, sizeof(*fx));

    /* SPCR */
    memcpy(fx->spcr, "SPCR", 4);
    wr32(fx->spcr + 4, 80u);
    fx->spcr[36] = AARCH64_ACPI_SPCR_IFACE_PL011;
    wr64(fx->spcr + 44, UINT64_C(0x09000000));
    wr32(fx->spcr + 56, 33u);

    /* GTDT */
    memcpy(fx->gtdt, "GTDT", 4);
    wr32(fx->gtdt + 4, 96u);
    wr32(fx->gtdt + 56, 30u);
    wr32(fx->gtdt + 64, 27u);

    /* MADT */
    memcpy(fx->madt, "APIC", 4);
    uint32_t off = 44u;
    /* GICD (type 0x0C, len 24) */
    fx->madt[off] = 0x0Cu;
    fx->madt[off + 1] = 24u;
    wr64(fx->madt + off + 8u, UINT64_C(0x08000000));
    fx->madt[off + 20u] = 3u; /* GICv3 */
    off += 24u;

    /* GICR (type 0x0E, len 16) */
    fx->madt[off] = 0x0Eu;
    fx->madt[off + 1] = 16u;
    wr64(fx->madt + off + 4u, UINT64_C(0x080a0000));
    wr32(fx->madt + off + 12u, 0x1000000u);
    off += 16u;

    /* GICC entries (type 0x0B, len 80) */
    for (uint32_t i = 0; i < n_cpus; i++) {
        fx->madt[off] = 0x0Bu;
        fx->madt[off + 1] = 80u;
        wr32(fx->madt + off + 12u, 1u); /* Enabled */
        wr64(fx->madt + off + 68u, mpidrs[i]);
        off += 80u;
    }
    wr32(fx->madt + 4, off);

    /* XSDT */
    memcpy(fx->xsdt, "XSDT", 4);
    wr32(fx->xsdt + 4, 36u + 3u * 8u);
    wr64(fx->xsdt + 36u, (uint64_t)(uintptr_t)fx->spcr);
    wr64(fx->xsdt + 44u, (uint64_t)(uintptr_t)fx->madt);
    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)fx->gtdt);

    /* RSDP v2 */
    memcpy(fx->rsdp, "RSD PTR ", 8);
    fx->rsdp[15] = 2u;
    wr32(fx->rsdp + 20, 36u);
    wr64(fx->rsdp + 24, (uint64_t)(uintptr_t)fx->xsdt);

    return (uint64_t)(uintptr_t)fx->rsdp;
}

/* ── Minimal DTB builder ── */
struct dtb_buf {
    uint8_t *data;
    uint32_t off;
    uint32_t cap;
    uint8_t strs[2048];
    uint32_t str_off;
};

static void dtb_be32(struct dtb_buf *b, uint32_t v)
{
    uint8_t *p = b->data + b->off;
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
    b->off += 4;
}

static uint32_t dtb_add_str(struct dtb_buf *b, const char *s)
{
    uint32_t len = (uint32_t)strlen(s) + 1u;
    for (uint32_t i = 0; i < b->str_off; ) {
        if (strcmp((char *)b->strs + i, s) == 0)
            return i;
        i += (uint32_t)strlen((char *)b->strs + i) + 1u;
    }
    uint32_t pos = b->str_off;
    memcpy(b->strs + pos, s, len);
    b->str_off += len;
    return pos;
}

static void dtb_begin_node(struct dtb_buf *b, const char *name)
{
    dtb_be32(b, 1u); /* FDT_BEGIN_NODE */
    uint32_t len = (uint32_t)strlen(name) + 1u;
    memcpy(b->data + b->off, name, len);
    b->off += len;
    while (b->off & 3u)
        b->data[b->off++] = 0;
}

static void dtb_end_node(struct dtb_buf *b)
{
    dtb_be32(b, 2u); /* FDT_END_NODE */
}

static void dtb_prop(struct dtb_buf *b, const char *name, const void *val, uint32_t len)
{
    uint32_t noff = dtb_add_str(b, name);
    dtb_be32(b, 3u); /* FDT_PROP */
    dtb_be32(b, len);
    dtb_be32(b, noff);
    if (len)
        memcpy(b->data + b->off, val, len);
    b->off += len;
    while (b->off & 3u)
        b->data[b->off++] = 0;
}

static void dtb_prop_u32(struct dtb_buf *b, const char *name, uint32_t v)
{
    uint8_t tmp[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    dtb_prop(b, name, tmp, 4);
}

static uint32_t build_65cpu_dtb(uint8_t *out_blob, uint32_t cap, const uint64_t *mpidrs, uint32_t n_cpus)
{
    struct dtb_buf b = { .data = out_blob, .off = 40u, .cap = cap, .str_off = 0 };
    memset(out_blob, 0, cap);

    dtb_begin_node(&b, "");
    dtb_prop_u32(&b, "#address-cells", 2);
    dtb_prop_u32(&b, "#size-cells", 2);

    dtb_begin_node(&b, "cpus");
    dtb_prop_u32(&b, "#address-cells", 2);
    dtb_prop_u32(&b, "#size-cells", 0);
    for (uint32_t i = 0; i < n_cpus; i++) {
        char name[24];
        snprintf(name, sizeof(name), "cpu@%u", i);
        dtb_begin_node(&b, name);
        dtb_prop(&b, "device_type", "cpu", 4);
        dtb_prop(&b, "enable-method", "psci", 5);
        uint32_t hi = (uint32_t)(mpidrs[i] >> 32);
        uint32_t lo = (uint32_t)(mpidrs[i] & 0xFFFFFFFFu);
        uint8_t reg[8] = {
            (uint8_t)(hi >> 24), (uint8_t)(hi >> 16), (uint8_t)(hi >> 8), (uint8_t)hi,
            (uint8_t)(lo >> 24), (uint8_t)(lo >> 16), (uint8_t)(lo >> 8), (uint8_t)lo,
        };
        dtb_prop(&b, "reg", reg, 8);
        dtb_end_node(&b);
    }
    dtb_end_node(&b);

    dtb_begin_node(&b, "psci");
    dtb_prop(&b, "compatible", "arm,psci-1.0", 13);
    dtb_prop(&b, "method", "hvc", 4);
    dtb_end_node(&b);

    dtb_begin_node(&b, "intc@8000000");
    dtb_prop(&b, "compatible", "arm,gic-v3", 11);
    uint8_t gic_reg[32] = {
        0,0,0,0, 0x08,0x00,0x00,0x00,  0,0,0,0, 0x00,0x01,0x00,0x00,
        0,0,0,0, 0x08,0x0a,0x00,0x00,  0,0,0,0, 0x01,0x00,0x00,0x00,
    };
    dtb_prop(&b, "reg", gic_reg, 32);
    dtb_end_node(&b);

    dtb_begin_node(&b, "timer");
    dtb_prop(&b, "compatible", "arm,armv8-timer", 16);
    uint8_t intrs[36] = {0};
    /* 2nd entry: PPI 14 (level 4) => 30 */
    intrs[15] = 1; intrs[19] = 14; intrs[23] = 4;
    dtb_prop(&b, "interrupts", intrs, 36);
    dtb_end_node(&b);

    dtb_begin_node(&b, "pl011@9000000");
    dtb_prop(&b, "compatible", "arm,pl011", 10);
    uint8_t uart_reg[16] = {
        0,0,0,0, 0x09,0x00,0x00,0x00,  0,0,0,0, 0x00,0x00,0x10,0x00,
    };
    dtb_prop(&b, "reg", uart_reg, 16);
    dtb_end_node(&b);

    dtb_end_node(&b);
    dtb_be32(&b, 9u); /* FDT_END */

    uint32_t dt_struct_size = b.off - 40u;
    uint32_t off_dt_strings = b.off;
    memcpy(out_blob + off_dt_strings, b.strs, b.str_off);
    /* The memory reservation map must live outside both blocks; the
     * zeroed 16 bytes after the strings terminate it. */
    uint32_t off_dt_rsvmap = (off_dt_strings + b.str_off + 7u) & ~7u;
    uint32_t total_size = off_dt_rsvmap + 16u;

    struct dtb_buf hdr = { .data = out_blob, .off = 0, .cap = 40u };
    dtb_be32(&hdr, 0xd00dfeedU);
    dtb_be32(&hdr, total_size);
    dtb_be32(&hdr, 40u);
    dtb_be32(&hdr, off_dt_strings);
    dtb_be32(&hdr, off_dt_rsvmap);
    dtb_be32(&hdr, 17u);
    dtb_be32(&hdr, 16u);
    dtb_be32(&hdr, 0u);
    dtb_be32(&hdr, b.str_off);
    dtb_be32(&hdr, dt_struct_size);
    return total_size;
}

static void test_acpi_65_cpus_multipage_and_dup_reject(void)
{
    static struct acpi_fixture fx;
    uint64_t mpidrs[65];
    for (uint32_t i = 0; i < 65; i++) {
        uint32_t aff1 = i / 16u;
        uint32_t aff0 = i % 16u;
        mpidrs[i] = ((uint64_t)aff1 << 8) | aff0;
    }

    uint64_t rsdp = build_acpi_fixture(&fx, mpidrs, 65u);

    /* Measure: 65 * 80 = 5200 bytes MADT + headers -> must exceed 1 page (4096) */
    uint32_t total_bytes = 0, pages = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));
    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    assert_true(total_bytes > 4096u);
    assert_true(pages >= 2u);
    assert_eq(65u, info.cpu_count);

    /* Multi-page pack */
    uint32_t buf_sz = pages * 4096u;
    uint8_t *packed = calloc(1, buf_sz);
    assert_true(packed != NULL);
    memset(&info, 0, sizeof(info));
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, buf_sz,
                                           (uint64_t)(uintptr_t)packed, &info));
    assert_eq(65u, info.cpu_count);

    /* Kernel re-parse with caller-allocated 65-entry MPIDR table */
    uint64_t parsed_mpidrs[65];
    memset(&info, 0, sizeof(info));
    assert_eq(0, aarch64_acpi_parse((uint64_t)(uintptr_t)packed, 0u, &info,
                                    parsed_mpidrs, 65u));
    assert_eq(65u, info.cpu_count);
    assert_true(info.cpu_mpidr == parsed_mpidrs);
    assert_eq(65u, info.cpu_mpidr_capacity);
    assert_eq(mpidrs[0], info.cpu_mpidr[0]);
    assert_eq(mpidrs[64], info.cpu_mpidr[64]);
    free(packed);

    /* Duplicate MPIDR rejection */
    mpidrs[10] = mpidrs[3];
    rsdp = build_acpi_fixture(&fx, mpidrs, 16u);
    memset(&info, 0, sizeof(info));
    assert_true(aarch64_acpi_parse(rsdp, 0u, &info, parsed_mpidrs, 16u) < 0);
}

/* Regression (final review A1): a caller that forgot to zero its result
 * struct leaves garbage in cpu_mpidr/cpu_mpidr_capacity.  The hardened API
 * takes the MPIDR table as an explicit parameter and zeroes *out before
 * parsing, so the stale pointer is never dereferenced and is replaced. */
static void test_acpi_parse_ignores_garbage_caller_state(void)
{
    static struct acpi_fixture fx;
    uint64_t mpidrs[4] = { 0x10, 0x11, 0x12, 0x13 };
    uint64_t rsdp = build_acpi_fixture(&fx, mpidrs, 4u);

    /* Count-only parse through a struct filled with 0xAA: cpu_mpidr is an
     * obviously invalid pointer, so the old save/restore contract would
     * dereference it on the first enabled CPU. */
    struct aarch64_acpi_info info;
    memset(&info, 0xAA, sizeof(info));
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, NULL, 0u));
    assert_eq(4u, info.cpu_count);
    assert_true(info.cpu_mpidr == NULL);
    assert_eq(0u, info.cpu_mpidr_capacity);

    /* Supplying a table through the explicit parameter overrides the
     * garbage that was in *out and records the real table/capacity. */
    uint64_t table[4];
    memset(&info, 0xAA, sizeof(info));
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, table, 4u));
    assert_eq(4u, info.cpu_count);
    assert_true(info.cpu_mpidr == table);
    assert_eq(4u, info.cpu_mpidr_capacity);
    for (uint32_t i = 0; i < 4u; i++)
        assert_eq(mpidrs[i], table[i]);
}

static void test_acpi_platform_entry_and_gate(void)
{
    static struct acpi_fixture fx;
    uint64_t mpidrs[4] = { 0x01, 0x02, 0x00, 0x03 }; /* BSP=0x00 at index 2 */
    uint64_t rsdp = build_acpi_fixture(&fx, mpidrs, 4u);

    uint32_t total_bytes = 0, pages = 0;
    struct aarch64_acpi_info info;
    memset(&info, 0, sizeof(info));
    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    uint8_t *packed = calloc(1, pages * 4096u);
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, pages * 4096u,
                                           (uint64_t)(uintptr_t)packed, &info));

    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION;
    ctx.size = BOOT_CONTEXT_V3_SIZE;
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    ctx.firmware.acpi_rsdp = (uint64_t)(uintptr_t)packed;
    host_test_mpidr_el1 = 0x00;

    /* Actual DTB-less ACPI platform entry */
    dtb_init(&ctx);
    assert_eq(4u, dtb_cpu_count());
    assert_eq(0x00u, dtb_mpidr(0)); /* BSP pinned to index 0 */
    assert_eq((int)PSCI_CONDUIT_SMC, (int)dtb_psci_conduit());
    assert_eq(UINT64_C(0x08000000), dtb_gicd_base());
    assert_eq(UINT64_C(0x080a0000), dtb_gicr_base());
    assert_eq(3u, dtb_gic_version());
    assert_eq(1u, dtb_gicr_region_count());
    assert_eq(0x20000u, dtb_gicr_stride());
    assert_eq(UINT64_C(0x1000000), dtb_gicr_region_size(0));
    assert_eq(UINT64_C(0x09000000), dtb_pl011_base());
    free(packed);
}

static void test_dtb_65_cpus_and_dup_reject(void)
{
    uint8_t *blob = malloc(16384u);
    assert_true(blob != NULL);

    uint64_t mpidrs[65];
    for (uint32_t i = 0; i < 65; i++)
        mpidrs[i] = ((uint64_t)(i / 16u) << 8) | (i % 16u);

    uint32_t sz = build_65cpu_dtb(blob, 16384u, mpidrs, 65u);
    uint32_t count = 0;
    assert_eq(0, aarch64_dtb_count_cpus(blob, sz, &count));
    assert_eq(65u, count);

    uint64_t out_mpidrs[65];
    struct aarch64_platform_info pinfo;
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 65u;
    /* BSP = mpidrs[3] */
    assert_eq(0, aarch64_dtb_parse(blob, sz, mpidrs[3], &pinfo));
    assert_eq(65u, pinfo.topology.cpu_count);
    assert_eq(mpidrs[3], pinfo.topology.mpidr[0]);
    assert_eq(mpidrs[64], pinfo.topology.mpidr[64]);
    assert_eq(1u, pinfo.gicr_region_count);
    assert_eq(0x20000u, pinfo.gicr_stride);
    assert_eq(UINT64_C(0x01000000), pinfo.gicr_region[0].size);

    /* Duplicate MPIDR in DTB -> -2 */
    mpidrs[5] = mpidrs[2];
    sz = build_65cpu_dtb(blob, 16384u, mpidrs, 8u);
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 8u;
    assert_eq(-2, aarch64_dtb_parse(blob, sz, mpidrs[0], &pinfo));

    free(blob);
}

int main(void)
{
    TEST_SUITE("aarch64 DTB two-pass & UEFI multi-page ACPI");
    test_acpi_65_cpus_multipage_and_dup_reject();
    test_acpi_parse_ignores_garbage_caller_state();
    test_acpi_platform_entry_and_gate();
    test_dtb_65_cpus_and_dup_reject();
    printf("\n%s: %d total, %d passed, %d failed\n",
           "test_aarch64_topology_parse",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
