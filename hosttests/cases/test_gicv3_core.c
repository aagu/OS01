/* @os01-test
 * id: test_gicv3_core
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: aarch64-gicv3-core
 * scenarios: [intr.aarch64.gicv3_core]
 */
/* GICv3 core controller contract host tests (Pillar A):
 *  - GICD_PIDR2.ArchRev validation (v3/v4 pass, v2/invalid -> -ENODEV)
 *  - GICD_CTLR.DS RMW & clean SPI initialization + GICD_CTLR.RWP polling
 *  - GICR_WAKER wakeup + timeout behavior + GICR_CTLR.RWP (bit 3)
 *  - ICC_* system register init & PMR readback via host seams
 *  - SGI/PPI (INTID 0..31) routing to current CPU GICR_SGI_BASE
 *  - gic_spi_get_state / gic_spi_restore_state 64-bit GICD_IROUTER
 *  - VLPIS 256 KiB stride vs 128 KiB stride & from_gicc single-frame discovery
 *  - Same-cluster TargetList[15:0] SGI coalescing
 *  - 24-bit INTID decode (LPI >= 8192) & weak gicv3_lpi_dispatch hook
 */
#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <intr/ipi.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/gic.h>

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

uint32_t num_cpus = 8u;

static uint32_t gicd_mock[0x10000u / 4u];
static uint8_t  gicr_mock[8u * STRIDE_256K];
static struct gic_dev dev;
static struct gic_platform_desc mock_desc;
static uint64_t mock_mpidr[32];
static uint32_t mock_cpu_count;
static uint64_t mock_self_mpidr;
static uint32_t cur_cpu_index;

/* MMIO trace / fault injection state */
static uint32_t rwp_gicd_countdown;
static uint32_t rwp_gicr_countdown;
static bool     waker_stuck_asleep;
static uint32_t mmio_write64_count;
static uint32_t mmio_read64_count;

/* ICC register mock state */
static uint64_t icc_regs[8];
static uint32_t icc_write_count[8];
static uint64_t icc_iar1_next = 1023u;
static uint64_t icc_pmr_mask = 0xFFu;

/* LPI hook trace */
static uint32_t lpi_dispatch_calls;
static uint32_t lpi_dispatch_last_intid;
static uint32_t lpi_init_cpu_calls;
static uint32_t its_init_cpu_calls;

/* Unexpected IRQ callback trace */
static uint32_t unexpected_calls;
static uint32_t unexpected_last_intid;

/* SGI1R log */
static uint64_t sgi1r_log[32];
static uint32_t sgi1r_count;

/* Bump arena for gic_prepare_targets */
static uint8_t prep_arena[1 << 20];
static size_t prep_arena_off;

/* ── Production seams ─────────────────────────────────────────── */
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
    fprintf(stderr, "unexpected gic_init_fatal(%u)\n", cpu_id);
    exit(2);
}

struct gic_dev *gic_dev_current(void) { return &dev; }
uint32_t dtb_cpu_count(void) { return mock_cpu_count; }
void ipi_fatal_itargets(uint32_t cpu_id, uint8_t byte) { (void)cpu_id; (void)byte; exit(2); }
void ipi_panic_unsupported_vector(uint32_t vector) { (void)vector; exit(2); }
void ipi_warn_mask_bit_out_of_range(uint64_t mask) { (void)mask; }

static uint32_t probe_cpu_index(void) { return cur_cpu_index; }

static void sgi1r_capture(uint64_t value)
{
    if (sgi1r_count < 32u)
        sgi1r_log[sgi1r_count++] = value;
}

static void unexpected_capture(uint32_t intid)
{
    unexpected_calls++;
    unexpected_last_intid = intid;
}

/* Override weak LPI hooks */
void gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs)
{
    (void)regs;
    lpi_dispatch_calls++;
    lpi_dispatch_last_intid = intid;
}

int gicv3_lpi_init_cpu(uint32_t cpu_id)
{
    (void)cpu_id;
    lpi_init_cpu_calls++;
    return 0;
}

int gicv3_its_init_cpu(uint32_t cpu_id)
{
    (void)cpu_id;
    its_init_cpu_calls++;
    return 0;
}

/* Override weak ICC seams */
uint64_t gicv3_host_icc_read(enum gicv3_icc_reg reg)
{
    if (reg == GICV3_ICC_IAR1_EL1)
        return icc_iar1_next;
    if ((unsigned)reg < 8u)
        return icc_regs[reg];
    return 0;
}

