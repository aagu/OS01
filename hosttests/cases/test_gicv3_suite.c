/* @os01-test
 * id: test_gicv3_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: gicv3-suite
 * scenarios: [intr.aarch64.gicv3_core, intr.aarch64.gicv3_its, intr.aarch64.gicv3_mpidr_ipi]
 */
/*
 * Aggregated aarch64 GICv3 suite combining three same-config sources
 * into one binary (TEST-2 consolidation):
 *
 *   - test_gicv3_core (8 cases): GICD_PIDR2.ArchRev validation, DS RMW
 *     + clean SPI init + RWP polling, ICC_* init & PMR readback +
 *     GICR_WAKER, SGI/PPI GICR_SGI_BASE routing, 64-bit GICD_IROUTER
 *     state, VLPIS stride / from_gicc discovery, same-cluster SGI1R
 *     coalescing, 24-bit LPI INTID dispatch.
 *   - test_gicv3_its (6 cases): LPI init with firmware pre-enable
 *     fail-closed, single-level and PTA=0 MAPC, two-level indirect
 *     GITS_BASER + DeviceID bounds, MSI/MSI-X lifecycle with stalled-
 *     queue rollback, ACPI IORT routing, non-coherent downgrade + PoC
 *     flush.
 *   - test_gicv3_mpidr_ipi (12 cases): full-MPIDR ICC_SGI1R targeting,
 *     ipi.c GICv3 delivery, >128-CPU logical IPI, topology admission
 *     (Aff0>=16 alias, duplicate/missing redistributor, unterminated
 *     region, GICv2 capacity), GICD_IROUTER SPI routing, explicit-
 *     cpu_id registration, fail-stop seam, dynamic trace evidence.
 *
 * The three sources shared one build config (AARCH64_GICV3_HOST_CFLAGS,
 * empty of LDFLAGS) but defined conflicting non-static mocks for the
 * same production seams.  The suite keeps ONE implementation of each,
 * parameterized by the g3_mode switch that every group's setup selects:
 *
 *   g3_mode        CORE (gicv3_core cases) / ITS (gicv3_its) /
 *                  IPI (gicv3_mpidr_ipi)
 *
 * Identical semantics in the core and mpidr_ipi sources — one shared
 * copy over shared state (mock_desc, mock_mpidr, mock_cpu_count,
 * mock_self_mpidr, prep_arena): gic_platform_describe/mpidr/
 * self_mpidr/alloc/free/cntp_ppi, dtb_cpu_count,
 * ipi_warn_mask_bit_out_of_range.  gic_init_fatal takes the mpidr_ipi
 * armed-longjmp form: with fatal_armed == 0 (cleared by every setup)
 * it fails closed exactly like the old core mock (fprintf + exit(2)).
 * ipi_fatal_itargets / ipi_panic_unsupported_vector use the mpidr_ipi
 * counted/fprintf forms; both paths still exit(2).
 *
 * Truly divergent semantics dispatch on g3_mode:
 *   gic_dev_current          CORE -> &g3c_dev, IPI -> &g3m_dev (the
 *                            ITS host build never reaches it:
 *                            gicv3_its.c uses its injected pointer)
 *   gicv3_lpi_dispatch /     CORE -> the counting mocks asserted by
 *   gicv3_lpi_init_cpu /     the core cases; ITS -> the production
 *   gicv3_its_init_cpu       gicv3_its.c implementations, compiled
 *                            into this binary under g3i_impl_* names
 *                            via -D renames (intr.mk) so the real
 *                            dispatcher and the core mocks coexist
 *   gicv3_host_icc_read /    CORE -> the icc_* register mock; other
 *   gicv3_host_icc_write     modes -> the weak gic_driver.c defaults
 *                            (spurious IAR1 reads so the mpidr_ipi
 *                            gic_ack() evidence contract holds)
 *
 * The MMIO trace hooks (gic_host_mmio_*) are address-scoped: they
 * intercept RWP/WAKER semantics only inside the g3c_ register banks
 * and fall through to plain volatile access everywhere else, so the
 * IPI group's larger banks and the ITS group's mapped banks behave
 * exactly like their original untraced production builds (64-bit
 * IROUTER access additionally counts into g3c_mmio_*64_count, which
 * only core cases read).
 *
 * Each group's setup pins the mock mode and clears the fatal arm;
 * every case body re-establishes its own fixture first (reset_env /
 * setup_common / fixture_v3 reset the group's banks and counters), so
 * no state leaks across cases under --shuffle.
 */
#define HOSTTEST_SUITE_ID gicv3_suite
#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <errno.h>

#include <intr/ipi.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/gicv3_its.h>
#include <arch/aarch64/pcie.h>
#include <arch/pci_msi.h>
#include <bus/pci/pci.h>

/* ══ Shared mock layer: mode switch + unified seams ═══════════ */

enum g3_mock_mode {
    G3_MODE_CORE = 0,
    G3_MODE_ITS,
    G3_MODE_IPI,
};
static enum g3_mock_mode g3_mode;

uint32_t num_cpus = 8u;

static struct gic_platform_desc mock_desc;
static uint64_t mock_mpidr[512];   /* core used [32], mpidr_ipi [512] */
static uint32_t mock_cpu_count;
static uint64_t mock_self_mpidr;
static struct gic_dev g3c_dev;
static struct gic_dev g3m_dev;

/* Bump arena for gic_prepare_targets (core + mpidr_ipi groups) */
static uint8_t prep_arena[1 << 20];
static size_t prep_arena_off;

/* gic_init_fatal expectation arm; every setup clears it */
static jmp_buf fatal_jb;
static int fatal_armed;
static uint32_t fatal_last_cpu;

/* ipi_fatal_itargets counter (never expected; the process exits) */
uint32_t ipi_fatal_calls;

/* ── Production seams (shared implementations) ────────────────── */
int gic_platform_describe(struct gic_platform_desc *out)
{
    *out = mock_desc;
    return 0;
}

uint64_t gic_platform_mpidr(uint32_t cpu)
{
    return cpu < mock_cpu_count ? mock_mpidr[cpu] : UINT64_MAX;
}

uint64_t gic_platform_self_mpidr(void) { return mock_self_mpidr; }

void *gic_platform_alloc(size_t bytes)
{
    size_t aligned = (prep_arena_off + 7u) & ~(size_t)7u;
    if (aligned > sizeof(prep_arena) || bytes > sizeof(prep_arena) - aligned)
        return NULL;
    void *p = &prep_arena[aligned];
    prep_arena_off = aligned + bytes;
    return p;
}

void gic_platform_free(void *ptr) { (void)ptr; }
uint32_t gic_platform_cntp_ppi(void) { return 30u; }

void gic_init_fatal(uint32_t cpu_id)
{
    fatal_last_cpu = cpu_id;
    if (fatal_armed) {
        fatal_armed = 0;
        longjmp(fatal_jb, 1);
    }
    fprintf(stderr, "unexpected gic_init_fatal(%u)\n", cpu_id);
    exit(2);
}

struct gic_dev *gic_dev_current(void)
{
    return g3_mode == G3_MODE_CORE ? &g3c_dev : &g3m_dev;
}

uint32_t dtb_cpu_count(void) { return mock_cpu_count; }

void ipi_fatal_itargets(uint32_t cpu_id, uint8_t byte)
{
    (void)cpu_id;
    (void)byte;
    ipi_fatal_calls++;
    fprintf(stderr, "ipi_fatal_itargets outside expectation\n");
    exit(2);
}

void ipi_panic_unsupported_vector(uint32_t vector)
{
    (void)vector;
    fprintf(stderr, "ipi_panic_unsupported_vector reached\n");
    exit(2);
}

void ipi_warn_mask_bit_out_of_range(uint64_t mask) { (void)mask; }
/* ══ Section 1: GICv3 core controller contracts (g3c_) ══════════
 *
 * hosttests/cases/test_gicv3_core.c
 */
#define M_GICD_CTLR         0x0000u
#define M_GICD_TYPER        0x0004u
#define M_GICD_IIDR         0x0008u
#define M_GICD_IGROUPR      0x0080u
#define M_GICD_ISENABLER    0x0100u
#define M_GICD_ICENABLER    0x0180u
#define M_GICD_ISPENDR      0x0200u
#define M_GICD_ICPENDR      0x0280u
#define M_GICD_ICACTIVER    0x0380u
#define M_GICD_IPRIORITYR   0x0400u
#define M_GICD_ICFGR        0x0C00u
#define M_GICD_IGRPMODR     0x0D00u
#define M_GICD_IROUTER      0x6000u
#define M_GICD_PIDR2        0xFFE8u

#define M_GICR_CTLR         0x0000u
#define M_GICR_TYPER        0x0008u
#define M_GICR_WAKER        0x0014u
#define M_GICR_SGI_OFF      0x10000u
#define M_GICR_IGROUPR0     0x0080u
#define M_GICR_ISENABLER0   0x0100u
#define M_GICR_ICENABLER0   0x0180u
#define M_GICR_ISPENDR0     0x0200u
#define M_GICR_ICPENDR0     0x0280u

#define STRIDE_128K         0x20000u
#define STRIDE_256K         0x40000u
static uint32_t g3c_gicd_mock[0x10000u / 4u];
static uint8_t  g3c_gicr_mock[8u * STRIDE_256K];
static uint32_t g3c_cur_cpu_index;

/* MMIO trace / fault injection state */
static uint32_t g3c_rwp_gicd_countdown;
static uint32_t g3c_rwp_gicr_countdown;
static bool     g3c_waker_stuck_asleep;
static uint32_t g3c_mmio_write64_count;
static uint32_t g3c_mmio_read64_count;

/* ICC register mock state */
static uint64_t g3c_icc_regs[8];
static uint32_t g3c_icc_write_count[8];
static uint64_t g3c_icc_iar1_next = 1023u;
static uint64_t g3c_icc_pmr_mask = 0xFFu;

/* LPI hook trace */
static uint32_t g3c_lpi_dispatch_calls;
static uint32_t g3c_lpi_dispatch_last_intid;
static uint32_t g3c_lpi_init_cpu_calls;
static uint32_t g3c_its_init_cpu_calls;

