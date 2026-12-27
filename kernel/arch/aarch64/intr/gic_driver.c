/* GICv2/GICv3 driver core — 纯逻辑, 无 UART/DTB 依赖（hosttest 可编译,
 * spec §4.1 / §3.4.3）。目标专属 asm（ICC_* 系统寄存器与 IAR/EOIR）由
 * OS01_HOST_TEST 编译掉；平台数据经 weak gic_platform_* seam 注入。
 * 寄存器偏移沿用 kernel/include/arch/aarch64/reg.h 的值, 此处自带同值定义
 * （<arch/aarch64/reg.h> 的 inline 访问器是 target 专用）。 */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <arch/aarch64/gic.h>
#include <trace/event.h>
#ifdef AARCH64_AP_SCHED_WAKE_TEST
#include <selftest/aarch64_ap_scheduler.h>
#endif
#ifdef AARCH64_SCHED_TICK_TEST
#include <selftest/aarch64_sched_tick.h>
#endif
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif

#define GICD_CTLR       0x000u
#define GICD_TYPER      0x004u
#define GICD_IIDR       0x008u
#define GICD_IGROUPR    0x080u
#define GICD_ISENABLER  0x100u
#define GICD_ICENABLER  0x180u
#define GICD_ISPENDR    0x200u
#define GICD_ICPENDR    0x280u
#define GICD_ISACTIVER  0x300u
#define GICD_ICACTIVER  0x380u
#define GICD_IPRIORITYR 0x400u
#define GICD_ITARGETSR  0x800u
#define GICD_ICFGR      0xC00u
#define GICD_IGRPMODR   0xD00u
#define GICD_SGIR       0xF00u
#define GICD_IROUTER    0x6000u
#define GICD_PIDR2      0xFFE8u

#define GICD_CTLR_ENABLE_GRP1_NS (1u << 1)
#define GICD_CTLR_ARE_NS         (1u << 4)
#define GICD_CTLR_DS             (1u << 6)
#define GICD_CTLR_RWP            (1u << 31)

#define GICC_CTLR       0x000u
#define GICC_PMR        0x004u
#define GICC_IAR        0x00Cu
#define GICC_EOIR       0x010u

#define GICR_CTLR       0x000u
#define GICR_TYPER      0x008u
#define GICR_WAKER      0x014u
#define GICR_SGI_OFF    0x10000u
#define GICR_IGROUPR0   0x080u
#define GICR_ISENABLER0 0x100u
#define GICR_ICENABLER0 0x180u
#define GICR_ISPENDR0   0x200u
#define GICR_ICPENDR0   0x280u
#define GICR_ICACTIVER0 0x380u
#define GICR_IPRIORITYR 0x400u
#define GICR_IGRPMODR0  0xD00u

#define GICR_CTLR_RWP       (1u << 3)
#define GICR_TYPER_PLPIS    (UINT64_C(1) << 0)
#define GICR_TYPER_VLPIS    (UINT64_C(1) << 1)
#define GICR_TYPER_LAST     (UINT64_C(1) << 4)
#define GICR_STRIDE_DEFAULT 0x20000u
#define GICR_STRIDE_V4      0x40000u
#define GIC_MAX_REDIST_FRAMES 4096u
#define GIC_MAX_PREPARED_CPUS 1024u
#define GIC_MPIDR_AFFINITY_MASK UINT64_C(0x000000ff00ffffff)
#define GIC_RWP_POLL_LIMIT  1000000u

static inline void w32(volatile uint32_t *m, uint32_t off, uint32_t v)
{
#ifdef OS01_HOST_GIC_MMIO_TRACE
    extern void gic_host_mmio_write(volatile uint32_t *, uint32_t);
    gic_host_mmio_write(m + off / 4u, v);
#else
    m[off / 4u] = v;
#endif
#if defined(AARCH64_AP_SCHED_WAKE_TEST) || defined(AARCH64_SCHED_TICK_TEST)
/* Observe each actual EOIR write, not just a completed dispatch call.
 * In this driver offset 0x10 is written only for the CPU-interface EOI. */
    if (off == GICC_EOIR && (v & 0x3ffu) == 4u) {
        extern uint32_t gic_trace_cpu(void);
#ifdef AARCH64_AP_SCHED_WAKE_TEST
        aarch64_ap_sched_sgi_trace(gic_trace_cpu(), v, true);
#else
        aarch64_sched_tick_sgi_trace(gic_trace_cpu(), v, true);
#endif
    }
#endif
}

static inline uint32_t r32(volatile uint32_t *m, uint32_t off)
{
#ifdef OS01_HOST_GIC_MMIO_READ_TRACE
    extern uint32_t gic_host_mmio_read(volatile uint32_t *);
    return gic_host_mmio_read(m + off / 4u);
#else
    return m[off / 4u];
#endif
}

#ifdef OS01_HOST_GIC_MMIO_TRACE
extern void gic_host_mmio_write64(volatile uint64_t *, uint64_t) __attribute__((weak));
#endif
#ifdef OS01_HOST_GIC_MMIO_READ_TRACE
extern uint64_t gic_host_mmio_read64(volatile uint64_t *) __attribute__((weak));
#endif

static inline void w64(volatile uint32_t *m, uint32_t off, uint64_t v)
{
    volatile uint64_t *p = (volatile uint64_t *)((volatile uint8_t *)m + off);
#ifdef OS01_HOST_GIC_MMIO_TRACE
    if (gic_host_mmio_write64) {
        gic_host_mmio_write64(p, v);
        return;
    }
#endif
    *p = v;
}

static inline uint64_t r64(volatile uint32_t *m, uint32_t off)
{
    volatile uint64_t *p = (volatile uint64_t *)((volatile uint8_t *)m + off);
#ifdef OS01_HOST_GIC_MMIO_READ_TRACE
    if (gic_host_mmio_read64)
        return gic_host_mmio_read64(p);
#endif
    return *p;
}

/* 模块级边界（最近一次 gic_dev_init 写入；handler 表 API 无 dev 指针，
 * 用此全局裁断 intid 范围——suite_registry 期望 intid >= nr_intids 拒绝）。 */
static uint32_t g_nr_intids;

/* ── Platform seams (weak host defaults, strong production overrides) ──
 * gic.c supplies the DTB/ACPI values; hosttests supply fixtures.  Keeping
 * these out of the driver body is what lets the GICv3 discovery and
 * MPIDR/SGI1R logic compile and run unmodified on the host. */
__attribute__((weak)) int gic_platform_describe(struct gic_platform_desc *out)
{ (void)out; return -1; }
__attribute__((weak)) uint64_t gic_platform_mpidr(uint32_t cpu)
{ (void)cpu; return UINT64_MAX; }
__attribute__((weak)) uint64_t gic_platform_self_mpidr(void)
{ return UINT64_MAX; }
__attribute__((weak)) void *gic_platform_alloc(size_t bytes)
{ (void)bytes; return NULL; }
__attribute__((weak)) void gic_platform_free(void *ptr)
{ (void)ptr; }
__attribute__((weak)) uint32_t gic_platform_cntp_ppi(void)
{ return 30u; }
__attribute__((weak)) void gic_init_fatal(uint32_t cpu_id)
{ (void)cpu_id; for (;;) { } }

static void (*unexpected_cb)(uint32_t) = 0;

__attribute__((weak)) void gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs)
{
    (void)regs;
    if (unexpected_cb)
        unexpected_cb(intid);
}

__attribute__((weak)) int gicv3_lpi_init_cpu(uint32_t cpu_id)
{
    (void)cpu_id;
    return 0;
}

__attribute__((weak)) int gicv3_its_init_cpu(uint32_t cpu_id)
{
    (void)cpu_id;
    return 0;
}

