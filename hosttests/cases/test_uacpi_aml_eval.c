/* @os01-test
 * id: test_uacpi_aml_eval
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: uacpi-aml-eval
 * scenarios: [acpi.uacpi.aml_eval]
 */

/*
 * Host unit test for AML-2 full-mode uACPI 7.0.0 interpreter + _PRT + PCI RMW:
 *   - Links all 18 full-mode thirdpart/uacpi/source/<all>.c files (UACPI_BAREBONES_MODE=0)
 *   - Links production kernel/acpi/acpi_prt.c, kernel/acpi/acpi_iova.c,
 *     and kernel/bus/pci/pci_cfg_rw.c
 *   - Builds a synthetic ACPI RSDP/XSDT/FADT/DSDT with valid AML bytecode for:
 *       \_S5 = Package(){ 0x05, 0x00 }
 *       \_SB.LNKA (PNP0C0F, _STA=0x0B, _CRS=IRQ(11))
 *       \_SB.PCI0 (PNP0A08, _SEG=0, _BBN=0, _PRT with direct GSI 23 + LNKA)
 *   - Exercises uacpi_initialize(0) -> uacpi_namespace_load() ->
 *     uacpi_namespace_initialize(), \_S5 evaluation, acpi_prt_route_gsi(),
 *     and pci_raw_cfg_{read,write}{8,16,32} RMW bounds & preservation.
 */

#include "test_framework.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <acpi/acpi_core.h>
#include <acpi/acpi_iova.h>
#include <bus/pci/pci_cfg_rw.h>
#include <uacpi/acpi.h>
#include <uacpi/kernel_api.h>
#include <uacpi/namespace.h>
#include <uacpi/resources.h>
#include <uacpi/sleep.h>
#include <uacpi/status.h>
#include <uacpi/tables.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

#include <arch/pci.h>

/* ── Synthetic PCI config space backing for pci_cfg_rw.c ── */
static uint32_t s_pci_dwords[64];

static int mock_cfg_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t func,
                           uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    (void)domain; (void)bus; (void)slot; (void)func;
    if (scope)
        *scope = PCI_ERROR_FUNCTION;
    if (!out || offset >= 256U || (offset & 3U) != 0U)
        return -EINVAL;
    *out = s_pci_dwords[(offset >> 2) & 63U];
    return 0;
}

static int mock_cfg_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t func,
                            uint16_t offset, uint32_t val, enum pci_error_scope *scope)
{
    (void)domain; (void)bus; (void)slot; (void)func;
    if (scope)
        *scope = PCI_ERROR_FUNCTION;
    if (offset >= 256U || (offset & 3U) != 0U)
        return -EINVAL;
    s_pci_dwords[(offset >> 2) & 63U] = val;
    return 0;
}

static const struct pci_backend s_mock_pci_backend = {
    .read32 = mock_cfg_read32,
    .write32 = mock_cfg_write32,
    .max_config_offset = 256U,
};

const struct pci_backend *arch_pci_backend(void)
{
    return &s_mock_pci_backend;
}

/* ── Synthetic ACPI table & AML builder ── */
static uint8_t s_mem[32768];
static uint64_t s_rsdp_phys;
static uint32_t s_io_writes;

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

typedef struct {
    uint8_t data[1024];
    size_t  len;
} aml_buf_t;

