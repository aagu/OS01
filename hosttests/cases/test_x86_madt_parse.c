/* @os01-test
 * id: test_x86_madt_parse
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: pr
 * link: x86-madt-parse
 * scenarios: [intr.madt.parse]
 */
#include "test_framework.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>

#include <arch/x86_64/apic.h>
#include <percpu/percpu.h>
#include <arch/x86_64/smp_boot.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/tss.h>
#include <arch/irq.h>
#include "../mock/test_cpu_capacity.h"

/* ── Production environment doubles ── */
uint32_t num_cpus = 0;
static percpu_t mock_percpu_data[TEST_MAX_CPUS];
percpu_t *percpu_data = mock_percpu_data;

/* The production allocator sizes percpu_data from the discovered CPU count.
 * This fixture owns a fixed TEST_MAX_CPUS arena; fail closed above it so a
 * case can never advertise a topology larger than its storage. */
int percpu_alloc_table(uint32_t n)
{
    if (n == 0u || n > TEST_MAX_CPUS)
        return -EINVAL;
    return 0;
}
uint32_t percpu_table_capacity(void) { return TEST_MAX_CPUS; }
struct tss_struct init_tss;

static uint64_t mock_apic_base_msr = DEFAULT_LAPIC_BASE | APIC_BASE_ENABLE;
static uint32_t mock_mmio_page[0x1000 / 4];

void *kzalloc(size_t size)
{
    return size ? calloc(1, size) : NULL;
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 0;
}

uint64_t mock_x86_madt_rdmsr(uint32_t msr)
{
    if (msr == IA32_APIC_BASE)
        return mock_apic_base_msr;
    return 0;
}

void mock_x86_madt_wrmsr(uint32_t msr, uint64_t value)
{
    if (msr == IA32_APIC_BASE)
        mock_apic_base_msr = value;
}

void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx,
           uint32_t *ecx, uint32_t *edx)
{
    (void)leaf;
    *eax = 0;
    *ebx = 0;
    *ecx = 0;
    *edx = (1U << 9); /* CPUID_FEAT_EDX_APIC */
}

void x86_vmm_map_2m(void *map, uint64_t phys, uintptr_t virt, uint64_t flags)
{
    (void)map; (void)phys; (void)virt; (void)flags;
}

int x86_vmm_unmap_low_identity(void) { return 0; }

__attribute__((noreturn))
void boot_failure_stop(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    (void)stage; (void)component; (void)rc; (void)phase; (void)cpu;
    abort();
}

void *kernel_map = NULL;

int ioapic_init(void) { return 0; }
int sched_init_bsp_cpumask(uint32_t n) { (void)n; return 0; }
/* P3 (remove-nr-cpus): the MADT harness does not exercise balancing. */
int sched_balance_init(uint32_t n) { (void)n; return 0; }
int tlb_shootdown_init(uint32_t n) { (void)n; return 0; }
void x86_boot_irq_context_prepare(void) {}
void sched_accounting_init(void) {}
void tick_start(void) {}
void lapic_timer_init(void) {}
void lapic_timer_set_premeasured(uint64_t hz) { (void)hz; }

void percpu_init(uint32_t cpu_id, uint32_t apic_id)
{
    memset(&percpu_data[cpu_id], 0, sizeof(percpu_t));
    percpu_data[cpu_id].self = (uint64_t)(uintptr_t)&percpu_data[cpu_id];
    percpu_data[cpu_id].cpu_id = cpu_id;
    percpu_data[cpu_id].arch_processor_id = apic_id;
}

void percpu_install_gs(uint32_t cpu_id)
{
    (void)cpu_id;
}

void *x86_task_boot_state(void)
{
    return NULL;
}

void kpanic(const char *fmt, ...)
{
    (void)fmt;
    abort();
}

void log_printf(int level, const char *fmt, ...)
{
    (void)level; (void)fmt;
}

int g_log_level = 0;
int boot2_if_flag = 0;
uint64_t arch_boot_rsdp = 0;
arch_intr_handler_fn intr_handler_table[256];
int register_subsys(const char *name, int (*init)(void), int phase, uint32_t flags)
{
    (void)name; (void)init; (void)phase; (void)flags;
    return 0;
}
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void arch_cpu_halt(void) { abort(); }
void *arch_this_cpu_ptr(void) { return &percpu_data[0]; }