#ifdef OS01_HOST_TEST
__attribute__((weak)) uint64_t gicv3_host_icc_read(enum gicv3_icc_reg reg)
{
    switch (reg) {
    case GICV3_ICC_SRE_EL1:  return 1ULL;
    case GICV3_ICC_PMR_EL1:  return 0xffULL;
    case GICV3_ICC_IAR1_EL1: return GIC_INTID_SPURIOUS;
    default:                 return 0ULL;
    }
}

__attribute__((weak)) void gicv3_host_icc_write(enum gicv3_icc_reg reg, uint64_t value)
{
    (void)reg;
    (void)value;
}
#endif

static inline uint64_t gicv3_icc_read(enum gicv3_icc_reg reg)
{
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    uint64_t v = 0;
    switch (reg) {
    case GICV3_ICC_SRE_EL1:
        __asm__ __volatile__("mrs %0, S3_0_C12_C12_5" : "=r"(v));
        return v;
    case GICV3_ICC_CTLR_EL1:
        __asm__ __volatile__("mrs %0, S3_0_C12_C12_4" : "=r"(v));
        return v;
    case GICV3_ICC_PMR_EL1:
        __asm__ __volatile__("mrs %0, S3_0_C4_C6_0" : "=r"(v));
        return v;
    case GICV3_ICC_BPR1_EL1:
        __asm__ __volatile__("mrs %0, S3_0_C12_C12_3" : "=r"(v));
        return v;
    case GICV3_ICC_IGRPEN1_EL1:
        __asm__ __volatile__("mrs %0, S3_0_C12_C12_7" : "=r"(v));
        return v;
    case GICV3_ICC_IAR1_EL1:
        __asm__ __volatile__("mrs %0, S3_0_C12_C12_0" : "=r"(v));
        return v;
    default:
        return 0;
    }
#elif defined(OS01_HOST_TEST)
    return gicv3_host_icc_read(reg);
#else
    (void)reg;
    return 0;
#endif
}

static inline void gicv3_icc_write(enum gicv3_icc_reg reg, uint64_t v)
{
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    switch (reg) {
    case GICV3_ICC_SRE_EL1:
        __asm__ __volatile__("msr S3_0_C12_C12_5, %0\n\tisb" :: "r"(v) : "memory");
        break;
    case GICV3_ICC_CTLR_EL1:
        __asm__ __volatile__("msr S3_0_C12_C12_4, %0\n\tisb" :: "r"(v) : "memory");
        break;
    case GICV3_ICC_PMR_EL1:
        __asm__ __volatile__("msr S3_0_C4_C6_0, %0\n\tisb" :: "r"(v) : "memory");
        break;
    case GICV3_ICC_BPR1_EL1:
        __asm__ __volatile__("msr S3_0_C12_C12_3, %0\n\tisb" :: "r"(v) : "memory");
        break;
    case GICV3_ICC_IGRPEN1_EL1:
        __asm__ __volatile__("msr S3_0_C12_C12_7, %0\n\tisb" :: "r"(v) : "memory");
        break;
    case GICV3_ICC_EOIR1_EL1:
        __asm__ __volatile__("msr S3_0_C12_C12_1, %0\n\tisb" :: "r"(v) : "memory");
        break;
    default:
        break;
    }
#elif defined(OS01_HOST_TEST)
    gicv3_host_icc_write(reg, v);
#else
    (void)reg;
    (void)v;
#endif
}

static int gicv3_wait_rwp_mask(volatile uint32_t *base, uint32_t ctlr_off,
                               uint32_t rwp_mask)
{
    for (uint32_t i = 0; i < GIC_RWP_POLL_LIMIT; ++i) {
        if ((r32(base, ctlr_off) & rwp_mask) == 0u)
            return 0;
    }
    return -ETIMEDOUT;
}

static inline int gicd_wait_rwp(volatile uint32_t *gicd)
{
    return gicv3_wait_rwp_mask(gicd, GICD_CTLR, GICD_CTLR_RWP);
}

static inline int gicr_wait_rwp(volatile uint32_t *rd)
{
    return gicv3_wait_rwp_mask(rd, GICR_CTLR, GICR_CTLR_RWP);
}

/* ── Prepared topology state (spec §3.4.3) ─────────────────────────── */
static struct gic_dev *g_active_dev;         /* last gic_dev_init* target */
static bool     g_prepared;
static bool     g_prepared_v3;
static uint32_t g_prepared_cpus;
static uint64_t *g_cpu_mpidr;               /* [g_prepared_cpus] */
static volatile uint32_t **g_cpu_redist;    /* [g_prepared_cpus], v3 only */
static struct gicv3_redist_info *g_cpu_redist_info; /* [g_prepared_cpus], v3 only */
static volatile uint32_t *g_trace_iar;      /* dynamic per-CPU IAR evidence */
static uint32_t g_trace_cpus;

/* wrappers inject these (R2-6 / full-MPIDR send); declared before the
 * early v3 paths that need to resolve this PE's logical CPU. */
static uint32_t (*cpu_index_fn)(void);
static uint64_t (*mpidr_lookup_fn)(uint32_t);
static uint8_t (*v2_target_byte_fn)(uint32_t);

static inline uint32_t gic_current_cpu_id(void)
{
    return cpu_index_fn ? cpu_index_fn() : 0u;
}

/* gic_send_sgi_mask() writer seam: target builds emit ICC_SGI1R_EL1; the
 * host injects a capture callback. */
static void (*sgi1r_writer_fn)(uint64_t value);
void gic_driver_set_sgi1r_writer(void (*fn)(uint64_t value))
{ sgi1r_writer_fn = fn; }

static void gic_targets_release(void)
{
    if (g_cpu_mpidr) { gic_platform_free(g_cpu_mpidr); g_cpu_mpidr = NULL; }
    if (g_cpu_redist) { gic_platform_free(g_cpu_redist); g_cpu_redist = NULL; }
    if (g_cpu_redist_info) { gic_platform_free(g_cpu_redist_info); g_cpu_redist_info = NULL; }
    if (g_trace_iar) { gic_platform_free((void *)g_trace_iar); g_trace_iar = NULL; }
    g_prepared = false;
    g_prepared_v3 = false;
    g_prepared_cpus = 0;
    g_trace_cpus = 0;
}

/* MPIDR affinity bytes squashed into the 32-bit GICR_TYPER/GICD_IROUTER
 * affinity layout (Aff3[31:24] Aff2[23:16] Aff1[15:8] Aff0[7:0]). */
static uint32_t mpidr_aff32(uint64_t mpidr)
{
    return (uint32_t)(((mpidr >> 8) & UINT64_C(0xff000000)) |
                      (mpidr & UINT64_C(0x00ffffff)));
}

bool gicv3_mpidr_target_valid(uint64_t mpidr)
{
    return (mpidr & UINT64_C(0xff)) < 16u;   /* ICC_SGI1R TargetList is Aff0 0..15 */
}

uint64_t gicv3_sgi1r_encode_list(uint32_t sgi, uint64_t cluster_mpidr,
                                 uint16_t target_list)
{
    uint64_t aff3 = (cluster_mpidr >> 32) & UINT64_C(0xff);
    uint64_t aff2 = (cluster_mpidr >> 16) & UINT64_C(0xff);
    uint64_t aff1 = (cluster_mpidr >> 8) & UINT64_C(0xff);
    return (aff3 << 48) | (aff2 << 32) | ((uint64_t)(sgi & 0xfu) << 24) |
           (aff1 << 16) | (uint64_t)target_list;
}

uint64_t gicv3_sgi1r_encode(uint32_t sgi, uint64_t mpidr)
{
    uint64_t aff0 = mpidr & UINT64_C(0xff);
    uint16_t list = (aff0 < 16u) ? (uint16_t)(1u << aff0) : 0u;
    return gicv3_sgi1r_encode_list(sgi, mpidr, list);
}