static void aml_put(aml_buf_t *b, uint8_t v) { b->data[b->len++] = v; }
static void aml_put_bytes(aml_buf_t *b, const void *src, size_t n)
{
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void aml_emit_pkg(aml_buf_t *dst, uint8_t op, bool ext_op, const aml_buf_t *body)
{
    if (ext_op)
        aml_put(dst, 0x5B);
    aml_put(dst, op);

    size_t total1 = body->len + 1;
    if (total1 < 64) {
        aml_put(dst, (uint8_t)total1);
    } else {
        size_t total2 = body->len + 2;
        aml_put(dst, (uint8_t)(0x40u | (total2 & 0x0Fu)));
        aml_put(dst, (uint8_t)((total2 >> 4) & 0xFFu));
    }
    aml_put_bytes(dst, body->data, body->len);
}

static void build_dsdt_aml(aml_buf_t *out)
{
    memset(out, 0, sizeof(*out));

    /* 1. Name (\_S5_, Package (2) { 0x05, 0x00 }) */
    aml_buf_t s5_pkg = { .len = 0 };
    aml_put(&s5_pkg, 0x02); /* NumElements */
    aml_put(&s5_pkg, 0x0A); aml_put(&s5_pkg, 0x05); /* ByteConst 5 */
    aml_put(&s5_pkg, 0x00);                         /* ZeroOp */
    aml_put(out, 0x08);                             /* NameOp */
    aml_put_bytes(out, "_S5_", 4);
    aml_emit_pkg(out, 0x12, false, &s5_pkg);        /* PackageOp */

    /* 2. Device (LNKA) inside \_SB_ */
    aml_buf_t lnka = { .len = 0 };
    aml_put_bytes(&lnka, "LNKA", 4);
    /* Name (_HID, EisaId("PNP0C0F")) = 0x0F0CD041 */
    aml_put(&lnka, 0x08); aml_put_bytes(&lnka, "_HID", 4);
    aml_put(&lnka, 0x0C);
    aml_put(&lnka, 0x41); aml_put(&lnka, 0xD0); aml_put(&lnka, 0x0C); aml_put(&lnka, 0x0F);
    /* Name (_STA, 0x0B) */
    aml_put(&lnka, 0x08); aml_put_bytes(&lnka, "_STA", 4);
    aml_put(&lnka, 0x0A); aml_put(&lnka, 0x0B);
    /* Name (_CRS, Buffer (5) { 0x22, 0x00, 0x08, 0x79, 0x00 }) -> IRQ 11 (bit 11 = 0x0800) */
    aml_buf_t crs_buf = { .len = 0 };
    aml_put(&crs_buf, 0x0A); aml_put(&crs_buf, 0x05); /* BufferSize = 5 */
    aml_put(&crs_buf, 0x22); aml_put(&crs_buf, 0x00); aml_put(&crs_buf, 0x08);
    aml_put(&crs_buf, 0x79); aml_put(&crs_buf, 0x00);
    aml_put(&lnka, 0x08); aml_put_bytes(&lnka, "_CRS", 4);
    aml_emit_pkg(&lnka, 0x11, false, &crs_buf);       /* BufferOp */

    /* 3. Device (PCI0) inside \_SB_ with _HID=PNP0A08, _SEG=0, _BBN=0, _PRT */
    aml_buf_t prt_e0 = { .len = 0 };
    aml_put(&prt_e0, 0x04);                           /* 4 elements */
    aml_put(&prt_e0, 0x0C);                           /* DWord 0x0002FFFF (slot 2) */
    aml_put(&prt_e0, 0xFF); aml_put(&prt_e0, 0xFF); aml_put(&prt_e0, 0x02); aml_put(&prt_e0, 0x00);
    aml_put(&prt_e0, 0x00);                           /* pin 0 (INTA#) */
    aml_put(&prt_e0, 0x00);                           /* source = 0 (direct GSI) */
    aml_put(&prt_e0, 0x0A); aml_put(&prt_e0, 23);     /* GSI 23 */

    aml_buf_t prt_e1 = { .len = 0 };
    aml_put(&prt_e1, 0x04);                           /* 4 elements */
    aml_put(&prt_e1, 0x0C);                           /* DWord 0x0003FFFF (slot 3) */
    aml_put(&prt_e1, 0xFF); aml_put(&prt_e1, 0xFF); aml_put(&prt_e1, 0x03); aml_put(&prt_e1, 0x00);
    aml_put(&prt_e1, 0x01);                           /* pin 1 (INTB#) */
    /* Source = \_SB_.LNKA (RootChar 0x5C + DualNamePrefix 0x2E + "_SB_" + "LNKA") */
    aml_put(&prt_e1, 0x5C); aml_put(&prt_e1, 0x2E);
    aml_put_bytes(&prt_e1, "_SB_", 4);
    aml_put_bytes(&prt_e1, "LNKA", 4);
    aml_put(&prt_e1, 0x00);                           /* source index 0 -> IRQ 11 */

    aml_buf_t prt_pkg = { .len = 0 };
    aml_put(&prt_pkg, 0x02);                          /* 2 entries */
    aml_emit_pkg(&prt_pkg, 0x12, false, &prt_e0);
    aml_emit_pkg(&prt_pkg, 0x12, false, &prt_e1);

    aml_buf_t pci0 = { .len = 0 };
    aml_put_bytes(&pci0, "PCI0", 4);
    /* Name (_HID, EisaId("PNP0A08")) = 0x080AD041 */
    aml_put(&pci0, 0x08); aml_put_bytes(&pci0, "_HID", 4);
    aml_put(&pci0, 0x0C);
    aml_put(&pci0, 0x41); aml_put(&pci0, 0xD0); aml_put(&pci0, 0x0A); aml_put(&pci0, 0x08);
    /* Name (_SEG, 0) */
    aml_put(&pci0, 0x08); aml_put_bytes(&pci0, "_SEG", 4); aml_put(&pci0, 0x00);
    /* Name (_BBN, 0) */
    aml_put(&pci0, 0x08); aml_put_bytes(&pci0, "_BBN", 4); aml_put(&pci0, 0x00);
    /* Name (_PRT, Package ...) */
    aml_put(&pci0, 0x08); aml_put_bytes(&pci0, "_PRT", 4);
    aml_emit_pkg(&pci0, 0x12, false, &prt_pkg);

    /* 4. Device (DEV0) inside \_SB_ with _HID="LNRO0005", _STA=0x0F,
     * _CRS = FixedMemory32(0x0a000000, 0x200) + ExtendedInterrupt(GSI 48, edge, active-high) */
    aml_buf_t dev0 = { .len = 0 };
    aml_put_bytes(&dev0, "DEV0", 4);
    /* Name (_HID, "LNRO0005") -> StringPrefix (0x0D) + ASCII + NUL */
    aml_put(&dev0, 0x08); aml_put_bytes(&dev0, "_HID", 4);
    aml_put(&dev0, 0x0D); aml_put_bytes(&dev0, "LNRO0005", 9);
    /* Name (_STA, 0x0F) */
    aml_put(&dev0, 0x08); aml_put_bytes(&dev0, "_STA", 4);
    aml_put(&dev0, 0x0A); aml_put(&dev0, 0x0F);
    /* _CRS buffer:
     *   0x86, 0x09, 0x00, 0x01 (RW), 0x00,0x00,0x00,0x0a (base), 0x00,0x02,0x00,0x00 (len=0x200) -> 12 bytes
     *   0x89, 0x06, 0x00, 0x03 (consumer=1, edge=1, active-high=0), 0x01 (count), 0x30,0x00,0x00,0x00 (GSI 48) -> 9 bytes
     *   0x79, 0x00 (EndTag) -> 2 bytes
     * Total = 23 bytes */
    aml_buf_t dev0_crs = { .len = 0 };
    aml_put(&dev0_crs, 0x0A); aml_put(&dev0_crs, 23);
    /* FixedMemory32 */
    aml_put(&dev0_crs, 0x86); aml_put(&dev0_crs, 0x09); aml_put(&dev0_crs, 0x00);
    aml_put(&dev0_crs, 0x01);
    aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x0A);
    aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x02); aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x00);
    /* ExtendedInterrupt */
    aml_put(&dev0_crs, 0x89); aml_put(&dev0_crs, 0x06); aml_put(&dev0_crs, 0x00);
    aml_put(&dev0_crs, 0x03); /* bit0=consumer, bit1=edge-triggered, bit2=active-high(0) */
    aml_put(&dev0_crs, 0x01); /* 1 IRQ */
    aml_put(&dev0_crs, 48); aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x00); aml_put(&dev0_crs, 0x00);
    /* EndTag */
    aml_put(&dev0_crs, 0x79); aml_put(&dev0_crs, 0x00);
    aml_put(&dev0, 0x08); aml_put_bytes(&dev0, "_CRS", 4);
    aml_emit_pkg(&dev0, 0x11, false, &dev0_crs);

    /* Scope (\_SB_) { Device(LNKA), Device(PCI0), Device(DEV0) } */
    aml_buf_t sb = { .len = 0 };
    aml_put_bytes(&sb, "_SB_", 4);
    aml_emit_pkg(&sb, 0x82, true, &lnka);
    aml_emit_pkg(&sb, 0x82, true, &pci0);
    aml_emit_pkg(&sb, 0x82, true, &dev0);
    aml_emit_pkg(out, 0x10, false, &sb);
}

