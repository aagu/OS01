/* @os01-test
 * id: test_boot_loader_suite
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: boot-loader-suite
 * scenarios: [boot.lma.validate_elf, boot.uefi.fdt_early.default, boot.uefi.config, boot.uefi.devpath, boot.uefi.aarch64_handoff_cache, boot.uefi.aarch64_memory]
 */
/* ── Aggregated from test_aarch64_boot_elf.c ── */
/* AArch64 UEFI kernel-ELF validator, two layout instances (LMA Task 2).
 *
 * The production boot/uefi/arch/aarch64/elf.c is compiled TWICE from the
 * same source: once with the default layout (0x40000000, exporting
 * aarch64_elf_validate / aarch64_page_interval) and once with the
 * relocated layout (AARCH64_BOOT_BLOCK_BASE=0x42000000, compile-time
 * renamed to aarch64_elf_validate_alt / aarch64_page_interval_alt).
 * One fixture builder emits synthetic ET_EXEC images from explicit
 * expected addresses — the test never derives addresses from the
 * production macros, so a stale default in loader.h cannot satisfy it.
 *
 * The default instance only accepts the valid default ELF. The alt
 * instance accepts its valid relocated ELF and rejects one
 * representative per invalid class: entry mismatch (the only class
 * with a dedicated error category), a 3-byte file entry (incomplete
 * instruction), a non-executable boot segment, a segment below the
 * LMA, a broken high-half VMA/PA relation, and a segment whose
 * memsz rounds past the handoff window.
 */
#include "test_framework.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../../boot/uefi/arch/aarch64/loader.h"

/* The relocated instance is the same production source compiled with
 * -DAARCH64_BOOT_BLOCK_BASE=0x42000000 and renamed exports. */
int aarch64_elf_validate_alt(const void *image, uint64_t image_size,
                             uint64_t *entry_out);
int aarch64_page_interval_alt(uint64_t paddr, uint64_t memsz,
                              uint64_t *start_out, uint64_t *pages_out);

#define FIXTURE_PAGE_OFFSET UINT64_C(0xffff000000000000)
#define FIXTURE_DEFAULT_BASE UINT64_C(0x40000000)
#define FIXTURE_ALT_BASE    UINT64_C(0x42000000)

#define FIX_EHDR_SIZE 64
#define FIX_PHOFF     FIX_EHDR_SIZE
#define FIX_PHENTSIZE 56
#define FIX_PAYLOAD   0x400
#define FIX_MAX_SEGS  6
#define FIX_BUF_SIZE  (FIX_PHOFF + FIX_MAX_SEGS * 0x1000 + FIX_PAYLOAD)

struct fixture_seg {
    uint32_t flags;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
};

struct elf_fixture {
    uint64_t entry;
    struct fixture_seg segs[FIX_MAX_SEGS];
    uint16_t seg_count;
};

