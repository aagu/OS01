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
#include <arch/pci.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/pcie.h>
#include <arch/aarch64/thermal_dtb.h>
#include <arch/aarch64/boot_ext.h>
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

int aarch64_dtb_parse_pcie(const void *b, uint32_t s, struct aarch64_pcie_topology *out)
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
int aarch64_dtb_parse_rp1_eth(const void *b, uint32_t s, void *out)
{
    (void)b; (void)s; (void)out;
    return -1;
}
static int s_fake_thermal_dtb_valid = 0;
int aarch64_dtb_parse_bcm2712_thermal(const void *b, uint32_t s,
                                      struct aarch64_bcm2712_thermal_desc *out)
{
    (void)b; (void)s;
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    if (!s_fake_thermal_dtb_valid)
        return -1;
    out->valid = true;
    out->mmio_pa = UINT64_C(0x107d542000);
    out->mmio_size = UINT64_C(0xf00);
    out->status_offset = BCM2712_AVS_RO_TEMP_STATUS;
    out->slope = -550;
    out->offset = 450000;
    return 0;
}

int aarch64_acpi_measure_handoff(uint64_t rsdp_phys, uint32_t *total_bytes_out,
                                 uint32_t *pages_out,
                                 struct aarch64_acpi_info *out);
int aarch64_acpi_pack_handoff(uint64_t rsdp_phys, void *dst_buf,
                              uint32_t dst_size, uint64_t dst_phys,
                              struct aarch64_acpi_info *out);

/* ── ACPI fixture builder ── */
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

struct acpi_fixture {
    uint8_t rsdp[36];
    uint8_t xsdt[128];
    uint8_t spcr[80];
    uint8_t gtdt[96];
    uint8_t madt[8192];
    uint8_t mcfg[3][256];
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

static void mcfg_init_table(uint8_t *tbl, uint32_t len)
{
    memset(tbl, 0, 256u);
    memcpy(tbl, "MCFG", 4);
    wr32(tbl + 4, len);
}

static void mcfg_write_entry(uint8_t *tbl, uint32_t index, uint64_t base_addr,
                             uint16_t segment, uint8_t bus_start, uint8_t bus_end)
{
    uint32_t off = 44u + index * 16u;
    wr64(tbl + off + 0u, base_addr);
    wr16(tbl + off + 8u, segment);
    tbl[off + 10u] = bus_start;
    tbl[off + 11u] = bus_end;
    wr32(tbl + off + 12u, 0u);
}

static void xsdt_append_table(struct acpi_fixture *fx, const uint8_t *tbl)
{
    uint32_t xsdt_len = (uint32_t)fx->xsdt[4] |
                        ((uint32_t)fx->xsdt[5] << 8) |
                        ((uint32_t)fx->xsdt[6] << 16) |
                        ((uint32_t)fx->xsdt[7] << 24);
    wr64(fx->xsdt + xsdt_len, (uint64_t)(uintptr_t)tbl);
    wr32(fx->xsdt + 4, xsdt_len + 8u);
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
    ctx.size = BOOT_CONTEXT_SIZE;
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
    assert_eq(0u, dtb_gicr_stride()); /* 0 => VLPIS adaptive stride */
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

static void test_acpi_parse_mcfg_basic_and_bus_start_nonzero(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_true(fx != NULL);
    uint64_t mpidrs[2] = { 0x00, 0x01 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    mcfg_init_table(fx->mcfg[0], 44u + 2u * 16u);
    mcfg_write_entry(fx->mcfg[0], 0u, UINT64_C(0x40000000), 0u, 0u, 7u);
    mcfg_write_entry(fx->mcfg[0], 1u, UINT64_C(0x50000000), 2u, 4u, 15u);
    xsdt_append_table(fx, fx->mcfg[0]);

    struct aarch64_acpi_info info;
    uint64_t parsed[2] = {0};
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, parsed, 2u));
    assert_eq(2u, info.mcfg_count);
    assert_eq(UINT64_C(0x40000000), info.mcfg[0].base_addr);
    assert_eq(0u, info.mcfg[0].segment);
    assert_eq(0u, info.mcfg[0].bus_start);
    assert_eq(7u, info.mcfg[0].bus_end);
    assert_eq(UINT64_C(0x50000000), info.mcfg[1].base_addr);
    assert_eq(2u, info.mcfg[1].segment);
    assert_eq(4u, info.mcfg[1].bus_start);
    assert_eq(15u, info.mcfg[1].bus_end);

    free(fx);
}

static void test_acpi_parse_mcfg_validation_and_limits(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_true(fx != NULL);
    uint64_t mpidrs[2] = { 0x00, 0x01 };
    uint64_t rsdp;
    struct aarch64_acpi_info info;

    /* 1. Short MCFG header (len = 40) -> returns 0 with mcfg_count == 0 */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 40u);
    xsdt_append_table(fx, fx->mcfg[0]);
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, NULL, 0u));
    assert_eq(0u, info.mcfg_count);

    /* 2. Non-16B aligned tail (len = 44 + 16 + 8) -> parses first entry only */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 44u + 16u + 8u);
    mcfg_write_entry(fx->mcfg[0], 0u, UINT64_C(0x40000000), 1u, 0u, 3u);
    xsdt_append_table(fx, fx->mcfg[0]);
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, NULL, 0u));
    assert_eq(1u, info.mcfg_count);
    assert_eq(1u, info.mcfg[0].segment);

    /* 3 & 4 & 5. Invalid entries, 3 overflow paths, and duplicate segment */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 44u + 9u * 16u);
    mcfg_write_entry(fx->mcfg[0], 0u, 0ULL, 0u, 0u, 1u);                        /* base == 0 */
    mcfg_write_entry(fx->mcfg[0], 1u, UINT64_C(0x40000100), 0u, 0u, 1u);       /* unaligned */
    mcfg_write_entry(fx->mcfg[0], 2u, UINT64_C(0x40000000), 0u, 5u, 2u);       /* bus_start > bus_end */
    mcfg_write_entry(fx->mcfg[0], 3u, UINT64_MAX - 0xFFFULL, 0u, 1u, 1u);      /* base + bus_start_off overflow */
    mcfg_write_entry(fx->mcfg[0], 4u, UINT64_C(0xFFFFFFFFFF000000), 0u, 0u, 31u); /* eff_base + active_size overflow (bus_start==0) */
    mcfg_write_entry(fx->mcfg[0], 5u, UINT64_C(0xFFFFFFFFFE000000), 0u, 1u, 32u); /* eff_base + active_size overflow (bus_start>0) */
    mcfg_write_entry(fx->mcfg[0], 6u, UINT64_C(0x60000000), 3u, 0u, 3u);       /* valid seg 3 */
    mcfg_write_entry(fx->mcfg[0], 7u, UINT64_C(0x70000000), 3u, 2u, 5u);       /* overlap seg 3 -> skip */
    mcfg_write_entry(fx->mcfg[0], 8u, UINT64_C(0x80000000), 4u, 0u, 1u);       /* valid seg 4 */
    xsdt_append_table(fx, fx->mcfg[0]);
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, NULL, 0u));
    assert_eq(2u, info.mcfg_count);
    assert_eq(3u, info.mcfg[0].segment);
    assert_eq(UINT64_C(0x60000000), info.mcfg[0].base_addr);
    assert_eq(4u, info.mcfg[1].segment);
    assert_eq(UINT64_C(0x80000000), info.mcfg[1].base_addr);

    /* 6. Multiple MCFG tables: skip short mcfg[0], take mcfg[1], ignore mcfg[2] */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 40u);
    mcfg_init_table(fx->mcfg[1], 44u + 16u);
    mcfg_write_entry(fx->mcfg[1], 0u, UINT64_C(0x90000000), 5u, 0u, 1u);
    mcfg_init_table(fx->mcfg[2], 44u + 16u);
    mcfg_write_entry(fx->mcfg[2], 0u, UINT64_C(0xA0000000), 6u, 0u, 1u);
    xsdt_append_table(fx, fx->mcfg[0]);
    xsdt_append_table(fx, fx->mcfg[1]);
    xsdt_append_table(fx, fx->mcfg[2]);
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, NULL, 0u));
    assert_eq(1u, info.mcfg_count);
    assert_eq(5u, info.mcfg[0].segment);

    /* 7. Capacity truncation at AARCH64_ACPI_MAX_MCFG_ALLOCS (8) */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 44u + 10u * 16u);
    for (uint16_t i = 0; i < 10u; i++) {
        mcfg_write_entry(fx->mcfg[0], i,
                         UINT64_C(0x40000000) + ((uint64_t)i << 24),
                         i, 0u, 1u);
    }
    xsdt_append_table(fx, fx->mcfg[0]);
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, NULL, 0u));
    assert_eq((uint32_t)AARCH64_ACPI_MAX_MCFG_ALLOCS, info.mcfg_count);
    assert_eq(0u, info.mcfg[0].segment);
    assert_eq(7u, info.mcfg[7].segment);

    free(fx);
}