static void build_synthetic_acpi_tables(void)
{
    memset(s_mem, 0, sizeof(s_mem));

    aml_buf_t aml;
    build_dsdt_aml(&aml);

    size_t rsdp_off = 0x100;
    size_t xsdt_off = 0x400;
    size_t fadt_off = 0x1000;
    size_t dsdt_off = 0x2000;

    uint64_t base_pa = (uint64_t)(uintptr_t)s_mem;
    s_rsdp_phys = base_pa + rsdp_off;

    /* DSDT */
    uint8_t *dsdt = s_mem + dsdt_off;
    uint32_t dsdt_len = (uint32_t)(36u + aml.len);
    memcpy(dsdt + 0, "DSDT", 4);
    write_u32(dsdt + 4, dsdt_len);
    dsdt[8] = 2u;
    memcpy(dsdt + 10, "OS01  ", 6);
    memcpy(dsdt + 16, "TESTDSDT", 8);
    memcpy(dsdt + 36, aml.data, aml.len);
    fix_checksum(dsdt, dsdt_len, 9u);

    /* FADT (ACPI 6.x, HW_REDUCED_ACPI so full init runs without legacy PM1 HW) */
    uint8_t *fadt = s_mem + fadt_off;
    memcpy(fadt + 0, "FACP", 4);
    write_u32(fadt + 4, 276u);
    fadt[8] = 6u;
    memcpy(fadt + 10, "OS01  ", 6);
    memcpy(fadt + 16, "TESTFADT", 8);
    write_u32(fadt + 112, (1u << 20));        /* HW_REDUCED_ACPI */
    write_u64(fadt + 140, base_pa + dsdt_off); /* X_DSDT */
    fix_checksum(fadt, 276u, 9u);

    /* XSDT */
    uint8_t *xsdt = s_mem + xsdt_off;
    memcpy(xsdt + 0, "XSDT", 4);
    write_u32(xsdt + 4, 44u);
    xsdt[8] = 1u;
    memcpy(xsdt + 10, "OS01  ", 6);
    memcpy(xsdt + 16, "TESTXSDT", 8);
    write_u64(xsdt + 36, base_pa + fadt_off);
    fix_checksum(xsdt, 44u, 9u);

    /* RSDP v2 */
    uint8_t *rsdp = s_mem + rsdp_off;
    memcpy(rsdp + 0, "RSD PTR ", 8);
    memcpy(rsdp + 9, "OS01  ", 6);
    rsdp[15] = 2u;
    write_u32(rsdp + 20, 36u);
    write_u64(rsdp + 24, base_pa + xsdt_off);
    fix_checksum(rsdp, 20u, 8u);
    fix_checksum(rsdp, 36u, 32u);
}