void x86_irq_entry(void) {}
void x86_intr_restore_only(void) {}

/* ── ACPI / MADT fixture builders ── */
struct test_rsdp {
    char     Signature[8];
    uint8_t  Checksum;
    char     OEMID[6];
    uint8_t  Revision;
    uint32_t RsdtAddress;
    uint32_t Length;
    uint64_t XsdtAddress;
    uint8_t  ExtendedChecksum;
    uint8_t  Reserved[3];
} __attribute__((packed));

struct test_sdt {
    char     Signature[4];
    uint32_t Length;
    uint8_t  Revision;
    uint8_t  Checksum;
    char     OEMID[6];
    char     OEMTableID[8];
    uint32_t OEMRevision;
    uint32_t CreatorID;
    uint32_t CreatorRevision;
} __attribute__((packed));

struct test_madt_hdr {
    struct test_sdt sdt;
    uint32_t LocalApicAddress;
    uint32_t Flags;
} __attribute__((packed));

struct test_madt_lapic {
    uint8_t  type;
    uint8_t  length;
    uint8_t  acpi_processor_id;
    uint8_t  apic_id;
    uint32_t flags;
} __attribute__((packed));

struct test_madt_x2apic {
    uint8_t  type;
    uint8_t  length;
    uint16_t reserved;
    uint32_t x2apic_id;
    uint32_t flags;
    uint32_t acpi_processor_id;
} __attribute__((packed));

struct test_madt_nmi {
    uint8_t  type;
    uint8_t  length;
    uint8_t  acpi_processor_id;
    uint16_t flags;
    uint8_t  lint;
} __attribute__((packed));

static void fix_checksum(void *buf, size_t len, uint8_t *csum_field)
{
    *csum_field = 0;
    uint8_t sum = 0;
    const uint8_t *p = (const uint8_t *)buf;
    for (size_t i = 0; i < len; i++)
        sum += p[i];
    *csum_field = (uint8_t)(0U - sum);
}

static uint64_t build_acpi_with_madt(uint8_t *madt_buf, size_t madt_len,
                                     struct test_rsdp *rsdp,
                                     uint8_t *xsdt_buf)
{
    struct test_madt_hdr *madt = (struct test_madt_hdr *)madt_buf;
    memcpy(madt->sdt.Signature, "APIC", 4);
    madt->sdt.Length = (uint32_t)madt_len;
    madt->LocalApicAddress = (uint32_t)(uintptr_t)mock_mmio_page;
    madt->Flags = 0;
    fix_checksum(madt_buf, madt_len, &madt->sdt.Checksum);

    struct {
        struct test_sdt sdt;
        uint64_t entry0;
    } __attribute__((packed)) *xsdt = (void *)xsdt_buf;
    memset(xsdt, 0, sizeof(*xsdt));
    memcpy(xsdt->sdt.Signature, "XSDT", 4);
    xsdt->sdt.Length = sizeof(*xsdt);
    xsdt->entry0 = (uint64_t)(uintptr_t)madt_buf;
    fix_checksum(xsdt, sizeof(*xsdt), &xsdt->sdt.Checksum);

    memset(rsdp, 0, sizeof(*rsdp));
    memcpy(rsdp->Signature, "RSD PTR ", 8);
    rsdp->Revision = 2;
    rsdp->Length = sizeof(*rsdp);
    rsdp->XsdtAddress = (uint64_t)(uintptr_t)xsdt_buf;
    fix_checksum(rsdp, 20, &rsdp->Checksum);
    return (uint64_t)(uintptr_t)rsdp;
}

static void reset_state(void)
{
    num_cpus = 0;
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    memset(mock_mmio_page, 0, sizeof(mock_mmio_page));
    mock_apic_base_msr = (uint64_t)(uintptr_t)mock_mmio_page | APIC_BASE_ENABLE;
    mock_mmio_page[LAPIC_ID / 4] = 0;
}