static uint8_t acpi_sum8(const uint8_t *p, uint32_t len)
{
    uint8_t s = 0;
    for (uint32_t i = 0; i < len; i++)
        s = (uint8_t)(s + p[i]);
    return s;
}

static void test_acpi_handoff_pack_mcfg_roundtrip(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_true(fx != NULL);
    uint64_t mpidrs[2] = { 0x00, 0x01 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    mcfg_init_table(fx->mcfg[0], 44u + 2u * 16u);
    mcfg_write_entry(fx->mcfg[0], 0u, UINT64_C(0x40000000), 0u, 0u, 7u);
    mcfg_write_entry(fx->mcfg[0], 1u, UINT64_C(0x50000000), 2u, 4u, 15u);
    xsdt_append_table(fx, fx->mcfg[0]);

    uint32_t total_bytes = 0, pages = 0;
    struct aarch64_acpi_info info;
    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    uint8_t *packed = calloc(1, pages * 4096u);
    assert_true(packed != NULL);
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, pages * 4096u,
                                           (uint64_t)(uintptr_t)packed, &info));

    /* Packed RSDP & XSDT checksums and 4-table XSDT length */
    assert_eq(0u, acpi_sum8(packed, 20u));
    assert_eq(0u, acpi_sum8(packed, 36u));
    uint32_t xsdt_off = 64u;
    uint32_t xsdt_len = (uint32_t)packed[xsdt_off + 4] |
                        ((uint32_t)packed[xsdt_off + 5] << 8) |
                        ((uint32_t)packed[xsdt_off + 6] << 16) |
                        ((uint32_t)packed[xsdt_off + 7] << 24);
    assert_eq(36u + 4u * 8u, xsdt_len);
    assert_eq(0u, acpi_sum8(packed + xsdt_off, xsdt_len));

    struct aarch64_acpi_info parsed;
    uint64_t out_mpidrs[2] = {0};
    assert_eq(0, aarch64_acpi_parse((uint64_t)(uintptr_t)packed, 0u, &parsed, out_mpidrs, 2u));
    assert_eq(2u, parsed.mcfg_count);
    assert_eq(UINT64_C(0x40000000), parsed.mcfg[0].base_addr);
    assert_eq(0u, parsed.mcfg[0].segment);
    assert_eq(UINT64_C(0x50000000), parsed.mcfg[1].base_addr);
    assert_eq(2u, parsed.mcfg[1].segment);
    assert_eq(4u, parsed.mcfg[1].bus_start);
    assert_eq(15u, parsed.mcfg[1].bus_end);
    free(packed);

    /* Short MCFG (40B) + two valid MCFGs -> packs only first valid MCFG */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 40u);
    mcfg_init_table(fx->mcfg[1], 44u + 16u);
    mcfg_write_entry(fx->mcfg[1], 0u, UINT64_C(0x70000000), 3u, 1u, 3u);
    mcfg_init_table(fx->mcfg[2], 44u + 16u);
    mcfg_write_entry(fx->mcfg[2], 0u, UINT64_C(0x80000000), 4u, 0u, 1u);
    xsdt_append_table(fx, fx->mcfg[0]);
    xsdt_append_table(fx, fx->mcfg[1]);
    xsdt_append_table(fx, fx->mcfg[2]);

    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    packed = calloc(1, pages * 4096u);
    assert_true(packed != NULL);
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, pages * 4096u,
                                           (uint64_t)(uintptr_t)packed, &info));
    xsdt_len = (uint32_t)packed[xsdt_off + 4] |
               ((uint32_t)packed[xsdt_off + 5] << 8) |
               ((uint32_t)packed[xsdt_off + 6] << 16) |
               ((uint32_t)packed[xsdt_off + 7] << 24);
    assert_eq(36u + 4u * 8u, xsdt_len);
    assert_eq(0, aarch64_acpi_parse((uint64_t)(uintptr_t)packed, 0u, &parsed, out_mpidrs, 2u));
    assert_eq(1u, parsed.mcfg_count);
    assert_eq(3u, parsed.mcfg[0].segment);
    assert_eq(UINT64_C(0x70000000), parsed.mcfg[0].base_addr);
    free(packed);

    /* pages_out rounding overflow guard: GTDT length 0xFFFFF800u */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    wr32(fx->gtdt + 4, 0xFFFFF800u);
    assert_true(aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info) < 0);

    free(fx);
}

static void run_dtb_init_with_packed_acpi(uint64_t rsdp)
{
    uint32_t total_bytes = 0, pages = 0;
    struct aarch64_acpi_info info;
    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    uint8_t *packed = calloc(1, pages * 4096u);
    assert_true(packed != NULL);
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, pages * 4096u,
                                           (uint64_t)(uintptr_t)packed, &info));

    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION;
    ctx.size = BOOT_CONTEXT_SIZE;
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    ctx.firmware.acpi_rsdp = (uint64_t)(uintptr_t)packed;
    host_test_mpidr_el1 = 0x00;
    dtb_init(&ctx);
    free(packed);
}