/* Unexpected IRQ callback trace */
static uint32_t g3c_unexpected_calls;
static uint32_t g3c_unexpected_last_intid;

/* SGI1R log */
static uint64_t g3c_sgi1r_log[32];
static uint32_t g3c_sgi1r_count;
static uint32_t g3c_probe_cpu_index(void) { return g3c_cur_cpu_index; }

static void g3c_sgi1r_capture(uint64_t value)
{
    if (g3c_sgi1r_count < 32u)
        g3c_sgi1r_log[g3c_sgi1r_count++] = value;
}

static void g3c_unexpected_capture(uint32_t intid)
{
    g3c_unexpected_calls++;
    g3c_unexpected_last_intid = intid;
}
/* MMIO trace hooks (OS01_HOST_GIC_MMIO_TRACE + READ_TRACE) */
void gic_host_mmio_write(volatile uint32_t *addr, uint32_t val)
{
    uintptr_t a = (uintptr_t)addr;
    if (a == (uintptr_t)g3c_gicd_mock + M_GICD_CTLR && g3c_rwp_gicd_countdown > 0) {
        *addr = val | (1u << 31);
        return;
    }
    if (a >= (uintptr_t)g3c_gicr_mock && a < (uintptr_t)(g3c_gicr_mock + sizeof(g3c_gicr_mock))) {
        uintptr_t rel = (a - (uintptr_t)g3c_gicr_mock) & (STRIDE_128K - 1u);
        if (rel == M_GICR_CTLR && g3c_rwp_gicr_countdown > 0) {
            *addr = val | (1u << 3);
            return;
        }
        if (rel == M_GICR_WAKER) {
            if (g3c_waker_stuck_asleep)
                *addr = val | (1u << 2); /* ChildrenAsleep stays 1 */
            else
                *addr = val & ~(1u << 2); /* ChildrenAsleep clears immediately */
            return;
        }
    }
    *addr = val;
}

uint32_t gic_host_mmio_read(volatile uint32_t *addr)
{
    uintptr_t a = (uintptr_t)addr;
    if (a == (uintptr_t)g3c_gicd_mock + M_GICD_CTLR && g3c_rwp_gicd_countdown > 0) {
        g3c_rwp_gicd_countdown--;
        if (g3c_rwp_gicd_countdown == 0)
            *addr &= ~(1u << 31);
        return *addr;
    }
    if (a >= (uintptr_t)g3c_gicr_mock && a < (uintptr_t)(g3c_gicr_mock + sizeof(g3c_gicr_mock))) {
        uintptr_t rel = (a - (uintptr_t)g3c_gicr_mock) & (STRIDE_128K - 1u);
        if (rel == M_GICR_CTLR && g3c_rwp_gicr_countdown > 0) {
            g3c_rwp_gicr_countdown--;
            if (g3c_rwp_gicr_countdown == 0)
                *addr &= ~(1u << 3);
            return *addr;
        }
    }
    return *addr;
}

void gic_host_mmio_write64(volatile uint64_t *addr, uint64_t val)
{
    g3c_mmio_write64_count++;
    *addr = val;
}

uint64_t gic_host_mmio_read64(volatile uint64_t *addr)
{
    g3c_mmio_read64_count++;
    return *addr;
}
static void write_rd_typer(uint8_t *region, uint64_t off, uint32_t proc_num,
                           uint64_t mpidr, bool vlpis, bool last)
{
    uint32_t aff = (uint32_t)(((mpidr >> 8) & UINT64_C(0xff000000)) |
                              (mpidr & UINT64_C(0x00ffffff)));
    uint32_t lo = (1u << 24) | ((proc_num & 0xffffu) << 8) |
                  (last ? (1u << 4) : 0u) | (vlpis ? (1u << 1) : 0u) | 1u; /* PLPIS=1 */
    *(uint32_t *)(region + off + M_GICR_TYPER) = lo;
    *(uint32_t *)(region + off + M_GICR_TYPER + 4u) = aff;
}
static void reset_env(uint32_t ncpus)
{
    memset(g3c_gicd_mock, 0, sizeof(g3c_gicd_mock));
    memset(g3c_gicr_mock, 0, sizeof(g3c_gicr_mock));
    memset(prep_arena, 0, sizeof(prep_arena));
    memset(&mock_desc, 0, sizeof(mock_desc));
    memset(g3c_icc_regs, 0, sizeof(g3c_icc_regs));
    memset(g3c_icc_write_count, 0, sizeof(g3c_icc_write_count));
    prep_arena_off = 0;
    g3c_rwp_gicd_countdown = 0;
    g3c_rwp_gicr_countdown = 0;
    g3c_waker_stuck_asleep = false;
    g3c_mmio_write64_count = 0;
    g3c_mmio_read64_count = 0;
    g3c_icc_iar1_next = 1023u;
    g3c_icc_pmr_mask = 0xFFu;
    g3c_lpi_dispatch_calls = 0;
    g3c_lpi_dispatch_last_intid = 0;
    g3c_lpi_init_cpu_calls = 0;
    g3c_its_init_cpu_calls = 0;
    g3c_unexpected_calls = 0;
    g3c_unexpected_last_intid = 0;
    g3c_sgi1r_count = 0;
    g3c_cur_cpu_index = 0;
    mock_self_mpidr = 0;

    mock_cpu_count = ncpus;
    num_cpus = ncpus;
    mock_desc.is_v3 = true;
    mock_desc.gicr_stride = STRIDE_128K;
    mock_desc.gicr_region_count = 1u;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)g3c_gicr_mock;
    mock_desc.gicr_region[0].phys_base = 0x080A0000ULL;
    mock_desc.gicr_region[0].size = (uint64_t)ncpus * STRIDE_128K;
    mock_desc.gicr_region[0].from_gicc = false;
    mock_desc.cntp_ppi = 30u;

    /* GICD_TYPER: ITLinesNumber=3 (128 INTIDs), LPIS=1 (bit 17), IDbits=15 (bits 23:19 -> 16-bit), RSS=1 (bit 26) */
    g3c_gicd_mock[M_GICD_TYPER / 4u] = 3u | (1u << 17) | (15u << 19) | (1u << 26);
    g3c_gicd_mock[M_GICD_IIDR / 4u] = 0x0200143bu;
    g3c_gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u; /* ArchRev = 3 */

    for (uint32_t i = 0; i < ncpus; i++) {
        mock_mpidr[i] = i;
        write_rd_typer(g3c_gicr_mock, (uint64_t)i * STRIDE_128K, i, mock_mpidr[i],
                       false, i + 1u == ncpus);
    }

    gic_driver_set_sgi1r_writer(g3c_sgi1r_capture);
    gic_driver_set_cpu_index(g3c_probe_cpu_index);
    gic_driver_set_unexpected(g3c_unexpected_capture);
}
/* ── 1. GICD_PIDR2.ArchRev validation ─────────────────────────── */
static void suite_pidr2_validation(void)
{
    TEST_SUITE("GICD_PIDR2.ArchRev accepts v3/v4 and rejects v2/invalid");
    reset_env(2u);

    /* v2 (ArchRev=2) -> -ENODEV */
    g3c_gicd_mock[M_GICD_PIDR2 / 4u] = 0x20u;
    assert_eq(-ENODEV, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));

    /* invalid (ArchRev=0) -> -ENODEV */
    g3c_gicd_mock[M_GICD_PIDR2 / 4u] = 0x00u;
    assert_eq(-ENODEV, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));

    /* v3 (ArchRev=3) -> 0 and parses LPIS/IDbits/RSS */
    g3c_gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u;
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(3u, g3c_dev.arch_rev);
    assert_true(g3c_dev.lpis_supported);
    assert_eq(16u, g3c_dev.lpi_id_bits);
    assert_true(g3c_dev.rss_supported);

    /* v4 (ArchRev=4) -> 0 */
    g3c_gicd_mock[M_GICD_PIDR2 / 4u] = 0x40u;
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(4u, g3c_dev.arch_rev);
}

/* ── 2. GICD_CTLR.DS RMW + clean SPI init + RWP polling ───────── */
static void suite_gicd_ctlr_ds_and_rwp(void)
{
    TEST_SUITE("GICD_CTLR.DS RMW, clean SPI init, and RWP polling");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));

    /* Case A: DS=0 (Non-Secure) -> ARE_NS (bit 4) | EnableGrp1NS (bit 1) */
    g3c_gicd_mock[M_GICD_CTLR / 4u] = 0u;
    g3c_rwp_gicd_countdown = 3u;
    assert_eq(0, gic_dev_dist_enable_checked(&g3c_dev));
    assert_eq(0u, g3c_rwp_gicd_countdown);
    uint32_t ctlr = g3c_gicd_mock[M_GICD_CTLR / 4u];
    assert_true((ctlr & (1u << 4)) != 0); /* ARE_NS */
    assert_true((ctlr & (1u << 1)) != 0); /* EnableGrp1NS */
    assert_true((ctlr & (1u << 6)) == 0); /* DS stays 0 */
    /* Clean SPI init landed on SPI 32..63 */
    assert_eq(0xffffffffu, g3c_gicd_mock[(M_GICD_IGROUPR + 4u) / 4u]);
    assert_eq(0u, g3c_gicd_mock[(M_GICD_IGRPMODR + 4u) / 4u]);
    assert_eq(0xa0a0a0a0u, g3c_gicd_mock[(M_GICD_IPRIORITYR + 32u) / 4u]);

    /* Case B: DS=1 (Single Security State) -> ARE_S (bit 4) | EnableGrp1S (bit 1) */
    g3c_gicd_mock[M_GICD_CTLR / 4u] = (1u << 6); /* DS=1 */
    assert_eq(0, gic_dev_dist_enable_checked(&g3c_dev));
    ctlr = g3c_gicd_mock[M_GICD_CTLR / 4u];
    assert_true((ctlr & (1u << 6)) != 0); /* DS preserved */
    assert_true((ctlr & (1u << 4)) != 0); /* ARE_S */
    assert_true((ctlr & (1u << 1)) != 0); /* EnableGrp1S (bit 1 when DS=1) */

    /* Disable clears enable bits while preserving DS */
    gic_dev_dist_disable(&g3c_dev);
    assert_true((g3c_gicd_mock[M_GICD_CTLR / 4u] & 0x7u) == 0);
    assert_true((g3c_gicd_mock[M_GICD_CTLR / 4u] & (1u << 6)) != 0);
}