void gicv3_host_icc_write(enum gicv3_icc_reg reg, uint64_t val)
{
    if ((unsigned)reg < 8u) {
        if (reg == GICV3_ICC_PMR_EL1)
            val &= icc_pmr_mask;
        icc_regs[reg] = val;
        icc_write_count[reg]++;
    }
}

/* MMIO trace hooks (OS01_HOST_GIC_MMIO_TRACE + READ_TRACE) */
void gic_host_mmio_write(volatile uint32_t *addr, uint32_t val)
{
    uintptr_t a = (uintptr_t)addr;
    if (a == (uintptr_t)gicd_mock + M_GICD_CTLR && rwp_gicd_countdown > 0) {
        *addr = val | (1u << 31);
        return;
    }
    if (a >= (uintptr_t)gicr_mock && a < (uintptr_t)(gicr_mock + sizeof(gicr_mock))) {
        uintptr_t rel = (a - (uintptr_t)gicr_mock) & (STRIDE_128K - 1u);
        if (rel == M_GICR_CTLR && rwp_gicr_countdown > 0) {
            *addr = val | (1u << 3);
            return;
        }
        if (rel == M_GICR_WAKER) {
            if (waker_stuck_asleep)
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
    if (a == (uintptr_t)gicd_mock + M_GICD_CTLR && rwp_gicd_countdown > 0) {
        rwp_gicd_countdown--;
        if (rwp_gicd_countdown == 0)
            *addr &= ~(1u << 31);
        return *addr;
    }
    if (a >= (uintptr_t)gicr_mock && a < (uintptr_t)(gicr_mock + sizeof(gicr_mock))) {
        uintptr_t rel = (a - (uintptr_t)gicr_mock) & (STRIDE_128K - 1u);
        if (rel == M_GICR_CTLR && rwp_gicr_countdown > 0) {
            rwp_gicr_countdown--;
            if (rwp_gicr_countdown == 0)
                *addr &= ~(1u << 3);
            return *addr;
        }
    }
    return *addr;
}

void gic_host_mmio_write64(volatile uint64_t *addr, uint64_t val)
{
    mmio_write64_count++;
    *addr = val;
}

uint64_t gic_host_mmio_read64(volatile uint64_t *addr)
{
    mmio_read64_count++;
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
    memset(gicd_mock, 0, sizeof(gicd_mock));
    memset(gicr_mock, 0, sizeof(gicr_mock));
    memset(prep_arena, 0, sizeof(prep_arena));
    memset(&mock_desc, 0, sizeof(mock_desc));
    memset(icc_regs, 0, sizeof(icc_regs));
    memset(icc_write_count, 0, sizeof(icc_write_count));
    prep_arena_off = 0;
    rwp_gicd_countdown = 0;
    rwp_gicr_countdown = 0;
    waker_stuck_asleep = false;
    mmio_write64_count = 0;
    mmio_read64_count = 0;
    icc_iar1_next = 1023u;
    icc_pmr_mask = 0xFFu;
    lpi_dispatch_calls = 0;
    lpi_dispatch_last_intid = 0;
    lpi_init_cpu_calls = 0;
    its_init_cpu_calls = 0;
    unexpected_calls = 0;
    unexpected_last_intid = 0;
    sgi1r_count = 0;
    cur_cpu_index = 0;
    mock_self_mpidr = 0;

    mock_cpu_count = ncpus;
    num_cpus = ncpus;
    mock_desc.is_v3 = true;
    mock_desc.gicr_stride = STRIDE_128K;
    mock_desc.gicr_region_count = 1u;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)gicr_mock;
    mock_desc.gicr_region[0].phys_base = 0x080A0000ULL;
    mock_desc.gicr_region[0].size = (uint64_t)ncpus * STRIDE_128K;
    mock_desc.gicr_region[0].from_gicc = false;
    mock_desc.cntp_ppi = 30u;

    /* GICD_TYPER: ITLinesNumber=3 (128 INTIDs), LPIS=1 (bit 17), IDbits=15 (bits 23:19 -> 16-bit), RSS=1 (bit 26) */
    gicd_mock[M_GICD_TYPER / 4u] = 3u | (1u << 17) | (15u << 19) | (1u << 26);
    gicd_mock[M_GICD_IIDR / 4u] = 0x0200143bu;
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u; /* ArchRev = 3 */

    for (uint32_t i = 0; i < ncpus; i++) {
        mock_mpidr[i] = i;
        write_rd_typer(gicr_mock, (uint64_t)i * STRIDE_128K, i, mock_mpidr[i],
                       false, i + 1u == ncpus);
    }

    gic_driver_set_sgi1r_writer(sgi1r_capture);
    gic_driver_set_cpu_index(probe_cpu_index);
    gic_driver_set_unexpected(unexpected_capture);
}

/* ── 1. GICD_PIDR2.ArchRev validation ─────────────────────────── */
static void suite_pidr2_validation(void)
{
    TEST_SUITE("GICD_PIDR2.ArchRev accepts v3/v4 and rejects v2/invalid");
    reset_env(2u);

    /* v2 (ArchRev=2) -> -ENODEV */
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x20u;
    assert_eq(-ENODEV, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));

    /* invalid (ArchRev=0) -> -ENODEV */
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x00u;
    assert_eq(-ENODEV, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));

    /* v3 (ArchRev=3) -> 0 and parses LPIS/IDbits/RSS */
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u;
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(3u, dev.arch_rev);
    assert_true(dev.lpis_supported);
    assert_eq(16u, dev.lpi_id_bits);
    assert_true(dev.rss_supported);

    /* v4 (ArchRev=4) -> 0 */
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x40u;
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(4u, dev.arch_rev);
}