static void test_acpi_platform_pcie_topology_handoff(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_true(fx != NULL);
    uint64_t mpidrs[2] = { 0x00, 0x01 };

    /* 1. Two MCFG entries (one with bus_start = 2, bus_end = 5) */
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 44u + 2u * 16u);
    mcfg_write_entry(fx->mcfg[0], 0u, UINT64_C(0x30000000), 0u, 0u, 3u);
    mcfg_write_entry(fx->mcfg[0], 1u, UINT64_C(0x40000000), 1u, 2u, 5u);
    xsdt_append_table(fx, fx->mcfg[0]);
    run_dtb_init_with_packed_acpi(rsdp);

    const struct aarch64_pcie_topology *topo = aarch64_pcie_topology_get();
    assert_true(topo != NULL);
    assert_eq(2u, topo->root_count);
    assert_eq(false, topo->v2m.valid);
    assert_eq(true, topo->roots[0].valid);
    assert_eq((int)AARCH64_PCIE_CTRL_ECAM_GENERIC, (int)topo->roots[0].kind);
    assert_eq(0u, topo->roots[0].domain);
    assert_eq(0u, topo->roots[0].bus_start);
    assert_eq(3u, topo->roots[0].bus_end);
    assert_eq(UINT64_C(0x30000000), topo->roots[0].reg_cpu_base);
    assert_eq(UINT64_C(4) << 20, topo->roots[0].reg_size);
    assert_eq(0u, topo->roots[0].range_count);

    assert_eq(true, topo->roots[1].valid);
    assert_eq((int)AARCH64_PCIE_CTRL_ECAM_GENERIC, (int)topo->roots[1].kind);
    assert_eq(1u, topo->roots[1].domain);
    assert_eq(2u, topo->roots[1].bus_start);
    assert_eq(5u, topo->roots[1].bus_end);
    assert_eq(UINT64_C(0x40200000), topo->roots[1].reg_cpu_base);
    assert_eq(UINT64_C(4) << 20, topo->roots[1].reg_size);
    assert_eq(0u, topo->roots[1].range_count);

    /* 2. Six distinct MCFG entries -> truncated to AARCH64_PCIE_MAX_ROOTS (4) */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 44u + 6u * 16u);
    for (uint16_t i = 0; i < 6u; i++) {
        mcfg_write_entry(fx->mcfg[0], i,
                         UINT64_C(0x40000000) + ((uint64_t)i << 24),
                         i, 0u, 1u);
    }
    xsdt_append_table(fx, fx->mcfg[0]);
    run_dtb_init_with_packed_acpi(rsdp);
    assert_eq((uint32_t)AARCH64_PCIE_MAX_ROOTS, topo->root_count);
    assert_eq(3u, topo->roots[3].domain);

    /* 3. Subsequent ACPI without MCFG -> clears stale s_pcie_topology and s_bcm2712_thermal_desc */
    {
        /* Simulate a prior DTB init populating s_bcm2712_thermal_desc, then switch to ACPI. */
        static _Alignas(8) uint8_t fake_dtb[4096];
        uint32_t dtb_sz = build_65cpu_dtb(fake_dtb, sizeof(fake_dtb), mpidrs, 2u);
        struct boot_context dctx;
        memset(&dctx, 0, sizeof(dctx));
        dctx.magic = BOOT_CONTEXT_MAGIC;
        dctx.version = BOOT_CONTEXT_VERSION;
        dctx.size = BOOT_CONTEXT_SIZE;
        dctx.flags = BOOT_CONTEXT_HAS_DTB;
        dctx.firmware.dtb = (uint64_t)(uintptr_t)fake_dtb;
        (void)dtb_sz;
        host_test_mpidr_el1 = 0x00;
        s_fake_thermal_dtb_valid = 1;
        dtb_init(&dctx);
        s_fake_thermal_dtb_valid = 0;
        assert_true(aarch64_bcm2712_thermal_desc_get() != NULL);
    }
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    run_dtb_init_with_packed_acpi(rsdp);
    assert_eq(0u, topo->root_count);
    assert_eq(false, topo->roots[0].valid);
    assert_eq(false, topo->v2m.valid);
    assert_true(aarch64_bcm2712_thermal_desc_get() == NULL);

    /* 4. With BOOT_EXT_A64_PCI_ALLOWLIST (7 MCFGs, allowlist only seg 4 & 6) */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    mcfg_init_table(fx->mcfg[0], 44u + 7u * 16u);
    for (uint16_t i = 0; i < 7u; i++) {
        mcfg_write_entry(fx->mcfg[0], i,
                         UINT64_C(0x40000000) + ((uint64_t)(6u - i) << 28),
                         i, 0u, 255u);
    }
    xsdt_append_table(fx, fx->mcfg[0]);

    uint32_t total_bytes = 0, pages = 0;
    struct aarch64_acpi_info info;
    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    uint8_t *packed = calloc(1, pages * 4096u);
    assert_true(packed != NULL);
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, pages * 4096u,
                                           (uint64_t)(uintptr_t)packed, &info));

    static _Alignas(8) uint8_t ext_buf[1024];
    uint32_t ext_sz = 0;
    struct boot_pci_allowlist_info al;
    memset(&al, 0, sizeof(al));
    al.count = 2u;
    al.entries[0] = (struct boot_pci_bdf){ .domain = 4u, .bus = 5u, .slot = 0u, .fn = 0u };
    al.entries[1] = (struct boot_pci_bdf){ .domain = 6u, .bus = 1u, .slot = 0u, .fn = 0u };
    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(ext_buf, sizeof(ext_buf), &ext_sz,
                                  BOOT_EXT_A64_PCI_ALLOWLIST, 1u, 0u,
                                  &al, sizeof(al)));

    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION;
    ctx.size = BOOT_CONTEXT_SIZE;
    ctx.flags = BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_EXT;
    ctx.firmware.acpi_rsdp = (uint64_t)(uintptr_t)packed;
    ctx.ext.phys = (uint64_t)(uintptr_t)ext_buf;
    ctx.ext.size = (uint32_t)ext_sz;
    host_test_mpidr_el1 = 0x00;
    dtb_init(&ctx);
    free(packed);

    assert_eq(2u, topo->root_count);
    assert_eq(4u, topo->roots[0].domain);
    assert_eq(6u, topo->roots[1].domain);

    free(fx);
}