uint64_t gicv3_gicd_irouter_encode(uint64_t mpidr)
{
    return (((mpidr >> 32) & UINT64_C(0xff)) << 32) |
           (mpidr & UINT64_C(0x00ffffff));
}

static void gicv3_emit_sgi1r(uint64_t value)
{
    if (sgi1r_writer_fn) {
        sgi1r_writer_fn(value);
        return;
    }
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("dsb ishst\n\tmsr S3_0_C12_C11_5, %0\n\tisb"
                         :: "r"(value) : "memory");
#else
    (void)value;
#endif
}

/* Fail gic_prepare_targets(): drop the in-flight allocation set.  The
 * globals are still unpublished here, so only the caller-owned buffers
 * need releasing. */
static int gic_prepare_abort(uint64_t *mpidrs, volatile uint32_t **redist,
                             struct gicv3_redist_info *rinfo,
                             volatile uint32_t *trace)
{
    gic_targets_release();
    gic_platform_free(mpidrs);
    gic_platform_free(redist);
    gic_platform_free(rinfo);
    gic_platform_free((void *)trace);
    return -1;
}

static volatile uint32_t *gicv3_redist_for(uint32_t cpu)
{
    if (!g_prepared || !g_prepared_v3 || cpu >= g_prepared_cpus || !g_cpu_redist)
        return NULL;
    return g_cpu_redist[cpu];
}

int gicv3_get_redist_info(uint32_t cpu, struct gicv3_redist_info *out)
{
    if (!out || !g_prepared || !g_prepared_v3 ||
        cpu >= g_prepared_cpus || !g_cpu_redist_info ||
        !g_cpu_redist_info[cpu].valid)
        return -ENOENT;
    *out = g_cpu_redist_info[cpu];
    return 0;
}

/* GICv3 banked SGI/PPI configuration in one redistributor's SGI frame. */
static int gicv3_banked_config(struct gic_dev *dev, volatile uint32_t *rd,
                               uint32_t intid, bool enable, uint8_t prio)
{
    (void)dev;
    if (!rd || intid >= 32u) return -1;
    volatile uint32_t *sgi = rd + (GICR_SGI_OFF / 4u);
    uint32_t pr_off = GICR_IPRIORITYR + (intid / 4u) * 4u;
    uint32_t shift = (intid % 4u) * 8u;
    w32(sgi, GICR_IGROUPR0, r32(sgi, GICR_IGROUPR0) | (1u << intid));
    w32(sgi, pr_off, (r32(sgi, pr_off) & ~(0xffu << shift)) |
                     ((uint32_t)prio << shift));
    /* ISENABLER is write-1-to-set: OR in the readback so the mock/logic
     * view accumulates instead of replacing earlier enables. */
    if (enable) {
        w32(sgi, GICR_ISENABLER0, r32(sgi, GICR_ISENABLER0) | (1u << intid));
    } else {
        w32(sgi, GICR_ICENABLER0, 1u << intid);
        if (gicr_wait_rwp(rd) != 0)
            return -ETIMEDOUT;
    }
    return 0;
}

static void gic_sync_barrier(void)
{
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    __asm__ __volatile__("dsb sy\n\tisb" ::: "memory");
#endif
}

static int gicv3_cpu_enable_rd(volatile uint32_t *rd)
{
    if (!rd) return -1;
    /* 1. Wake Redistributor: clear ProcessorSleep (bit 1), wait ChildrenAsleep (bit 2). */
    uint32_t waker = r32(rd, GICR_WAKER);
    w32(rd, GICR_WAKER, waker & ~(1u << 1));
    bool awake = false;
    for (uint32_t i = 0; i < GIC_RWP_POLL_LIMIT; ++i) {
        if ((r32(rd, GICR_WAKER) & (1u << 2)) == 0u) {
            awake = true;
            break;
        }
    }
    if (!awake)
        return -ETIMEDOUT;

    /* 2. Clean & initialize SGI/PPI banked state in GICR_SGI_BASE. */
    volatile uint32_t *sgi = rd + (GICR_SGI_OFF / 4u);
    w32(sgi, GICR_ICENABLER0, 0xffffffffu);
    w32(sgi, GICR_ICACTIVER0, 0xffffffffu);
    w32(sgi, GICR_ICPENDR0, 0xffffffffu);
    if (gicr_wait_rwp(rd) != 0)
        return -ETIMEDOUT;

    w32(sgi, GICR_IGROUPR0, 0xffffffffu);
    w32(sgi, GICR_IGRPMODR0, 0u);
    for (uint32_t w = 0; w < 8u; ++w)
        w32(sgi, GICR_IPRIORITYR + w * 4u, 0xA0A0A0A0u);

    /* 3. Enable & verify System Register Interface (ICC_SRE_EL1). */
    uint64_t sre = gicv3_icc_read(GICV3_ICC_SRE_EL1);
    sre |= 1ULL;
    gicv3_icc_write(GICV3_ICC_SRE_EL1, sre);
    if ((gicv3_icc_read(GICV3_ICC_SRE_EL1) & 1ULL) == 0ULL)
        return -EIO;

    /* 4. Explicitly set ICC_CTLR_EL1 = 0 (EOImode=0, CBPR=0). */
    gicv3_icc_write(GICV3_ICC_CTLR_EL1, 0ULL);

    /* 5. Set ICC_PMR_EL1 = 0xff and verify readback != 0. */
    gicv3_icc_write(GICV3_ICC_PMR_EL1, 0xffULL);
    if ((gicv3_icc_read(GICV3_ICC_PMR_EL1) & 0xffULL) == 0ULL)
        return -EIO;

    /* 6. Set ICC_BPR1_EL1 = 0 and enable Group 1 NS (ICC_IGRPEN1_EL1 = 1). */
    gicv3_icc_write(GICV3_ICC_BPR1_EL1, 0ULL);
    gicv3_icc_write(GICV3_ICC_IGRPEN1_EL1, 1ULL);
    return 0;
}

static int gicv3_route_spi(struct gic_dev *dev, uint32_t intid, uint32_t cpu)
{
    if (!dev || !dev->gicd) return -1;
    uint64_t mpidr = (g_prepared && g_cpu_mpidr && cpu < g_prepared_cpus)
        ? g_cpu_mpidr[cpu] : UINT64_MAX;
    if (mpidr == UINT64_MAX || !gicv3_mpidr_target_valid(mpidr))
        return -1;
    uint64_t router = gicv3_gicd_irouter_encode(mpidr);
    w64(dev->gicd, GICD_IROUTER + intid * 8u, router);
    return 0;
}