/* ── 2. GICD_CTLR.DS RMW + clean SPI init + RWP polling ───────── */
static void suite_gicd_ctlr_ds_and_rwp(void)
{
    TEST_SUITE("GICD_CTLR.DS RMW, clean SPI init, and RWP polling");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));

    /* Case A: DS=0 (Non-Secure) -> ARE_NS (bit 4) | EnableGrp1NS (bit 1) */
    gicd_mock[M_GICD_CTLR / 4u] = 0u;
    rwp_gicd_countdown = 3u;
    assert_eq(0, gic_dev_dist_enable_checked(&dev));
    assert_eq(0u, rwp_gicd_countdown);
    uint32_t ctlr = gicd_mock[M_GICD_CTLR / 4u];
    assert_true((ctlr & (1u << 4)) != 0); /* ARE_NS */
    assert_true((ctlr & (1u << 1)) != 0); /* EnableGrp1NS */
    assert_true((ctlr & (1u << 6)) == 0); /* DS stays 0 */
    /* Clean SPI init landed on SPI 32..63 */
    assert_eq(0xffffffffu, gicd_mock[(M_GICD_IGROUPR + 4u) / 4u]);
    assert_eq(0u, gicd_mock[(M_GICD_IGRPMODR + 4u) / 4u]);
    assert_eq(0xa0a0a0a0u, gicd_mock[(M_GICD_IPRIORITYR + 32u) / 4u]);

    /* Case B: DS=1 (Single Security State) -> ARE_S (bit 4) | EnableGrp1S (bit 1) */
    gicd_mock[M_GICD_CTLR / 4u] = (1u << 6); /* DS=1 */
    assert_eq(0, gic_dev_dist_enable_checked(&dev));
    ctlr = gicd_mock[M_GICD_CTLR / 4u];
    assert_true((ctlr & (1u << 6)) != 0); /* DS preserved */
    assert_true((ctlr & (1u << 4)) != 0); /* ARE_S */
    assert_true((ctlr & (1u << 1)) != 0); /* EnableGrp1S (bit 1 when DS=1) */

    /* Disable clears enable bits while preserving DS */
    gic_dev_dist_disable(&dev);
    assert_true((gicd_mock[M_GICD_CTLR / 4u] & 0x7u) == 0);
    assert_true((gicd_mock[M_GICD_CTLR / 4u] & (1u << 6)) != 0);
}

/* ── 3. ICC_* init & PMR readback + GICR_WAKER ────────────────── */
static void suite_icc_init_and_waker(void)
{
    TEST_SUITE("gic_cpu_init_for() configures ICC_* regs and calls LPI/ITS hooks");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(0, gic_prepare_targets(2u));

    /* Set WAKER.ProcessorSleep=1, ChildrenAsleep=1 initially */
    *(uint32_t *)(gicr_mock + M_GICR_WAKER) = (1u << 1) | (1u << 2);
    *(uint32_t *)(gicr_mock + M_GICR_CTLR) = (1u << 3);
    rwp_gicr_countdown = 2u;

    gic_cpu_init_for(0u);
    assert_eq(0u, rwp_gicr_countdown);
    assert_eq(0u, *(uint32_t *)(gicr_mock + M_GICR_WAKER));
    assert_true((icc_regs[GICV3_ICC_SRE_EL1] & 1u) != 0);
    assert_eq(0u, icc_regs[GICV3_ICC_CTLR_EL1]);
    assert_eq(0xFFu, icc_regs[GICV3_ICC_PMR_EL1]);
    assert_eq(0u, icc_regs[GICV3_ICC_BPR1_EL1]);
    assert_eq(1u, icc_regs[GICV3_ICC_IGRPEN1_EL1]);
    assert_eq(1u, lpi_init_cpu_calls);
    assert_eq(1u, its_init_cpu_calls);
}