static uint32_t build_mbox_dtb(uint8_t *out_blob, uint32_t cap,
                               bool include_mbox, const char *status_str)
{
    struct dtb_buf b = { .data = out_blob, .off = 40u, .cap = cap, .str_off = 0 };
    memset(out_blob, 0, cap);

    dtb_begin_node(&b, "");
    dtb_prop_u32(&b, "#address-cells", 2);
    dtb_prop_u32(&b, "#size-cells", 2);

    dtb_begin_node(&b, "cpus");
    dtb_prop_u32(&b, "#address-cells", 2);
    dtb_prop_u32(&b, "#size-cells", 0);
    dtb_begin_node(&b, "cpu@0");
    dtb_prop(&b, "device_type", "cpu", 4);
    dtb_prop(&b, "enable-method", "psci", 5);
    uint8_t cpu_reg[8] = { 0,0,0,0, 0,0,0,0 };
    dtb_prop(&b, "reg", cpu_reg, 8);
    dtb_end_node(&b);
    dtb_end_node(&b);

    dtb_begin_node(&b, "psci");
    dtb_prop(&b, "compatible", "arm,psci-1.0", 13);
    dtb_prop(&b, "method", "smc", 4);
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

    if (include_mbox) {
        dtb_begin_node(&b, "soc");
        dtb_prop(&b, "compatible", "simple-bus", 11);
        dtb_prop_u32(&b, "#address-cells", 1);
        dtb_prop_u32(&b, "#size-cells", 1);
        /* ranges: child=0x7c000000 -> parent=0x00000010_7c000000, size=0x04000000 */
        uint8_t ranges[16] = {
            0x7c, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x10, 0x7c, 0x00, 0x00, 0x00,
            0x04, 0x00, 0x00, 0x00,
        };
        dtb_prop(&b, "ranges", ranges, sizeof(ranges));

        dtb_begin_node(&b, "mailbox@7c013880");
        dtb_prop(&b, "compatible", "brcm,bcm2835-mbox", 18);
        uint8_t mbox_reg[8] = {
            0x7c, 0x01, 0x38, 0x80,
            0x00, 0x00, 0x00, 0x40,
        };
        dtb_prop(&b, "reg", mbox_reg, sizeof(mbox_reg));
        if (status_str) {
            dtb_prop(&b, "status", status_str, (uint32_t)strlen(status_str) + 1u);
        }
        dtb_end_node(&b);
        dtb_end_node(&b);
    }

    dtb_end_node(&b);
    dtb_be32(&b, 9u); /* FDT_END */

    uint32_t dt_struct_size = b.off - 40u;
    uint32_t off_dt_strings = b.off;
    memcpy(out_blob + off_dt_strings, b.strs, b.str_off);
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

static void test_dtb_bcm2835_mbox_parse(void)
{
    uint8_t *blob = malloc(8192u);
    assert_true(blob != NULL);
    uint64_t out_mpidrs[2];
    struct aarch64_platform_info pinfo;
    uint32_t sz;

    /* 1. Default status (omitted) with /soc ranges translation */
    sz = build_mbox_dtb(blob, 8192u, true, NULL);
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 2u;
    assert_eq(0, aarch64_dtb_parse(blob, sz, 0ULL, &pinfo));
    assert_eq(UINT64_C(0x107c013880), pinfo.mbox_base);
    assert_eq(UINT64_C(0x40), pinfo.mbox_size);

    /* 2. status="okay" */
    sz = build_mbox_dtb(blob, 8192u, true, "okay");
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 2u;
    assert_eq(0, aarch64_dtb_parse(blob, sz, 0ULL, &pinfo));
    assert_eq(UINT64_C(0x107c013880), pinfo.mbox_base);
    assert_eq(UINT64_C(0x40), pinfo.mbox_size);

    /* 3. status="ok" */
    sz = build_mbox_dtb(blob, 8192u, true, "ok");
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 2u;
    assert_eq(0, aarch64_dtb_parse(blob, sz, 0ULL, &pinfo));
    assert_eq(UINT64_C(0x107c013880), pinfo.mbox_base);
    assert_eq(UINT64_C(0x40), pinfo.mbox_size);

    /* 4. status="disabled" -> skipped cleanly */
    sz = build_mbox_dtb(blob, 8192u, true, "disabled");
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 2u;
    assert_eq(0, aarch64_dtb_parse(blob, sz, 0ULL, &pinfo));
    assert_eq(0ULL, pinfo.mbox_base);
    assert_eq(0ULL, pinfo.mbox_size);

    /* 5. Absent mailbox node -> 0 */
    sz = build_mbox_dtb(blob, 8192u, false, NULL);
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.topology.mpidr = out_mpidrs;
    pinfo.topology.mpidr_capacity = 2u;
    assert_eq(0, aarch64_dtb_parse(blob, sz, 0ULL, &pinfo));
    assert_eq(0ULL, pinfo.mbox_base);
    assert_eq(0ULL, pinfo.mbox_size);

    free(blob);
}


static void fix_acpi_csum(uint8_t *buf, uint32_t len)
{
    uint8_t sum = 0u;
    buf[9] = 0u;
    for (uint32_t i = 0u; i < len; ++i)
        sum = (uint8_t)(sum + buf[i]);
    buf[9] = (uint8_t)(0u - sum);
}

static void test_acpi_madt_0x0b_0x0e_priority_and_merge(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[4] = { 0, 1, 2, 3 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 4);

    /* Rebuild MADT: GICD, then 0x0B with gicr_base != 0 BEFORE 0x0E */
    memset(fx->madt, 0, sizeof(fx->madt));
    memcpy(fx->madt, "APIC", 4);
    uint32_t off = 44u;
    fx->madt[off] = 0x0Cu; fx->madt[off + 1] = 24u;
    wr64(fx->madt + off + 8u, UINT64_C(0x08000000));
    fx->madt[off + 20u] = 3u;
    off += 24u;
    for (uint32_t i = 0; i < 2; i++) {
        fx->madt[off] = 0x0Bu; fx->madt[off + 1] = 80u;
        wr32(fx->madt + off + 12u, 1u);
        wr64(fx->madt + off + 60u, UINT64_C(0x09000000) + i * UINT64_C(0x20000));
        wr64(fx->madt + off + 68u, mpidrs[i]);
        off += 80u;
    }
    fx->madt[off] = 0x0Eu; fx->madt[off + 1] = 16u;
    wr64(fx->madt + off + 4u, UINT64_C(0x080a0000));
    wr32(fx->madt + off + 12u, 0x00400000u);
    off += 16u;
    wr32(fx->madt + 4, off);

    struct aarch64_acpi_info info;
    uint64_t out_mpidrs[4];
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 4u));
    assert_eq(1u, info.gicr_region_count);
    assert_eq(UINT64_C(0x080a0000), info.gicr_region[0].base);
    assert_eq(UINT64_C(0x00400000), info.gicr_region[0].size);
    assert_false(info.gicr_region[0].from_gicc);

    /* Now 0x0B-only (no 0x0E): out-of-order contiguous 0x20000 + isolated frame */
    memset(fx->madt, 0, sizeof(fx->madt));
    memcpy(fx->madt, "APIC", 4);
    off = 44u;
    fx->madt[off] = 0x0Cu; fx->madt[off + 1] = 24u;
    wr64(fx->madt + off + 8u, UINT64_C(0x08000000));
    fx->madt[off + 20u] = 3u;
    off += 24u;
    const uint64_t bases[4] = {
        UINT64_C(0x080c0000), /* 2nd in contiguous pair */
        UINT64_C(0x09100000), /* isolated */
        UINT64_C(0x080a0000), /* 1st in contiguous pair */
        UINT64_C(0x080e0000), /* 3rd in contiguous run */
    };
    for (uint32_t i = 0; i < 4; i++) {
        fx->madt[off] = 0x0Bu; fx->madt[off + 1] = 80u;
        wr32(fx->madt + off + 12u, 1u);
        wr64(fx->madt + off + 60u, bases[i]);
        wr64(fx->madt + off + 68u, mpidrs[i]);
        off += 80u;
    }
    wr32(fx->madt + 4, off);

    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 4u));
    assert_eq(2u, info.gicr_region_count);
    assert_eq(UINT64_C(0x080a0000), info.gicr_region[0].base);
    assert_eq(UINT64_C(0x00060000), info.gicr_region[0].size);
    assert_false(info.gicr_region[0].from_gicc);
    assert_eq(UINT64_C(0x09100000), info.gicr_region[1].base);
    assert_eq(UINT64_C(0x00020000), info.gicr_region[1].size);
    assert_true(info.gicr_region[1].from_gicc);

    /* Verify dtb_init() propagates from_gicc via dtb_gicr_region_from_gicc() */
    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION;
    ctx.size = sizeof(ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    ctx.firmware.acpi_rsdp = rsdp;
    host_test_mpidr_el1 = 0;
    dtb_init(&ctx);
    assert_eq(2u, dtb_gicr_region_count());
    assert_eq(0u, dtb_gicr_stride());
    assert_false(dtb_gicr_region_from_gicc(0u));
    assert_true(dtb_gicr_region_from_gicc(1u));

    free(fx);
}

