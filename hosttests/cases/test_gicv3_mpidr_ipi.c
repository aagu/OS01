/* @os01-test
 * id: test_gicv3_mpidr_ipi
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: aarch64-gicv3-ipi
 * scenarios: [intr.aarch64.gicv3_mpidr_ipi]
 */
/* GICv3 discovery, per-logical-CPU redistributor mapping, full-MPIDR
 * ICC_SGI1R_EL1 targeting, GICD_IROUTER SPI routing and explicit-cpu_id
 * gic_cpu_init_for() registration (spec §3.4.3, Task 11).
 *
 * Compiles the production kernel/arch/aarch64/intr/gic_driver.c and
 * intr/ipi.c unmodified on the host.  The driver's target-only asm is
 * compiled out by OS01_HOST_TEST; the platform seams (gic_platform_*)
 * are fixtures here.  MMIO is plain mock arrays.
 */
#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

#include <intr/ipi.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/gic.h>

#define MOCK_CPUS      66u
#define MOCK_STRIDE    0x20000u
/* Enough space for all 66 redistributor frames plus their SGI frames. */
#define GICR_MOCK_WORDS ((MOCK_CPUS * MOCK_STRIDE + 0x20000u) / 4u)

#define M_GICD_TYPER       0x004u
#define M_GICD_IIDR        0x008u
#define M_GICD_ISENABLER   0x100u
#define M_GICD_IROUTER     0x6000u
#define M_GICD_PIDR2       0xFFE8u
#define M_GICR_TYPER       0x008u
#define M_GICR_SGI_OFF     0x10000u
#define M_GICR_IGROUPR0    0x080u
#define M_GICR_ISENABLER0  0x100u

uint32_t num_cpus = MOCK_CPUS;

static uint32_t gicd_mock[0x10000u / 4u];
static uint32_t gicr_mock[GICR_MOCK_WORDS];
static struct gic_dev dev;

static struct gic_platform_desc mock_desc;
static uint64_t mock_mpidr[512];
static uint32_t mock_cpu_count;
static uint64_t mock_self_mpidr = 0;

static uint64_t sgi1r_log[64];
static uint32_t sgi1r_count;

static uint32_t cpu_index_value;
static uint32_t cpu_index_calls;

static uint64_t mock_mpidr_for(uint32_t cpu)
{
    /* Keep Aff0 in 0..15 so every CPU is a legal ICC_SGI1R target. */
    return (uint64_t)((cpu / 16u) << 8) | (uint64_t)(cpu % 16u);
}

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

/* Bump arena so gic_prepare_targets()' three live allocations never
 * overlap; gic_platform_free() is a no-op between reset points. */
static uint8_t prep_arena[1 << 20];
static size_t prep_arena_off;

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

static jmp_buf fatal_jb;
static int fatal_armed;
static uint32_t fatal_last_cpu;

void gic_init_fatal(uint32_t cpu_id)
{
    fatal_last_cpu = cpu_id;
    if (fatal_armed) {
        fatal_armed = 0;
        longjmp(fatal_jb, 1);
    }
    fprintf(stderr, "gic_init_fatal outside expectation cpu=%u\n", cpu_id);
    exit(2);
}