int gic_prepare_targets(uint32_t candidate_cpus)
{
    gic_targets_release();
    if (candidate_cpus == 0u || candidate_cpus > GIC_MAX_PREPARED_CPUS)
        return -1;

    /* Keep desc static (not on stack) to stay well under -Wframe-larger-than=512. */
    static struct gic_platform_desc desc;
    for (size_t i = 0; i < sizeof(desc); i++)
        ((uint8_t *)&desc)[i] = 0;
    if (gic_platform_describe(&desc) != 0)
        return -1;

    uint32_t fixed_stride = desc.gicr_stride;
    if (fixed_stride != 0u &&
        (fixed_stride < GICR_STRIDE_DEFAULT ||
         (fixed_stride % GICR_STRIDE_DEFAULT) != 0u))
        return -1;

    /* Per-CPU IAR evidence storage follows the admitted topology. */
    volatile uint32_t *trace =
        (volatile uint32_t *)gic_platform_alloc((size_t)candidate_cpus *
                                                sizeof(uint32_t));
    if (!trace)
        return -1;

    if (!desc.is_v3) {
        /* spec §3.4.3 point 5 / §4.1: GICv2 supports at most 8 interfaces. */
        if (candidate_cpus > 8u) {
            gic_platform_free((void *)trace);
            return -1;
        }
        g_trace_iar = trace;
        g_trace_cpus = candidate_cpus;
        g_prepared_cpus = candidate_cpus;
        g_prepared_v3 = false;
        g_prepared = true;
        return 0;
    }

    if (desc.gicr_region_count == 0u ||
        desc.gicr_region_count > GIC_PLATFORM_MAX_REDIST_REGIONS) {
        gic_platform_free((void *)trace);
        return -1;
    }

    uint64_t *mpidrs = (uint64_t *)gic_platform_alloc((size_t)candidate_cpus *
                                                      sizeof(uint64_t));
    volatile uint32_t **redist =
        (volatile uint32_t **)gic_platform_alloc((size_t)candidate_cpus *
                                                 sizeof(*redist));
    struct gicv3_redist_info *rinfo =
        (struct gicv3_redist_info *)gic_platform_alloc((size_t)candidate_cpus *
                                                       sizeof(*rinfo));
    if (!mpidrs || !redist || !rinfo)
        return gic_prepare_abort(mpidrs, redist, rinfo, trace);
    for (uint32_t cpu = 0; cpu < candidate_cpus; cpu++) {
        uint64_t m = gic_platform_mpidr(cpu);
        if (m == UINT64_MAX)
            return gic_prepare_abort(mpidrs, redist, rinfo, trace);
        m &= GIC_MPIDR_AFFINITY_MASK;
        if (!gicv3_mpidr_target_valid(m))
            return gic_prepare_abort(mpidrs, redist, rinfo, trace);
        for (uint32_t prev = 0; prev < cpu; prev++) {
            if (mpidrs[prev] == m)
                return gic_prepare_abort(mpidrs, redist, rinfo, trace);
        }
        mpidrs[cpu] = m;
        redist[cpu] = NULL;
        rinfo[cpu].virt_base = NULL;
        rinfo[cpu].phys_base = 0;
        rinfo[cpu].processor_number = 0;
        rinfo[cpu].plpis = false;
        rinfo[cpu].valid = false;
    }

    /* Enumerate every frame in every admitted region, bounded by the
     * region size and GICR_TYPER.Last (or single frame for ACPI 0x0B
     * from_gicc entries).  Dynamic VLPIS stride handles GICv3 (128 KiB)
     * and GICv4 (256 KiB) frames when gicr_stride == 0. */
    uint32_t assigned = 0;
    uint32_t total_frames = 0;
    for (uint32_t r = 0; r < desc.gicr_region_count; r++) {
        uint64_t base = desc.gicr_region[r].base;
        uint64_t phys_base = desc.gicr_region[r].phys_base;
        uint64_t size = desc.gicr_region[r].size;
        bool from_gicc = desc.gicr_region[r].from_gicc;
        uint32_t min_size = fixed_stride ? fixed_stride : GICR_STRIDE_DEFAULT;
        if (base == 0u || size < min_size)
            return gic_prepare_abort(mpidrs, redist, rinfo, trace);

        bool saw_last = false;
        uint64_t offset = 0;
        while (offset + GICR_STRIDE_DEFAULT <= size) {
            if (total_frames >= GIC_MAX_REDIST_FRAMES)
                return gic_prepare_abort(mpidrs, redist, rinfo, trace);
            volatile uint32_t *rd =
                (volatile uint32_t *)(uintptr_t)(base + offset);
            uint64_t typer = r64(rd, GICR_TYPER);
            uint32_t typer_hi = (uint32_t)(typer >> 32);
            uint32_t frame_stride = fixed_stride
                ? fixed_stride
                : ((typer & GICR_TYPER_VLPIS) ? GICR_STRIDE_V4 : GICR_STRIDE_DEFAULT);
            if (!from_gicc && (frame_stride > size || offset > size - frame_stride))
                return gic_prepare_abort(mpidrs, redist, rinfo, trace);
            total_frames++;

            for (uint32_t cpu = 0; cpu < candidate_cpus; cpu++) {
                if (mpidr_aff32(mpidrs[cpu]) != typer_hi)
                    continue;
                if (redist[cpu] != NULL)     /* duplicate frame affinity */
                    return gic_prepare_abort(mpidrs, redist, rinfo, trace);
                redist[cpu] = rd;
                rinfo[cpu].virt_base = rd;
                rinfo[cpu].phys_base = (phys_base != 0u) ? (phys_base + offset)
                                                         : (base + offset);
                rinfo[cpu].processor_number = (uint32_t)((typer >> 8) & 0xffffu);
                rinfo[cpu].plpis = (typer & GICR_TYPER_PLPIS) != 0u;
                rinfo[cpu].valid = true;
                assigned++;
                break;
            }
            if (from_gicc) {
                saw_last = true;
                break;
            }
            if ((typer & GICR_TYPER_LAST) != 0u) {
                saw_last = true;
                break;
            }
            offset += frame_stride;
        }
        if (!saw_last)
            return gic_prepare_abort(mpidrs, redist, rinfo, trace);
    }
    if (assigned != candidate_cpus)          /* missing redistributor */
        return gic_prepare_abort(mpidrs, redist, rinfo, trace);

    g_cpu_mpidr = mpidrs;
    g_cpu_redist = redist;
    g_cpu_redist_info = rinfo;
    g_trace_iar = trace;
    g_trace_cpus = candidate_cpus;
    g_prepared_cpus = candidate_cpus;
    g_prepared_v3 = true;
    g_prepared = true;
    return 0;
}

bool gic_targets_prepared(void)
{
    return g_prepared;
}

void gic_cpu_init_for(uint32_t cpu_id)
{
    struct gic_dev *dev = g_active_dev;
    if (!dev) {
        gic_init_fatal(cpu_id);
        return;
    }
    if (dev->is_v3) {
        volatile uint32_t *rd = gicv3_redist_for(cpu_id);
        if (!rd || gicv3_cpu_enable_rd(rd) != 0) {
            gic_init_fatal(cpu_id);
            return;
        }
        for (uint32_t intid = 0; intid <= 5u; intid++)
            (void)gicv3_banked_config(dev, rd, intid, true, 0x00);
        (void)gicv3_banked_config(dev, rd, gic_platform_cntp_ppi(), true, 0x00);
        gic_sync_barrier();
        /* Per-CPU LPI & ITS collection init (no-op for CPU 0 before gicv3_lpi_init;
         * APs enable LPIs and issue MAPC+INVALL+SYNC once awakened). */
        (void)gicv3_lpi_init_cpu(cpu_id);
        (void)gicv3_its_init_cpu(cpu_id);
        return;
    }
    if (gic_dev_cpu_enable(dev) != 0) {
        gic_init_fatal(cpu_id);
        return;
    }
    for (uint32_t intid = 0; intid <= 5u; intid++)
        (void)gic_irq_config(dev, intid, true, 0x00, 0x00);
    (void)gic_irq_config(dev, gic_platform_cntp_ppi(), true, 0x00, 0x00);
    gic_sync_barrier();
}

void gic_send_sgi_cpu(struct gic_dev *dev, uint32_t sgi, uint32_t cpu)
{
    if (!dev) return;
    if (!dev->is_v3) {
        if (cpu < 8u)
            gic_send_sgi(dev, sgi, (uint8_t)(1u << cpu), GICD_SGIR_FILTER_LIST);
        return;
    }
    if (!g_prepared || !g_prepared_v3 || !g_cpu_mpidr || cpu >= g_prepared_cpus)
        return;
    uint64_t mpidr = g_cpu_mpidr[cpu];
    if (gicv3_mpidr_target_valid(mpidr))
        gicv3_emit_sgi1r(gicv3_sgi1r_encode(sgi, mpidr));
}