static void test_acpi_madt_its_and_iort_pack_and_overflow(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0, 1 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2);

    /* Append 2 MADT Type 0x0F ITS entries */
    uint32_t madt_off = 44u + 24u + 16u + 2u * 80u;
    fx->madt[madt_off] = 0x0Fu; fx->madt[madt_off + 1] = 20u;
    wr32(fx->madt + madt_off + 4u, 7u);
    wr64(fx->madt + madt_off + 8u, UINT64_C(0x08080000));
    madt_off += 20u;
    fx->madt[madt_off] = 0x0Fu; fx->madt[madt_off + 1] = 20u;
    wr32(fx->madt + madt_off + 4u, 9u);
    wr64(fx->madt + madt_off + 8u, UINT64_C(0x08090000));
    madt_off += 20u;
    wr32(fx->madt + 4, madt_off);

    /* MCFG with segment 0 */
    memcpy(fx->mcfg[0], "MCFG", 4);
    wr32(fx->mcfg[0] + 4, 60u);
    wr64(fx->mcfg[0] + 44u, UINT64_C(0x4010000000));
    wr16(fx->mcfg[0] + 52u, 0u);
    fx->mcfg[0][54] = 0u;
    fx->mcfg[0][55] = 0xFFu;

    /* Build IORT:
     * Node 0 @ 48: Type 0 (ITS Group, len 24, its_id=7)
     * Node 1 @ 72: Type 4 (SMMUv3, len 20)
     * Node 2 @ 92: Type 2 (Root Complex, segment 0, 4 ID maps):
     *   map0: input=0x100, id_count=0 (single dev), out=0x200, ref=48 (ITS 7), flags=0
     *   map1: input=0x0, id_count=0xFFFF, out=0x1000, ref=48 (ITS 7), flags=1 (Single Mapping)
     *   map2: input=0x200, id_count=0x10, out=0x300, ref=72 (SMMU -> skipped)
     *   map3: valid ref=48
     * Node 3 @ 204: Type 2 (Root Complex, malicious id_map_count=0x20000000 -> overflow rejected)
     */
    uint8_t iort[512];
    memset(iort, 0, sizeof(iort));
    memcpy(iort, "IORT", 4);
    wr32(iort + 36u, 4u);  /* node_count */
    wr32(iort + 40u, 48u); /* node_offset */

    /* Node 0: Type 0 ITS Group at 48, len 24 */
    iort[48] = 0u; wr16(iort + 49, 24u);
    wr32(iort + 48 + 16, 1u); /* its_count */
    wr32(iort + 48 + 20, 7u); /* its_id */

    /* Node 1: Type 4 SMMU at 72, len 20 */
    iort[72] = 4u; wr16(iort + 73, 20u);

    /* Node 2: Type 2 Root Complex at 92, len 32 + 3*20 = 92 */
    iort[92] = 2u; wr16(iort + 93, 92u);
    wr32(iort + 92 + 8, 3u);   /* num_id_maps */
    wr32(iort + 92 + 12, 32u); /* id_map_off */
    wr32(iort + 92 + 28, 0u);  /* pci_segment_number = 0 */
    /* map 0 */
    wr32(iort + 92 + 32 + 0, 0x100u);
    wr32(iort + 92 + 32 + 4, 0u);      /* closed interval id_count=0 */
    wr32(iort + 92 + 32 + 8, 0x200u);
    wr32(iort + 92 + 32 + 12, 48u);    /* ITS Group */
    wr32(iort + 92 + 32 + 16, 0u);
    /* map 1 (Single Mapping) */
    wr32(iort + 92 + 52 + 0, 0x0u);
    wr32(iort + 92 + 52 + 4, 0xFFFFu);
    wr32(iort + 92 + 52 + 8, 0x1000u);
    wr32(iort + 92 + 52 + 12, 48u);
    wr32(iort + 92 + 52 + 16, 1u);     /* flags bit 0 = Single Mapping */
    /* map 2 (SMMU target -> skipped) */
    wr32(iort + 92 + 72 + 0, 0x200u);
    wr32(iort + 92 + 72 + 4, 0x10u);
    wr32(iort + 92 + 72 + 8, 0x300u);
    wr32(iort + 92 + 72 + 12, 72u);    /* Type 4 SMMU */
    wr32(iort + 92 + 72 + 16, 0u);

    /* Node 3: Type 2 malicious overflow at 184, len 32 */
    iort[184] = 2u; wr16(iort + 185, 32u);
    wr32(iort + 184 + 8, 0x10000001u); /* would overflow 32-bit * 20 */
    wr32(iort + 184 + 12, 32u);
    wr32(iort + 184 + 28, 1u);

    uint32_t iort_len = 184u + 32u;
    wr32(iort + 4, iort_len);
    fix_acpi_csum(iort, iort_len);

    /* Wire all 5 tables into XSDT: SPCR, MADT, GTDT, MCFG, IORT */
    wr32(fx->xsdt + 4, 36u + 5u * 8u);
    wr64(fx->xsdt + 36u, (uint64_t)(uintptr_t)fx->spcr);
    wr64(fx->xsdt + 44u, (uint64_t)(uintptr_t)fx->madt);
    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)fx->gtdt);
    wr64(fx->xsdt + 60u, (uint64_t)(uintptr_t)fx->mcfg[0]);
    wr64(fx->xsdt + 68u, (uint64_t)(uintptr_t)iort);

    /* Pack all 5 tables through UEFI acpi_early.c and re-parse from packed copy */
    uint32_t total_bytes = 0u, pages = 0u;
    struct aarch64_acpi_info info;
    assert_eq(0, aarch64_acpi_measure_handoff(rsdp, &total_bytes, &pages, &info));
    assert_true(pages >= 1u);
    uint8_t *packed = calloc(pages, 4096u);
    assert_not_null(packed);
    assert_eq(0, aarch64_acpi_pack_handoff(rsdp, packed, pages * 4096u,
                                           (uint64_t)(uintptr_t)packed, &info));

    uint64_t out_mpidrs[2];
    assert_eq(0, aarch64_acpi_parse((uint64_t)(uintptr_t)packed, 0u, &info, out_mpidrs, 2u));
    assert_eq(2u, info.its_count);
    assert_eq(7u, info.its[0].its_id);
    assert_eq(UINT64_C(0x08080000), info.its[0].base_addr);
    assert_eq(UINT64_C(0x20000), info.its[0].size);
    assert_eq(9u, info.its[1].its_id);
    assert_eq(UINT64_C(0x08090000), info.its[1].base_addr);

    assert_eq(2u, info.iort_map_count);
    assert_eq(0u, info.iort_maps[0].segment);
    assert_eq(0x100u, info.iort_maps[0].input_base);
    assert_eq(0u, info.iort_maps[0].id_count);
    assert_eq(0x200u, info.iort_maps[0].output_base);
    assert_eq(7u, info.iort_maps[0].its_id);
    assert_false(info.iort_maps[0].single_map);

    assert_eq(0u, info.iort_maps[1].segment);
    assert_eq(0x1000u, info.iort_maps[1].output_base);
    assert_true(info.iort_maps[1].single_map);

    /* Verify dtb_init() imports ITS + IORT into s_pcie_topology, and
     * switching to a clean ACPI without ITS zeroes old s_pcie_topology. */
    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION;
    ctx.size = sizeof(ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    ctx.firmware.acpi_rsdp = (uint64_t)(uintptr_t)packed;
    host_test_mpidr_el1 = 0;
    dtb_init(&ctx);

    const struct aarch64_pcie_topology *topo = aarch64_pcie_topology_get();
    assert_eq(2u, topo->its_count);
    assert_true(topo->its[0].valid);
    assert_eq(7u, topo->its[0].its_id);
    assert_eq(UINT64_C(0x08080000), topo->its[0].reg_cpu_base);
    assert_eq(1u, topo->root_count);
    assert_eq(2u, topo->roots[0].msi_map_count);
    assert_true(topo->roots[0].msi_maps[0].is_iort);
    assert_false(topo->roots[0].msi_maps[0].single_map);
    assert_true(topo->roots[0].msi_maps[1].single_map);

    /* Re-init with ACPI lacking ITS/IORT -> must completely zero s_pcie_topology */
    uint64_t rsdp2 = build_acpi_fixture(fx, mpidrs, 2);
    ctx.firmware.acpi_rsdp = rsdp2;
    dtb_init(&ctx);
    assert_eq(0u, topo->its_count);
    assert_eq(0u, topo->root_count);
    assert_eq(0u, topo->roots[0].msi_map_count);

    free(packed);
    free(fx);
}