/* ── 3. ICC_* init & PMR readback + GICR_WAKER ────────────────── */
static void suite_icc_init_and_waker(void)
{
    TEST_SUITE("gic_cpu_init_for() configures ICC_* regs and calls LPI/ITS hooks");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(0, gic_prepare_targets(2u));

    /* Set WAKER.ProcessorSleep=1, ChildrenAsleep=1 initially */
    *(uint32_t *)(g3c_gicr_mock + M_GICR_WAKER) = (1u << 1) | (1u << 2);
    *(uint32_t *)(g3c_gicr_mock + M_GICR_CTLR) = (1u << 3);
    g3c_rwp_gicr_countdown = 2u;

    gic_cpu_init_for(0u);
    assert_eq(0u, g3c_rwp_gicr_countdown);
    assert_eq(0u, *(uint32_t *)(g3c_gicr_mock + M_GICR_WAKER));
    assert_true((g3c_icc_regs[GICV3_ICC_SRE_EL1] & 1u) != 0);
    assert_eq(0u, g3c_icc_regs[GICV3_ICC_CTLR_EL1]);
    assert_eq(0xFFu, g3c_icc_regs[GICV3_ICC_PMR_EL1]);
    assert_eq(0u, g3c_icc_regs[GICV3_ICC_BPR1_EL1]);
    assert_eq(1u, g3c_icc_regs[GICV3_ICC_IGRPEN1_EL1]);
    assert_eq(1u, g3c_lpi_init_cpu_calls);
    assert_eq(1u, g3c_its_init_cpu_calls);
}

/* ── 4. SGI/PPI routing to GICR_SGI_BASE ──────────────────────── */
static void suite_sgi_ppi_routing(void)
{
    TEST_SUITE("INTID 0..31 enable/disable/pending route to current CPU GICR_SGI_BASE");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(0, gic_prepare_targets(2u));

    g3c_cur_cpu_index = 1u;
    uint8_t *sgi1 = g3c_gicr_mock + STRIDE_128K + M_GICR_SGI_OFF;

    gic_irq_enable(&g3c_dev, 27u);
    assert_eq(1u << 27u, *(uint32_t *)(sgi1 + M_GICR_ISENABLER0));
    assert_eq(0u, g3c_gicd_mock[M_GICD_ISENABLER / 4u]); /* GICD untouched */

    gic_irq_disable(&g3c_dev, 27u);
    assert_eq(1u << 27u, *(uint32_t *)(sgi1 + M_GICR_ICENABLER0));

    gic_set_pending(&g3c_dev, 30u);
    assert_eq(1u << 30u, *(uint32_t *)(sgi1 + M_GICR_ISPENDR0));

    gic_clear_pending(&g3c_dev, 30u);
    assert_eq(1u << 30u, *(uint32_t *)(sgi1 + M_GICR_ICPENDR0));
}

/* ── 5. gic_spi_get_state / restore_state 64-bit IROUTER ──────── */
static void suite_spi_state_irouter64(void)
{
    TEST_SUITE("gic_spi_get_state/restore_state preserves 64-bit GICD_IROUTER");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));

    uint64_t expected_irouter = (UINT64_C(0x12) << 32) | 0x00030405ULL;
    *(uint64_t *)((uintptr_t)g3c_gicd_mock + M_GICD_IROUTER + 40u * 8u) = expected_irouter;
    g3c_gicd_mock[(M_GICD_ISENABLER + 4u) / 4u] = (1u << 8u); /* SPI 40 */

    struct gic_spi_state st;
    uint32_t before_r64 = g3c_mmio_read64_count;
    assert_eq(0, gic_spi_get_state(&g3c_dev, 40u, &st));
    assert_true(g3c_mmio_read64_count > before_r64);
    assert_true(st.has_irouter);
    assert_eq(expected_irouter, st.irouter);
    assert_true(st.enable);

    /* Register handler and disable SPI 40 before restore (per gic_spi_restore_state contract) */
    gic_register_handler(40u, (gic_handler_fn)(uintptr_t)0x1234u, 0u, "spi40");
    g3c_gicd_mock[(M_GICD_ISENABLER + 4u) / 4u] = 0u;
    /* Clobber and restore */
    *(uint64_t *)((uintptr_t)g3c_gicd_mock + M_GICD_IROUTER + 40u * 8u) = 0ULL;
    uint32_t before_w64 = g3c_mmio_write64_count;
    assert_eq(0, gic_spi_restore_state(&g3c_dev, 40u, &st));
    assert_true(g3c_mmio_write64_count > before_w64);
    assert_eq(expected_irouter, *(uint64_t *)((uintptr_t)g3c_gicd_mock + M_GICD_IROUTER + 40u * 8u));

    /* Restoring without has_irouter on GICv3 must fail */
    st.has_irouter = false;
    assert_eq(-1, gic_spi_restore_state(&g3c_dev, 40u, &st));
}

/* ── 6. VLPIS 256 KiB stride + from_gicc single-frame + redist_info */
static void suite_vlpis_and_from_gicc(void)
{
    TEST_SUITE("VLPIS 256 KiB stride and ACPI GICC single-frame discovery");
    reset_env(3u);

    /* Region 0: 2 CPUs with VLPIS=1 (256 KiB stride each) */
    memset(g3c_gicr_mock, 0, sizeof(g3c_gicr_mock));
    mock_mpidr[0] = 0x0000u;
    mock_mpidr[1] = 0x0001u;
    mock_mpidr[2] = 0x0100u;
    write_rd_typer(g3c_gicr_mock, 0u, 10u, mock_mpidr[0], true, false);
    write_rd_typer(g3c_gicr_mock, STRIDE_256K, 11u, mock_mpidr[1], true, true);

    /* Region 1: single frame from ACPI GICC (Last=0 is allowed, stops after 1) */
    uint64_t reg1_off = 2u * STRIDE_256K;
    write_rd_typer(g3c_gicr_mock, reg1_off, 12u, mock_mpidr[2], false, false);

    mock_desc.gicr_stride = 0u;
    mock_desc.gicr_region_count = 2u;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)g3c_gicr_mock;
    mock_desc.gicr_region[0].phys_base = 0x080A0000ULL;
    mock_desc.gicr_region[0].size = 2u * STRIDE_256K;
    mock_desc.gicr_region[0].from_gicc = false;

    mock_desc.gicr_region[1].base = (uint64_t)(uintptr_t)(g3c_gicr_mock + reg1_off);
    mock_desc.gicr_region[1].phys_base = 0x081A0000ULL;
    mock_desc.gicr_region[1].size = STRIDE_128K;
    mock_desc.gicr_region[1].from_gicc = true;

    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(0, gic_prepare_targets(3u));

    struct gicv3_redist_info info;
    assert_eq(0, gicv3_get_redist_info(1u, &info));
    assert_true(info.valid);
    assert_true(info.plpis);
    assert_eq(0x080A0000ULL + STRIDE_256K, info.phys_base);
    assert_eq(11u, info.processor_number);
    assert_eq((uintptr_t)(g3c_gicr_mock + STRIDE_256K), (uintptr_t)info.virt_base);

    assert_eq(0, gicv3_get_redist_info(2u, &info));
    assert_true(info.valid);
    assert_eq(0x081A0000ULL, info.phys_base);
    assert_eq(12u, info.processor_number);
    assert_eq((uintptr_t)(g3c_gicr_mock + reg1_off), (uintptr_t)info.virt_base);
}

/* ── 7. Same-cluster SGI TargetList[15:0] coalescing ──────────── */
static void suite_sgi_cluster_coalescing(void)
{
    TEST_SUITE("gic_send_sgi_mask() coalesces same-cluster CPUs into one SGI1R write");
    reset_env(6u);
    /* CPUs 0,1,2 in cluster (Aff1=0), CPUs 3,4,5 in cluster (Aff1=1) */
    mock_mpidr[0] = 0x0000u; /* Aff1=0, Aff0=0 */
    mock_mpidr[1] = 0x0002u; /* Aff1=0, Aff0=2 */
    mock_mpidr[2] = 0x0005u; /* Aff1=0, Aff0=5 */
    mock_mpidr[3] = 0x0101u; /* Aff1=1, Aff0=1 */
    mock_mpidr[4] = 0x0104u; /* Aff1=1, Aff0=4 */
    mock_mpidr[5] = 0x0107u; /* Aff1=1, Aff0=7 */
    for (uint32_t i = 0; i < 6u; i++)
        write_rd_typer(g3c_gicr_mock, (uint64_t)i * STRIDE_128K, i, mock_mpidr[i],
                       false, i + 1u == 6u);

    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(0, gic_prepare_targets(6u));

    uint64_t bits[1] = { (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5) };
    cpumask_t mask = { .bits = bits };
    g3c_sgi1r_count = 0;
    gic_send_sgi_mask(&g3c_dev, 4u, &mask, GICD_SGIR_FILTER_LIST);

    /* Must coalesce into exactly 2 writes (one per cluster). */
    assert_eq(2u, g3c_sgi1r_count);
    uint64_t expect_c0 = (UINT64_C(4) << 24) | (1u << 0) | (1u << 2) | (1u << 5);
    uint64_t expect_c1 = (UINT64_C(1) << 16) | (UINT64_C(4) << 24) | (1u << 1) | (1u << 7);
    assert_eq(expect_c0, g3c_sgi1r_log[0]);
    assert_eq(expect_c1, g3c_sgi1r_log[1]);
}