/* ── Self-contained host OSL for full-mode uACPI 7.0.0 ── */
uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out_rsdp_address)
{
    if (!out_rsdp_address)
        return UACPI_STATUS_INVALID_ARGUMENT;
    *out_rsdp_address = (uacpi_phys_addr)s_rsdp_phys;
    return UACPI_STATUS_OK;
}

void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    uint64_t base = 0;
    size_t off = 0, pages = 0;
    if (!acpi_iova_align_range((uint64_t)addr, (size_t)len, &base, &off, &pages))
        return UACPI_MAP_FAILED;
    return (void *)(uintptr_t)addr;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len)
{
    (void)addr;
    (void)len;
}

void uacpi_kernel_log(uacpi_log_level level, const uacpi_char *msg)
{
    (void)level;
    (void)msg;
}

void *uacpi_kernel_alloc(uacpi_size size) { return malloc(size ? size : 1); }
void *uacpi_kernel_alloc_zeroed(uacpi_size size) { return calloc(1, size ? size : 1); }
void  uacpi_kernel_free(void *mem) { free(mem); }

uacpi_u64 uacpi_kernel_get_nanoseconds_since_boot(void) { return 1000000ULL; }
void uacpi_kernel_stall(uacpi_u8 usec) { (void)usec; }
void uacpi_kernel_sleep(uacpi_u64 msec) { (void)msec; }