static void build_opi6p_dbg2_table(uint8_t *tbl, uint64_t addr, uint16_t subtype)
{
    memset(tbl, 0, 92u);
    memcpy(tbl, "DBG2", 4);
    wr32(tbl + 4u, 92u);
    wr32(tbl + 36u, 44u); /* OffsetDbgDeviceInfo */
    wr32(tbl + 40u, 1u);  /* NumberDbgDeviceInfo */
    uint8_t *dev = tbl + 44u;
    dev[0] = 0u;
    wr16(dev + 1u, 48u);
    dev[3] = 1u;
    wr16(dev + 4u, 10u);
    wr16(dev + 6u, 38u);
    wr16(dev + 12u, 0x8000u);
    wr16(dev + 14u, subtype);
    wr16(dev + 18u, 22u);
    wr16(dev + 20u, 34u);
    dev[22] = 0u;
    dev[23] = 32u;
    dev[25] = 3u;
    wr64(dev + 26u, addr);
    wr32(dev + 34u, 0x1000u);
    memcpy(dev + 38u, "\\_SB.COM2", 10);
    fix_acpi_csum(tbl, 92u);
}

static void test_acpi_dbg2_fallback_and_spcr_precedence(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0xA00u, 0xB00u };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    uint8_t dbg2[92];
    build_opi6p_dbg2_table(dbg2, UINT64_C(0x040D0000), 0x0003u);

    /* Case 1: SPCR absent, DBG2 present -> fallback to DBG2 PL011 @ 0x040D0000 */
    wr32(fx->xsdt + 4u, 36u + 3u * 8u);
    wr64(fx->xsdt + 36u, (uint64_t)(uintptr_t)dbg2);
    wr64(fx->xsdt + 44u, (uint64_t)(uintptr_t)fx->madt);
    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)fx->gtdt);

    struct aarch64_acpi_info info;
    uint64_t out_mpidrs[2] = { 0 };
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 2u));
    assert_eq(UINT64_C(0x040D0000), info.dbg2_base);
    assert_eq(AARCH64_ACPI_SPCR_IFACE_PL011, info.dbg2_iface);
    assert_eq(UINT64_C(0x040D0000), info.spcr_base);
    assert_eq(AARCH64_ACPI_SPCR_IFACE_PL011, info.spcr_iface);

    /* Case 2: Both DBG2 (first) and SPCR (second) present -> SPCR wins */
    wr32(fx->xsdt + 4u, 36u + 4u * 8u);
    wr64(fx->xsdt + 36u, (uint64_t)(uintptr_t)dbg2);
    wr64(fx->xsdt + 44u, (uint64_t)(uintptr_t)fx->spcr);
    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)fx->madt);
    wr64(fx->xsdt + 60u, (uint64_t)(uintptr_t)fx->gtdt);

    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 2u));
    assert_eq(UINT64_C(0x040D0000), info.dbg2_base);
    assert_eq(UINT64_C(0x09000000), info.spcr_base);
    assert_eq(AARCH64_ACPI_SPCR_IFACE_PL011, info.spcr_iface);

    /* Case 3: Bad DBG2 checksum -> ignored cleanly */
    dbg2[9] ^= 0x55u;
    wr32(fx->xsdt + 4u, 36u + 3u * 8u);
    wr64(fx->xsdt + 36u, (uint64_t)(uintptr_t)dbg2);
    wr64(fx->xsdt + 44u, (uint64_t)(uintptr_t)fx->madt);
    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)fx->gtdt);
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 2u));
    assert_eq(0ULL, info.dbg2_base);
    assert_eq(0ULL, info.spcr_base);

    free(fx);
}

static void test_acpi_platform_opi6p_pl011_irq_fallback(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0x00u, 0x01u };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    uint8_t dbg2[92];
    build_opi6p_dbg2_table(dbg2, UINT64_C(0x040D0000), 0x0003u);

    /* OPI6PLUS: no SPCR, DBG2 identifies \_SB.COM2 PL011 @ 0x040D0000.
     * The DSDT _CRS publishes Interrupt (Level, ActiveHigh, Exclusive)
     * {0x14A} = GSIV 330, which the static ACPI handoff does not carry. */
    wr64(fx->madt + 44u + 8u, UINT64_C(0x0E010000));
    wr32(fx->xsdt + 4u, 36u + 3u * 8u);
    wr64(fx->xsdt + 36u, (uint64_t)(uintptr_t)dbg2);
    wr64(fx->xsdt + 44u, (uint64_t)(uintptr_t)fx->madt);
    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)fx->gtdt);

    run_dtb_init_with_packed_acpi(rsdp);
    assert_eq(UINT64_C(0x040D0000), dtb_pl011_base());
    assert_eq(330u, dtb_pl011_spi());
    assert_eq(0u, dtb_pl011_clock());

    /* QEMU virt ACPI SPCR keeps its own SPI (no cross-board pollution). */
    rsdp = build_acpi_fixture(fx, mpidrs, 2u);
    run_dtb_init_with_packed_acpi(rsdp);
    assert_eq(UINT64_C(0x09000000), dtb_pl011_base());
    assert_eq(33u, dtb_pl011_spi());

    free(fx);
}

static void test_acpi_gtdt_sbsa_watchdog_parse(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0, 1 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    /* Orange Pi 6 Plus GTDT (132 bytes): 1 Platform Timer at offset 0x68 (104),
     * Type 1 (ARM SBSA Generic Watchdog, len 28):
     *   RefreshFrame = 0x16008000, ControlFrame = 0x16003000, GSIV = 0x198 */
    uint8_t gtdt[132];
    memset(gtdt, 0, sizeof(gtdt));
    memcpy(gtdt, "GTDT", 4);
    wr32(gtdt + 4u, 132u);
    wr32(gtdt + 56u, 30u); /* NS EL1 timer GSIV */
    wr32(gtdt + 64u, 27u); /* Virtual timer GSIV */
    wr32(gtdt + 88u, 1u);  /* Platform Timer Count */
    wr32(gtdt + 92u, 104u);/* Platform Timer Offset */

    uint8_t *wdt = gtdt + 104u;
    wdt[0] = 1u;           /* Type 1 = ARM Generic Watchdog */
    wr16(wdt + 1u, 28u);   /* Length */
    wr64(wdt + 4u, UINT64_C(0x16008000));
    wr64(wdt + 12u, UINT64_C(0x16003000));
    wr32(wdt + 20u, 0x198u);
    fix_acpi_csum(gtdt, sizeof(gtdt));

    wr64(fx->xsdt + 52u, (uint64_t)(uintptr_t)gtdt);

    struct aarch64_acpi_info info;
    uint64_t out_mpidrs[2] = { 0 };
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 2u));
    assert_eq(UINT64_C(0x16008000), info.wdt_refresh_base);
    assert_eq(UINT64_C(0x16003000), info.wdt_control_base);

    /* Propagates through dtb_init() */
    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION;
    ctx.size = sizeof(ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    ctx.firmware.acpi_rsdp = rsdp;
    host_test_mpidr_el1 = 0;
    dtb_init(&ctx);
    assert_eq(UINT64_C(0x16003000), dtb_wdt_control_base());
    assert_eq(UINT64_C(0x16008000), dtb_wdt_refresh_base());

    free(fx);
}