/* ── 8. 24-bit INTID decode (LPI >= 8192) & gic_dev_dispatch ──── */
static void suite_lpi_24bit_intid(void)
{
    TEST_SUITE("gic_dev_dispatch() handles 24-bit LPIs, spurious 1020..1023, and 1024..8191");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&g3c_dev, g3c_gicd_mock, (volatile uint32_t *)g3c_gicr_mock));
    assert_eq(0, gic_prepare_targets(2u));

    /* LPI 8192 -> gicv3_lpi_dispatch + EOI */
    g3c_icc_iar1_next = 8192u;
    g3c_icc_write_count[GICV3_ICC_EOIR1_EL1] = 0;
    gic_dev_dispatch(&g3c_dev, NULL);
    assert_eq(1u, g3c_lpi_dispatch_calls);
    assert_eq(8192u, g3c_lpi_dispatch_last_intid);
    assert_eq(1u, g3c_icc_write_count[GICV3_ICC_EOIR1_EL1]);
    assert_eq(8192u, g3c_icc_regs[GICV3_ICC_EOIR1_EL1]);
    assert_eq(0u, g3c_unexpected_calls);

    /* Spurious 1023 -> no dispatch, no EOI */
    g3c_icc_iar1_next = 1023u;
    g3c_icc_write_count[GICV3_ICC_EOIR1_EL1] = 0;
    gic_dev_dispatch(&g3c_dev, NULL);
    assert_eq(1u, g3c_lpi_dispatch_calls);
    assert_eq(0u, g3c_icc_write_count[GICV3_ICC_EOIR1_EL1]);
    assert_eq(0u, g3c_unexpected_calls);

    /* Reserved 2048 (1024..8191) -> unexpected_cb + EOI */
    g3c_icc_iar1_next = 2048u;
    g3c_icc_write_count[GICV3_ICC_EOIR1_EL1] = 0;
    gic_dev_dispatch(&g3c_dev, NULL);
    assert_eq(1u, g3c_unexpected_calls);
    assert_eq(2048u, g3c_unexpected_last_intid);
    assert_eq(1u, g3c_icc_write_count[GICV3_ICC_EOIR1_EL1]);
    assert_eq(2048u, g3c_icc_regs[GICV3_ICC_EOIR1_EL1]);
}
/* ── Mode-switched overrides (weak gic_driver.c seams) ──────────
 * Production gicv3_its.c is compiled into this binary with its
 * dispatcher/init entry points renamed (g3i_impl_*, see intr.mk), so
 * the ITS group reaches the real implementations while the core group
 * keeps its counting mocks under the canonical names. */

void g3i_impl_lpi_dispatch(uint32_t intid, pt_regs_t *regs);
int g3i_impl_lpi_init_cpu(uint32_t cpu_id);
int g3i_impl_its_init_cpu(uint32_t cpu_id);

void gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs)
{
    if (g3_mode == G3_MODE_ITS) {
        g3i_impl_lpi_dispatch(intid, regs);
        return;
    }
    (void)regs;
    g3c_lpi_dispatch_calls++;
    g3c_lpi_dispatch_last_intid = intid;
}

int gicv3_lpi_init_cpu(uint32_t cpu_id)
{
    if (g3_mode == G3_MODE_ITS)
        return g3i_impl_lpi_init_cpu(cpu_id);
    (void)cpu_id;
    g3c_lpi_init_cpu_calls++;
    return 0;
}

int gicv3_its_init_cpu(uint32_t cpu_id)
{
    if (g3_mode == G3_MODE_ITS)
        return g3i_impl_its_init_cpu(cpu_id);
    (void)cpu_id;
    g3c_its_init_cpu_calls++;
    return 0;
}

/* Override weak ICC seams: core-mode register mock vs the weak
 * gic_driver.c host defaults for the other groups (SRE=1, PMR=0xff,
 * IAR1 spurious) — the mpidr_ipi gic_ack() evidence case depends on
 * the spurious IAR1 read. */
uint64_t gicv3_host_icc_read(enum gicv3_icc_reg reg)
{
    if (g3_mode != G3_MODE_CORE) {
        switch (reg) {
        case GICV3_ICC_SRE_EL1:  return 1ULL;
        case GICV3_ICC_PMR_EL1:  return 0xffULL;
        case GICV3_ICC_IAR1_EL1: return GIC_INTID_SPURIOUS;
        default:                 return 0ULL;
        }
    }
    if (reg == GICV3_ICC_IAR1_EL1)
        return g3c_icc_iar1_next;
    if ((unsigned)reg < 8u)
        return g3c_icc_regs[reg];
    return 0;
}

void gicv3_host_icc_write(enum gicv3_icc_reg reg, uint64_t val)
{
    if (g3_mode != G3_MODE_CORE)
        return;
    if ((unsigned)reg < 8u) {
        if (reg == GICV3_ICC_PMR_EL1)
            val &= g3c_icc_pmr_mask;
        g3c_icc_regs[reg] = val;
        g3c_icc_write_count[reg]++;
    }
}
/* ══ Section 2: GICv3 LPI / ITS / PCI MSI backend (g3i_) ════════
 *
 * hosttests/cases/test_gicv3_its.c
 */
/* ── Mock GICR & GITS register banks ───────────────────────────────── */
static uint8_t g3i_gicr_cpu0[0x10000];
static uint8_t g3i_gicr_cpu1[0x10000];
static uint8_t g3i_gits_regs[0x20000];

static struct gic_dev g3i_mock_gic;
static struct aarch64_pcie_topology g3i_mock_topo;

static uint32_t g3i_flush_count = 0U;
static uint32_t g3i_flush_inval_count = 0U;
static bool g3i_stall_next_cmd = false;
static uint32_t g3i_cwriter_calls = 0U;

struct captured_cmd {
    uint64_t dw[4];
};
static struct captured_cmd g3i_captured[64];
static uint32_t g3i_captured_count = 0U;
static uint64_t g3i_last_read_off = 0ULL;
static void test_flush_hook(void *va, size_t len)
{
    (void)va;
    (void)len;
    g3i_flush_count++;
}

static void test_flush_inval_hook(void *va, size_t len)
{
    (void)va;
    (void)len;
    g3i_flush_inval_count++;
}

static int test_mmio_map(uint64_t phys, uint64_t size, volatile void **out_va)
{
    (void)phys;
    (void)size;
    *out_va = (volatile void *)g3i_gits_regs;
    return 0;
}

static int test_redist_lookup(uint32_t cpu, struct gicv3_redist_info *out)
{
    memset(out, 0, sizeof(*out));
    if (cpu == 0U) {
        out->virt_base = (volatile uint32_t *)g3i_gicr_cpu0;
        out->phys_base = 0x080A0000ULL;
        out->processor_number = 0x10U;
        out->plpis = true;
        out->valid = true;
        return 0;
    }
    if (cpu == 1U) {
        out->virt_base = (volatile uint32_t *)g3i_gicr_cpu1;
        out->phys_base = 0x080C0000ULL;
        out->processor_number = 0x11U;
        out->plpis = true;
        out->valid = true;
        return 0;
    }
    return -1;
}

static void test_cwriter_hook(uint32_t its_idx, uint64_t cwriter_val)
{
    g3i_cwriter_calls++;
    volatile uint64_t *creadr = (volatile uint64_t *)(g3i_gits_regs + 0x0090U);
    if (g3i_stall_next_cmd) {
        *creadr = g3i_last_read_off | 1ULL; /* Stalled bit */
        return;
    }
    uint8_t *cmdq = (uint8_t *)gicv3_its_get_cmd_queue_for_test(its_idx);
    while (cmdq && g3i_last_read_off != cwriter_val) {
        if (g3i_captured_count < 64U) {
            memcpy(&g3i_captured[g3i_captured_count], cmdq + g3i_last_read_off, 32U);
            g3i_captured_count++;
        }
        g3i_last_read_off = (g3i_last_read_off + 32U) % 65536U;
    }
    *creadr = cwriter_val;
}
static void setup_common(uint64_t gits_typer, bool indirect_dev, bool coll_baser)
{
    gicv3_its_reset_for_test();
    memset(g3i_gicr_cpu0, 0, sizeof(g3i_gicr_cpu0));
    memset(g3i_gicr_cpu1, 0, sizeof(g3i_gicr_cpu1));
    memset(g3i_gits_regs, 0, sizeof(g3i_gits_regs));
    memset(&g3i_mock_gic, 0, sizeof(g3i_mock_gic));
    memset(&g3i_mock_topo, 0, sizeof(g3i_mock_topo));

    g3i_flush_count = 0U;
    g3i_flush_inval_count = 0U;
    g3i_stall_next_cmd = false;
    g3i_last_read_off = *(uint64_t *)(g3i_gits_regs + 0x0088U);
    g3i_cwriter_calls = 0U;
    g3i_captured_count = 0U;
    g3i_last_read_off = 0ULL;

    g3i_mock_gic.is_v3 = true;
    g3i_mock_gic.lpis_supported = true;
    g3i_mock_gic.lpi_id_bits = 16U;

    /* GITS_TYPER */
    *(uint64_t *)(g3i_gits_regs + 0x0008U) = gits_typer;
    /* GITS_BASER0: Type=1 (Devices), EntrySize=7 (8 bytes) */
    *(uint64_t *)(g3i_gits_regs + 0x0100U) =
        (1ULL << 56) | (7ULL << 48) | (indirect_dev ? (1ULL << 62) : 0ULL);
    if (coll_baser) {
        /* GITS_BASER1: Type=4 (Collections), EntrySize=7 (8 bytes) */
        *(uint64_t *)(g3i_gits_regs + 0x0108U) = (4ULL << 56) | (7ULL << 48);
    }

    /* Default DTB topology with 1 ITS + 1 PCIe root + msi-map */
    g3i_mock_topo.its_count = 1U;
    g3i_mock_topo.its[0].valid = true;
    g3i_mock_topo.its[0].phandle = 0x8002U;
    g3i_mock_topo.its[0].its_id = 0U;
    g3i_mock_topo.its[0].reg_cpu_base = 0x08080000ULL;
    g3i_mock_topo.its[0].reg_size = 0x20000ULL;

    g3i_mock_topo.root_count = 1U;
    g3i_mock_topo.roots[0].valid = true;
    g3i_mock_topo.roots[0].domain = 0U;
    g3i_mock_topo.roots[0].bus_start = 0U;
    g3i_mock_topo.roots[0].bus_end = 255U;
    g3i_mock_topo.roots[0].msi_map_count = 1U;
    g3i_mock_topo.roots[0].msi_maps[0].rid_base = 0U;
    g3i_mock_topo.roots[0].msi_maps[0].msi_phandle = 0x8002U;
    g3i_mock_topo.roots[0].msi_maps[0].out_base = 0x100U;
    g3i_mock_topo.roots[0].msi_maps[0].length = 0x10000U;
    g3i_mock_topo.roots[0].msi_maps[0].is_iort = false;

    gicv3_its_set_gic_dev_for_test(&g3i_mock_gic);
    gicv3_its_set_topology_for_test(&g3i_mock_topo);
    gicv3_its_set_redist_lookup_for_test(test_redist_lookup);
    gicv3_its_set_mmio_map_for_test(test_mmio_map);
    gicv3_its_set_cache_hooks_for_test(test_flush_hook, test_flush_inval_hook);
    gicv3_its_set_cwriter_hook_for_test(test_cwriter_hook);
}
/* ── Test 1: LPI init + firmware pre-enable fail-closed ────────────── */
static void test_lpi_init_and_firmware_pre_enable(void)
{
    /* Physical=1, ITT_entry_size=8(7), IDbits=16(15), Devbits=10(9), PTA=1, HCC=8 */
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, false, true);

    /* Case A: firmware pre-enabled GICR_CTLR.EnableLPIs = 1 -> fail-closed */
    *(uint32_t *)(g3i_gicr_cpu0 + 0x0000U) = 1U;
    *(uint64_t *)(g3i_gicr_cpu0 + 0x0070U) = 0xDEADBEEF0000ULL;
    assert_eq(-EBUSY, gicv3_lpi_init());
    assert_false(gicv3_lpi_is_ready_for_test());
    assert_eq(0xDEADBEEF0000ULL, *(uint64_t *)(g3i_gicr_cpu0 + 0x0070U));

    /* Case B: clean boot -> EnableLPIs=1, PROPBASER/PENDBASER valid */
    setup_common(typer, false, true);
    assert_eq(0, gicv3_lpi_init());
    assert_true(gicv3_lpi_is_ready_for_test());
    assert_false(gicv3_lpi_is_non_coherent_for_test());
    assert_eq(1U, *(uint32_t *)(g3i_gicr_cpu0 + 0x0000U) & 1U);
    uint64_t prop = *(uint64_t *)(g3i_gicr_cpu0 + 0x0070U);
    uint64_t pend = *(uint64_t *)(g3i_gicr_cpu0 + 0x0078U);
    assert_eq(13ULL, prop & 0x1FULL);
    assert_eq(7ULL, (prop >> 7) & 7ULL);   /* RaWaWb */
    assert_eq(1ULL, (prop >> 10) & 3ULL);  /* Inner Shareable */
    assert_true((pend & (1ULL << 62)) != 0ULL); /* PTZ */
}