static void fill_valid_fixture(struct elf_fixture *f, uint64_t base)
{
    uint64_t entry = base + UINT64_C(0x80000);
    uint64_t boot_block_end = base + UINT64_C(0x1000000);

    memset(f, 0, sizeof(*f));
    f->entry = entry;
    f->seg_count = 4;
    /* Identity boot segment: PF_R|PF_W|PF_X, 4-byte entry instruction
     * fully covered by p_filesz. */
    f->segs[0].flags = UINT32_C(7);
    f->segs[0].vaddr = entry;
    f->segs[0].paddr = entry;
    f->segs[0].filesz = 8;
    f->segs[0].memsz = 0x1000;
    /* Two byte-disjoint segments sharing one allocation page. */
    f->segs[1].flags = UINT32_C(5);
    f->segs[1].vaddr = FIXTURE_PAGE_OFFSET + entry + UINT64_C(0x1000);
    f->segs[1].paddr = entry + UINT64_C(0x1000);
    f->segs[1].filesz = 0x800;
    f->segs[1].memsz = 0x800;
    f->segs[2].flags = UINT32_C(6);
    f->segs[2].vaddr = FIXTURE_PAGE_OFFSET + entry + UINT64_C(0x1800);
    f->segs[2].paddr = entry + UINT64_C(0x1800);
    f->segs[2].filesz = 0x800;
    f->segs[2].memsz = 0x800;
    /* Final page abuts boot_block_end exactly (legal boundary). */
    f->segs[3].flags = UINT32_C(6);
    f->segs[3].vaddr = FIXTURE_PAGE_OFFSET + (boot_block_end - UINT64_C(0x1000));
    f->segs[3].paddr = boot_block_end - UINT64_C(0x1000);
    f->segs[3].filesz = 0x1000;
    f->segs[3].memsz = 0x1000;
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put_le64(uint8_t *p, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static size_t build_elf(const struct elf_fixture *f, uint8_t *buf)
{
    uint16_t i;

    memset(buf, 0, FIX_BUF_SIZE);
    /* ELF64 little-endian ET_EXEC AArch64 header. */
    buf[0] = 0x7f;
    buf[1] = 'E';
    buf[2] = 'L';
    buf[3] = 'F';
    buf[4] = 2;  /* ELFCLASS64 */
    buf[5] = 1;  /* ELFDATA2LSB */
    buf[6] = 1;  /* EV_CURRENT */
    put_le16(buf + 16, 2);   /* e_type = ET_EXEC */
    put_le16(buf + 18, 183); /* e_machine = EM_AARCH64 */
    put_le32(buf + 20, 1);   /* e_version */
    put_le64(buf + 24, f->entry);
    put_le64(buf + 32, FIX_PHOFF);
    put_le16(buf + 52, FIX_EHDR_SIZE);
    put_le16(buf + 54, FIX_PHENTSIZE);
    put_le16(buf + 56, f->seg_count);
    for (i = 0; i < f->seg_count; i++) {
        uint8_t *ph = buf + FIX_PHOFF + (size_t)i * FIX_PHENTSIZE;
        uint64_t off = FIX_PAYLOAD + (uint64_t)i * 0x1000;

        put_le32(ph + 0, 1);            /* p_type = PT_LOAD */
        put_le32(ph + 4, f->segs[i].flags);
        put_le64(ph + 8, off);          /* p_offset */
        put_le64(ph + 16, f->segs[i].vaddr);
        put_le64(ph + 24, f->segs[i].paddr);
        put_le64(ph + 32, f->segs[i].filesz);
        put_le64(ph + 40, f->segs[i].memsz);
        put_le64(ph + 48, 0x1000);      /* p_align */
    }
    return FIX_PAYLOAD + (size_t)f->seg_count * 0x1000;
}

/* Two call entries, one per linked production instance. */
static int validate_default(const void *image, uint64_t size, uint64_t *entry)
{
    return aarch64_elf_validate(image, size, entry);
}

static int validate_alt(const void *image, uint64_t size, uint64_t *entry)
{
    return aarch64_elf_validate_alt(image, size, entry);
}

static void expect_valid(int (*validate)(const void *, uint64_t, uint64_t *),
                         const struct elf_fixture *f, uint64_t expect_entry)
{
    uint8_t buf[FIX_BUF_SIZE];
    size_t size = build_elf(f, buf);
    uint64_t entry = 0;

    assert_eq(0, validate(buf, (uint64_t)size, &entry));
    assert_eq(expect_entry, entry);
}

static void expect_reject(int (*validate)(const void *, uint64_t, uint64_t *),
                          const struct elf_fixture *f)
{
    uint8_t buf[FIX_BUF_SIZE];
    size_t size = build_elf(f, buf);
    uint64_t entry = 0;

    assert_true(validate(buf, (uint64_t)size, &entry) != 0);
}

static void test_default_layout_valid_elf(void)
{
    struct elf_fixture f;

    fill_valid_fixture(&f, FIXTURE_DEFAULT_BASE);
    expect_valid(validate_default, &f, FIXTURE_DEFAULT_BASE + UINT64_C(0x80000));
}

static void test_alt_layout_valid_elf(void)
{
    struct elf_fixture f;

    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    expect_valid(validate_alt, &f, FIXTURE_ALT_BASE + UINT64_C(0x80000));
}

static void test_alt_layout_rejections(void)
{
    struct elf_fixture f;
    int rc;
    uint8_t buf[FIX_BUF_SIZE];
    size_t size;
    uint64_t entry;

    /* Entry mismatch: the only class with a dedicated error category. */
    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    f.entry = FIXTURE_DEFAULT_BASE + UINT64_C(0x80000);
    size = build_elf(&f, buf);
    rc = validate_alt(buf, (uint64_t)size, &entry);
    assert_true(rc != 0);
#ifdef AARCH64_ELF_ERR_ENTRY_MISMATCH
    assert_eq(AARCH64_ELF_ERR_ENTRY_MISMATCH, rc);
#endif

    /* The 4-byte entry instruction only partly provided by the file. */
    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    f.segs[0].filesz = 3;
    expect_reject(validate_alt, &f);

    /* Boot segment without PF_X. */
    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    f.segs[0].flags = UINT32_C(6);
    expect_reject(validate_alt, &f);

    /* A second identity segment below the LMA. */
    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    f.seg_count = 5;
    f.segs[4].flags = UINT32_C(7);
    f.segs[4].vaddr = FIXTURE_ALT_BASE;
    f.segs[4].paddr = FIXTURE_ALT_BASE;
    f.segs[4].filesz = 0x100;
    f.segs[4].memsz = 0x100;
    expect_reject(validate_alt, &f);

    /* High-half VMA/PA relation broken. */
    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    f.segs[1].vaddr += UINT64_C(0x1000);
    expect_reject(validate_alt, &f);

    /* p_memsz rounds past the handoff window. */
    fill_valid_fixture(&f, FIXTURE_ALT_BASE);
    f.segs[3].memsz = 0x2000;
    expect_reject(validate_alt, &f);
}

/* ── Aggregated from test_aarch64_fdt_early.c ── */
/* AArch64 loader early-MMIO FDT walker (boot/uefi/arch/aarch64/
 * fdt_early.c) — derives the early console PA and the 2 MiB Device
 * window from the firmware FDT (roadmap P2 hardcode item: head.S
 * Device block slots 0x40..0x4F must come from the platform).
 *
 * The fixture builder emits synthetic device-tree blobs (header +
 * memory reservation + structure + strings blocks) from explicit
 * node/prop lists; expectations are hard values, never derived from
 * the production walker.
 *
 * Cases: the QEMU virt shape (GICv2 with a v2m child + PL011 →
 * console=0x09000000, window=[0x08000000, 0x09200000), 9 blocks),
 * GIC-only, UART-only, no match, far-apart devices past the block
 * cap, 1-cell buses (RPi shape), and one negative per malformed
 * class (bad magic, truncated header, unknown token, old version,
 * oversized offsets, unterminated tree).
 */
#include "page_table_test_runner.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../../boot/uefi/arch/aarch64/loader.h"

/* ── Synthetic FDT builder ─────────────────────────────────────── */

#define FW_MAGIC UINT32_C(0xd00dfeed)
#define FDT_BEGIN_NODE_TOKEN UINT32_C(0x00000001)
#define FDT_END_NODE_TOKEN   UINT32_C(0x00000002)
#define FDT_PROP_TOKEN       UINT32_C(0x00000003)
#define FDT_END_TOKEN        UINT32_C(0x00000009)

struct fdt_writer {
    uint8_t buf[4096];
    size_t struct_off;
    size_t struct_len;
    size_t strings_off;
    size_t strings_len;
};

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void fw_init(struct fdt_writer *w, uint32_t version)
{
    memset(w->buf, 0, sizeof(w->buf));
    put_be32(w->buf + 0, FW_MAGIC);
    put_be32(w->buf + 20, version);          /* version */
    put_be32(w->buf + 36, 0);                /* size_struct, fixed at emit */
    w->struct_off = 56;                      /* after header + memrsv */
    w->struct_len = 0;
    w->strings_off = sizeof(w->buf) / 2;
    w->strings_len = 0;
}

static void fw_token(struct fdt_writer *w, uint32_t token)
{
    put_be32(w->buf + w->struct_off + w->struct_len, token);
    w->struct_len += 4;
}

static void fw_begin_node(struct fdt_writer *w, const char *name)
{
    size_t n = strlen(name);

    fw_token(w, FDT_BEGIN_NODE_TOKEN);
    memcpy(w->buf + w->struct_off + w->struct_len, name, n + 1);
    w->struct_len += n + 1;
    w->struct_len = (w->struct_len + 3u) & ~(size_t)3;
}

static size_t fw_strings_add(struct fdt_writer *w, const char *name)
{
    size_t off = w->strings_len;
    size_t n = strlen(name) + 1;

    memcpy(w->buf + w->strings_off + off, name, n);
    w->strings_len += n;
    return off;
}

static void fw_prop(struct fdt_writer *w, const char *name,
                    const void *value, size_t len)
{
    put_be32(w->buf + w->struct_off + w->struct_len, FDT_PROP_TOKEN);
    put_be32(w->buf + w->struct_off + w->struct_len + 4, (uint32_t)len);
    put_be32(w->buf + w->struct_off + w->struct_len + 8,
             (uint32_t)fw_strings_add(w, name));
    w->struct_len += 12;
    memcpy(w->buf + w->struct_off + w->struct_len, value, len);
    w->struct_len += len;
    w->struct_len = (w->struct_len + 3u) & ~(size_t)3;
}

static void fw_end_node(struct fdt_writer *w)
{
    fw_token(w, FDT_END_NODE_TOKEN);
}

static void fw_finish(struct fdt_writer *w, size_t *size_out)
{
    fw_token(w, FDT_END_TOKEN);
    w->strings_off = w->struct_off + w->struct_len;
    memmove(w->buf + w->strings_off, w->buf + sizeof(w->buf) / 2,
            w->strings_len);
    put_be32(w->buf + 4, (uint32_t)(w->strings_off + w->strings_len));
    put_be32(w->buf + 8, (uint32_t)w->struct_off);
    put_be32(w->buf + 12, (uint32_t)w->strings_off);
    put_be32(w->buf + 16, w->struct_off);    /* off_mem_rsv */
    put_be32(w->buf + 32, 0);                /* size_strings (unchecked) */
    put_be32(w->buf + 36, (uint32_t)w->struct_len);
    *size_out = w->strings_off + w->strings_len;
}

/* Prop cell values are BIG-endian on the wire (the walker and every
 * FDT consumer load them that way). */
static void cells64(uint32_t *out, uint64_t v)
{
    put_be32((uint8_t *)&out[0], (uint32_t)(v >> 32));
    put_be32((uint8_t *)&out[1], (uint32_t)v);
}

static void prop_u32(struct fdt_writer *w, const char *name, uint32_t v)
{
    uint8_t be[4];

    put_be32(be, v);
    fw_prop(w, name, be, 4);
}

static void prop_reg_2_2(struct fdt_writer *w, const uint64_t *pairs,
                         size_t count)
{
    uint32_t cells[16];

    for (size_t i = 0; i < count; ++i) {
        cells64(&cells[i * 4 + 0], pairs[i * 2 + 0]);   /* address cells */
        cells64(&cells[i * 4 + 2], pairs[i * 2 + 1]);   /* size cells */
    }
    fw_prop(w, "reg", cells, (uint32_t)(count * 16));
}

/* Node shapes. */
static void fw_root(struct fdt_writer *w, unsigned address_cells,
                    unsigned size_cells)
{
    fw_begin_node(w, "");
    prop_u32(w, "#address-cells", address_cells);
    prop_u32(w, "#size-cells", size_cells);
}

static void fw_uart(struct fdt_writer *w, uint64_t base, uint64_t size)
{
    const char compat[] = "arm,pl011\0arm,primecell";
    const uint64_t reg[2] = { base, size };

    fw_begin_node(w, "uart");
    fw_prop(w, "compatible", compat, sizeof(compat));
    prop_reg_2_2(w, reg, 1);
    fw_end_node(w);
}

static void fw_gic(struct fdt_writer *w, uint64_t gicd, uint64_t gicd_size,
                   uint64_t gicc, uint64_t gicc_size, int with_v2m_child,
                   uint64_t v2m, uint64_t v2m_size)
{
    const char compat[] = "arm,cortex-a15-gic";
    const uint64_t reg[4] = { gicd, gicd_size, gicc, gicc_size };

    fw_begin_node(w, "intc");
    fw_prop(w, "compatible", compat, sizeof(compat));
    prop_reg_2_2(w, reg, 2);
    if (with_v2m_child) {
        const char v2m_compat[] = "arm,gic-v2m-frame";
        const uint64_t v2m_reg[2] = { v2m, v2m_size };

        fw_begin_node(w, "v2m");
        fw_prop(w, "compatible", v2m_compat, sizeof(v2m_compat));
        prop_reg_2_2(w, v2m_reg, 1);
        fw_end_node(w);
    }
    fw_end_node(w);
}

/* ── Cases ─────────────────────────────────────────────────────── */

static void test_fdt_early_qemu_virt_shape(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_gic(&w, 0x08000000, 0x10000, 0x08010000, 0x10000, 1,
           0x08020000, 0x1000);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(1, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
    assert_eq(UINT64_C(0x09000000), out.console_base);
    assert_eq(UINT64_C(0x08000000), out.device_base);
    assert_eq(9u, out.device_blocks);
    assert_eq(0u, out.reserved);
}

static void test_fdt_early_gic_only(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_gic(&w, 0x08000000, 0x1000, 0x08010000, 0x2000, 0, 0, 0);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(1, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
    assert_eq(UINT64_C(0), out.console_base);   /* no UART → fallback */
    assert_eq(UINT64_C(0x08000000), out.device_base);
    assert_eq(1u, out.device_blocks);           /* GICC within block 0x40 */
}

static void test_fdt_early_uart_only(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(1, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
    assert_eq(UINT64_C(0x09000000), out.console_base);
    assert_eq(UINT64_C(0x09000000), out.device_base);
    assert_eq(1u, out.device_blocks);
}

static void test_fdt_early_unaligned_base_snapped_down(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09001000, 0x1000);   /* not 2 MiB-aligned */
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(1, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
    assert_eq(UINT64_C(0x09001000), out.console_base);  /* exact PA */
    assert_eq(UINT64_C(0x09000000), out.device_base);   /* snapped */
    assert_eq(1u, out.device_blocks);
}

static void test_fdt_early_no_match(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;
    const char compat[] = "virtio,mmio";
    const uint64_t reg[2] = { 0x0a000000, 0x200 };

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_begin_node(&w, "virtio");
    fw_prop(&w, "compatible", compat, sizeof(compat));
    prop_reg_2_2(&w, reg, 1);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void test_fdt_early_far_apart_devices_rejected(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    /* RPi4-ish shape: UART and GIC over 1 GiB apart → the contiguous
     * 2 MiB-block window would exceed the 1024-block cap. */
    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_gic(&w, 0x4c800000, 0x1000, 0x4c810000, 0x2000, 0, 0, 0);
    fw_uart(&w, 0xfe201000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void test_fdt_early_one_cell_bus(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;
    const char compat[] = "arm,pl011\0arm,primecell";
    uint8_t reg_cells[8];

    put_be32(&reg_cells[0], 0xfe201000);
    put_be32(&reg_cells[4], 0x1000);

    /* RPi shape: #address-cells/#size-cells = 1/1, UART under /soc
     * which re-specifies its own cell counts. */
    fw_init(&w, 17);
    fw_begin_node(&w, "");
    prop_u32(&w, "#address-cells", 1);
    prop_u32(&w, "#size-cells", 1);
    fw_begin_node(&w, "soc");
    prop_u32(&w, "#address-cells", 1);
    prop_u32(&w, "#size-cells", 1);
    fw_begin_node(&w, "uart");
    fw_prop(&w, "compatible", compat, sizeof(compat));
    fw_prop(&w, "reg", reg_cells, sizeof(reg_cells));
    fw_end_node(&w);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(1, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
    assert_eq(UINT64_C(0xfe201000), out.console_base);
    assert_eq(UINT64_C(0xfe200000), out.device_base);
    assert_eq(1u, out.device_blocks);
}

static void test_fdt_early_bad_magic(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);
    put_be32(w.buf, 0x12345678);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void test_fdt_early_truncated(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, 8, &out));
    assert_eq(0, aarch64_fdt_early_mmio(NULL, 4096, &out));
}

static void test_fdt_early_old_version(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 2);   /* property names pre-v3: unsupported */
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void test_fdt_early_unknown_token(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_token(&w, UINT32_C(0x00000042));   /* undefined token */
    fw_token(&w, FDT_END_TOKEN);
    fw_finish(&w, &size);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void test_fdt_early_offsets_out_of_range(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_finish(&w, &size);

    put_be32(w.buf + 8, UINT32_C(0xffff0000));   /* off_struct past end */
    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void test_fdt_early_unterminated_tree(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;

    /* Structure block ends with END_NODE but never reaches FDT_END:
     * the walker must stop at the block bound, not run off. */
    fw_init(&w, 17);
    fw_root(&w, 2, 2);
    fw_uart(&w, 0x09000000, 0x1000);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(0, aarch64_fdt_early_mmio(w.buf, (uint32_t)size, &out));
}

static void fw_prop_str(struct fdt_writer *w, const char *name, const char *s)
{
    fw_prop(w, name, s, strlen(s) + 1u);
}

static void fw_prop_u32(struct fdt_writer *w, const char *name, uint32_t v)
{
    uint8_t b[4];
    put_be32(b, v);
    fw_prop(w, name, b, sizeof(b));
}

static void fw_prop_cells(struct fdt_writer *w, const char *name,
                          const uint32_t *vals, size_t count)
{
    uint8_t b[64];
    for (size_t i = 0; i < count; i++)
        put_be32(b + i * 4u, vals[i]);
    fw_prop(w, name, b, count * 4u);
}

static void test_fdt_boot_scan_stdout_alias_and_nested_buses(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;
    const uint32_t gic_reg[] = { 0, 0x08000000, 0, 0x10000, 0, 0x08010000, 0, 0x10000 };
    const uint32_t u0_reg[] = { 0, 0x09000000, 0, 0x1000 };
    const uint32_t u1_reg[] = { 0x00020000, 0x1000 };
    const uint32_t bus_ranges[] = { 0x00000000, 0x0, 0x09000000, 0x00100000 };

    fw_init(&w, 17);
    fw_begin_node(&w, "");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_prop_str(&w, "compatible", "linux,dummy-virt");

    fw_begin_node(&w, "chosen");
    fw_prop_str(&w, "stdout-path", "serial1:115200n8");
    fw_end_node(&w);

    fw_begin_node(&w, "aliases");
    fw_prop_str(&w, "serial1", "/bus/sub/pl011@20000");
    fw_end_node(&w);

    fw_begin_node(&w, "intc@8000000");
    fw_prop_str(&w, "compatible", "arm,cortex-a15-gic");
    fw_prop_cells(&w, "reg", gic_reg, 8);
    fw_end_node(&w);

    fw_begin_node(&w, "pl011@9000000");
    fw_prop_str(&w, "compatible", "arm,pl011");
    fw_prop_cells(&w, "reg", u0_reg, 4);
    fw_end_node(&w);

    fw_begin_node(&w, "bus");
    fw_prop_u32(&w, "#address-cells", 1);
    fw_prop_u32(&w, "#size-cells", 1);
    fw_prop_cells(&w, "ranges", bus_ranges, 4);
    fw_begin_node(&w, "sub");
    fw_prop_u32(&w, "#address-cells", 1);
    fw_prop_u32(&w, "#size-cells", 1);
    fw_prop(&w, "ranges", "", 0); /* empty ranges = identity */
    fw_begin_node(&w, "pl011@20000");
    fw_prop_str(&w, "compatible", "arm,pl011");
    fw_prop_cells(&w, "reg", u1_reg, 2);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_end_node(&w);

    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(AARCH64_FDT_SCAN_OK,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size, "linux,dummy-virt",
                                    0, &out));
    assert_eq(UINT64_C(0x09020000), out.console_base);
    assert_eq(UINT64_C(0x08000000), out.device_base);
    assert_eq(9u, out.device_blocks);

    assert_eq(AARCH64_FDT_SCAN_PLATFORM_MISMATCH,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size, "raspberrypi,5-model-b",
                                    0, &out));
}

static void test_fdt_boot_scan_rejects_bad_stdout_and_missing_ranges(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;
    const uint32_t gic_reg[] = { 0, 0x08000000, 0, 0x10000, 0, 0x08010000, 0, 0x10000 };
    const uint32_t u0_reg[] = { 0, 0x09000000, 0, 0x1000 };

    /* Disabled stdout-path target */
    fw_init(&w, 17);
    fw_begin_node(&w, "");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_prop_str(&w, "compatible", "linux,dummy-virt");
    fw_begin_node(&w, "chosen");
    fw_prop_str(&w, "stdout-path", "/pl011@9000000");
    fw_end_node(&w);
    fw_begin_node(&w, "intc@8000000");
    fw_prop_str(&w, "compatible", "arm,cortex-a15-gic");
    fw_prop_cells(&w, "reg", gic_reg, 8);
    fw_end_node(&w);
    fw_begin_node(&w, "pl011@9000000");
    fw_prop_str(&w, "compatible", "arm,pl011");
    fw_prop_str(&w, "status", "disabled");
    fw_prop_cells(&w, "reg", u0_reg, 4);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);
    assert_eq(AARCH64_FDT_SCAN_MISSING_MMIO,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size, NULL, 0, &out));

    /* Non-existent stdout-path target */
    fw_init(&w, 17);
    fw_begin_node(&w, "");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_begin_node(&w, "chosen");
    fw_prop_str(&w, "stdout-path", "/no-such-uart");
    fw_end_node(&w);
    fw_begin_node(&w, "intc@8000000");
    fw_prop_str(&w, "compatible", "arm,cortex-a15-gic");
    fw_prop_cells(&w, "reg", gic_reg, 8);
    fw_end_node(&w);
    fw_begin_node(&w, "pl011@9000000");
    fw_prop_str(&w, "compatible", "arm,pl011");
    fw_prop_cells(&w, "reg", u0_reg, 4);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);
    assert_eq(AARCH64_FDT_SCAN_MISSING_MMIO,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size, NULL, 0, &out));

    /* Intermediate bus missing ranges property */
    fw_init(&w, 17);
    fw_begin_node(&w, "");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_begin_node(&w, "intc@8000000");
    fw_prop_str(&w, "compatible", "arm,cortex-a15-gic");
    fw_prop_cells(&w, "reg", gic_reg, 8);
    fw_end_node(&w);
    fw_begin_node(&w, "bus");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_begin_node(&w, "pl011@9000000");
    fw_prop_str(&w, "compatible", "arm,pl011");
    fw_prop_cells(&w, "reg", u0_reg, 4);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);
    assert_eq(AARCH64_FDT_SCAN_MISSING_MMIO,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size, NULL, 0, &out));
}

static void test_fdt_boot_scan_rpi5_firmware_mode_and_partial_ranges(void)
{
    struct fdt_writer w;
    struct aarch64_early_mmio_handoff out;
    size_t size;
    const uint32_t soc_ranges[] = {
        0x7fff9000, 0x10, 0x7fff9000, 0x00003000
    };
    const uint32_t gic_ok[] = {
        0x7fff9000, 0x1000,
        0x7fffa000, 0x2000
    };
    const uint32_t gic_cross_end[] = {
        0x7fff9000, 0x1000,
        0x7fffa000, 0x3000 /* ends at 0x7fffd000, past 0x7fffc000 */
    };

    /* Pi GIC-only fixture in firmware console mode */
    fw_init(&w, 17);
    fw_begin_node(&w, "");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_prop_str(&w, "compatible", "raspberrypi,5-model-b");
    fw_begin_node(&w, "soc");
    fw_prop_u32(&w, "#address-cells", 1);
    fw_prop_u32(&w, "#size-cells", 1);
    fw_prop_cells(&w, "ranges", soc_ranges, 4);
    fw_begin_node(&w, "interrupt-controller@7fff9000");
    fw_prop_str(&w, "compatible", "arm,gic-400");
    fw_prop_cells(&w, "reg", gic_ok, 4);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(AARCH64_FDT_SCAN_OK,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size,
                                    "raspberrypi,5-model-b",
                                    UINT64_C(0x1f00030000), &out));
    assert_eq(UINT64_C(0x1f00030000), out.console_base);
    assert_eq(UINT64_C(0x107fe00000), out.device_base);
    assert_eq(1u, out.device_blocks);

    /* GICC crosses bus mapping endpoint -> rejected */
    fw_init(&w, 17);
    fw_begin_node(&w, "");
    fw_prop_u32(&w, "#address-cells", 2);
    fw_prop_u32(&w, "#size-cells", 2);
    fw_prop_str(&w, "compatible", "raspberrypi,5-model-b");
    fw_begin_node(&w, "soc");
    fw_prop_u32(&w, "#address-cells", 1);
    fw_prop_u32(&w, "#size-cells", 1);
    fw_prop_cells(&w, "ranges", soc_ranges, 4);
    fw_begin_node(&w, "interrupt-controller@7fff9000");
    fw_prop_str(&w, "compatible", "arm,gic-400");
    fw_prop_cells(&w, "reg", gic_cross_end, 4);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_end_node(&w);
    fw_finish(&w, &size);

    assert_eq(AARCH64_FDT_SCAN_MISSING_MMIO,
              aarch64_fdt_boot_scan(w.buf, (uint32_t)size,
                                    "raspberrypi,5-model-b",
                                    UINT64_C(0x1f00030000), &out));
}