static void test_acpi_iort_two_hop_rc_smmuv3_its(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0, 1 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    /* MADT Type 0x0F ITS ID 0 @ 0x0E050000 */
    uint32_t madt_off = 44u + 24u + 16u + 2u * 80u;
    fx->madt[madt_off] = 0x0Fu; fx->madt[madt_off + 1] = 20u;
    wr32(fx->madt + madt_off + 4u, 0u);
    wr64(fx->madt + madt_off + 8u, UINT64_C(0x0E050000));
    madt_off += 20u;
    wr32(fx->madt + 4u, madt_off);

    /* Build IORT with:
     *   Node 0 @ 48: Type 0 ITS Group (len 24, its_id=0)
     *   Node 1 @ 72: Type 4 SMMUv3 (len 68 + 2*20 = 108):
     *     id_map[0]: in=0x0, cnt=0xFFFF, out=0x0, ref=48 (ITS 0), flags=0
     *     id_map[1]: in=0x0, cnt=0xFFFF, out=0x5000, ref=48 (ITS 0), flags=1 (single_map -> skipped for RC composition)
     *   Node 2 @ 180: Type 4 SMMUv3 (len 68 + 2*20 = 108) with shifted split ranges:
     *     id_map[0]: in=0x100, cnt=0x0F (0x100..0x10F), out=0x1100, ref=48, flags=0
     *     id_map[1]: in=0x120, cnt=0x0F (0x120..0x12F), out=0x1200, ref=48, flags=0
     *   Node 3 @ 288: Type 2 Root Complex (Seg 0, len 32 + 3*20 = 92):
     *     id_map[0]: in=0x0, cnt=0xFFFF, out=0x0, ref=72 (Node 1 SMMUv3), flags=0  -> exact OPI6P identity 2-hop
     *     id_map[1]: in=0x50, cnt=0x3F (0x50..0x8F), out=0x100 (0x100..0x13F), ref=180 (Node 2 SMMUv3), flags=0
     *                -> intersects Node 2's two ranges:
     *                   [0x50..0x5F] -> [0x1100..0x110F] (cnt=0x0F)
     *                   [0x70..0x7F] -> [0x1200..0x120F] (cnt=0x0F)
     *     id_map[2]: in=0x0, cnt=0xFFFF, out=0x105, ref=180 (Node 2 SMMUv3), flags=1 (RC single_map)
     *                -> 0x105 hits Node 2 id_map[0] -> single_map out=0x1105
     */
    uint8_t iort[512];
    memset(iort, 0, sizeof(iort));
    memcpy(iort, "IORT", 4);
    wr32(iort + 36u, 4u);  /* node_count */
    wr32(iort + 40u, 48u); /* node_offset */

    /* Node 0: Type 0 ITS Group @ 48 */
    iort[48] = 0u; wr16(iort + 49, 24u);
    wr32(iort + 48 + 16, 1u);
    wr32(iort + 48 + 20, 0u);

    /* Node 1: Type 4 SMMUv3 @ 72, len 108 */
    iort[72] = 4u; wr16(iort + 73, 108u);
    wr32(iort + 72 + 8, 2u);   /* num_id_maps */
    wr32(iort + 72 + 12, 68u); /* id_map_off */
    wr32(iort + 72 + 68 + 0, 0x0u);
    wr32(iort + 72 + 68 + 4, 0xFFFFu);
    wr32(iort + 72 + 68 + 8, 0x0u);
    wr32(iort + 72 + 68 + 12, 48u);
    wr32(iort + 72 + 68 + 16, 0u);
    wr32(iort + 72 + 88 + 0, 0x0u);
    wr32(iort + 72 + 88 + 4, 0xFFFFu);
    wr32(iort + 72 + 88 + 8, 0x5000u);
    wr32(iort + 72 + 88 + 12, 48u);
    wr32(iort + 72 + 88 + 16, 1u); /* single_map on SMMU -> skipped */

    /* Node 2: Type 4 SMMUv3 @ 180, len 108 */
    iort[180] = 4u; wr16(iort + 181, 108u);
    wr32(iort + 180 + 8, 2u);
    wr32(iort + 180 + 12, 68u);
    wr32(iort + 180 + 68 + 0, 0x100u);
    wr32(iort + 180 + 68 + 4, 0x0Fu);
    wr32(iort + 180 + 68 + 8, 0x1100u);
    wr32(iort + 180 + 68 + 12, 48u);
    wr32(iort + 180 + 68 + 16, 0u);
    wr32(iort + 180 + 88 + 0, 0x120u);
    wr32(iort + 180 + 88 + 4, 0x0Fu);
    wr32(iort + 180 + 88 + 8, 0x1200u);
    wr32(iort + 180 + 88 + 12, 48u);
    wr32(iort + 180 + 88 + 16, 0u);

    /* Node 3: Type 2 Root Complex @ 288, len 92 */
    iort[288] = 2u; wr16(iort + 289, 92u);
    wr32(iort + 288 + 8, 3u);
    wr32(iort + 288 + 12, 32u);
    wr32(iort + 288 + 28, 0u); /* segment 0 */
    /* RC map 0 */
    wr32(iort + 288 + 32 + 0, 0x0u);
    wr32(iort + 288 + 32 + 4, 0xFFFFu);
    wr32(iort + 288 + 32 + 8, 0x0u);
    wr32(iort + 288 + 32 + 12, 72u);
    wr32(iort + 288 + 32 + 16, 0u);
    /* RC map 1 */
    wr32(iort + 288 + 52 + 0, 0x50u);
    wr32(iort + 288 + 52 + 4, 0x3Fu);
    wr32(iort + 288 + 52 + 8, 0x100u);
    wr32(iort + 288 + 52 + 12, 180u);
    wr32(iort + 288 + 52 + 16, 0u);
    /* RC map 2 (single_map) */
    wr32(iort + 288 + 72 + 0, 0x0u);
    wr32(iort + 288 + 72 + 4, 0xFFFFu);
    wr32(iort + 288 + 72 + 8, 0x105u);
    wr32(iort + 288 + 72 + 12, 180u);
    wr32(iort + 288 + 72 + 16, 1u);

    uint32_t iort_len = 288u + 92u;
    wr32(iort + 4u, iort_len);
    fix_acpi_csum(iort, iort_len);

    xsdt_append_table(fx, iort);

    struct aarch64_acpi_info info;
    uint64_t out_mpidrs[2] = { 0 };
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 2u));
    assert_eq(4u, info.iort_map_count);

    /* Composed 0: OPI6P identity 0..0xFFFF -> 0..0xFFFF @ ITS 0 */
    assert_eq(0u, info.iort_maps[0].segment);
    assert_eq(0x0u, info.iort_maps[0].input_base);
    assert_eq(0xFFFFu, info.iort_maps[0].id_count);
    assert_eq(0x0u, info.iort_maps[0].output_base);
    assert_eq(0u, info.iort_maps[0].its_id);
    assert_false(info.iort_maps[0].single_map);

    /* Composed 1: [0x50..0x5F] -> [0x1100..0x110F] */
    assert_eq(0x50u, info.iort_maps[1].input_base);
    assert_eq(0x0Fu, info.iort_maps[1].id_count);
    assert_eq(0x1100u, info.iort_maps[1].output_base);
    assert_false(info.iort_maps[1].single_map);

    /* Composed 2: [0x70..0x7F] -> [0x1200..0x120F] */
    assert_eq(0x70u, info.iort_maps[2].input_base);
    assert_eq(0x0Fu, info.iort_maps[2].id_count);
    assert_eq(0x1200u, info.iort_maps[2].output_base);
    assert_false(info.iort_maps[2].single_map);

    /* Composed 3: RC single_map 0x105 -> 0x1105 */
    assert_eq(0x1105u, info.iort_maps[3].output_base);
    assert_true(info.iort_maps[3].single_map);

    free(fx);
}