/* ── Test 2: Single-level ITS init, PTA=1/PTA=0 MAPC, AP init ──────── */
static void test_its_single_level_and_smp_mapc(void)
{
    /* PTA=1, dev_bits=10 (flat_bytes = 1024*8 = 8 KiB <= 64 KiB) */
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, false, true);
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));
    assert_true(gicv3_its_ready());

    uint64_t baser0 = *(uint64_t *)(g3i_gits_regs + 0x0100U);
    assert_true((baser0 & (1ULL << 63)) != 0ULL);  /* Valid */
    assert_true((baser0 & (1ULL << 62)) == 0ULL);  /* Single-level */
    assert_eq(1U, *(uint32_t *)(g3i_gits_regs + 0x0000U) & 1U); /* GITS_CTLR.Enabled */

    /* BSP batch: MAPC(0), INVALL(0), SYNC(0) */
    assert_eq(3U, g3i_captured_count);
    assert_eq(0x09ULL, g3i_captured[0].dw[0] & 0xFFULL); /* MAPC */
    assert_eq(0ULL, g3i_captured[0].dw[2] & 0xFFFFULL);  /* ICID 0 */
    assert_eq(0x080A0000ULL >> 16, (g3i_captured[0].dw[2] >> 16) & 0xFFFFFFFFFULL); /* PTA=1 */
    assert_true((g3i_captured[0].dw[2] & (1ULL << 63)) != 0ULL); /* V=1 */
    assert_eq(0x0DULL, g3i_captured[1].dw[0] & 0xFFULL); /* INVALL */
    assert_eq(0x05ULL, g3i_captured[2].dw[0] & 0xFFULL); /* SYNC */

    /* AP CPU 1 wake: LPI init + ITS MAPC(1)/INVALL(1)/SYNC(1) */
    assert_eq(0, gicv3_lpi_init_cpu(1U));
    assert_eq(0, gicv3_its_init_cpu(1U));
    assert_eq(6U, g3i_captured_count);
    assert_eq(0x09ULL, g3i_captured[3].dw[0] & 0xFFULL);
    assert_eq(1ULL, g3i_captured[3].dw[2] & 0xFFFFULL);
    assert_eq(0x080C0000ULL >> 16, (g3i_captured[3].dw[2] >> 16) & 0xFFFFFFFFFULL);

    /* Now verify PTA=0 uses Processor_Number (0x10) instead of phys_base >> 16 */
    uint64_t typer_pta0 = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (0ULL << 19) | (8ULL << 24);
    setup_common(typer_pta0, false, false); /* also tests HCC-only without Type=4 BASER */
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));
    assert_eq(3U, g3i_captured_count);
    assert_eq(0x10ULL, (g3i_captured[0].dw[2] >> 16) & 0xFFFFULL);
}

/* ── Test 3: Two-level indirect GITS_BASER + DeviceID bounds check ─── */
static void test_its_two_level_indirect_and_bounds(void)
{
    /* dev_bits = 16 (flat_bytes = 65536*8 = 512 KiB > 64 KiB) -> Indirect = 1 */
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (15ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, true, true);
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));

    uint64_t baser0 = *(uint64_t *)(g3i_gits_regs + 0x0100U);
    assert_true((baser0 & (1ULL << 62)) != 0ULL); /* Indirect = 1 */
    assert_eq(0U, gicv3_its_get_l2_alloc_count_for_test(0U));

    const struct pci_msi_domain_ops *ops = gicv3_its_msi_domain_ops();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.domain = 0U;
    pdev.bus = 0U;
    pdev.slot = 2U;
    pdev.fn = 0U;

    struct pci_msi_vector vecs[4];
    assert_eq(0, ops->alloc_vectors(&pdev, 4U, true, vecs));
    assert_eq(1U, gicv3_its_get_l2_alloc_count_for_test(0U));
    ops->free_vectors(&pdev, vecs, 4U);

    /* Out-of-range DeviceID (>= 2^16): map out_base = 0x10000 -> -ERANGE */
    g3i_mock_topo.roots[0].msi_maps[0].out_base = 0x10000U;
    assert_eq(-ERANGE, ops->alloc_vectors(&pdev, 1U, false, vecs));
    assert_eq(1U, gicv3_its_get_l2_alloc_count_for_test(0U)); /* No L2 allocated */
}

/* ── Test 4: Full MSI/MSI-X lifecycle, MAPD/MAPTI/INV/DISCARD, dispatch, stall rollback */
static uint32_t g3i_fired_irq = 0U;
static void *g3i_fired_ctx = NULL;
static uint32_t g3i_fired_count = 0U;

static void test_pci_handler(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)regs;
    g3i_fired_irq = irq_id;
    g3i_fired_ctx = ctx;
    g3i_fired_count++;
}