/* ── Aggregated from test_uefi_boot_config.c ── */
#include "../../boot/uefi/boot_config.h"
#include <string.h>

static void test_missing_and_empty_defaults(void)
{
    struct uefi_boot_config cfg;
    unsigned err_line = 99u;

    assert_eq(0, uefi_boot_config_parse(NULL, 0, true, &cfg, &err_line));
    assert_eq(UEFI_BOOT_PLATFORM_AUTO, cfg.platform);
    assert_eq(UEFI_BOOT_CONSOLE_DTB, cfg.console);
    assert_eq(1440u, cfg.width);
    assert_eq(900u, cfg.height);
    assert_eq(0u, err_line);

    assert_eq(0, uefi_boot_config_parse("", 0, false, &cfg, NULL));
    assert_eq(UEFI_BOOT_PLATFORM_AUTO, cfg.platform);
    assert_eq(UEFI_BOOT_CONSOLE_DTB, cfg.console);
    assert_eq(1440u, cfg.width);
    assert_eq(900u, cfg.height);
}

static void test_comments_crlf_tab_and_no_trailing_nl(void)
{
    static const char buf[] =
        "# RPi5 config\r\n"
        "  \t # indented comment\r\n"
        "\r\n"
        "  platform\trpi5  \r\n"
        "console   rp1-header\t";
    struct uefi_boot_config cfg;
    unsigned err_line = 99u;

    assert_eq(0, uefi_boot_config_parse(buf, sizeof(buf) - 1u, true, &cfg,
                                        &err_line));
    assert_eq(UEFI_BOOT_PLATFORM_RPI5, cfg.platform);
    assert_eq(UEFI_BOOT_CONSOLE_RP1_HEADER, cfg.console);
    assert_eq(1440u, cfg.width);
    assert_eq(900u, cfg.height);
    assert_eq(0u, err_line);
}