/* ipi.c seams */
struct gic_dev *gic_dev_current(void) { return &dev; }
uint32_t dtb_cpu_count(void) { return mock_cpu_count; }
uint32_t mock_ipi_fatal_calls;
void ipi_fatal_itargets(uint32_t cpu_id, uint8_t byte)
{
    (void)cpu_id; (void)byte;
    mock_ipi_fatal_calls++;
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

static uint32_t probe_cpu_index(void)
{
    cpu_index_calls++;
    return cpu_index_value;
}

static void sgi1r_capture(uint64_t value)
{
    if (sgi1r_count < sizeof(sgi1r_log) / sizeof(sgi1r_log[0]))
        sgi1r_log[sgi1r_count++] = value;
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
    write_frame_typer_at(gicr_mock, frame, mpidr, last);
}

/* Build a single-region, @ncpus-frame fixture with identity affinities. */
static void fixture_v3(uint32_t ncpus)
{
    memset(prep_arena, 0, sizeof(prep_arena));
    prep_arena_off = 0;
    sgi1r_count = 0;
    cpu_index_calls = 0;

    memset(&mock_desc, 0, sizeof(mock_desc));
    mock_desc.is_v3 = true;
    mock_desc.gicr_stride = MOCK_STRIDE;
    mock_desc.gicr_region_count = 1;
    mock_desc.gicr_region[0].base = (uint64_t)(uintptr_t)gicr_mock;
    mock_desc.gicr_region[0].phys_base = (uint64_t)(uintptr_t)gicr_mock;
    mock_desc.gicr_region[0].size = (uint64_t)ncpus * MOCK_STRIDE;
    mock_desc.cntp_ppi = 30u;

    mock_cpu_count = ncpus;
    num_cpus = ncpus;
    for (uint32_t i = 0; i < ncpus; i++)
        mock_mpidr[i] = mock_mpidr_for(i);

    memset(gicd_mock, 0, sizeof(gicd_mock));
    gicd_mock[M_GICD_TYPER / 4u] = 0x1fu;        /* 1020 INTIDs */
    gicd_mock[M_GICD_IIDR / 4u] = 0x0200143b;
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u;        /* GICv3 ArchRev = 3 */

    memset(gicr_mock, 0, sizeof(gicr_mock));
    for (uint32_t i = 0; i < ncpus; i++)
        write_frame_typer(i, mock_mpidr[i], i + 1u == ncpus);

    gic_driver_set_sgi1r_writer(sgi1r_capture);
    gic_driver_set_cpu_index(probe_cpu_index);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, gicr_mock));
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
        sgi1r_count = 0;
        gic_send_sgi_mask(&dev, 4u, &mask, GICD_SGIR_FILTER_LIST);
        assert_eq(1u, sgi1r_count);
        assert_eq(oracle_sgi1r(4u, cpus[i]), sgi1r_log[0]);
    }

    /* Multi-word mask: CPU 0 and CPU 65 both get a targeted SGI1R. */
    uint64_t words[2] = { 1u, 0u };
    cpumask_t both = { .bits = words };
    cpumask_set(65u, &both);
    sgi1r_count = 0;
    gic_send_sgi_mask(&dev, 3u, &both, GICD_SGIR_FILTER_LIST);
    assert_eq(2u, sgi1r_count);
    assert_eq(oracle_sgi1r(3u, 0u), sgi1r_log[0]);
    assert_eq(oracle_sgi1r(3u, 65u), sgi1r_log[1]);

    /* SELF and OTHERS semantics. */
    mock_self_mpidr = mock_mpidr_for(7u);
    sgi1r_count = 0;
    gic_send_sgi_mask(&dev, 4u, &both, GICD_SGIR_FILTER_SELF);
    assert_eq(1u, sgi1r_count);
    assert_eq(oracle_sgi1r(4u, 7u), sgi1r_log[0]);
    sgi1r_count = 0;
    gic_send_sgi_mask(&dev, 4u, &both, GICD_SGIR_FILTER_OTHERS);
    assert_eq(1u, sgi1r_count);
    assert_eq((UINT64_C(1) << 40) | (UINT64_C(4) << 24), sgi1r_log[0]);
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
    sgi1r_count = 0;
    ipi_broadcast(IPI_VECTOR_RESCHED, &mask);
    assert_eq(1u, sgi1r_count);
    assert_eq(oracle_sgi1r(4u, 65u), sgi1r_log[0]);

    sgi1r_count = 0;
    ipi_send_logical(IPI_VECTOR_TLB, 65u);
    assert_eq(1u, sgi1r_count);
    assert_eq(oracle_sgi1r(3u, 65u), sgi1r_log[0]);
}