void gic_send_sgi_mask(struct gic_dev *dev, uint32_t sgi,
                       const cpumask_t *targets, uint8_t filter)
{
    if (!dev) return;
    if (!dev->is_v3) {
        if (!targets || !targets->bits) return;
        uint8_t byte = 0;
        for (uint32_t cpu = 0; cpu < 8u; cpu++) {
            if (cpumask_test(cpu, targets)) {
                byte |= v2_target_byte_fn ? v2_target_byte_fn(cpu)
                                          : (uint8_t)(1u << cpu);
            }
        }
        if (byte != 0u)
            gic_send_sgi(dev, sgi, byte, filter);
        return;
    }

    if (filter == GICD_SGIR_FILTER_OTHERS) {
        gicv3_emit_sgi1r((UINT64_C(1) << 40) |
                         ((uint64_t)(sgi & 0xfu) << 24));
        return;
    }
    if (filter == GICD_SGIR_FILTER_SELF) {
        uint64_t mpidr = gic_platform_self_mpidr();
        if (mpidr != UINT64_MAX && gicv3_mpidr_target_valid(mpidr))
            gicv3_emit_sgi1r(gicv3_sgi1r_encode(sgi, mpidr));
        return;
    }
    if (!targets || !targets->bits || !g_prepared || !g_prepared_v3)
        return;

    /* Coalesce consecutive CPUs sharing the same (Aff3, Aff2, Aff1) cluster
     * into one ICC_SGI1R_EL1 TargetList[15:0] write. */
    bool have_cluster = false;
    uint64_t cur_cluster = 0;
    uint16_t cur_list = 0;
    uint32_t cpu = cpumask_first(targets);
    while (cpu < g_prepared_cpus && cpu < num_cpus) {
        uint64_t mpidr = g_cpu_mpidr[cpu];
        if (gicv3_mpidr_target_valid(mpidr)) {
            uint64_t cluster = mpidr & ~UINT64_C(0xff);
            uint16_t bit = (uint16_t)(1u << (mpidr & 0xfu));
            if (have_cluster && cluster == cur_cluster) {
                cur_list |= bit;
            } else {
                if (have_cluster && cur_list != 0u)
                    gicv3_emit_sgi1r(gicv3_sgi1r_encode_list(sgi, cur_cluster, cur_list));
                cur_cluster = cluster;
                cur_list = bit;
                have_cluster = true;
            }
        }
        uint32_t next = cpumask_next(cpu, targets);
        if (next <= cpu) break;              /* exhausted / no progress */
        cpu = next;
    }
    if (have_cluster && cur_list != 0u)
        gicv3_emit_sgi1r(gicv3_sgi1r_encode_list(sgi, cur_cluster, cur_list));
}

uint32_t gic_driver_trace_capacity(void)
{
    return g_trace_cpus;
}

int gic_dev_init(struct gic_dev *dev, volatile uint32_t *gicd, volatile uint32_t *gicc)
{
    if (!dev || !gicd || !gicc) return -1;
    dev->gicd = gicd; dev->gicc = gicc; dev->gicr = 0;
    dev->is_v3 = false; dev->dbg_last_iar = 0;
    dev->lpi_id_bits = 0; dev->lpis_supported = false;
    dev->rss_supported = false; dev->arch_rev = 2u;
    if (r32(gicd, GICD_IIDR) == 0) return -1;         /* 镜像 gic.c:30-33 的门 */
    uint32_t typer = r32(gicd, GICD_TYPER);
    uint32_t lines = (typer & 0x1fu) + 1u;
    dev->nr_intids = lines * 32u;
    if (dev->nr_intids > GIC_HANDLER_MAX) dev->nr_intids = GIC_HANDLER_MAX;
    dev->security_extn = ((typer >> 10) & 1u) != 0u;
    dev->nr_cpu_interfaces = (uint8_t)(((typer >> 5) & 7u) + 1u);
    g_nr_intids = dev->nr_intids;                     /* 同步给 handler 表 */
    g_active_dev = dev;
    return 0;
}

int gic_dev_init_v3(struct gic_dev *dev, volatile uint32_t *gicd, volatile uint32_t *gicr)
{
    if (!dev || !gicd || !gicr) return -1;
    dev->gicd = gicd; dev->gicc = 0; dev->gicr = gicr;
    dev->is_v3 = true; dev->dbg_last_iar = 0;
    if (r32(gicd, GICD_IIDR) == 0) return -1;

    uint8_t arch_rev = (uint8_t)((r32(gicd, GICD_PIDR2) >> 4) & 0xfu);
    if (arch_rev != 3u && arch_rev != 4u)
        return -ENODEV;
    dev->arch_rev = arch_rev;

    uint32_t typer = r32(gicd, GICD_TYPER);
    uint32_t lines = (typer & 0x1fu) + 1u;
    dev->nr_intids = lines * 32u;
    if (dev->nr_intids > GIC_HANDLER_MAX) dev->nr_intids = GIC_HANDLER_MAX;
    dev->security_extn = ((typer >> 10) & 1u) != 0u;
    dev->lpis_supported = ((typer >> 17) & 1u) != 0u;
    dev->lpi_id_bits = dev->lpis_supported ? (((typer >> 19) & 0x1fu) + 1u) : 0u;
    dev->rss_supported = ((typer >> 26) & 1u) != 0u;
    dev->nr_cpu_interfaces = 8u;
    g_nr_intids = dev->nr_intids;
    g_active_dev = dev;
    return 0;
}

/* The former fixed 64-frame gicr_find_self() scan is gone: the complete
 * redistributor enumeration happens once in gic_prepare_targets(), and
 * every CPU enable/SGI-PPI path indexes that per-logical-CPU mapping. */

int gic_dev_dist_enable_checked(struct gic_dev *dev)
{
    if (!dev || !dev->gicd) return -EINVAL;
    if (!dev->is_v3) {
        w32(dev->gicd, GICD_CTLR, 1u);
        return 0;
    }

    volatile uint32_t *gicd = dev->gicd;
    /* Preserve DS (bit 6) and set ARE_NS (bit 4) while keeping EnableGrp1NS=0. */
    uint32_t base_ctlr = (r32(gicd, GICD_CTLR) & GICD_CTLR_DS) | GICD_CTLR_ARE_NS;
    w32(gicd, GICD_CTLR, base_ctlr);
    if (gicd_wait_rwp(gicd) != 0)
        return -ETIMEDOUT;

    /* Clean-initialize all SPIs (32 .. nr_intids - 1).
     * Note: When DS=0 in Non-Secure EL1, IGROUPR/IGRPMODR are RAZ/WI; writing
     * them handles DS=1 platforms cleanly while remaining harmless on DS=0. */
    uint32_t nr_words = (dev->nr_intids + 31u) / 32u;
    for (uint32_t w = 1u; w < nr_words; ++w) {
        w32(gicd, GICD_ICENABLER + w * 4u, 0xffffffffu);
        w32(gicd, GICD_ICACTIVER + w * 4u, 0xffffffffu);
        w32(gicd, GICD_IGROUPR + w * 4u, 0xffffffffu);
        w32(gicd, GICD_IGRPMODR + w * 4u, 0x00000000u);
    }

    uint32_t prio_words = (dev->nr_intids + 3u) / 4u;
    for (uint32_t w = 8u; w < prio_words; ++w)
        w32(gicd, GICD_IPRIORITYR + w * 4u, 0xA0A0A0A0u);

    uint32_t cfg_words = (dev->nr_intids + 15u) / 16u;
    for (uint32_t w = 2u; w < cfg_words; ++w)
        w32(gicd, GICD_ICFGR + w * 4u, 0u);

    if (g_prepared && g_prepared_v3 && g_cpu_mpidr && g_prepared_cpus > 0u) {
        uint64_t bsp_route = gicv3_gicd_irouter_encode(g_cpu_mpidr[0]);
        for (uint32_t intid = GIC_INTID_SPI_FIRST; intid < dev->nr_intids; ++intid)
            w64(gicd, GICD_IROUTER + intid * 8u, bsp_route);
    }

    if (gicd_wait_rwp(gicd) != 0)
        return -ETIMEDOUT;

    w32(gicd, GICD_CTLR, base_ctlr | GICD_CTLR_ENABLE_GRP1_NS);
    return gicd_wait_rwp(gicd);
}