static void test_its_msi_lifecycle_and_stall_rollback(void)
{
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (15ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, true, true);
    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));

    const struct pci_msi_domain_ops *ops = gicv3_its_msi_domain_ops();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.domain = 0U;
    pdev.bus = 0U;
    pdev.slot = 3U;
    pdev.fn = 0U; /* RID = 0x18, out_base = 0x100 -> DeviceID = 0x118 */

    assert_true(ops->supported(&pdev));

    g3i_captured_count = 0U;
    struct pci_msi_vector vecs[4];
    assert_eq(0, ops->alloc_vectors(&pdev, 4U, true, vecs));
    for (uint32_t i = 0U; i < 4U; i++) {
        assert_eq(8192U + i, vecs[i].arch_irq);
        assert_eq(0x08080000ULL + 0x10040ULL, vecs[i].msg.address);
        assert_eq(i, vecs[i].msg.data);
    }

    /* Verify MAPD encoding: DeviceID=0x118, Size = event_id_bits - 1 = 5 - 1 = 4, V=1 */
    assert_eq(2U, g3i_captured_count);
    assert_eq(0x08ULL, g3i_captured[0].dw[0] & 0xFFULL);
    assert_eq(0x118ULL, g3i_captured[0].dw[0] >> 32);
    assert_eq(4ULL, g3i_captured[0].dw[1] & 0x1FULL); /* 32 events -> 5 bits -> Size=4 */
    assert_true((g3i_captured[0].dw[2] & (1ULL << 63)) != 0ULL);

    /* Bind handler on vecs[1] (LPI 8193, EventID 1) */
    g3i_captured_count = 0U;
    int cookie = 0x42;
    assert_eq(0, ops->bind_handler(&pdev, &vecs[1], test_pci_handler, &cookie, "xhci"));
    uint8_t *prop = gicv3_lpi_get_prop_table_for_test();
    assert_eq(0xA1U, prop[1]); /* Priority 0xA0 | Enable */
    assert_eq(3U, g3i_captured_count);
    assert_eq(0x0AULL, g3i_captured[0].dw[0] & 0xFFULL); /* MAPTI */
    assert_eq(0x118ULL, g3i_captured[0].dw[0] >> 32);
    assert_eq(1ULL, g3i_captured[0].dw[1] & 0xFFFFFFFFULL); /* EventID 1 */
    assert_eq(8193ULL, g3i_captured[0].dw[1] >> 32);        /* pINTID 8193 */
    assert_eq(0x0CULL, g3i_captured[1].dw[0] & 0xFFULL);    /* INV */
    assert_eq(0x05ULL, g3i_captured[2].dw[0] & 0xFFULL);    /* SYNC */

    /* Dispatch LPI 8193 -> invokes PCI handler */
    g3i_fired_irq = 0U;
    g3i_fired_ctx = NULL;
    g3i_fired_count = 0U;
    gicv3_lpi_dispatch(8193U, NULL);
    assert_eq(1U, g3i_fired_count);
    assert_eq(8193U, g3i_fired_irq);
    assert_true(g3i_fired_ctx == &cookie);

    /* Unbind handler -> prop disabled, INV + DISCARD + SYNC */
    g3i_captured_count = 0U;
    assert_eq(0, ops->unbind_handler(&pdev, &vecs[1]));
    assert_eq(0xA0U, prop[1]);
    assert_eq(3U, g3i_captured_count);
    assert_eq(0x0CULL, g3i_captured[0].dw[0] & 0xFFULL); /* INV */
    assert_eq(0x0FULL, g3i_captured[1].dw[0] & 0xFFULL); /* DISCARD */
    assert_eq(0x05ULL, g3i_captured[2].dw[0] & 0xFFULL); /* SYNC */

    /* Dispatch after unbind -> no-op */
    gicv3_lpi_dispatch(8193U, NULL);
    assert_eq(1U, g3i_fired_count);

    /* Simulate Stalled queue during bind_handler -> -ETIMEDOUT + clean rollback */
    g3i_stall_next_cmd = true;
    assert_eq(-ETIMEDOUT, ops->bind_handler(&pdev, &vecs[2], test_pci_handler, &cookie, "xhci"));
    assert_eq(0xA0U, prop[2]); /* Rolled back to disabled */
    gicv3_lpi_dispatch(8194U, NULL);
    assert_eq(1U, g3i_fired_count);
    g3i_stall_next_cmd = false;
    g3i_last_read_off = *(uint64_t *)(g3i_gits_regs + 0x0088U);

    /* MSI-X table mapping: the host fixture treats a resolved physical
     * address as a direct pointer, and the shared unmap is a no-op */
    void *tbl = (void *)(uintptr_t)0xDEADULL;
    assert_eq(0, ops->map_msix_table(&pdev, 0x1000ULL, 16ULL, &tbl));
    assert_true(tbl == (void *)(uintptr_t)0x1000ULL);
    ops->unmap_msix_table(&pdev, tbl, 16ULL);
    tbl = (void *)(uintptr_t)0xDEADULL;
    assert_eq(-ENOTSUP, ops->map_msix_table(NULL, 0x1000ULL, 16ULL, &tbl));
    assert_null(tbl);

    /* Free vectors -> MAPD(V=0) + SYNC, LPIs returned to pool */
    g3i_captured_count = 0U;
    ops->free_vectors(&pdev, vecs, 4U);
    assert_eq(2U, g3i_captured_count);
    assert_eq(0x08ULL, g3i_captured[0].dw[0] & 0xFFULL);
    assert_true((g3i_captured[0].dw[2] & (1ULL << 63)) == 0ULL); /* V=0 */

    /* Re-allocate proves zero LPI bitmap leak */
    struct pci_msi_vector vecs2[4];
    assert_eq(0, ops->alloc_vectors(&pdev, 4U, true, vecs2));
    assert_eq(8192U, vecs2[0].arch_irq);
    ops->free_vectors(&pdev, vecs2, 4U);
}

/* ── Test 5: ACPI IORT Single Mapping & closed interval routing ────── */
static void test_its_acpi_iort_routing(void)
{
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (15ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, true, true);

    /* Configure ACPI ITS (phandle=0, its_id=7) + IORT mappings */
    g3i_mock_topo.its[0].phandle = 0U;
    g3i_mock_topo.its[0].its_id = 7U;
    g3i_mock_topo.roots[0].msi_map_count = 2U;
    /* Map 0: closed interval [0x0010, 0x0010 + 0x0008] -> out_base 0x200 */
    g3i_mock_topo.roots[0].msi_maps[0].rid_base = 0x0010U;
    g3i_mock_topo.roots[0].msi_maps[0].msi_phandle = 7U;
    g3i_mock_topo.roots[0].msi_maps[0].out_base = 0x200U;
    g3i_mock_topo.roots[0].msi_maps[0].length = 0x0008U;
    g3i_mock_topo.roots[0].msi_maps[0].is_iort = true;
    g3i_mock_topo.roots[0].msi_maps[0].single_map = false;
    /* Map 1: Single Mapping -> fixed DeviceID 0x555 */
    g3i_mock_topo.roots[0].msi_maps[1].rid_base = 0U;
    g3i_mock_topo.roots[0].msi_maps[1].msi_phandle = 7U;
    g3i_mock_topo.roots[0].msi_maps[1].out_base = 0x555U;
    g3i_mock_topo.roots[0].msi_maps[1].length = 0U;
    g3i_mock_topo.roots[0].msi_maps[1].is_iort = true;
    g3i_mock_topo.roots[0].msi_maps[1].single_map = true;

    assert_eq(0, gicv3_lpi_init());
    assert_eq(0, gicv3_its_init(NULL));

    const struct pci_msi_domain_ops *ops = gicv3_its_msi_domain_ops();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    /* RID = (0<<8) | (3<<3) | 0 = 0x18 == rid_base + length (closed upper bound!) */
    pdev.slot = 3U;
    g3i_captured_count = 0U;
    struct pci_msi_vector vec;
    assert_eq(0, ops->alloc_vectors(&pdev, 1U, false, &vec));
    assert_eq(0x208ULL, g3i_captured[0].dw[0] >> 32); /* 0x200 + (0x18 - 0x10) */
    ops->free_vectors(&pdev, &vec, 1U);

    /* RID = 0x40 misses Map 0, hits Map 1 Single Mapping -> DeviceID 0x555 */
    pdev.slot = 8U;
    g3i_captured_count = 0U;
    assert_eq(0, ops->alloc_vectors(&pdev, 1U, false, &vec));
    assert_eq(0x555ULL, g3i_captured[0].dw[0] >> 32);
    ops->free_vectors(&pdev, &vec, 1U);
}

/* ── Test 6: Non-coherent GICR & GITS downgrade + PoC cache flush ──── */
static uint64_t nc_strip_shareability_read64(volatile void *base, uint32_t off, uint64_t raw)
{
    (void)base;
    /* Hardware clears Shareability bits [11:10] on PROPBASER/PENDBASER/BASER/CBASER */
    if (off == 0x0070U || off == 0x0078U || off == 0x0080U ||
        (off >= 0x0100U && off < 0x0140U)) {
        return raw & ~(3ULL << 10);
    }
    return raw;
}

static void test_non_coherent_downgrade_and_poc_flush(void)
{
    uint64_t typer = 1ULL | (7ULL << 4) | (15ULL << 8) | (9ULL << 13) | (1ULL << 19) | (8ULL << 24);
    setup_common(typer, false, true);
    gicv3_its_set_read64_hook_for_test(nc_strip_shareability_read64);

    assert_eq(0, gicv3_lpi_init());
    assert_true(gicv3_lpi_is_non_coherent_for_test());
    assert_true(g3i_flush_count > 0U);
    assert_true(g3i_flush_inval_count > 0U);
    uint64_t prop = *(uint64_t *)(g3i_gicr_cpu0 + 0x0070U);
    uint64_t pend = *(uint64_t *)(g3i_gicr_cpu0 + 0x0078U);
    assert_eq(1ULL, (prop >> 7) & 7ULL);   /* InnerCache = NC (0b001) */
    assert_eq(0ULL, (prop >> 10) & 3ULL);  /* Shareability = None */
    assert_eq(1ULL, (pend >> 7) & 7ULL);   /* InnerCache = NC (0b001) */
    assert_eq(0ULL, (pend >> 10) & 3ULL);  /* Shareability = None */

    uint32_t flushes_before = g3i_flush_count;
    assert_eq(0, gicv3_its_init(NULL));
    assert_true(gicv3_its_is_non_coherent_for_test(0U));
    assert_true(g3i_flush_count > flushes_before);
    uint64_t baser0 = *(uint64_t *)(g3i_gits_regs + 0x0100U);
    uint64_t cbaser = *(uint64_t *)(g3i_gits_regs + 0x0080U);
    assert_eq(1ULL, (baser0 >> 59) & 7ULL); /* GITS_BASER InnerCache = NC */
    assert_eq(0ULL, (baser0 >> 10) & 3ULL); /* Shareability = None */
    assert_eq(1ULL, (cbaser >> 59) & 7ULL); /* GITS_CBASER InnerCache = NC */
    assert_eq(0ULL, (cbaser >> 10) & 3ULL); /* Shareability = None */
}
/* ══ Section 3: GICv3 MPIDR/IPI + topology admission (g3m_) ═════
 *
 * hosttests/cases/test_gicv3_mpidr_ipi.c
 */
#define MOCK_CPUS      66u
#define MOCK_STRIDE    0x20000u
/* Enough space for all 66 redistributor frames plus their SGI frames. */
#define GICR_MOCK_WORDS ((MOCK_CPUS * MOCK_STRIDE + 0x20000u) / 4u)
static uint32_t g3m_gicd_mock[0x10000u / 4u];
static uint32_t g3m_gicr_mock[GICR_MOCK_WORDS];
static uint64_t g3m_sgi1r_log[64];
static uint32_t g3m_sgi1r_count;

static uint32_t g3m_cpu_index_value;
static uint32_t g3m_cpu_index_calls;
static uint64_t mock_mpidr_for(uint32_t cpu)
{
    /* Keep Aff0 in 0..15 so every CPU is a legal ICC_SGI1R target. */
    return (uint64_t)((cpu / 16u) << 8) | (uint64_t)(cpu % 16u);
}
static uint32_t g3m_probe_cpu_index(void)
{
    g3m_cpu_index_calls++;
    return g3m_cpu_index_value;
}