static void suite_ipi_send_logical_beyond_128(void)
{
    TEST_SUITE("ipi_send_logical() on GICv3 supports CPU >= 128 without stack mask cap");
    const uint32_t ncpus = 260u;
    uint32_t *big_gicr = calloc((size_t)ncpus * (MOCK_STRIDE / 4u), sizeof(uint32_t));
    assert_true(big_gicr != NULL);

    memset(prep_arena, 0, sizeof(prep_arena));
    prep_arena_off = 0;
    sgi1r_count = 0;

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

    memset(gicd_mock, 0, sizeof(gicd_mock));
    gicd_mock[M_GICD_TYPER / 4u] = 0x1fu;
    gicd_mock[M_GICD_IIDR / 4u] = 0x0200143b;
    gicd_mock[M_GICD_PIDR2 / 4u] = 0x30u;

    gic_driver_set_sgi1r_writer(sgi1r_capture);
    gic_driver_set_cpu_index(probe_cpu_index);
    assert_eq(0, gic_dev_init_v3(&dev, gicd_mock, big_gicr));
    assert_eq(0, gic_prepare_targets(ncpus));

    sgi1r_count = 0;
    ipi_send_logical(IPI_VECTOR_RESCHED, 259u);
    assert_eq(1u, sgi1r_count);
    assert_eq(oracle_sgi1r(4u, 259u), sgi1r_log[0]);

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
    memset(gicr_mock, 0, 5u * MOCK_STRIDE / 4u * sizeof(uint32_t));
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
    memset(gicr_mock, 0, 3u * MOCK_STRIDE / 4u * sizeof(uint32_t));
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
    gicr_mock[M_GICR_TYPER / 4u] &= ~(1u << 4);
    gicr_mock[(MOCK_STRIDE + M_GICR_TYPER) / 4u] &= ~(1u << 4);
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

    assert_eq(0, gic_irq_config_cpu(&dev, 33u, true, 0x10u, 65u));
    uint64_t router = gicv3_gicd_irouter_encode(mock_mpidr_for(65u));
    uint32_t off = (M_GICD_IROUTER + 33u * 8u) / 4u;
    assert_eq((uint32_t)router, gicd_mock[off]);
    assert_eq((uint32_t)(router >> 32), gicd_mock[off + 1u]);
    /* Enable landed (SPI 33 → ISENABLER[1] bit 1). */
    assert_eq(1u << 1u, gicd_mock[(M_GICD_ISENABLER + 4u) / 4u]);

    /* BSP target (cpu 0) encodes Aff0=0. */
    assert_eq(0, gic_irq_config_cpu(&dev, 32u, true, 0x00u, 0u));
    router = gicv3_gicd_irouter_encode(mock_mpidr_for(0u));
    off = (M_GICD_IROUTER + 32u * 8u) / 4u;
    assert_eq((uint32_t)router, gicd_mock[off]);

    /* Legacy 8-bit targets mask (0x04 -> CPU 2, not CPU 4). */
    assert_eq(0, gic_irq_config(&dev, 34u, true, 0x00u, 0x04u));
    router = gicv3_gicd_irouter_encode(mock_mpidr_for(2u));
    off = (M_GICD_IROUTER + 34u * 8u) / 4u;
    assert_eq((uint32_t)router, gicd_mock[off]);
    assert_eq((uint32_t)(router >> 32), gicd_mock[off + 1u]);
}

/* ── Explicit-cpu_id per-CPU registration ─────────────────────── */
static void suite_cpu_init_for_explicit_id(void)
{
    TEST_SUITE("gic_cpu_init_for(BSP 0 / AP 64) before percpu_init()");
    fixture_v3(MOCK_CPUS);
    assert_eq(0, gic_prepare_targets(MOCK_CPUS));
    cpu_index_calls = 0;

    gic_cpu_init_for(64u);
    assert_eq(0u, cpu_index_calls);              /* no percpu/TPIDR_EL1 path */
    uint32_t base64 = (64u * MOCK_STRIDE + M_GICR_SGI_OFF) / 4u;
    assert_eq(0xffffffffu, gicr_mock[base64 + M_GICR_IGROUPR0 / 4u]);
    uint32_t enabled = gicr_mock[base64 + M_GICR_ISENABLER0 / 4u];
    assert_eq((uint32_t)((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) |
                         (1u << 4) | (1u << 5) | (1u << 30)), enabled);
    /* CPU 0's SGI frame stayed untouched. */
    assert_eq(0u, gicr_mock[(M_GICR_SGI_OFF + M_GICR_IGROUPR0) / 4u]);

    gic_cpu_init_for(0u);
    assert_eq(0u, cpu_index_calls);
    assert_eq(0xffffffffu,
              gicr_mock[(M_GICR_SGI_OFF + M_GICR_IGROUPR0) / 4u]);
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

    cpu_index_value = 65u;
    (void)gic_ack(&dev);                          /* host v3 ack → 1023 */
    assert_eq(1023u, gic_driver_trace_get(65u));
    assert_eq(0u, gic_driver_trace_get(8u));
    assert_eq(0u, gic_driver_trace_get(MOCK_CPUS));
}

int main(void)
{
    suite_sgi1r_targets();
    suite_ipi_v3_routes_full_mpidr();
    suite_ipi_send_logical_beyond_128();
    suite_aff0_reject();
    suite_duplicate_redistributor();
    suite_missing_redistributor();
    suite_unterminated_region();
    suite_gicv2_capacity_reject();
    suite_gicd_irouter();
    suite_cpu_init_for_explicit_id();
    suite_cpu_init_missing_mapping_fatal();
    suite_dynamic_trace();
    printf("\n%s: %d total, %d passed, %d failed\n", "test_gicv3_mpidr_ipi",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