void gic_dev_dist_enable(struct gic_dev *dev)
{
    (void)gic_dev_dist_enable_checked(dev);
}

void gic_dev_dist_disable(struct gic_dev *dev)
{
    if (!dev || !dev->gicd) return;
    if (dev->is_v3) {
        /* Preserve DS (bit 6) and ARE_NS (bit 4); clear EnableGrp1NS (bit 1). */
        uint32_t ctlr = r32(dev->gicd, GICD_CTLR);
        ctlr &= ~GICD_CTLR_ENABLE_GRP1_NS;
        ctlr |= GICD_CTLR_ARE_NS;
        w32(dev->gicd, GICD_CTLR, ctlr);
        (void)gicd_wait_rwp(dev->gicd);
        return;
    }
    w32(dev->gicd, GICD_CTLR, 0u);
}

enum gic_irq_type gic_irq_type(uint32_t intid)
{
    if (intid <= 15u)  return GIC_IRQ_SGI;
    if (intid <= 31u)  return GIC_IRQ_PPI;
    if (intid <= GIC_INTID_SPI_LAST) return GIC_IRQ_SPI;
    return GIC_IRQ_INVALID;
}

static int intid_ok(const struct gic_dev *dev, uint32_t intid)
{
    return gic_irq_type(intid) != GIC_IRQ_INVALID && intid < dev->nr_intids;
}

static int gicv3_spi_config(struct gic_dev *dev, uint32_t intid, bool enable,
                            uint8_t prio, uint32_t cpu)
{
    volatile uint32_t *g = dev->gicd;
    uint32_t grp_off = GICD_IGROUPR + (intid / 32u) * 4u;
    uint32_t bit = 1u << (intid % 32u);
    uint32_t pr_off = GICD_IPRIORITYR + (intid / 4u) * 4u;
    uint32_t shift = (intid % 4u) * 8u;
    if (enable) {
        /* Affinity routing first: GICD_IROUTER is programmed from the full
         * MPIDR before anything else, so a routing failure leaves the SPI
         * without group/priority writes and without an enable (spec §3.4.3
         * point 4). */
        if (gicv3_route_spi(dev, intid, cpu) != 0)
            return -1;
    }
    w32(g, grp_off, r32(g, grp_off) | bit);
    w32(g, pr_off, (r32(g, pr_off) & ~(0xffu << shift)) |
                   ((uint32_t)prio << shift));
    if (enable) w32(g, GICD_ISENABLER + (intid / 32u) * 4u, bit);
    else        w32(g, GICD_ICENABLER + (intid / 32u) * 4u, bit);
    return 0;
}

int gic_irq_config_cpu(struct gic_dev *dev, uint32_t intid, bool enable,
                       uint8_t prio, uint32_t cpu)
{
    if (!dev || !intid_ok(dev, intid)) return -1;
    if (!dev->is_v3) {
        /* GICv2 keeps the controller-level target-byte translation. */
        if (cpu >= 8u) return -1;
        return gic_irq_config(dev, intid, enable, prio, (uint8_t)(1u << cpu));
    }
    if (intid < 32u) {
        volatile uint32_t *rd = gicv3_redist_for(cpu);
        if (!rd) return -1;
        return gicv3_banked_config(dev, rd, intid, enable, prio);
    }
    return gicv3_spi_config(dev, intid, enable, prio, cpu);
}

int gic_irq_config(struct gic_dev *dev, uint32_t intid, bool enable,
                   uint8_t prio, uint8_t targets)
{
    if (!dev || !intid_ok(dev, intid)) return -1;
    if (dev->is_v3) {
        if (intid < 32u) {
            uint32_t cpu = cpu_index_fn ? cpu_index_fn() : UINT32_MAX;
            return gic_irq_config_cpu(dev, intid, enable, prio, cpu);
        }
        if (!enable)
            return gicv3_spi_config(dev, intid, false, prio, 0u);
        if (targets == 0u)
            return -1;
        uint32_t cpu = (uint32_t)__builtin_ctz((unsigned int)targets);
        return gicv3_spi_config(dev, intid, true, prio, cpu);
    }
    volatile uint32_t *g = dev->gicd;
    /* 无 Security Extensions 时配置 Group 0；有 Security Extensions 时
     * Non-secure EL1 由固件提供 Group 1，跳过 IGROUPR 访问。 */
    if (!dev->security_extn) {
        uint32_t grp_off = GICD_IGROUPR + (intid / 32u) * 4u;
        w32(g, grp_off, r32(g, grp_off) & ~(1u << (intid % 32u)));
    }
    /* 优先级字节（SGI/PPI 的 banked 域同样可写） */
    uint32_t pr_off = GICD_IPRIORITYR + (intid / 4u) * 4u;
    uint32_t shift = (intid % 4u) * 8u;
    w32(g, pr_off, (r32(g, pr_off) & ~(0xffu << shift)) | ((uint32_t)prio << shift));
    /* SPI 路由；SGI/PPI 的 ITARGETSR 只读 banked, 不写。
     * R1-2: SPI 递送先决条件 = enable(ITARGETSR 后的 ISENABLER) + route。 */
    if (gic_irq_type(intid) == GIC_IRQ_SPI) {
        uint32_t tg_off = GICD_ITARGETSR + (intid / 4u) * 4u;
        w32(g, tg_off, (r32(g, tg_off) & ~(0xffu << shift))
                       | ((uint32_t)targets << shift));
    }
    if (enable) w32(g, GICD_ISENABLER + (intid / 32u) * 4u, 1u << (intid % 32u));
    else        w32(g, GICD_ICENABLER + (intid / 32u) * 4u, 1u << (intid % 32u));
    return 0;
}

int gic_irq_enable(struct gic_dev *dev, uint32_t intid)
{
    if (dev && dev->is_v3) {
        uint32_t cpu = (intid < 32u) ? gic_current_cpu_id() : 0u;
        return gic_irq_config_cpu(dev, intid, true, 0x00, cpu);
    }
    return gic_irq_config(dev, intid, true, 0x00, 0x01);
}

int gic_irq_disable(struct gic_dev *dev, uint32_t intid)
{
    if (!dev || !intid_ok(dev, intid)) return -1;
    if (dev->is_v3 && intid < 32u) {
        volatile uint32_t *rd = gicv3_redist_for(gic_current_cpu_id());
        if (!rd) return -1;
        volatile uint32_t *sgi = rd + (GICR_SGI_OFF / 4u);
        w32(sgi, GICR_ICENABLER0, 1u << intid);
        return gicr_wait_rwp(rd);
    }
    w32(dev->gicd, GICD_ICENABLER + (intid / 32u) * 4u, 1u << (intid % 32u));
    return 0;
}