static void g3m_sgi1r_capture(uint64_t value)
{
    if (g3m_sgi1r_count < sizeof(g3m_sgi1r_log) / sizeof(g3m_sgi1r_log[0]))
        g3m_sgi1r_log[g3m_sgi1r_count++] = value;
}
static void write_frame_typer_at(uint32_t *base, uint32_t frame, uint64_t mpidr, bool last)
{
    uint32_t off = frame * MOCK_STRIDE;
    uint32_t aff = (uint32_t)(((mpidr >> 8) & UINT64_C(0xff000000)) |
                              (mpidr & UINT64_C(0x00ffffff)));
    base[(off + M_GICR_TYPER) / 4u] =
        (1u << 24) | (frame << 8) | (last ? (1u << 4) : 0u);
    base[(off + M_GICR_TYPER + 4u) / 4u] = aff;
}

static void write_frame_typer(uint32_t frame, uint64_t mpidr, bool last)
{
    write_frame_typer_at(g3m_gicr_mock, frame, mpidr, last);
}
/* Build a single-region, @ncpus-frame fixture with identity affinities. */
static void fixture_v3(uint32_t ncpus)
{
    memset(prep_arena, 0, sizeof(prep_arena));
    prep_arena_off = 0;
    g3m_sgi1r_count = 0;
    g3m_cpu_index_calls = 0;

    memset(&mock_desc, 0, sizeof(mock_desc));
    mock_desc.is_v3 = true;
    mock_desc.gicr_stride = MOCK_STRIDE;
    mock_desc.gicr_region_count = 1;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)g3m_gicr_mock;
    mock_desc.gicr_region[0].phys_base = (uint64_t)(uintptr_t)g3m_gicr_mock;
    mock_desc.gicr_region[0].size = (uint64_t)ncpus * MOCK_STRIDE;
    mock_desc.cntp_ppi = 30u;

    mock_cpu_count = ncpus;
    num_cpus = ncpus;
    for (uint32_t i = 0; i < ncpus; i++)
        mock_mpidr[i] = mock_mpidr_for(i);

    memset(g3m_gicd_mock, 0, sizeof(g3m_gicd_mock));
    g3m_gicd_mock[M_GICD_TYPER / 4u] = 0x1fu;        /* 1020 INTIDs */
    g3m_gicd_mock[M_GICD_IIDR / 4u] = 0x0200143b;
    g3m_gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u;        /* GICv3 ArchRev = 3 */

    memset(g3m_gicr_mock, 0, sizeof(g3m_gicr_mock));
    for (uint32_t i = 0; i < ncpus; i++)
        write_frame_typer(i, mock_mpidr[i], i + 1u == ncpus);

    gic_driver_set_sgi1r_writer(g3m_sgi1r_capture);
    gic_driver_set_cpu_index(g3m_probe_cpu_index);
    assert_eq(0, gic_dev_init_v3(&g3m_dev, g3m_gicd_mock, g3m_gicr_mock));
}
static void mask_set(cpumask_t *m, uint64_t words[2], uint32_t cpu)
{
    memset(words, 0, 2u * sizeof(uint64_t));
    m->bits = words;
    m->capacity = 0u;
    cpumask_set(cpu, m);
}

/* Independent oracle for ICC_SGI1R_EL1 bit layout (ARM IHI 0069H §12.2.15):
 * [55:48]=Aff3, [40]=IRM, [39:32]=Aff2, [27:24]=INTID, [23:16]=Aff1, [15:0]=TargetList */
static uint64_t oracle_sgi1r(uint32_t sgi, uint32_t cpu)
{
    uint64_t aff1 = (uint64_t)(cpu / 16u) & 0xffu;
    uint64_t aff0 = (uint64_t)(cpu % 16u);
    return (aff1 << 16) | ((uint64_t)(sgi & 0xfu) << 24) | (UINT64_C(1) << aff0);
}
/* ── Full-MPIDR SGI targeting ─────────────────────────────────── */
static void suite_sgi1r_targets(void)
{
    TEST_SUITE("ICC_SGI1R_EL1 encodes logical CPUs 9/33/65 via full MPIDR");
    fixture_v3(MOCK_CPUS);
    assert_eq(0, gic_prepare_targets(MOCK_CPUS));
    assert_eq(MOCK_CPUS, gic_driver_trace_capacity());

    const uint32_t cpus[] = { 9u, 33u, 65u };
    for (unsigned i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
        cpumask_t mask;
        uint64_t words[2];
        mask_set(&mask, words, cpus[i]);
        g3m_sgi1r_count = 0;
        gic_send_sgi_mask(&g3m_dev, 4u, &mask, GICD_SGIR_FILTER_LIST);
        assert_eq(1u, g3m_sgi1r_count);
        assert_eq(oracle_sgi1r(4u, cpus[i]), g3m_sgi1r_log[0]);
    }

    /* Multi-word mask: CPU 0 and CPU 65 both get a targeted SGI1R. */
    uint64_t words[2] = { 1u, 0u };
    cpumask_t both = { .bits = words };
    cpumask_set(65u, &both);
    g3m_sgi1r_count = 0;
    gic_send_sgi_mask(&g3m_dev, 3u, &both, GICD_SGIR_FILTER_LIST);
    assert_eq(2u, g3m_sgi1r_count);
    assert_eq(oracle_sgi1r(3u, 0u), g3m_sgi1r_log[0]);
    assert_eq(oracle_sgi1r(3u, 65u), g3m_sgi1r_log[1]);

    /* SELF and OTHERS semantics. */
    mock_self_mpidr = mock_mpidr_for(7u);
    g3m_sgi1r_count = 0;
    gic_send_sgi_mask(&g3m_dev, 4u, &both, GICD_SGIR_FILTER_SELF);
    assert_eq(1u, g3m_sgi1r_count);
    assert_eq(oracle_sgi1r(4u, 7u), g3m_sgi1r_log[0]);
    g3m_sgi1r_count = 0;
    gic_send_sgi_mask(&g3m_dev, 4u, &both, GICD_SGIR_FILTER_OTHERS);
    assert_eq(1u, g3m_sgi1r_count);
    assert_eq((UINT64_C(1) << 40) | (UINT64_C(4) << 24), g3m_sgi1r_log[0]);
}

static void suite_ipi_v3_routes_full_mpidr(void)
{
    TEST_SUITE("ipi.c GICv3 delivery bypasses the 8-bit target-byte cache");
    fixture_v3(MOCK_CPUS);
    assert_eq(0, gic_prepare_targets(MOCK_CPUS));

    /* gic_target_bit_init() must not index the 8-slot cache nor fatal. */
    gic_target_bit_init(64u);
    gic_target_bit_init(0u);

    cpumask_t mask;
    uint64_t words[2];
    mask_set(&mask, words, 65u);
    g3m_sgi1r_count = 0;
    ipi_broadcast(IPI_VECTOR_RESCHED, &mask);
    assert_eq(1u, g3m_sgi1r_count);
    assert_eq(oracle_sgi1r(4u, 65u), g3m_sgi1r_log[0]);

    g3m_sgi1r_count = 0;
    ipi_send_logical(IPI_VECTOR_TLB, 65u);
    assert_eq(1u, g3m_sgi1r_count);
    assert_eq(oracle_sgi1r(3u, 65u), g3m_sgi1r_log[0]);
}

static void suite_ipi_send_logical_beyond_128(void)
{
    TEST_SUITE("ipi_send_logical() on GICv3 supports CPU >= 128 without stack mask cap");
    const uint32_t ncpus = 260u;
    uint32_t *big_gicr = calloc((size_t)ncpus * (MOCK_STRIDE / 4u), sizeof(uint32_t));
    assert_true(big_gicr != NULL);

    memset(prep_arena, 0, sizeof(prep_arena));
    prep_arena_off = 0;
    g3m_sgi1r_count = 0;

    memset(&mock_desc, 0, sizeof(mock_desc));
    mock_desc.is_v3 = true;
    mock_desc.gicr_stride = MOCK_STRIDE;
    mock_desc.gicr_region_count = 1;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)big_gicr;
    mock_desc.gicr_region[0].phys_base = (uint64_t)(uintptr_t)big_gicr;
    mock_desc.gicr_region[0].size = (uint64_t)ncpus * MOCK_STRIDE;
    mock_desc.cntp_ppi = 30u;

    mock_cpu_count = ncpus;
    num_cpus = ncpus;
    for (uint32_t i = 0; i < ncpus; i++) {
        mock_mpidr[i] = mock_mpidr_for(i);
        write_frame_typer_at(big_gicr, i, mock_mpidr[i], i + 1u == ncpus);
    }

    memset(g3m_gicd_mock, 0, sizeof(g3m_gicd_mock));
    g3m_gicd_mock[M_GICD_TYPER / 4u] = 0x1fu;
    g3m_gicd_mock[M_GICD_IIDR / 4u] = 0x0200143b;
    g3m_gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u;

    gic_driver_set_sgi1r_writer(g3m_sgi1r_capture);
    gic_driver_set_cpu_index(g3m_probe_cpu_index);
    assert_eq(0, gic_dev_init_v3(&g3m_dev, g3m_gicd_mock, big_gicr));
    assert_eq(0, gic_prepare_targets(ncpus));

    g3m_sgi1r_count = 0;
    ipi_send_logical(IPI_VECTOR_RESCHED, 259u);
    assert_eq(1u, g3m_sgi1r_count);
    assert_eq(oracle_sgi1r(4u, 259u), g3m_sgi1r_log[0]);

    free(big_gicr);
}

/* ── Topology admission ───────────────────────────────────────── */
static void suite_aff0_reject(void)
{
    TEST_SUITE("Aff0 >= 16 target alias topology is rejected at admission");
    fixture_v3(4u);
    mock_mpidr[2] = 0x10u;                        /* Aff0 = 16 */
    assert_true(gic_prepare_targets(4u) < 0);
}