static void test_bootable_predicate_and_bsp_pinning(void)
{
    reset_state();
    assert_false(madt_lapic_bootable(0));
    assert_true(madt_lapic_bootable(1));
    assert_false(madt_lapic_bootable(2)); /* Online Capable only */
    assert_true(madt_lapic_bootable(3));

    uint8_t madt_buf[512];
    uint8_t xsdt_buf[128];
    struct test_rsdp rsdp;
    memset(madt_buf, 0, sizeof(madt_buf));

    size_t off = sizeof(struct test_madt_hdr);
    /* Entry 0: APIC ID 2 */
    *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
        MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), 2, 2, 1
    };
    off += sizeof(struct test_madt_lapic);
    /* Entry 1: Online Capable only (skipped) */
    *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
        MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), 99, 99, 2
    };
    off += sizeof(struct test_madt_lapic);
    /* Entry 2: APIC ID 4 */
    *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
        MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), 4, 4, 1
    };
    off += sizeof(struct test_madt_lapic);
    /* Entry 3: BSP APIC ID 0 (at index 3, not index 0!) */
    *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
        MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), 0, 0, 1
    };
    off += sizeof(struct test_madt_lapic);

    uint64_t rsdp_phys = build_acpi_with_madt(madt_buf, off, &rsdp, xsdt_buf);
    assert_eq(1, acpi_parse(rsdp_phys));
    assert_eq(3, (int)apic_info.lapic_count);
    assert_eq(2, (int)apic_info.lapics[0].apic_id);
    assert_eq(4, (int)apic_info.lapics[1].apic_id);
    assert_eq(0, (int)apic_info.lapics[2].apic_id);

    /* BSP hardware LAPIC ID = 0 -> must be pinned to CPU 0 */
    apic_info.lapic_base = (uint64_t)(uintptr_t)mock_mmio_page;
    mock_mmio_page[LAPIC_ID / 4] = 0U << 24;
    x86_64_boot_percpu();
    assert_eq(3, (int)num_cpus);
    assert_eq(0, (int)percpu_data[0].arch_processor_id);
    assert_eq(2, (int)percpu_data[1].arch_processor_id);
    assert_eq(4, (int)percpu_data[2].arch_processor_id);
}

static void test_duplicate_and_unaddressable_apic_ids(void)
{
    uint8_t madt_buf[512];
    uint8_t xsdt_buf[128];
    struct test_rsdp rsdp;

    /* Duplicate APIC ID */
    reset_state();
    memset(madt_buf, 0, sizeof(madt_buf));
    size_t off = sizeof(struct test_madt_hdr);
    *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
        MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), 0, 3, 1
    };
    off += sizeof(struct test_madt_lapic);
    *(struct test_madt_x2apic *)(madt_buf + off) = (struct test_madt_x2apic){
        MADT_TYPE_X2APIC, sizeof(struct test_madt_x2apic), 0, 3, 1, 1
    };
    off += sizeof(struct test_madt_x2apic);
    uint64_t rsdp_phys = build_acpi_with_madt(madt_buf, off, &rsdp, xsdt_buf);
    assert_true(acpi_parse(rsdp_phys) < 0);

    /* LAPIC apic_id == 0xFF (broadcast / unaddressable) */
    reset_state();
    memset(madt_buf, 0, sizeof(madt_buf));
    off = sizeof(struct test_madt_hdr);
    *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
        MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), 0, 0xFF, 1
    };
    off += sizeof(struct test_madt_lapic);
    rsdp_phys = build_acpi_with_madt(madt_buf, off, &rsdp, xsdt_buf);
    assert_true(acpi_parse(rsdp_phys) < 0);

    /* x2APIC x2apic_id >= 0xFF */
    reset_state();
    memset(madt_buf, 0, sizeof(madt_buf));
    off = sizeof(struct test_madt_hdr);
    *(struct test_madt_x2apic *)(madt_buf + off) = (struct test_madt_x2apic){
        MADT_TYPE_X2APIC, sizeof(struct test_madt_x2apic), 0, 0x100, 1, 0
    };
    off += sizeof(struct test_madt_x2apic);
    rsdp_phys = build_acpi_with_madt(madt_buf, off, &rsdp, xsdt_buf);
    assert_true(acpi_parse(rsdp_phys) < 0);
}