int gic_spi_get_state(struct gic_dev *dev, uint32_t intid, struct gic_spi_state *out)
{
    if (!dev || !out || !dev->gicd ||
        gic_irq_type(intid) != GIC_IRQ_SPI || intid >= dev->nr_intids)
        return -1;
    volatile uint32_t *g = dev->gicd;
    uint32_t bit = 1u << (intid % 32u);
    uint32_t word_off = (intid / 32u) * 4u;
    uint32_t byte_off = (intid / 4u) * 4u;
    uint32_t shift = (intid % 4u) * 8u;
    uint32_t cfg_off = GICD_ICFGR + (intid / 16u) * 4u;
    uint32_t cfg_bit = 1u << (((intid % 16u) * 2u) + 1u);

    /* enable / active / pending / edge / priority / group come from the same
     * distributor words on GICv2 and GICv3. */
    out->enable = (r32(g, GICD_ISENABLER + word_off) & bit) != 0u;
    out->active = (r32(g, GICD_ISACTIVER + word_off) & bit) != 0u;
    out->pending = (r32(g, GICD_ISPENDR + word_off) & bit) != 0u;
    out->edge = (r32(g, cfg_off) & cfg_bit) != 0u;
    out->priority = (uint8_t)((r32(g, GICD_IPRIORITYR + byte_off) >> shift) & 0xffu);
    out->group = (uint8_t)((r32(g, GICD_IGROUPR + word_off) & bit) != 0u ? 1u : 0u);
    if (dev->is_v3) {
        out->target = 0u;
        out->group_writable = false;
        out->irouter = r64(g, GICD_IROUTER + intid * 8u);
        out->has_irouter = true;
    } else {
        out->target = (uint8_t)((r32(g, GICD_ITARGETSR + byte_off) >> shift) & 0xffu);
        out->group_writable = !dev->security_extn;
        out->irouter = 0u;
        out->has_irouter = false;
    }
    return 0;
}

int gic_spi_set_edge(struct gic_dev *dev, uint32_t intid, bool edge)
{
    /* ICFGR and ISENABLER exist with the same layout on GICv2 and GICv3. */
    if (!dev || !dev->gicd ||
        gic_irq_type(intid) != GIC_IRQ_SPI || intid >= dev->nr_intids)
        return -1;
    volatile uint32_t *g = dev->gicd;
    uint32_t bit = 1u << (intid % 32u);
    uint32_t word_off = (intid / 32u) * 4u;
    if ((r32(g, GICD_ISENABLER + word_off) & bit) != 0u)
        return -1; /* only modify disabled SPI */

    uint32_t cfg_off = GICD_ICFGR + (intid / 16u) * 4u;
    uint32_t cfg_bit = 1u << (((intid % 16u) * 2u) + 1u);
    uint32_t v = r32(g, cfg_off);
    if (edge) v |= cfg_bit;
    else      v &= ~cfg_bit;
    w32(g, cfg_off, v);
    uint32_t rb = r32(g, cfg_off);
    return ((rb & cfg_bit) != 0u) == edge ? 0 : -1;
}

/* Mask an SPI and confirm the mask took effect before returning.  GICv3
 * additionally waits for the distributor's RWP bit to clear, so a caller
 * that releases DMA memory afterwards knows no delivery is in flight. */
int gic_spi_disable_sync(struct gic_dev *dev, uint32_t intid)
{
    if (!dev || !dev->gicd ||
        gic_irq_type(intid) != GIC_IRQ_SPI || intid >= dev->nr_intids)
        return -EINVAL;
    uint32_t off = (intid / 32u) * 4u;
    uint32_t mask = 1u << (intid % 32u);
    w32(dev->gicd, GICD_ICENABLER + off, mask);
    for (uint32_t i = 0; i < GIC_RWP_POLL_LIMIT; i++) {
        if (dev->is_v3 && (r32(dev->gicd, GICD_CTLR) & GICD_CTLR_RWP) != 0u)
            continue;   /* distributor still writing */
        if ((r32(dev->gicd, GICD_ISENABLER + off) & mask) == 0u)
            return 0;
    }
    return -ETIMEDOUT;
}

int gic_spi_restore_state(struct gic_dev *dev, uint32_t intid,
                          const struct gic_spi_state *saved)
{
    if (!dev || !saved || !dev->gicd ||
        gic_irq_type(intid) != GIC_IRQ_SPI || intid >= dev->nr_intids)
        return -1;
    if (!gic_get_handler(intid, (uint64_t *)0))
        return -1;

    volatile uint32_t *g = dev->gicd;
    uint32_t bit = 1u << (intid % 32u);
    uint32_t word_off = (intid / 32u) * 4u;
    if ((r32(g, GICD_ISENABLER + word_off) & bit) != 0u)
        return -1;

    if (dev->is_v3 && !saved->has_irouter)
        return -1;

    if (gic_spi_set_edge(dev, intid, saved->edge) != 0)
        return -1;

    uint32_t byte_off = (intid / 4u) * 4u;
    uint32_t shift = (intid % 4u) * 8u;
    uint32_t pr_val = (r32(g, GICD_IPRIORITYR + byte_off) & ~(0xffu << shift)) |
                      ((uint32_t)saved->priority << shift);
    w32(g, GICD_IPRIORITYR + byte_off, pr_val);
    if (((r32(g, GICD_IPRIORITYR + byte_off) >> shift) & 0xffu) != saved->priority)
        return -1;

    if (dev->is_v3) {
        w64(g, GICD_IROUTER + intid * 8u, saved->irouter);
        if (r64(g, GICD_IROUTER + intid * 8u) != saved->irouter)
            return -1;
        return 0;
    }

    uint32_t tg_val = (r32(g, GICD_ITARGETSR + byte_off) & ~(0xffu << shift)) |
                      ((uint32_t)saved->target << shift);
    w32(g, GICD_ITARGETSR + byte_off, tg_val);
    if (((r32(g, GICD_ITARGETSR + byte_off) >> shift) & 0xffu) != saved->target)
        return -1;

    if (!dev->security_extn && saved->group_writable) {
        uint32_t grp_off = GICD_IGROUPR + word_off;
        uint32_t gv = r32(g, grp_off);
        if (saved->group) gv |= bit;
        else              gv &= ~bit;
        w32(g, grp_off, gv);
        uint8_t rb_grp = (uint8_t)((r32(g, grp_off) & bit) != 0u ? 1u : 0u);
        if (rb_grp != (saved->group ? 1u : 0u))
            return -1;
    }
    return 0;
}

int gic_dev_cpu_enable(struct gic_dev *dev)
{
    if (!dev) return -1;
    if (dev->is_v3) {
        uint32_t cpu = cpu_index_fn ? cpu_index_fn() : UINT32_MAX;
        return gicv3_cpu_enable_rd(gicv3_redist_for(cpu));
    }
    if (!dev->gicc) return -1;
    w32(dev->gicc, GICC_PMR, 0xffu);
    if ((r32(dev->gicc, GICC_PMR) & 0xffu) == 0u) {
        return -1;
    }
    w32(dev->gicc, GICC_CTLR, 1u);
    return 0;
}

uint8_t gic_cpu_target_mask(const struct gic_dev *dev, bool single_cpu_topology)
{
    if (!dev || !dev->gicd) return 0;
    uint8_t mask = 0;
    for (uint32_t w = 0; w < 8u; w++) {
        uint32_t word = r32(dev->gicd, GICD_ITARGETSR + w * 4u);
        for (uint32_t b = 0; b < 4u; b++) {
            uint8_t val = (uint8_t)((word >> (b * 8u)) & 0xffu);
            if (val == 0u) continue;
            if ((val & (uint8_t)(val - 1u)) != 0u) return 0;
            if (mask == 0u) {
                mask = val;
            } else if (mask != val) {
                return 0;
            }
        }
    }
    if (mask == 0u) {
        if (single_cpu_topology && dev->nr_cpu_interfaces == 1u) {
            return 1u;
        }
        return 0;
    }
    return mask;
}

/* per-CPU IAR trace (R2-6)：跨核 ack 只写本 CPU 槽——BSP 在 handler 上下文
 * 读到的必是本核最近一次 ack（同核 dispatch 串行 + IRQ masked, 无嵌套），
 * AP 的 ack 写各自槽，互不覆写。hosttest 用 mock hook 覆盖。 */