static void suite_duplicate_redistributor(void)
{
    TEST_SUITE("duplicate redistributor affinity is rejected");
    fixture_v3(4u);
    /* Five frames: frame 1 repeats frame 0's affinity. */
    mock_desc.gicr_region[0].size = 5u * MOCK_STRIDE;
    memset(g3m_gicr_mock, 0, 5u * MOCK_STRIDE / 4u * sizeof(uint32_t));
    write_frame_typer(0u, mock_mpidr_for(0u), false);
    write_frame_typer(1u, mock_mpidr_for(0u), false);
    write_frame_typer(2u, mock_mpidr_for(1u), false);
    write_frame_typer(3u, mock_mpidr_for(2u), false);
    write_frame_typer(4u, mock_mpidr_for(3u), true);
    assert_true(gic_prepare_targets(4u) < 0);
}

static void suite_missing_redistributor(void)
{
    TEST_SUITE("missing redistributor for an admitted CPU is rejected");
    fixture_v3(4u);
    /* Only CPUs 0..2 have frames; frame 3 is absent. */
    mock_desc.gicr_region[0].size = 3u * MOCK_STRIDE;
    memset(g3m_gicr_mock, 0, 3u * MOCK_STRIDE / 4u * sizeof(uint32_t));
    write_frame_typer(0u, mock_mpidr_for(0u), false);
    write_frame_typer(1u, mock_mpidr_for(1u), false);
    write_frame_typer(2u, mock_mpidr_for(2u), true);
    assert_true(gic_prepare_targets(4u) < 0);
}

static void suite_unterminated_region(void)
{
    TEST_SUITE("region without GICR_TYPER.Last is rejected");
    fixture_v3(2u);
    /* Clear Last on the only frame. */
    g3m_gicr_mock[M_GICR_TYPER / 4u] &= ~(1u << 4);
    g3m_gicr_mock[(MOCK_STRIDE + M_GICR_TYPER) / 4u] &= ~(1u << 4);
    assert_true(gic_prepare_targets(2u) < 0);
}

static void suite_gicv2_capacity_reject(void)
{
    TEST_SUITE("GICv2 rejects num_cpus > 8 before any CPU_ON");
    prep_arena_off = 0;
    memset(&mock_desc, 0, sizeof(mock_desc));
    mock_desc.is_v3 = false;
    mock_desc.cntp_ppi = 30u;

    assert_eq(0, gic_prepare_targets(8u));
    assert_eq(8u, gic_driver_trace_capacity());
    assert_true(gic_prepare_targets(9u) < 0);
}

/* ── GICD_IROUTER SPI routing ─────────────────────────────────── */
static void suite_gicd_irouter(void)
{
    TEST_SUITE("enabled GICv3 SPI gets GICD_IROUTER from the full MPIDR");
    fixture_v3(MOCK_CPUS);
    assert_eq(0, gic_prepare_targets(MOCK_CPUS));

    assert_eq(0, gic_irq_config_cpu(&g3m_dev, 33u, true, 0x10u, 65u));
    uint64_t router = gicv3_gicd_irouter_encode(mock_mpidr_for(65u));
    uint32_t off = (M_GICD_IROUTER + 33u * 8u) / 4u;
    assert_eq((uint32_t)router, g3m_gicd_mock[off]);
    assert_eq((uint32_t)(router >> 32), g3m_gicd_mock[off + 1u]);
    /* Enable landed (SPI 33 → ISENABLER[1] bit 1). */
    assert_eq(1u << 1u, g3m_gicd_mock[(M_GICD_ISENABLER + 4u) / 4u]);

    /* BSP target (cpu 0) encodes Aff0=0. */
    assert_eq(0, gic_irq_config_cpu(&g3m_dev, 32u, true, 0x00u, 0u));
    router = gicv3_gicd_irouter_encode(mock_mpidr_for(0u));
    off = (M_GICD_IROUTER + 32u * 8u) / 4u;
    assert_eq((uint32_t)router, g3m_gicd_mock[off]);

    /* Legacy 8-bit targets mask (0x04 -> CPU 2, not CPU 4). */
    assert_eq(0, gic_irq_config(&g3m_dev, 34u, true, 0x00u, 0x04u));
    router = gicv3_gicd_irouter_encode(mock_mpidr_for(2u));
    off = (M_GICD_IROUTER + 34u * 8u) / 4u;
    assert_eq((uint32_t)router, g3m_gicd_mock[off]);
    assert_eq((uint32_t)(router >> 32), g3m_gicd_mock[off + 1u]);
}

/* ── Explicit-cpu_id per-CPU registration ─────────────────────── */
static void suite_cpu_init_for_explicit_id(void)
{
    TEST_SUITE("gic_cpu_init_for(BSP 0 / AP 64) before percpu_init()");
    fixture_v3(MOCK_CPUS);
    assert_eq(0, gic_prepare_targets(MOCK_CPUS));
    g3m_cpu_index_calls = 0;

    gic_cpu_init_for(64u);
    assert_eq(0u, g3m_cpu_index_calls);              /* no percpu/TPIDR_EL1 path */
    uint32_t base64 = (64u * MOCK_STRIDE + M_GICR_SGI_OFF) / 4u;
    assert_eq(0xffffffffu, g3m_gicr_mock[base64 + M_GICR_IGROUPR0 / 4u]);
    uint32_t enabled = g3m_gicr_mock[base64 + M_GICR_ISENABLER0 / 4u];
    assert_eq((uint32_t)((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) |
                         (1u << 4) | (1u << 5) | (1u << 30)), enabled);
    /* CPU 0's SGI frame stayed untouched. */
    assert_eq(0u, g3m_gicr_mock[(M_GICR_SGI_OFF + M_GICR_IGROUPR0) / 4u]);

    gic_cpu_init_for(0u);
    assert_eq(0u, g3m_cpu_index_calls);
    assert_eq(0xffffffffu,
              g3m_gicr_mock[(M_GICR_SGI_OFF + M_GICR_IGROUPR0) / 4u]);
}

static void suite_cpu_init_missing_mapping_fatal(void)
{
    TEST_SUITE("unprepared/unknown CPU reaches the fail-stop seam");
    fixture_v3(4u);
    assert_eq(0, gic_prepare_targets(4u));
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_cpu_init_for(9u);                    /* beyond prepared capacity */
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq(9u, fatal_last_cpu);
    }
}

/* ── Dynamic per-CPU IAR evidence storage ─────────────────────── */
static void suite_dynamic_trace(void)
{
    TEST_SUITE("GIC_TRACE evidence storage follows the admitted CPU count");
    fixture_v3(MOCK_CPUS);
    assert_eq(0, gic_prepare_targets(MOCK_CPUS));
    assert_eq(MOCK_CPUS, gic_driver_trace_capacity());

    g3m_cpu_index_value = 65u;
    (void)gic_ack(&g3m_dev);                          /* host v3 ack → 1023 */
    assert_eq(1023u, gic_driver_trace_get(65u));
    assert_eq(0u, gic_driver_trace_get(8u));
    assert_eq(0u, gic_driver_trace_get(MOCK_CPUS));
}
/* ── Group setups ─────────────────────────────────────────────
 * Each setup selects its group's mock semantics and clears the fatal
 * arm (the only cross-group mutable flag not owned by a fixture).
 * Group banks/counters are re-established by the fixture at the top
 * of every case body, keeping the cases order-independent. */

static void g3c_setup(void)
{
    g3_mode = G3_MODE_CORE;
    fatal_armed = 0;
}

static void g3i_setup(void)
{
    g3_mode = G3_MODE_ITS;
    fatal_armed = 0;
}

static void g3m_setup(void)
{
    g3_mode = G3_MODE_IPI;
    fatal_armed = 0;
}

/* ── Case registration ────────────────────────────────────────
 * Section order matches the three merged sources:
 *   g3c_ = test_gicv3_core, g3i_ = test_gicv3_its,
 *   g3m_ = test_gicv3_mpidr_ipi. */

HOST_CASE(HOSTTEST_SUITE_ID, suite_pidr2_validation, g3c_setup, suite_pidr2_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_gicd_ctlr_ds_and_rwp, g3c_setup, suite_gicd_ctlr_ds_and_rwp, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_icc_init_and_waker, g3c_setup, suite_icc_init_and_waker, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_sgi_ppi_routing, g3c_setup, suite_sgi_ppi_routing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_spi_state_irouter64, g3c_setup, suite_spi_state_irouter64, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_vlpis_and_from_gicc, g3c_setup, suite_vlpis_and_from_gicc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_sgi_cluster_coalescing, g3c_setup, suite_sgi_cluster_coalescing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_lpi_24bit_intid, g3c_setup, suite_lpi_24bit_intid, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lpi_init_and_firmware_pre_enable, g3i_setup, test_lpi_init_and_firmware_pre_enable, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_its_single_level_and_smp_mapc, g3i_setup, test_its_single_level_and_smp_mapc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_its_two_level_indirect_and_bounds, g3i_setup, test_its_two_level_indirect_and_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_its_msi_lifecycle_and_stall_rollback, g3i_setup, test_its_msi_lifecycle_and_stall_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_its_acpi_iort_routing, g3i_setup, test_its_acpi_iort_routing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_non_coherent_downgrade_and_poc_flush, g3i_setup, test_non_coherent_downgrade_and_poc_flush, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_sgi1r_targets, g3m_setup, suite_sgi1r_targets, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_ipi_v3_routes_full_mpidr, g3m_setup, suite_ipi_v3_routes_full_mpidr, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_ipi_send_logical_beyond_128, g3m_setup, suite_ipi_send_logical_beyond_128, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_aff0_reject, g3m_setup, suite_aff0_reject, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_duplicate_redistributor, g3m_setup, suite_duplicate_redistributor, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_missing_redistributor, g3m_setup, suite_missing_redistributor, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_unterminated_region, g3m_setup, suite_unterminated_region, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_gicv2_capacity_reject, g3m_setup, suite_gicv2_capacity_reject, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_gicd_irouter, g3m_setup, suite_gicd_irouter, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_cpu_init_for_explicit_id, g3m_setup, suite_cpu_init_for_explicit_id, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_cpu_init_missing_mapping_fatal, g3m_setup, suite_cpu_init_missing_mapping_fatal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, suite_dynamic_trace, g3m_setup, suite_dynamic_trace, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