uacpi_handle uacpi_kernel_create_semaphore(uacpi_u32 initial_units)
{
    uint64_t *c = malloc(sizeof(uint64_t));
    if (c)
        *c = initial_units;
    return c;
}
void uacpi_kernel_free_semaphore(uacpi_handle h) { free(h); }
uacpi_status uacpi_kernel_wait_for_semaphore(uacpi_handle h, uacpi_u16 to)
{
    (void)to;
    uint64_t *c = (uint64_t *)h;
    if (!c || *c == 0)
        return UACPI_STATUS_TIMEOUT;
    (*c)--;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_signal_semaphore(uacpi_handle h)
{
    if (h)
        (*(uint64_t *)h)++;
}

uacpi_cpu_flags uacpi_kernel_disable_interrupts(void) { return 0; }
void uacpi_kernel_restore_interrupts(uacpi_cpu_flags f) { (void)f; }

uacpi_handle uacpi_kernel_create_spinlock(void) { return malloc(sizeof(int)); }
void uacpi_kernel_free_spinlock(uacpi_handle h) { free(h); }
uacpi_cpu_flags uacpi_kernel_lock_spinlock(uacpi_handle h) { (void)h; return 0; }
void uacpi_kernel_unlock_spinlock(uacpi_handle h, uacpi_cpu_flags f) { (void)h; (void)f; }

uacpi_thread_id uacpi_kernel_get_thread_id(void) { return (uacpi_thread_id)(uintptr_t)1; }

uacpi_status uacpi_kernel_pci_device_open(uacpi_pci_address address, uacpi_handle *out_handle)
{
    uacpi_pci_address *p = malloc(sizeof(*p));
    *p = address;
    *out_handle = p;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_pci_device_close(uacpi_handle h) { free(h); }
uacpi_status uacpi_kernel_pci_read8(uacpi_handle h, uacpi_size off, uacpi_u8 *v)
{
    uacpi_pci_address *a = h;
    return pci_raw_cfg_read8(a->segment, a->bus, a->device, a->function, (uint32_t)off, v) == 0
        ? UACPI_STATUS_OK : UACPI_STATUS_INVALID_ARGUMENT;
}
uacpi_status uacpi_kernel_pci_read16(uacpi_handle h, uacpi_size off, uacpi_u16 *v)
{
    uacpi_pci_address *a = h;
    return pci_raw_cfg_read16(a->segment, a->bus, a->device, a->function, (uint32_t)off, v) == 0
        ? UACPI_STATUS_OK : UACPI_STATUS_INVALID_ARGUMENT;
}
uacpi_status uacpi_kernel_pci_read32(uacpi_handle h, uacpi_size off, uacpi_u32 *v)
{
    uacpi_pci_address *a = h;
    return pci_raw_cfg_read32(a->segment, a->bus, a->device, a->function, (uint32_t)off, v) == 0
        ? UACPI_STATUS_OK : UACPI_STATUS_INVALID_ARGUMENT;
}
uacpi_status uacpi_kernel_pci_write8(uacpi_handle h, uacpi_size off, uacpi_u8 v)
{
    uacpi_pci_address *a = h;
    return pci_raw_cfg_write8(a->segment, a->bus, a->device, a->function, (uint32_t)off, v) == 0
        ? UACPI_STATUS_OK : UACPI_STATUS_INVALID_ARGUMENT;
}
uacpi_status uacpi_kernel_pci_write16(uacpi_handle h, uacpi_size off, uacpi_u16 v)
{
    uacpi_pci_address *a = h;
    return pci_raw_cfg_write16(a->segment, a->bus, a->device, a->function, (uint32_t)off, v) == 0
        ? UACPI_STATUS_OK : UACPI_STATUS_INVALID_ARGUMENT;
}
uacpi_status uacpi_kernel_pci_write32(uacpi_handle h, uacpi_size off, uacpi_u32 v)
{
    uacpi_pci_address *a = h;
    return pci_raw_cfg_write32(a->segment, a->bus, a->device, a->function, (uint32_t)off, v) == 0
        ? UACPI_STATUS_OK : UACPI_STATUS_INVALID_ARGUMENT;
}

uacpi_status uacpi_kernel_io_map(uacpi_io_addr base, uacpi_size len, uacpi_handle *out_handle)
{
    (void)len;
    *out_handle = (uacpi_handle)(uintptr_t)base;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_io_unmap(uacpi_handle h) { (void)h; }
uacpi_status uacpi_kernel_io_read8(uacpi_handle h, uacpi_size o, uacpi_u8 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_read16(uacpi_handle h, uacpi_size o, uacpi_u16 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_read32(uacpi_handle h, uacpi_size o, uacpi_u32 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write8(uacpi_handle h, uacpi_size o, uacpi_u8 v) { (void)h; (void)o; (void)v; s_io_writes++; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write16(uacpi_handle h, uacpi_size o, uacpi_u16 v) { (void)h; (void)o; (void)v; s_io_writes++; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write32(uacpi_handle h, uacpi_size o, uacpi_u32 v) { (void)h; (void)o; (void)v; s_io_writes++; return UACPI_STATUS_OK; }

uacpi_status uacpi_kernel_install_interrupt_handler(
    uacpi_u32 irq, uacpi_interrupt_handler handler, uacpi_handle ctx, uacpi_handle *out_irq_handle)
{
    (void)irq; (void)handler; (void)ctx;
    *out_irq_handle = (uacpi_handle)(uintptr_t)1;
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_uninstall_interrupt_handler(
    uacpi_interrupt_handler handler, uacpi_handle irq_handle)
{
    (void)handler; (void)irq_handle;
    return UACPI_STATUS_OK;
}

uacpi_handle uacpi_kernel_create_work_item(void) { return malloc(sizeof(int)); }
void uacpi_kernel_free_work_item(uacpi_handle h) { free(h); }
void uacpi_kernel_schedule_work(uacpi_work_type t, uacpi_handle w, uacpi_work_handler h, uacpi_handle ctx)
{
    (void)t; (void)w;
    if (h)
        h(ctx);
}
uacpi_status uacpi_kernel_wait_for_work_completion(void) { return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_handle_firmware_request(uacpi_firmware_request *req)
{
    (void)req;
    return UACPI_STATUS_OK;
}

/* ── Tests ── */
static void test_pci_cfg_rmw_bounds_and_width(void)
{
    memset(s_pci_dwords, 0, sizeof(s_pci_dwords));
    s_pci_dwords[1] = 0x11223344U; /* offset 0x04..0x07 */

    uint8_t v8 = 0;
    uint16_t v16 = 0;
    uint32_t v32 = 0;

    assert_eq(pci_raw_cfg_read8(0, 0, 0, 0, 0x05, &v8), 0);
    assert_eq(v8, 0x33U);
    assert_eq(pci_raw_cfg_read16(0, 0, 0, 0, 0x06, &v16), 0);
    assert_eq(v16, 0x1122U);

    /* RMW write8 preserves adjacent 3 bytes */
    assert_eq(pci_raw_cfg_write8(0, 0, 0, 0, 0x05, 0xAAU), 0);
    assert_eq(pci_raw_cfg_read32(0, 0, 0, 0, 0x04, &v32), 0);
    assert_eq(v32, 0x1122AA44U);

    /* RMW write16 preserves adjacent 2 bytes */
    assert_eq(pci_raw_cfg_write16(0, 0, 0, 0, 0x06, 0xBEEFU), 0);
    assert_eq(pci_raw_cfg_read32(0, 0, 0, 0, 0x04, &v32), 0);
    assert_eq(v32, 0xBEEFAA44U);

    /* Strict bounds & alignment checks */
    assert_eq(pci_raw_cfg_read16(0, 0, 0, 0, 0x05, &v16), -EINVAL);  /* unaligned */
    assert_eq(pci_raw_cfg_read32(0, 0, 0, 0, 0x06, &v32), -EINVAL);  /* unaligned */
    assert_eq(pci_raw_cfg_read8(0, 0, 0, 0, 256, &v8), -ENOTSUP);    /* extended cfg */
    assert_eq(pci_raw_cfg_read16(0, 0, 0, 0, 256, &v16), -ENOTSUP);  /* extended cfg */
    assert_eq(pci_raw_cfg_read32(0, 0, 0, 0, 256, &v32), -ENOTSUP);  /* extended cfg */
    assert_eq(pci_raw_cfg_read8(1, 0, 0, 0, 0x00, &v8), -ENOTSUP);   /* segment != 0 */
}

static void test_uacpi_full_aml_s5_and_prt(void)
{
    build_synthetic_acpi_tables();

    uacpi_status st = uacpi_initialize(0);
    assert_eq((int)st, (int)UACPI_STATUS_OK);

    st = uacpi_namespace_load();
    assert_eq((int)st, (int)UACPI_STATUS_OK);

    st = uacpi_namespace_initialize();
    assert_eq((int)st, (int)UACPI_STATUS_OK);

    /* Verify \_S5 package evaluation */
    uacpi_object *s5_obj = UACPI_NULL;
    st = uacpi_eval_typed(uacpi_namespace_root(), "\\_S5", UACPI_NULL,
                          UACPI_OBJECT_PACKAGE_BIT, &s5_obj);
    assert_eq((int)st, (int)UACPI_STATUS_OK);
    assert_true(s5_obj != UACPI_NULL);

    uacpi_object_array arr = { 0 };
    st = uacpi_object_get_package(s5_obj, &arr);
    assert_eq((int)st, (int)UACPI_STATUS_OK);
    assert_eq(arr.count, 2U);

    uacpi_u64 slp_typa = 0;
    assert_eq((int)uacpi_object_get_integer(arr.objects[0], &slp_typa), (int)UACPI_STATUS_OK);
    assert_eq(slp_typa, 5ULL);
    uacpi_object_unref(s5_obj);

    /* Verify production acpi_prt_route_gsi() for direct GSI (slot 2, INTA# -> GSI 23) */
    uint32_t gsi = 0;
    assert_eq(acpi_prt_route_gsi(0, 0, 2, 1, &gsi), 0);
    assert_eq(gsi, 23U);

    /* Verify production acpi_prt_route_gsi() via Link Device LNKA._CRS (slot 3, INTB# -> GSI 11) */
    gsi = 0;
    assert_eq(acpi_prt_route_gsi(0, 0, 3, 2, &gsi), 0);
    assert_eq(gsi, 11U);

    /* Unmapped slot/pin -> -ENOENT; invalid pin -> -EINVAL */
    assert_eq(acpi_prt_route_gsi(0, 0, 9, 1, &gsi), -ENOENT);
    assert_eq(acpi_prt_route_gsi(0, 0, 2, 0, &gsi), -EINVAL);
    assert_eq(acpi_prt_route_gsi(0, 0, 2, 5, &gsi), -EINVAL);

    /* Verify generic _CRS parser (Extended IRQ + FixedMemory32) on LNRO0005 */
    struct acpi_crs_resources crs;
    memset(&crs, 0, sizeof(crs));
    assert_eq(acpi_crs_find_by_hid("LNRO0005", &crs), 0);
    assert_eq(crs.mmio_count, 1U);
    assert_eq(crs.mmios[0].base, UINT64_C(0x0a000000));
    assert_eq(crs.mmios[0].length, UINT64_C(0x200));
    assert_eq(crs.irq_count, 1U);
    assert_eq(crs.irqs[0].gsi, 48U);
    assert_eq(crs.irqs[0].trigger_mode, 1U);  /* edge */
    assert_eq(crs.irqs[0].polarity, 0U); /* active-high */

    /* Missing HID -> -ENOENT */
    assert_eq(acpi_crs_find_by_hid("NOSUCH01", &crs), -ENOENT);

    /* Probe summary runs without error */
    acpi_crs_probe_summary();

    uacpi_state_reset();
}

int main(void)
{
    test_pci_cfg_rmw_bounds_and_width();
    test_uacpi_full_aml_s5_and_prt();

    printf("test_uacpi_aml_eval: %d total, %d passed, %d failed\n",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