/* ── 4. SGI/PPI routing to GICR_SGI_BASE ──────────────────────── */
static void suite_sgi_ppi_routing(void)
{
    TEST_SUITE("INTID 0..31 enable/disable/pending route to current CPU GICR_SGI_BASE");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(0, gic_prepare_targets(2u));

    cur_cpu_index = 1u;
    uint8_t *sgi1 = gicr_mock + STRIDE_128K + M_GICR_SGI_OFF;

    gic_irq_enable(&dev, 27u);
    assert_eq(1u << 27u, *(uint32_t *)(sgi1 + M_GICR_ISENABLER0));
    assert_eq(0u, gicd_mock[M_GICD_ISENABLER / 4u]); /* GICD untouched */

    gic_irq_disable(&dev, 27u);
    assert_eq(1u << 27u, *(uint32_t *)(sgi1 + M_GICR_ICENABLER0));

    gic_set_pending(&dev, 30u);
    assert_eq(1u << 30u, *(uint32_t *)(sgi1 + M_GICR_ISPENDR0));

    gic_clear_pending(&dev, 30u);
    assert_eq(1u << 30u, *(uint32_t *)(sgi1 + M_GICR_ICPENDR0));
}

/* ── 5. gic_spi_get_state / restore_state 64-bit IROUTER ──────── */
static void suite_spi_state_irouter64(void)
{
    TEST_SUITE("gic_spi_get_state/restore_state preserves 64-bit GICD_IROUTER");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));

    uint64_t expected_irouter = (UINT64_C(0x12) << 32) | 0x00030405ULL;
    *(uint64_t *)((uintptr_t)gicd_mock + M_GICD_IROUTER + 40u * 8u) = expected_irouter;
    gicd_mock[(M_GICD_ISENABLER + 4u) / 4u] = (1u << 8u); /* SPI 40 */

    struct gic_spi_state st;
    uint32_t before_r64 = mmio_read64_count;
    assert_eq(0, gic_spi_get_state(&dev, 40u, &st));
    assert_true(mmio_read64_count > before_r64);
    assert_true(st.has_irouter);
    assert_eq(expected_irouter, st.irouter);
    assert_true(st.enable);

    /* Register handler and disable SPI 40 before restore (per gic_spi_restore_state contract) */
    gic_register_handler(40u, (gic_handler_fn)(uintptr_t)0x1234u, 0u, "spi40");
    gicd_mock[(M_GICD_ISENABLER + 4u) / 4u] = 0u;
    /* Clobber and restore */
    *(uint64_t *)((uintptr_t)gicd_mock + M_GICD_IROUTER + 40u * 8u) = 0ULL;
    uint32_t before_w64 = mmio_write64_count;
    assert_eq(0, gic_spi_restore_state(&dev, 40u, &st));
    assert_true(mmio_write64_count > before_w64);
    assert_eq(expected_irouter, *(uint64_t *)((uintptr_t)gicd_mock + M_GICD_IROUTER + 40u * 8u));

    /* Restoring without has_irouter on GICv3 must fail */
    st.has_irouter = false;
    assert_eq(-1, gic_spi_restore_state(&dev, 40u, &st));
}