static void test_rp1_header_requires_explicit_rpi5(void)
{
    static const char only_console[] = "console rp1-header\n";
    static const char auto_platform[] =
        "platform auto\nconsole rp1-header\n";
    static const char qemu_platform[] =
        "platform qemu-virt\nconsole rp1-header\n";
    struct uefi_boot_config cfg;
    unsigned err_line = 0u;

    assert_true(uefi_boot_config_parse(only_console, sizeof(only_console) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_true(uefi_boot_config_parse(auto_platform, sizeof(auto_platform) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_true(uefi_boot_config_parse(qemu_platform, sizeof(qemu_platform) - 1u,
                                       true, &cfg, &err_line) < 0);
}

static void test_duplicate_console_and_platform_fail_on_aarch64(void)
{
    static const char dup_console[] =
        "platform rpi5\n"
        "console dtb\n"
        "console rp1-header\n";
    static const char dup_platform[] =
        "platform qemu-virt\n"
        "platform qemu-virt\n";
    struct uefi_boot_config cfg;
    unsigned err_line = 0u;

    assert_true(uefi_boot_config_parse(dup_console, sizeof(dup_console) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_eq(3u, err_line);

    err_line = 0u;
    assert_true(uefi_boot_config_parse(dup_platform, sizeof(dup_platform) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_eq(2u, err_line);
}

static void test_bare_cr_embedded_nul_and_oversize(void)
{
    static const char bare_cr[] = "platform qemu-virt\rconsole dtb\n";
    static const char embedded_nul[] = "platform qemu-virt\n\0console dtb\n";
    char big[UEFI_BOOT_CONFIG_MAX_BYTES + 1u];
    struct uefi_boot_config cfg;
    unsigned err_line = 0u;

    assert_true(uefi_boot_config_parse(bare_cr, sizeof(bare_cr) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_eq(1u, err_line);

    err_line = 0u;
    assert_true(uefi_boot_config_parse(embedded_nul, sizeof(embedded_nul) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_eq(2u, err_line);

    memset(big, '#', UEFI_BOOT_CONFIG_MAX_BYTES);
    big[UEFI_BOOT_CONFIG_MAX_BYTES] = '\n';
    assert_true(uefi_boot_config_parse(big, sizeof(big), true, &cfg,
                                       &err_line) < 0);

    assert_eq(0, uefi_boot_config_parse(big, UEFI_BOOT_CONFIG_MAX_BYTES, true,
                                        &cfg, &err_line));
}

static void test_opi6plus_platform_and_console_rules(void)
{
    static const char valid_opi6p[] =
        "platform opi6plus\n"
        "console acpi\n";
    static const char opi6p_rp1_bad[] =
        "platform opi6plus\n"
        "console rp1-header\n";
    static const char rpi5_acpi_bad[] =
        "platform rpi5\n"
        "console acpi\n";
    struct uefi_boot_config cfg;
    unsigned err_line = 99u;

    assert_eq(0, uefi_boot_config_parse(valid_opi6p, sizeof(valid_opi6p) - 1u,
                                        true, &cfg, &err_line));
    assert_eq(UEFI_BOOT_PLATFORM_OPI6PLUS, cfg.platform);
    assert_eq(UEFI_BOOT_CONSOLE_ACPI, cfg.console);
    assert_eq(0u, err_line);

    err_line = 0u;
    assert_true(uefi_boot_config_parse(opi6p_rp1_bad, sizeof(opi6p_rp1_bad) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_eq(2u, err_line);

    err_line = 0u;
    assert_true(uefi_boot_config_parse(rpi5_acpi_bad, sizeof(rpi5_acpi_bad) - 1u,
                                       true, &cfg, &err_line) < 0);
    assert_eq(2u, err_line);
}

static void test_unknown_keys_and_x86_resolution_rules(void)
{
    static const char aarch64_buf[] =
        "kernel.arg console=ttyAMA0\n"
        "console dtb\n"
        "init.arg --quiet\n";
    static const char x86_buf[] =
        "platform rpi5\n"
        "console rp1-header\n"
        "resolution 800x600\n"
        "resolution 1024x768\n"
        "resolution 0x768\n"
        "resolution 1024x0\n"
        "resolution 999999999999x768\n"
        "resolution 1280xabc\n"
        "kernel.arg foo=bar\n";
    struct uefi_boot_config cfg;

    assert_eq(0, uefi_boot_config_parse(aarch64_buf, sizeof(aarch64_buf) - 1u,
                                        true, &cfg, NULL));
    assert_eq(UEFI_BOOT_PLATFORM_AUTO, cfg.platform);
    assert_eq(UEFI_BOOT_CONSOLE_DTB, cfg.console);

    assert_eq(0, uefi_boot_config_parse(x86_buf, sizeof(x86_buf) - 1u,
                                        false, &cfg, NULL));
    assert_eq(1024u, cfg.width);
    assert_eq(768u, cfg.height);
}

/* ── Aggregated from test_boot_devpath.c ── */
#include <core/bootinfo.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_sdhci_profile.h>
#include "../../boot/uefi/boot_device.h"
#include <stdint.h>
#include <string.h>

static void write_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void write_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
}

static void fill_hd_node(uint8_t *p, uint32_t part_num, uint64_t start,
                         uint64_t size, const uint8_t guid[16],
                         uint8_t mbr_type, uint8_t sig_type)
{
    p[0] = 0x04;
    p[1] = 0x01;
    write_le16(p + 2, 42);
    write_le32(p + 4, part_num);
    write_le64(p + 8, start);
    write_le64(p + 16, size);
    memcpy(p + 24, guid, 16);
    p[40] = mbr_type;
    p[41] = sig_type;
}

static void fill_end_entire(uint8_t *p)
{
    p[0] = 0x7f;
    p[1] = 0xff;
    p[2] = 0x04;
    p[3] = 0x00;
}

static const uint8_t k_test_guid[16] = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01
};

static void assert_rejects_untouched(const uint8_t *dp, size_t len)
{
    struct boot_device_info out;
    struct boot_device_info expected;

    memset(&out, 0xa5, sizeof(out));
    memset(&expected, 0xa5, sizeof(expected));

    assert_true(os01_bootdev_from_devpath(dp, len, &out) != 0);
    assert_true(memcmp(&out, &expected, sizeof(out)) == 0);
}

static void test_boot_devpath_wire_unaligned(void)
{
    uint8_t raw[1 + 6 + 42 + 4];
    uint8_t *dp = raw + 1; /* intentionally unaligned */
    struct boot_device_info out;

    /* Preceding dummy Messaging node (type 03, sub 05, len 6) */
    dp[0] = 0x03;
    dp[1] = 0x05;
    dp[2] = 0x06;
    dp[3] = 0x00;
    dp[4] = 0x01;
    dp[5] = 0x00;

    fill_hd_node(dp + 6, 3u, UINT64_C(0x123456789), UINT64_C(0x23456789),
                 k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 6 + 42);

    memset(&out, 0, sizeof(out));
    assert_eq(0, os01_bootdev_from_devpath(dp, 6 + 42 + 4, &out));
    assert_true(memcmp(out.partition_guid, k_test_guid, 16) == 0);
    assert_eq(3u, out.partition_number);
    assert_eq(UINT64_C(0x123456789), out.partition_start_lba);
    assert_eq(UINT64_C(0x23456789), out.partition_size_lba);
    assert_eq(2u, out.signature_type);
}

static void test_boot_devpath_bare_hd(void)
{
    uint8_t dp[42 + 4];
    struct boot_device_info out;

    fill_hd_node(dp, 1u, 2048u, 131072u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);

    memset(&out, 0, sizeof(out));
    assert_eq(0, os01_bootdev_from_devpath(dp, sizeof(dp), &out));
    assert_true(memcmp(out.partition_guid, k_test_guid, 16) == 0);
    assert_eq(1u, out.partition_number);
    assert_eq(2048u, out.partition_start_lba);
    assert_eq(131072u, out.partition_size_lba);
    assert_eq(2u, out.signature_type);
}

static void test_boot_devpath_rejections(void)
{
    uint8_t dp[128];
    uint8_t zero_guid[16];
    struct boot_device_info out;

    memset(zero_guid, 0, sizeof(zero_guid));

    /* NULL / zero length */
    memset(&out, 0xa5, sizeof(out));
    assert_true(os01_bootdev_from_devpath(NULL, 46, &out) != 0);
    assert_true(os01_bootdev_from_devpath(dp, 46, NULL) != 0);
    assert_rejects_untouched(dp, 0);
    assert_rejects_untouched(dp, 3);

    /* Type 03 masquerading as HD */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    dp[0] = 0x03;
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* MBR type != 0x02 */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x01, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Signature type != 0x02 */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x01);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Zero GUID */
    fill_hd_node(dp, 1u, 2048u, 4096u, zero_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Zero partition number */
    fill_hd_node(dp, 0u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Zero partition size */
    fill_hd_node(dp, 1u, 2048u, 0u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Undersized HD node (len = 41) */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    write_le16(dp + 2, 41);
    fill_end_entire(dp + 41);
    assert_rejects_untouched(dp, 45);

    /* Oversized HD node (len = 43) */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    write_le16(dp + 2, 43);
    dp[42] = 0;
    fill_end_entire(dp + 43);
    assert_rejects_untouched(dp, 47);

    /* Node length < 4 */
    dp[0] = 0x04;
    dp[1] = 0x01;
    write_le16(dp + 2, 3);
    assert_rejects_untouched(dp, 46);

    /* Truncated node (max_len too short) */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 45);
    assert_rejects_untouched(dp, 42); /* missing End Entire */
    assert_rejects_untouched(dp, 20); /* truncated inside HD node */

    /* Trailing bytes after End Entire */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    dp[46] = 0x00;
    assert_rejects_untouched(dp, 47);

    /* Bad End Entire length */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    write_le16(dp + 42 + 2, 5);
    dp[46] = 0x00;
    assert_rejects_untouched(dp, 47);

    /* End Instance instead of End Entire */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    dp[42] = 0x7f;
    dp[43] = 0x01;
    dp[44] = 0x04;
    dp[45] = 0x00;
    fill_hd_node(dp + 46, 2u, 8192u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 88);
    assert_rejects_untouched(dp, 92);

    /* Duplicate HD node */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_hd_node(dp + 42, 2u, 8192u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 84);
    assert_rejects_untouched(dp, 88);
}

static void fill_acpi_hid_node(uint8_t *p, uint32_t hid, uint32_t uid)
{
    p[0] = 0x02;
    p[1] = 0x01;
    write_le16(p + 2, 12);
    write_le32(p + 4, hid);
    write_le32(p + 8, uid);
}

static void fill_usb_node(uint8_t *p, uint8_t port, uint8_t iface)
{
    p[0] = 0x03;
    p[1] = 0x05;
    write_le16(p + 2, 6);
    p[4] = port;
    p[5] = iface;
}

static void test_q8b_devpath_boot_source(void)
{
    static const uint8_t k_prefix[] = {
        0x02, 0x01, 0x0c, 0x00, 0x41, 0xd0, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_other_prefix[] = {
        0x02, 0x01, 0x0c, 0x00, 0x41, 0xd0, 0x0a, 0x00, 0x01, 0x00, 0x00, 0x00
    };
    const struct q8b_usb_profile prof = {
        .profile_id = 100u,
        .uefi_prefix = k_prefix,
        .uefi_prefix_len = sizeof(k_prefix),
        .usb_port_count = 2u,
        .usb_ports = { 1u, 3u },
        .root_port = 2u,
        .depth = 1u,
        .route = 0x3u,
    };

    uint8_t dp[128];
    struct uefi_boot_devpath_view view;
    struct boot_device_info hd;
    int rc;

    /* Exact controller prefix + USB(1,0) + USB(3,0) + GPT HD + EndEntire */
    fill_acpi_hid_node(dp, 0x000ad041u, 0u);
    fill_usb_node(dp + 12, 1u, 0u);
    fill_usb_node(dp + 18, 3u, 0u);
    fill_hd_node(dp + 24, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 66);
    view.bytes = dp;
    view.size = 70u;

    memset(&hd, 0, sizeof(hd));
    rc = q8b_usb_match_devpath(&prof, &view, &hd);
    assert_eq(0, rc);
    assert_eq(1u, hd.partition_number);

    /* Changed controller prefix -> not eligible (-ENODEV / < 0) */
    memcpy(dp, k_other_prefix, sizeof(k_other_prefix));
    assert_true(q8b_usb_match_devpath(&prof, &view, &hd) != 0);
    memcpy(dp, k_prefix, sizeof(k_prefix));

    /* Changed Hub port -> not eligible */
    fill_usb_node(dp + 18, 4u, 0u);
    assert_true(q8b_usb_match_devpath(&prof, &view, &hd) != 0);
    fill_usb_node(dp + 18, 3u, 0u);

    /* Multi-instance End Instance (0x7f, 0x01) -> rejected */
    dp[67] = 0x01;
    assert_true(q8b_usb_match_devpath(&prof, &view, &hd) != 0);
    dp[67] = 0xff;

    /* Target USB route matched, but GPT HD missing/invalid -> -EINVAL (blocks EBS) */
    fill_end_entire(dp + 24);
    view.size = 28u;
    assert_eq(-22, q8b_usb_match_devpath(&prof, &view, &hd));

    /* Production lookup returns NULL for 0 or unknown ID */
    assert_true(q8b_usb_profile_lookup(0u) == NULL);
    assert_true(q8b_usb_profile_lookup(0xdeadbeefu) == NULL);
}

static void fill_sd_node(uint8_t *p, uint8_t slot)
{
    p[0] = 0x03;
    p[1] = 0x1a;
    write_le16(p + 2, 5);
    p[4] = slot;
}

static void test_q8b_sdhci_devpath_boot_source(void)
{
    static const uint8_t k_prefix[] = {
        0x02, 0x01, 0x0c, 0x00, 0x41, 0xd0, 0x0a, 0x00, 0x02, 0x00, 0x00, 0x00
    };
    struct q8b_sdhci_profile prof = {
        .profile_id = 1u,
        .uefi_prefix = k_prefix,
        .uefi_prefix_len = sizeof(k_prefix),
        .sd_slot = 0u,
        .qualified = true,
    };
    uint8_t dp[128];
    struct uefi_boot_devpath_view view;
    struct boot_device_info hd;

    /* Valid prefix + MSG_SD_DP(slot=0) + GPT HD + EndEntire */
    memcpy(dp, k_prefix, sizeof(k_prefix));
    fill_sd_node(dp + 12, 0u);
    fill_hd_node(dp + 17, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 59);
    view.bytes = dp;
    view.size = 63u;

    assert_eq(63u, (uint32_t)os01_bounded_devpath_size(dp, sizeof(dp)));
    memset(&hd, 0, sizeof(hd));
    assert_eq(0, q8b_sdhci_match_devpath(&prof, &view, &hd));
    assert_eq(1u, hd.partition_number);

    /* Unqualified profile -> -19 (-ENODEV) */
    prof.qualified = false;
    assert_eq(-19, q8b_sdhci_match_devpath(&prof, &view, &hd));
    prof.qualified = true;

    /* Wrong slot number -> -19 */
    fill_sd_node(dp + 12, 1u);
    assert_eq(-19, q8b_sdhci_match_devpath(&prof, &view, &hd));
    fill_sd_node(dp + 12, 0u);

    /* Matched SDHCI route without GPT HD -> -22 (-EINVAL) */
    fill_end_entire(dp + 17);
    view.size = 21u;
    assert_eq(-22, q8b_sdhci_match_devpath(&prof, &view, &hd));

    /* Production lookup returns NULL for 0 or unknown ID */
    assert_true(q8b_sdhci_profile_lookup(0u) == NULL);
    assert_true(q8b_sdhci_profile_lookup(99u) == NULL);
    assert_true(q8b_sdhci_profile_lookup(1u) != NULL);

    /* Production Dragon Q8B VenHw prefix (no MSG_SD_DP) + GPT HD + EndEntire */
    const struct q8b_sdhci_profile *prod = q8b_sdhci_profile_lookup(1u);
    assert_true(prod != NULL && prod->qualified && prod->uefi_prefix != NULL);
    assert_eq(20u, (uint32_t)prod->uefi_prefix_len);
    memcpy(dp, prod->uefi_prefix, prod->uefi_prefix_len);
    fill_hd_node(dp + 20, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 62);
    view.bytes = dp;
    view.size = 66u;
    memset(&hd, 0, sizeof(hd));
    assert_eq(0, q8b_sdhci_match_devpath(prod, &view, &hd));
    assert_eq(1u, hd.partition_number);

    /* Production VenHw route without GPT HD -> -22 (-EINVAL) */
    fill_end_entire(dp + 20);
    view.size = 24u;
    assert_eq(-22, q8b_sdhci_match_devpath(prod, &view, &hd));
}

HOST_CASE(boot_loader_suite, test_default_layout_valid_elf, NULL, test_default_layout_valid_elf, NULL)
HOST_CASE(boot_loader_suite, test_alt_layout_valid_elf, NULL, test_alt_layout_valid_elf, NULL)
HOST_CASE(boot_loader_suite, test_alt_layout_rejections, NULL, test_alt_layout_rejections, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_qemu_virt_shape, NULL, test_fdt_early_qemu_virt_shape, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_gic_only, NULL, test_fdt_early_gic_only, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_uart_only, NULL, test_fdt_early_uart_only, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_unaligned_base_snapped_down, NULL, test_fdt_early_unaligned_base_snapped_down, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_no_match, NULL, test_fdt_early_no_match, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_far_apart_devices_rejected, NULL, test_fdt_early_far_apart_devices_rejected, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_one_cell_bus, NULL, test_fdt_early_one_cell_bus, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_bad_magic, NULL, test_fdt_early_bad_magic, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_truncated, NULL, test_fdt_early_truncated, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_old_version, NULL, test_fdt_early_old_version, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_unknown_token, NULL, test_fdt_early_unknown_token, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_offsets_out_of_range, NULL, test_fdt_early_offsets_out_of_range, NULL)
HOST_CASE(boot_loader_suite, test_fdt_early_unterminated_tree, NULL, test_fdt_early_unterminated_tree, NULL)
HOST_CASE(boot_loader_suite, test_fdt_boot_scan_stdout_alias_and_nested_buses, NULL, test_fdt_boot_scan_stdout_alias_and_nested_buses, NULL)
HOST_CASE(boot_loader_suite, test_fdt_boot_scan_rejects_bad_stdout_and_missing_ranges, NULL, test_fdt_boot_scan_rejects_bad_stdout_and_missing_ranges, NULL)
HOST_CASE(boot_loader_suite, test_fdt_boot_scan_rpi5_firmware_mode_and_partial_ranges, NULL, test_fdt_boot_scan_rpi5_firmware_mode_and_partial_ranges, NULL)
HOST_CASE(boot_loader_suite, test_missing_and_empty_defaults, NULL, test_missing_and_empty_defaults, NULL)
HOST_CASE(boot_loader_suite, test_comments_crlf_tab_and_no_trailing_nl, NULL, test_comments_crlf_tab_and_no_trailing_nl, NULL)
HOST_CASE(boot_loader_suite, test_rp1_header_requires_explicit_rpi5, NULL, test_rp1_header_requires_explicit_rpi5, NULL)
HOST_CASE(boot_loader_suite, test_duplicate_console_and_platform_fail_on_aarch64, NULL, test_duplicate_console_and_platform_fail_on_aarch64, NULL)
HOST_CASE(boot_loader_suite, test_bare_cr_embedded_nul_and_oversize, NULL, test_bare_cr_embedded_nul_and_oversize, NULL)
HOST_CASE(boot_loader_suite, test_unknown_keys_and_x86_resolution_rules, NULL, test_unknown_keys_and_x86_resolution_rules, NULL)
HOST_CASE(boot_loader_suite, test_opi6plus_platform_and_console_rules, NULL, test_opi6plus_platform_and_console_rules, NULL)

HOST_CASE(boot_loader_suite, test_boot_devpath_wire_unaligned, NULL, test_boot_devpath_wire_unaligned, NULL)
HOST_CASE(boot_loader_suite, test_boot_devpath_bare_hd, NULL, test_boot_devpath_bare_hd, NULL)
HOST_CASE(boot_loader_suite, test_boot_devpath_rejections, NULL, test_boot_devpath_rejections, NULL)
HOST_CASE(boot_loader_suite, test_q8b_devpath_boot_source, NULL, test_q8b_devpath_boot_source, NULL)
HOST_CASE(boot_loader_suite, test_q8b_sdhci_devpath_boot_source, NULL, test_q8b_sdhci_devpath_boot_source, NULL)

/* ======================================================================
 * Folded from hosttests/cases/test_boot_uefi_aarch64_suite.c
 * ====================================================================== */

#include "test_framework.h"

/* ── Aggregated from test_aarch64_handoff_cache.c ── */
/*
 * Host unit test for boot/uefi/arch/aarch64/cache_handoff.h
 * (flush_handoff_caches() path in boot/uefi/arch/aarch64/boot.c).
 * Verifies CTR_EL0.DminLine decoding, unaligned range rounding, full
 * coverage of all handoff regions, skipping of absent optional regions,
 * and exact post-clean barrier ordering (dsb sy -> ic iallu -> dsb sy -> isb).
 */


#include "../../boot/uefi/arch/aarch64/cache_handoff.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum cache_op_kind {
    OP_DC_CIVAC = 1,
    OP_DSB_SY   = 2,
    OP_IC_IALLU = 3,
    OP_ISB      = 4,
};

#define MAX_RECORDED_OPS 2048

struct cache_trace {
    uint64_t ctr_val;
    uint32_t dc_count;
    uint32_t total_ops;
    uint64_t dc_addrs[MAX_RECORDED_OPS];
    enum cache_op_kind seq[MAX_RECORDED_OPS];
    bool overflow;
};

static uint64_t mock_read_ctr(void *ctx)
{
    struct cache_trace *t = (struct cache_trace *)ctx;
    return t->ctr_val;
}

static void record_op(struct cache_trace *t, enum cache_op_kind k)
{
    if (t->total_ops < MAX_RECORDED_OPS)
        t->seq[t->total_ops++] = k;
    else
        t->overflow = true;
}

static void mock_dc_civac(void *ctx, uint64_t addr)
{
    struct cache_trace *t = (struct cache_trace *)ctx;
    if (t->dc_count < MAX_RECORDED_OPS)
        t->dc_addrs[t->dc_count++] = addr;
    else
        t->overflow = true;
    record_op(t, OP_DC_CIVAC);
}

static void mock_dsb_sy(void *ctx)
{
    record_op((struct cache_trace *)ctx, OP_DSB_SY);
}

static void mock_ic_iallu(void *ctx)
{
    record_op((struct cache_trace *)ctx, OP_IC_IALLU);
}

static void mock_isb(void *ctx)
{
    record_op((struct cache_trace *)ctx, OP_ISB);
}

static const struct aarch64_cache_ops g_mock_ops = {
    .read_ctr = mock_read_ctr,
    .dc_civac = mock_dc_civac,
    .dsb_sy   = mock_dsb_sy,
    .ic_iallu = mock_ic_iallu,
    .isb      = mock_isb,
};

static bool range_covered(const struct cache_trace *t, uint64_t base,
                          uint64_t size, uint32_t line)
{
    uint64_t start = base & ~(uint64_t)(line - 1u);
    uint64_t end = (base + size + line - 1u) & ~(uint64_t)(line - 1u);
    for (uint64_t a = start; a < end; a += line) {
        bool found = false;
        for (uint32_t i = 0; i < t->dc_count; i++) {
            if (t->dc_addrs[i] == a) {
                found = true;
                break;
            }
        }
        if (!found)
            return false;
    }
    return true;
}

static void test_ctr_dminline_decode(void)
{
    assert_eq(4u,   aarch64_ctr_dminline_bytes(UINT64_C(0) << 16));
    assert_eq(32u,  aarch64_ctr_dminline_bytes(UINT64_C(3) << 16));
    assert_eq(64u,  aarch64_ctr_dminline_bytes(UINT64_C(4) << 16));
    assert_eq(128u, aarch64_ctr_dminline_bytes(UINT64_C(5) << 16));
}

static void test_unaligned_range_rounding(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    /* [0x1003, 0x1083) with 64-byte line must clean 0x1000, 0x1040, 0x1080. */
    aarch64_clean_invalidate_dcache_range(0x1003ULL, 128ULL, 64u, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(3u, t.dc_count);
    assert_eq(0x1000ULL, t.dc_addrs[0]);
    assert_eq(0x1040ULL, t.dc_addrs[1]);
    assert_eq(0x1080ULL, t.dc_addrs[2]);
}

static void test_flush_all_handoff_regions_and_barriers(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64-byte line (RPi5 Cortex-A76) */

    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = UINT64_C(0x40080000),
        .boot_block_size = UINT64_C(0x4000),     /* 16 KiB */
        .trampoline_base = UINT64_C(0x37f40000),
        .page_size       = UINT64_C(0x1000),
        .ctx_phys        = UINT64_C(0x37f43000),
        .fdt_phys        = UINT64_C(0x37f50000),
        .fdt_pages       = 2u,
        .mmap_phys       = UINT64_C(0x37f60000),
        .mmap_pages      = 1u,
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);

    /* Expected total lines: (16K + 4K + 4K + 8K + 4K) / 64 = 36K / 64 = 576 */
    assert_eq(576u, t.dc_count);
    assert_true(range_covered(&t, regions.boot_block_base, regions.boot_block_size, 64u));
    assert_true(range_covered(&t, regions.trampoline_base, regions.page_size, 64u));
    assert_true(range_covered(&t, regions.ctx_phys, regions.page_size, 64u));
    assert_true(range_covered(&t, regions.fdt_phys, regions.fdt_pages * regions.page_size, 64u));
    assert_true(range_covered(&t, regions.mmap_phys, regions.mmap_pages * regions.page_size, 64u));

    /* All dc_civac ops must precede the 4-op barrier sequence:
     * dsb sy -> ic iallu -> dsb sy -> isb */
    assert_eq(t.dc_count + 4u, t.total_ops);
    for (uint32_t i = 0; i < t.dc_count; i++)
        assert_eq(OP_DC_CIVAC, t.seq[i]);
    assert_eq(OP_DSB_SY,   t.seq[t.dc_count + 0u]);
    assert_eq(OP_IC_IALLU, t.seq[t.dc_count + 1u]);
    assert_eq(OP_DSB_SY,   t.seq[t.dc_count + 2u]);
    assert_eq(OP_ISB,      t.seq[t.dc_count + 3u]);
}

static void test_skip_absent_optional_regions(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64-byte line */

    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = UINT64_C(0x40080000),
        .boot_block_size = UINT64_C(0x1000),
        .trampoline_base = UINT64_C(0x37f40000),
        .page_size       = UINT64_C(0x1000),
        .ctx_phys        = 0u,
        .fdt_phys        = UINT64_C(0x37f50000),
        .fdt_pages       = 0u,
        .mmap_phys       = 0u,
        .mmap_pages      = 3u,
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    /* Only boot_block (4K) + trampoline (4K) = 8K / 64 = 128 lines */
    assert_eq(128u, t.dc_count);
    assert_eq(132u, t.total_ops);
}


static void test_flush_external_ext_pages_and_bounds(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64B line */

    /* External 2-page ext region must be cleaned before dsb sy */
    struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = UINT64_C(0x40000000),
        .boot_block_size = UINT64_C(0x1000),
        .trampoline_base = UINT64_C(0x401ff000),
        .page_size       = UINT64_C(0x1000),
        .ctx_phys        = UINT64_C(0x41000000),
        .ext_phys        = UINT64_C(0x40300000),
        .ext_pages       = 2u,
    };
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_true(range_covered(&t, UINT64_C(0x40300000), UINT64_C(0x2000), 64u));
    /* 1 + 1 + 1 + 2 = 5 pages -> 5 * 64 = 320 dc lines + 4 barriers */
    assert_eq(320u, t.dc_count);
    assert_eq(324u, t.total_ops);
    assert_eq(OP_DSB_SY,   t.seq[t.total_ops - 4u]);
    assert_eq(OP_IC_IALLU, t.seq[t.total_ops - 3u]);
    assert_eq(OP_DSB_SY,   t.seq[t.total_ops - 2u]);
    assert_eq(OP_ISB,      t.seq[t.total_ops - 1u]);

    /* Inline mode (ext_phys == 0, ext_pages == 0): only ctx_phys flushed once */
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;
    regions.ext_phys = 0u;
    regions.ext_pages = 0u;
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(192u, t.dc_count); /* 3 pages * 64 lines */

    /* Over-limit ext_pages (17 > 64KiB/4KiB = 16) and huge value skipped safely */
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;
    regions.ext_phys = UINT64_C(0x40300000);
    regions.ext_pages = 17u;
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(192u, t.dc_count);

    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;
    regions.ext_pages = UINT64_C(1) << 56;
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(192u, t.dc_count);
}

static void test_flush_exact_kernel_spans_skips_holes(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64-byte line */

    const struct aarch64_cache_span spans[2] = {
        { .base = UINT64_C(0x40080000), .size = UINT64_C(0x2000) },
        { .base = UINT64_C(0x40120000), .size = UINT64_C(0x1000) },
    };
    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base   = UINT64_C(0x40000000),
        .boot_block_size   = UINT64_C(0x200000), /* ignored when kernel_span_count > 0 */
        .kernel_spans      = spans,
        .kernel_span_count = 2u,
        .trampoline_base   = UINT64_C(0x37f40000),
        .page_size         = UINT64_C(0x1000),
        .ctx_phys          = UINT64_C(0x37f43000),
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    /* (8K + 4K + 4K + 4K) / 64 = 20K / 64 = 320 lines */
    assert_eq(320u, t.dc_count);
    assert_true(range_covered(&t, spans[0].base, spans[0].size, 64u));
    assert_true(range_covered(&t, spans[1].base, spans[1].size, 64u));
    assert_true(range_covered(&t, regions.trampoline_base, regions.page_size, 64u));
    assert_true(range_covered(&t, regions.ctx_phys, regions.page_size, 64u));
    /* Hole between spans [0x40082000, 0x40120000) must not be touched. */
    for (uint32_t i = 0; i < t.dc_count; i++) {
        assert_false(t.dc_addrs[i] >= UINT64_C(0x40082000) &&
                     t.dc_addrs[i] < UINT64_C(0x40120000));
    }
}

static void test_null_kernel_spans_and_zero_trampoline_safe(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;

    const struct aarch64_handoff_cache_regions regions = {
        .kernel_spans      = NULL,
        .kernel_span_count = 3u,
        .trampoline_base   = 0u,
        .page_size         = UINT64_C(0x1000),
        .ctx_phys          = UINT64_C(0x37f43000),
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    /* Only ctx_phys (4K / 64 = 64 lines) cleaned; PA 0 never touched. */
    assert_eq(64u, t.dc_count);
    for (uint32_t i = 0; i < t.dc_count; i++)
        assert_true(t.dc_addrs[i] >= UINT64_C(0x37f43000));
    assert_eq(68u, t.total_ops);
}


/* ── Aggregated from test_aarch64_uefi_boot_memory.c ── */

#include <core/bootinfo.h>
#include <arch/aarch64/uefi_memory_map.h>
#include "../../boot/uefi/arch/aarch64/loader.h"
#include <string.h>

struct test_efi_desc {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t num_pages;
    uint64_t attribute;
    uint64_t extra;
};

static void test_fw_dtb_readable_rules(void)
{
    struct test_efi_desc single = {
        .type = AARCH64_UEFI_MEM_RESERVED,
        .phys_start = UINT64_C(0x1f0000),
        .num_pages = 32u,
        .attribute = AARCH64_UEFI_ATTR_WB,
    };
    struct test_efi_desc split[2] = {
        {
            .type = AARCH64_UEFI_MEM_RESERVED,
            .phys_start = UINT64_C(0x1f0000),
            .num_pages = 16u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
        {
            .type = AARCH64_UEFI_MEM_CONVENTIONAL,
            .phys_start = UINT64_C(0x200000),
            .num_pages = 16u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
    };
    struct test_efi_desc hole[2] = {
        {
            .type = AARCH64_UEFI_MEM_RESERVED,
            .phys_start = UINT64_C(0x1f0000),
            .num_pages = 15u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
        {
            .type = AARCH64_UEFI_MEM_RESERVED,
            .phys_start = UINT64_C(0x200000),
            .num_pages = 16u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
    };
    struct test_efi_desc mmio = single;
    struct test_efi_desc rp = single;

    mmio.type = AARCH64_UEFI_MEM_MMIO;
    rp.attribute = AARCH64_UEFI_ATTR_WB | AARCH64_UEFI_ATTR_RP;

    assert_true(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                        UINT64_C(0x1f0000), 40u));
    assert_true(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                        UINT64_C(0x1f0000), 0x20000u));
    assert_true(aarch64_fw_dtb_readable(split, sizeof(split[0]), 2u,
                                        UINT64_C(0x1f0000), 0x20000u));

    assert_false(aarch64_fw_dtb_readable(&mmio, sizeof(mmio), 1u,
                                         UINT64_C(0x1f0000), 40u));
    assert_false(aarch64_fw_dtb_readable(&rp, sizeof(rp), 1u,
                                         UINT64_C(0x1f0000), 40u));
    assert_false(aarch64_fw_dtb_readable(hole, sizeof(hole[0]), 2u,
                                         UINT64_C(0x1f0000), 0x20000u));
    assert_false(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                         UINT64_C(0x1f0000), 0x20001u));
    assert_false(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                         UINT64_C(0x1f0000), UINT64_MAX));
}

static void test_early_mmio_map_safe_and_overlap_rules(void)
{
    struct test_efi_desc map[2];
    struct boot_context ctx;

    memset(map, 0, sizeof(map));
    map[0].type = AARCH64_UEFI_MEM_CONVENTIONAL;
    map[0].phys_start = UINT64_C(0x40000000);
    map[0].num_pages = 0x1000u; /* [0x40000000, 0x41000000) */
    map[0].attribute = AARCH64_UEFI_ATTR_WB;

    map[1].type = AARCH64_UEFI_MEM_MMIO;
    map[1].phys_start = UINT64_C(0x08000000);
    map[1].num_pages = 0x1200u; /* [0x08000000, 0x09200000) */

    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_MEMORY_MAP | BOOT_CONTEXT_HAS_EARLY_MMIO;
    ctx.memory.entries = (uint64_t)(uintptr_t)map;
    ctx.memory.entry_size = sizeof(map[0]);
    ctx.memory.entry_count = 2u;
    ctx.memory.format = BOOT_MEMORY_FORMAT_UEFI_RAW;
    ctx.early_mmio.console_base = UINT64_C(0x09000000);
    ctx.early_mmio.device_base = UINT64_C(0x08000000);
    ctx.early_mmio.device_blocks = 9u;

    assert_true(aarch64_early_mmio_map_safe(&ctx));

    /* Adjacent RAM boundary: [0x3fe00000, 0x40000000) does not overlap [0x40000000, ...) */
    assert_eq(0, aarch64_uefi_range_overlaps_ram(map, sizeof(map[0]), 2u,
                                                 UINT64_C(0x3fe00000),
                                                 UINT64_C(0x40000000)));
    assert_eq(1, aarch64_uefi_range_overlaps_ram(map, sizeof(map[0]), 2u,
                                                 UINT64_C(0x3fe00000),
                                                 UINT64_C(0x40001000)));

    /* Window covering conventional RAM -> rejected */
    ctx.early_mmio.device_base = UINT64_C(0x40000000);
    ctx.early_mmio.device_blocks = 1u;
    ctx.early_mmio.console_base = UINT64_C(0x40000000);
    assert_false(aarch64_early_mmio_map_safe(&ctx));

    /* Re-evaluation under second map key where RAM classification changes */
    ctx.early_mmio.device_base = UINT64_C(0x08000000);
    ctx.early_mmio.device_blocks = 9u;
    ctx.early_mmio.console_base = UINT64_C(0x09000000);
    assert_true(aarch64_early_mmio_map_safe(&ctx));

    map[1].type = AARCH64_UEFI_MEM_CONVENTIONAL;
    assert_false(aarch64_early_mmio_map_safe(&ctx));

    /* Off-window firmware console whose +0x48 crosses end of its 2 MiB block */
    map[1].type = AARCH64_UEFI_MEM_MMIO;
    ctx.flags |= BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED;
    ctx.early_mmio.console_base = UINT64_C(0x1f001fffc0);
    assert_false(aarch64_early_mmio_map_safe(&ctx));
}


HOST_CASE(boot_uefi_a64, test_ctr_dminline_decode, NULL, test_ctr_dminline_decode, NULL)
HOST_CASE(boot_uefi_a64, test_unaligned_range_rounding, NULL, test_unaligned_range_rounding, NULL)
HOST_CASE(boot_uefi_a64, test_flush_all_handoff_regions_and_barriers, NULL, test_flush_all_handoff_regions_and_barriers, NULL)
HOST_CASE(boot_uefi_a64, test_skip_absent_optional_regions, NULL, test_skip_absent_optional_regions, NULL)
HOST_CASE(boot_uefi_a64, test_flush_external_ext_pages_and_bounds, NULL, test_flush_external_ext_pages_and_bounds, NULL)
HOST_CASE(boot_uefi_a64, test_flush_exact_kernel_spans_skips_holes, NULL, test_flush_exact_kernel_spans_skips_holes, NULL)
HOST_CASE(boot_uefi_a64, test_null_kernel_spans_and_zero_trampoline_safe, NULL, test_null_kernel_spans_and_zero_trampoline_safe, NULL)
HOST_CASE(boot_uefi_a64, test_fw_dtb_readable_rules, NULL, test_fw_dtb_readable_rules, NULL)
HOST_CASE(boot_uefi_a64, test_early_mmio_map_safe_and_overlap_rules, NULL, test_early_mmio_map_safe_and_overlap_rules, NULL)


HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