static void test_nine_cpus_and_independent_nmi_capacity(void)
{
    reset_state();
    uint8_t madt_buf[2048];
    uint8_t xsdt_buf[128];
    struct test_rsdp rsdp;
    memset(madt_buf, 0, sizeof(madt_buf));

    size_t off = sizeof(struct test_madt_hdr);
    for (uint32_t i = 0; i < 8; i++) {
        *(struct test_madt_lapic *)(madt_buf + off) = (struct test_madt_lapic){
            MADT_TYPE_LAPIC, sizeof(struct test_madt_lapic), (uint8_t)i, (uint8_t)i, 1
        };
        off += sizeof(struct test_madt_lapic);
    }
    /* 9th CPU with UID 42 */
    *(struct test_madt_x2apic *)(madt_buf + off) = (struct test_madt_x2apic){
        MADT_TYPE_X2APIC, sizeof(struct test_madt_x2apic), 0, 8, 1, 42
    };
    off += sizeof(struct test_madt_x2apic);

    /* 20 NMI entries (> old MAX_LAPIC_NMIS = 18) */
    for (uint32_t i = 0; i < 18; i++) {
        *(struct test_madt_nmi *)(madt_buf + off) = (struct test_madt_nmi){
            MADT_TYPE_NMI, sizeof(struct test_madt_nmi), (uint8_t)(100 + i), 0, 0
        };
        off += sizeof(struct test_madt_nmi);
    }
    *(struct test_madt_nmi *)(madt_buf + off) = (struct test_madt_nmi){
        MADT_TYPE_NMI, sizeof(struct test_madt_nmi), 42, 0, 0
    };
    off += sizeof(struct test_madt_nmi);
    *(struct test_madt_nmi *)(madt_buf + off) = (struct test_madt_nmi){
        MADT_TYPE_NMI, sizeof(struct test_madt_nmi), 0xFF, 0, 1
    };
    off += sizeof(struct test_madt_nmi);

    uint64_t rsdp_phys = build_acpi_with_madt(madt_buf, off, &rsdp, xsdt_buf);
    assert_eq(1, acpi_parse(rsdp_phys));
    assert_eq(9, (int)apic_info.lapic_count);
    assert_eq(20, (int)apic_info.nmi_count);

    /* P4 unlocked: x86_64_boot_percpu() admits the complete bootable MADT
     * set (9 CPUs) rather than the retired 8-core gate. */
    apic_info.lapic_base = (uint64_t)(uintptr_t)mock_mmio_page;
    mock_mmio_page[LAPIC_ID / 4] = 0;
    x86_64_boot_percpu();
    assert_eq(9, (int)num_cpus);
    assert_eq(9, (int)apic_info.lapic_count);
    assert_eq(8, (int)percpu_data[8].cpu_id);
    assert_eq(8, (int)percpu_data[8].arch_processor_id);

    /* NMI configure on CPU 8 (apic_id=8, acpi_id=42): both specific LINT0 and wildcard LINT1 */
    mock_mmio_page[LAPIC_ID / 4] = 8U << 24;
    mock_mmio_page[LAPIC_LVT_LINT0 / 4] = LVT_MASK;
    mock_mmio_page[LAPIC_LVT_LINT1 / 4] = LVT_MASK;
    lapic_configure_nmi();
    assert_eq(LVT_DELIVERY_NMI, mock_mmio_page[LAPIC_LVT_LINT0 / 4]);
    assert_eq(LVT_DELIVERY_NMI, mock_mmio_page[LAPIC_LVT_LINT1 / 4]);
}

static void test_x2apic_msr_rejected_before_mmio(void)
{
    reset_state();
    mock_apic_base_msr = (uint64_t)(uintptr_t)mock_mmio_page | APIC_BASE_ENABLE | APIC_BASE_X2APIC;
    /* Point lapic_base to NULL so any MMIO would segfault if attempted */
    apic_info.lapic_base = 0;
    assert_true(apic_init(0) < 0);
    assert_true(lapic_validate_xapic_mode(mock_apic_base_msr) < 0);
    assert_eq(0, lapic_validate_xapic_mode(DEFAULT_LAPIC_BASE | APIC_BASE_ENABLE));
}

HOST_CASE(x86_madt_parse, test_bootable_predicate_and_bsp_pinning, NULL, test_bootable_predicate_and_bsp_pinning, NULL);
HOST_CASE(x86_madt_parse, test_duplicate_and_unaddressable_apic_ids, NULL, test_duplicate_and_unaddressable_apic_ids, NULL);
HOST_CASE(x86_madt_parse, test_nine_cpus_and_independent_nmi_capacity, NULL, test_nine_cpus_and_independent_nmi_capacity, NULL);
HOST_CASE(x86_madt_parse, test_x2apic_msr_rejected_before_mmio, NULL, test_x2apic_msr_rejected_before_mmio, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