/* ── 6. VLPIS 256 KiB stride + from_gicc single-frame + redist_info */
static void suite_vlpis_and_from_gicc(void)
{
    TEST_SUITE("VLPIS 256 KiB stride and ACPI GICC single-frame discovery");
    reset_env(3u);

    /* Region 0: 2 CPUs with VLPIS=1 (256 KiB stride each) */
    memset(gicr_mock, 0, sizeof(gicr_mock));
    mock_mpidr[0] = 0x0000u;
    mock_mpidr[1] = 0x0001u;
    mock_mpidr[2] = 0x0100u;
    write_rd_typer(gicr_mock, 0u, 10u, mock_mpidr[0], true, false);
    write_rd_typer(gicr_mock, STRIDE_256K, 11u, mock_mpidr[1], true, true);

    /* Region 1: single frame from ACPI GICC (Last=0 is allowed, stops after 1) */
    uint64_t reg1_off = 2u * STRIDE_256K;
    write_rd_typer(gicr_mock, reg1_off, 12u, mock_mpidr[2], false, false);

    mock_desc.gicr_stride = 0u;
    mock_desc.gicr_region_count = 2u;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)gicr_mock;
    mock_desc.gicr_region[0].phys_base = 0x080A0000ULL;
    mock_desc.gicr_region[0].size = 2u * STRIDE_256K;
    mock_desc.gicr_region[0].from_gicc = false;

    mock_desc.gicr_region[1].base = (uint64_t)(uintptr_t)(gicr_mock + reg1_off);
    mock_desc.gicr_region[1].phys_base = 0x081A0000ULL;
    mock_desc.gicr_region[1].size = STRIDE_128K;
    mock_desc.gicr_region[1].from_gicc = true;

    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(0, gic_prepare_targets(3u));

    struct gicv3_redist_info info;
    assert_eq(0, gicv3_get_redist_info(1u, &info));
    assert_true(info.valid);
    assert_true(info.plpis);
    assert_eq(0x080A0000ULL + STRIDE_256K, info.phys_base);
    assert_eq(11u, info.processor_number);
    assert_eq((uintptr_t)(gicr_mock + STRIDE_256K), (uintptr_t)info.virt_base);

    assert_eq(0, gicv3_get_redist_info(2u, &info));
    assert_true(info.valid);
    assert_eq(0x081A0000ULL, info.phys_base);
    assert_eq(12u, info.processor_number);
    assert_eq((uintptr_t)(gicr_mock + reg1_off), (uintptr_t)info.virt_base);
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
        write_rd_typer(gicr_mock, (uint64_t)i * STRIDE_128K, i, mock_mpidr[i],
                       false, i + 1u == 6u);

    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(0, gic_prepare_targets(6u));

    uint64_t bits[1] = { (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5) };
    cpumask_t mask = { .bits = bits };
    sgi1r_count = 0;
    gic_send_sgi_mask(&dev, 4u, &mask, GICD_SGIR_FILTER_LIST);

    /* Must coalesce into exactly 2 writes (one per cluster). */
    assert_eq(2u, sgi1r_count);
    uint64_t expect_c0 = (UINT64_C(4) << 24) | (1u << 0) | (1u << 2) | (1u << 5);
    uint64_t expect_c1 = (UINT64_C(1) << 16) | (UINT64_C(4) << 24) | (1u << 1) | (1u << 7);
    assert_eq(expect_c0, sgi1r_log[0]);
    assert_eq(expect_c1, sgi1r_log[1]);
}

/* ── 8. 24-bit INTID decode (LPI >= 8192) & gic_dev_dispatch ──── */
static void suite_lpi_24bit_intid(void)
{
    TEST_SUITE("gic_dev_dispatch() handles 24-bit LPIs, spurious 1020..1023, and 1024..8191");
    reset_env(2u);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, (volatile uint32_t *)gicr_mock));
    assert_eq(0, gic_prepare_targets(2u));

    /* LPI 8192 -> gicv3_lpi_dispatch + EOI */
    icc_iar1_next = 8192u;
    icc_write_count[GICV3_ICC_EOIR1_EL1] = 0;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1u, lpi_dispatch_calls);
    assert_eq(8192u, lpi_dispatch_last_intid);
    assert_eq(1u, icc_write_count[GICV3_ICC_EOIR1_EL1]);
    assert_eq(8192u, icc_regs[GICV3_ICC_EOIR1_EL1]);
    assert_eq(0u, unexpected_calls);

    /* Spurious 1023 -> no dispatch, no EOI */
    icc_iar1_next = 1023u;
    icc_write_count[GICV3_ICC_EOIR1_EL1] = 0;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1u, lpi_dispatch_calls);
    assert_eq(0u, icc_write_count[GICV3_ICC_EOIR1_EL1]);
    assert_eq(0u, unexpected_calls);

    /* Reserved 2048 (1024..8191) -> unexpected_cb + EOI */
    icc_iar1_next = 2048u;
    icc_write_count[GICV3_ICC_EOIR1_EL1] = 0;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1u, unexpected_calls);
    assert_eq(2048u, unexpected_last_intid);
    assert_eq(1u, icc_write_count[GICV3_ICC_EOIR1_EL1]);
    assert_eq(2048u, icc_regs[GICV3_ICC_EOIR1_EL1]);
}

int main(void)
{
    suite_pidr2_validation();
    suite_gicd_ctlr_ds_and_rwp();
    suite_icc_init_and_waker();
    suite_sgi_ppi_routing();
    suite_spi_state_irouter64();
    suite_vlpis_and_from_gicc();
    suite_sgi_cluster_coalescing();
    suite_lpi_24bit_intid();
    printf("\n%s: %d total, %d passed, %d failed\n", "test_gicv3_core",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