static void test_acpi_mcfg_same_segment_disjoint_buses(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0, 1 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    /* Exact Orange Pi 6 Plus MCFG: Segment 0 with two non-contiguous bus ranges
     * sharing Base=0x20000000: Bus 0x60..0x7F and Bus 0x30..0x4F */
    mcfg_init_table(fx->mcfg[0], 44u + 2u * 16u);
    mcfg_write_entry(fx->mcfg[0], 0u, UINT64_C(0x20000000), 0u, 0x60u, 0x7Fu);
    mcfg_write_entry(fx->mcfg[0], 1u, UINT64_C(0x20000000), 0u, 0x30u, 0x4Fu);
    xsdt_append_table(fx, fx->mcfg[0]);

    struct aarch64_acpi_info info;
    uint64_t out_mpidrs[2] = { 0 };
    assert_eq(0, aarch64_acpi_parse(rsdp, 0u, &info, out_mpidrs, 2u));
    assert_eq(2u, info.mcfg_count);
    assert_eq(0u, info.mcfg[0].segment);
    assert_eq(0x60u, info.mcfg[0].bus_start);
    assert_eq(0x7Fu, info.mcfg[0].bus_end);
    assert_eq(0u, info.mcfg[1].segment);
    assert_eq(0x30u, info.mcfg[1].bus_start);
    assert_eq(0x4Fu, info.mcfg[1].bus_end);

    /* Verify dtb_init() computes distinct effective ECAM bases */
    run_dtb_init_with_packed_acpi(rsdp);
    const struct aarch64_pcie_topology *topo = aarch64_pcie_topology_get();
    assert_eq(2u, topo->root_count);
    assert_eq(0u, topo->roots[0].domain);
    assert_eq(0x60u, topo->roots[0].bus_start);
    assert_eq(0x7Fu, topo->roots[0].bus_end);
    assert_eq(UINT64_C(0x26000000), topo->roots[0].reg_cpu_base);
    assert_eq(UINT64_C(0x2000000), topo->roots[0].reg_size);

    assert_eq(0u, topo->roots[1].domain);
    assert_eq(0x30u, topo->roots[1].bus_start);
    assert_eq(0x4Fu, topo->roots[1].bus_end);
    assert_eq(UINT64_C(0x23000000), topo->roots[1].reg_cpu_base);
    assert_eq(UINT64_C(0x2000000), topo->roots[1].reg_size);

    free(fx);
}

static void test_acpi_mcfg_sky1_crs_fallback(void)
{
    struct acpi_fixture *fx = calloc(1, sizeof(*fx));
    assert_not_null(fx);
    uint64_t mpidrs[2] = { 0, 1 };
    uint64_t rsdp = build_acpi_fixture(fx, mpidrs, 2u);

    /* Sky1 / OPI6P: GICD @ 0x0E010000 and two non-contiguous ECAM roots on
     * segment 0 sharing MCFG base 0x20000000. */
    wr64(fx->madt + 44u + 8u, UINT64_C(0x0E010000));
    mcfg_init_table(fx->mcfg[0], 44u + 2u * 16u);
    mcfg_write_entry(fx->mcfg[0], 0u, UINT64_C(0x20000000), 0u, 0x60u, 0x7Fu);
    mcfg_write_entry(fx->mcfg[0], 1u, UINT64_C(0x20000000), 0u, 0x30u, 0x4Fu);
    xsdt_append_table(fx, fx->mcfg[0]);

    run_dtb_init_with_packed_acpi(rsdp);
    const struct aarch64_pcie_topology *topo = aarch64_pcie_topology_get();
    assert_eq(2u, topo->root_count);
    assert_eq(UINT64_C(0x26000000), topo->roots[0].reg_cpu_base);
    assert_eq(UINT64_C(0x23000000), topo->roots[1].reg_cpu_base);

    /* Both roots carry the DSDT _CRS fallback apertures. */
    for (uint32_t r = 0u; r < 2u; r++) {
        const struct aarch64_pcie_root_desc *root = &topo->roots[r];
        bool have32 = false, have64 = false;
        for (uint8_t k = 0u; k < root->range_count; k++) {
            const struct aarch64_pcie_range *rng = &root->ranges[k];
            if (rng->space == PCI_SPACE_MMIO32 &&
                rng->pci_base == UINT64_C(0x30000000) &&
                rng->cpu_base == UINT64_C(0x30000000) &&
                rng->size == UINT64_C(0x50000000)) {
                have32 = true;
            }
            if (rng->space == PCI_SPACE_MMIO64 &&
                rng->pci_base == UINT64_C(0x0800000000) &&
                rng->cpu_base == UINT64_C(0x0800000000) &&
                rng->size == UINT64_C(0x1400000000)) {
                have64 = true;
            }
        }
        assert_true(have32);
        assert_true(have64);
    }
    free(fx);
}

HOST_CASE(aarch64_topology_parse, test_acpi_65_cpus_multipage_and_dup_reject, NULL, test_acpi_65_cpus_multipage_and_dup_reject, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_parse_ignores_garbage_caller_state, NULL, test_acpi_parse_ignores_garbage_caller_state, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_platform_entry_and_gate, NULL, test_acpi_platform_entry_and_gate, NULL);
HOST_CASE(aarch64_topology_parse, test_dtb_65_cpus_and_dup_reject, NULL, test_dtb_65_cpus_and_dup_reject, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_parse_mcfg_basic_and_bus_start_nonzero, NULL, test_acpi_parse_mcfg_basic_and_bus_start_nonzero, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_parse_mcfg_validation_and_limits, NULL, test_acpi_parse_mcfg_validation_and_limits, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_handoff_pack_mcfg_roundtrip, NULL, test_acpi_handoff_pack_mcfg_roundtrip, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_platform_pcie_topology_handoff, NULL, test_acpi_platform_pcie_topology_handoff, NULL);
HOST_CASE(aarch64_topology_parse, test_dtb_bcm2835_mbox_parse, NULL, test_dtb_bcm2835_mbox_parse, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_madt_0x0b_0x0e_priority_and_merge, NULL, test_acpi_madt_0x0b_0x0e_priority_and_merge, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_madt_its_and_iort_pack_and_overflow, NULL, test_acpi_madt_its_and_iort_pack_and_overflow, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_dbg2_fallback_and_spcr_precedence, NULL, test_acpi_dbg2_fallback_and_spcr_precedence, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_platform_opi6p_pl011_irq_fallback, NULL, test_acpi_platform_opi6p_pl011_irq_fallback, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_gtdt_sbsa_watchdog_parse, NULL, test_acpi_gtdt_sbsa_watchdog_parse, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_iort_two_hop_rc_smmuv3_its, NULL, test_acpi_iort_two_hop_rc_smmuv3_its, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_mcfg_same_segment_disjoint_buses, NULL, test_acpi_mcfg_same_segment_disjoint_buses, NULL);
HOST_CASE(aarch64_topology_parse, test_acpi_mcfg_sky1_crs_fallback, NULL, test_acpi_mcfg_sky1_crs_fallback, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