void gic_driver_set_cpu_index(uint32_t (*fn)(void))
{ cpu_index_fn = fn; }

void gic_driver_set_mpidr_lookup(uint64_t (*fn)(uint32_t cpu))
{ mpidr_lookup_fn = fn; }

void gic_driver_set_v2_target_byte(uint8_t (*fn)(uint32_t cpu))
{ v2_target_byte_fn = fn; }

uint32_t gic_driver_trace_get(uint32_t cpu)
{ return (g_trace_iar && cpu < g_trace_cpus) ? g_trace_iar[cpu] : 0u; }

uint32_t gic_ack(struct gic_dev *dev)
{
    uint32_t iar = GIC_INTID_SPURIOUS;
    if (dev->is_v3) {
        iar = (uint32_t)gicv3_icc_read(GICV3_ICC_IAR1_EL1);
    } else {
        iar = r32(dev->gicc, GICC_IAR);
    }
    dev->dbg_last_iar = iar;                /* 单槽 trace（hosttest 默认路径） */
    if (cpu_index_fn) {
        uint32_t c = cpu_index_fn();
        if (g_trace_iar && c < g_trace_cpus) g_trace_iar[c] = iar;
    }
    return iar;
}

void gic_eoi(struct gic_dev *dev, uint32_t iar)
{
    if (dev->is_v3) {
        gicv3_icc_write(GICV3_ICC_EOIR1_EL1, (uint64_t)iar);
        return;
    }
    w32(dev->gicc, GICC_EOIR, iar);         /* 完整 IAR 原样写回 — D7 修复 */
}

void gic_send_sgi(struct gic_dev *dev, uint32_t sgi, uint8_t targets, uint8_t filter)
{
    if (dev->is_v3) {
        if (filter == GICD_SGIR_FILTER_OTHERS) {
            gicv3_emit_sgi1r((UINT64_C(1) << 40) |
                             (((uint64_t)(sgi & 0xfu)) << 24));
            return;
        }
        if (filter == GICD_SGIR_FILTER_SELF) {
            uint64_t mpidr = gic_platform_self_mpidr();
            if (mpidr != UINT64_MAX && gicv3_mpidr_target_valid(mpidr))
                gicv3_emit_sgi1r(gicv3_sgi1r_encode(sgi, mpidr));
            return;
        }
        for (uint32_t cpu = 0; cpu < 8u; ++cpu) {
            if ((targets & (1u << cpu)) == 0u)
                continue;
            uint64_t mpidr;
            if (g_prepared && g_cpu_mpidr) {
                if (cpu >= g_prepared_cpus)
                    continue;
                mpidr = g_cpu_mpidr[cpu];
            } else {
                mpidr = mpidr_lookup_fn ? mpidr_lookup_fn(cpu) : (uint64_t)cpu;
            }
            if (mpidr != UINT64_MAX && gicv3_mpidr_target_valid(mpidr))
                gicv3_emit_sgi1r(gicv3_sgi1r_encode(sgi, mpidr));
        }
        return;
    }
    w32(dev->gicd, GICD_SGIR,
        ((uint32_t)(filter & 3u) << 24) | ((uint32_t)targets << 16) | (sgi & 0xfu));
}

void gic_set_pending(struct gic_dev *dev, uint32_t intid)
{
    if (!dev || !intid_ok(dev, intid)) return;
    if (dev->is_v3 && intid < 32u) {
        volatile uint32_t *rd = gicv3_redist_for(gic_current_cpu_id());
        if (!rd) return;
        volatile uint32_t *sgi = rd + (GICR_SGI_OFF / 4u);
        w32(sgi, GICR_ISPENDR0, 1u << intid);
        return;
    }
    w32(dev->gicd, GICD_ISPENDR + (intid / 32u) * 4u, 1u << (intid % 32u));
}

void gic_clear_pending(struct gic_dev *dev, uint32_t intid)
{
    if (!dev || !intid_ok(dev, intid)) return;
    if (dev->is_v3 && intid < 32u) {
        volatile uint32_t *rd = gicv3_redist_for(gic_current_cpu_id());
        if (!rd) return;
        volatile uint32_t *sgi = rd + (GICR_SGI_OFF / 4u);
        w32(sgi, GICR_ICPENDR0, 1u << intid);
        return;
    }
    w32(dev->gicd, GICD_ICPENDR + (intid / 32u) * 4u, 1u << (intid % 32u));
}

struct gic_handler_slot {
    gic_handler_fn fn;
    uint64_t param;
    const char *name;
};
static struct gic_handler_slot handlers[GIC_HANDLER_MAX];

void gic_driver_set_unexpected(void (*cb)(uint32_t intid))   /* R1-3: 定义在此 */
{ unexpected_cb = cb; }

int gic_register_handler(uint32_t intid, gic_handler_fn fn, uint64_t param,
                         const char *name)
{
    if (gic_irq_type(intid) == GIC_IRQ_INVALID ||
        intid >= GIC_HANDLER_MAX || intid >= g_nr_intids || !fn)
        return -1;
    if (handlers[intid].fn) return -2;
    handlers[intid].fn = fn; handlers[intid].param = param; handlers[intid].name = name;
    return 0;
}

int gic_unregister_handler(uint32_t intid)
{
    if (gic_irq_type(intid) == GIC_IRQ_INVALID ||
        intid >= GIC_HANDLER_MAX || intid >= g_nr_intids) return -1;
    if (!handlers[intid].fn) return -3;
    handlers[intid].fn = 0; return 0;
}

gic_handler_fn gic_get_handler(uint32_t intid, uint64_t *param_out)
{
    if (gic_irq_type(intid) == GIC_IRQ_INVALID ||
        intid >= GIC_HANDLER_MAX || intid >= g_nr_intids)
        return 0;
    if (param_out) *param_out = handlers[intid].param;
    return handlers[intid].fn;
}

void gic_dev_dispatch(struct gic_dev *dev, struct pt_regs *regs)
{
    uint32_t iar = gic_ack(dev);
    uint32_t intid = dev->is_v3 ? (iar & 0x00ffffffu) : (iar & 0x3ffu);
    if (intid >= 1020u && intid <= 1023u)
        return;                                       /* 1020-1023 绝不查表、绝不写 EOIR */
    event_trace_emit(EVENT_IRQ, intid, 2);            /* 追踪：已校验 INTID 的分派入口 */
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    aarch64_user_mig_note_irq(intid);
#endif
#if defined(AARCH64_AP_SCHED_WAKE_TEST) || defined(AARCH64_SCHED_TICK_TEST)
    if (intid == 4u) {
        extern uint32_t gic_trace_cpu(void);
#ifdef AARCH64_AP_SCHED_WAKE_TEST
        aarch64_ap_sched_sgi_trace(gic_trace_cpu(), iar, false);
#else
        aarch64_sched_tick_sgi_trace(gic_trace_cpu(), iar, false);
#endif
    }
#endif
    if (dev->is_v3 && intid >= GIC_INTID_LPI_FIRST) {
        gicv3_lpi_dispatch(intid, regs);
    } else if (intid < GIC_HANDLER_MAX) {
        uint64_t param = 0;
        gic_handler_fn fn = gic_get_handler(intid, &param);
        if (fn) fn(intid, param, regs);               /* 设备清源在 EOI 前 */
        else if (unexpected_cb) unexpected_cb(intid); /* 对齐 time.c:105-115 语义 */
    } else if (unexpected_cb) {
        unexpected_cb(intid);
    }
    gic_eoi(dev, iar);                                /* 完整 IAR 回写 (D7) */
#ifdef AARCH64_USER_RUNTIME_TEST
    if (intid == 30u)
        aarch64_user_runtime_test_timer_eoi(intid, regs);
#endif
}
