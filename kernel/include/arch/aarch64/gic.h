#ifndef OS01_AARCH64_GIC_H
#define OS01_AARCH64_GIC_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <arch/regs.h>                         /* pt_regs_t */
#include <lib/cpumask.h>                       /* cpumask_t */

#define GIC_INTID_SPURIOUS   1023u
#define GIC_INTID_SPI_FIRST  32u
#define GIC_INTID_SPI_LAST   1019u
#define GIC_INTID_LPI_FIRST  8192u
#define GIC_LPI_POOL_SIZE    1024u
#define GIC_HANDLER_MAX      1020u          /* 表容量上限（TYPER 再大也截断） */
#define GICD_SGIR_FILTER_LIST   0u
#define GICD_SGIR_FILTER_OTHERS 1u
#define GICD_SGIR_FILTER_SELF   2u

typedef void (*gic_handler_fn)(uint32_t intid, uint64_t param, pt_regs_t *regs);

/* ── GICv3 dynamic platform description (spec §3.4.3) ───────────────
 * The driver core is dependency-light and host-testable, so the platform
 * supplies one description through the weak seam gic_platform_describe()
 * (gic.c overrides it from DTB/ACPI; hosttests inject fixtures).  All
 * addresses are CPU-view addresses: the kernel wrapper adds the high-half
 * device alias before handing them to the driver. */
#define GIC_PLATFORM_MAX_REDIST_REGIONS 16u
struct gic_platform_gicr_region {
    uint64_t base;                            /* kernel virtual base (or host mock addr) */
    uint64_t phys_base;                       /* physical base (for ITS PTA=1 MAPC/SYNC) */
    uint64_t size;
    bool     from_gicc;                       /* true: unmerged ACPI MADT Type 0x0B frame */
};
struct gic_platform_desc {
    bool     is_v3;
    uint32_t gicr_stride;                     /* bytes; 0 -> dynamic VLPIS (128K/256K) */
    uint32_t gicr_region_count;
    struct gic_platform_gicr_region gicr_region[GIC_PLATFORM_MAX_REDIST_REGIONS];
    uint32_t cntp_ppi;
};

/* Per-CPU redistributor descriptor populated by gic_prepare_targets(). */
struct gicv3_redist_info {
    volatile uint32_t *virt_base;
    uint64_t           phys_base;
    uint32_t           processor_number;      /* GICR_TYPER[23:8] (ITS PTA=0) */
    bool               plpis;                 /* GICR_TYPER.PLPIS (bit 0) */
    bool               valid;
};

/* Weak production seams (strong overrides in gic.c; hosttests inject
 * their own strong definitions): */
int      gic_platform_describe(struct gic_platform_desc *out);
uint64_t gic_platform_mpidr(uint32_t cpu);    /* UINT64_MAX when absent */
uint64_t gic_platform_self_mpidr(void);
void    *gic_platform_alloc(size_t bytes);
void     gic_platform_free(void *ptr);
uint32_t gic_platform_cntp_ppi(void);
void     gic_init_fatal(uint32_t cpu_id);     /* default spins forever */

/* Weak LPI/ITS seams (strong overrides in gicv3_its.c). */
void     gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs);
int      gicv3_lpi_init_cpu(uint32_t cpu_id);
int      gicv3_its_init_cpu(uint32_t cpu_id);

enum gicv3_icc_reg {
    GICV3_ICC_SRE_EL1     = 0,
    GICV3_ICC_CTLR_EL1    = 1,
    GICV3_ICC_PMR_EL1     = 2,
    GICV3_ICC_BPR1_EL1    = 3,
    GICV3_ICC_IGRPEN1_EL1 = 4,
    GICV3_ICC_IAR1_EL1    = 5,
    GICV3_ICC_EOIR1_EL1   = 6,
};
#ifdef OS01_HOST_TEST
uint64_t gicv3_host_icc_read(enum gicv3_icc_reg reg);
void     gicv3_host_icc_write(enum gicv3_icc_reg reg, uint64_t value);
#endif

enum gic_irq_type { GIC_IRQ_INVALID = 0, GIC_IRQ_SGI, GIC_IRQ_PPI, GIC_IRQ_SPI };

struct gic_dev {
    volatile uint32_t *gicd;                 /* Device-nGnRnE mapping */
    volatile uint32_t *gicc;
    volatile uint32_t *gicr;                 /* GICv3 redistributor base */
    uint32_t nr_intids;                      /* (TYPER.ITLinesNumber+1)*32, cap 1020 */
    uint32_t lpi_id_bits;                    /* GICD_TYPER.IDbits + 1 (14..24), 0=none */
    bool security_extn;                      /* TYPER.SecurityExtn (bit 10) */
    bool lpis_supported;                     /* GICD_TYPER.LPIS (bit 17) */
    bool rss_supported;                      /* GICD_TYPER.RSS (bit 26) */
    bool is_v3;
    uint8_t arch_rev;                        /* GICD_PIDR2[7:4]: 1/2/3/4 */
    uint8_t nr_cpu_interfaces;               /* TYPER.CPUNumber[7:5] + 1 */
    volatile uint32_t dbg_last_iar;          /* 单槽 trace（hosttest 默认路径）;
                                              内核配 set_cpu_index 后另写 per-CPU 槽 */
};

/* hw 层 —— 全部经 dev 指针；返回 0 成功 / 非 0 失败；不打印 */
int  gic_dev_init(struct gic_dev *dev, volatile uint32_t *gicd, volatile uint32_t *gicc);
int  gic_dev_init_v3(struct gic_dev *dev, volatile uint32_t *gicd, volatile uint32_t *gicr);
int  gic_dev_dist_enable_checked(struct gic_dev *dev);
void gic_dev_dist_enable(struct gic_dev *dev);    /* GICD_CTLR = 1 */
void gic_dev_dist_disable(struct gic_dev *dev);
int  gic_dev_cpu_enable(struct gic_dev *dev);     /* PMR=0xff + 读回校验 + GICC_CTLR=1 */
uint8_t gic_cpu_target_mask(const struct gic_dev *dev, bool single_cpu_topology);
enum gic_irq_type gic_irq_type(uint32_t intid);
int  gic_irq_config(struct gic_dev *dev, uint32_t intid, bool enable,
                    uint8_t prio, uint8_t targets); /* IGROUPR0+ISENABLER/ICENABLER
                                                     + IPRIORITYR + ITARGETSR(仅 SPI)
                                                     —— SPI 递送先决条件 (spec §2.2 R1-2) */
/* Logical-CPU target variant (spec §3.4.3 point 4): GICv3 programs
 * GICD_IROUTER from the full MPIDR of @cpu before enabling an SPI; GICv2
 * keeps the controller-level target-byte translation (1 << cpu, <= 8). */
int  gic_irq_config_cpu(struct gic_dev *dev, uint32_t intid, bool enable,
                        uint8_t prio, uint32_t cpu);
int  gic_irq_enable(struct gic_dev *dev, uint32_t intid);
int  gic_irq_disable(struct gic_dev *dev, uint32_t intid);

struct gic_spi_state {
    bool enable;
    bool active;
    bool pending;
    bool edge;
    uint8_t priority;
    uint8_t target;
    uint8_t group;
    bool group_writable;
    uint64_t irouter;
    bool has_irouter;
};

int  gic_spi_get_state(struct gic_dev *dev, uint32_t intid, struct gic_spi_state *out);
int  gic_spi_set_edge(struct gic_dev *dev, uint32_t intid, bool edge);
int  gic_spi_restore_state(struct gic_dev *dev, uint32_t intid,
                           const struct gic_spi_state *saved);
/* Mask an SPI and confirm the mask is visible (GICv3 waits for CTLR.RWP);
 * 0 on success, -EINVAL for a non-SPI / out-of-range INTID, -ETIMEDOUT when
 * the mask cannot be confirmed. */
int  gic_spi_disable_sync(struct gic_dev *dev, uint32_t intid);
uint32_t gic_ack(struct gic_dev *dev);            /* 原始 IAR（含 CPUID 位）+ 记录 dbg_last_iar */
void gic_eoi(struct gic_dev *dev, uint32_t iar);  /* 原样写回完整 IAR (spec §2.3/D7) */
void gic_send_sgi(struct gic_dev *dev, uint32_t sgi, uint8_t targets, uint8_t filter);
void gic_send_sgi_cpu(struct gic_dev *dev, uint32_t sgi, uint32_t cpu);

/* GICv3 full-MPIDR targeted SGI (spec §3.4.3 point 3).  @targets is a
 * logical-CPU mask; each logical CPU resolves to its full MPIDR via the
 * table readied by gic_prepare_targets().  FILTER_LIST targets the mask,
 * FILTER_SELF the current PE, FILTER_OTHERS all PEs except self.  GICv2
 * keeps the <= 8 target-byte mapping. */
void gic_send_sgi_mask(struct gic_dev *dev, uint32_t sgi,
                       const cpumask_t *targets, uint8_t filter);

/* GICv3 encoding & query helpers (host-testable, target asm free). */
bool     gicv3_mpidr_target_valid(uint64_t mpidr); /* Aff0 < 16 */
uint64_t gicv3_sgi1r_encode_list(uint32_t sgi, uint64_t cluster_mpidr,
                                 uint16_t target_list);
uint64_t gicv3_sgi1r_encode(uint32_t sgi, uint64_t mpidr);
uint64_t gicv3_gicd_irouter_encode(uint64_t mpidr);
int      gicv3_get_redist_info(uint32_t cpu, struct gicv3_redist_info *out);
void gic_set_pending(struct gic_dev *dev, uint32_t intid);   /* ISPENDR — 测试注入 */
void gic_clear_pending(struct gic_dev *dev, uint32_t intid); /* ICPENDR — 测试拆除 (R1-2) */

/* unexpected 回调注入（R1-3：声明在此，定义在 gic_driver.c） */
void gic_driver_set_unexpected(void (*cb)(uint32_t intid));

/* per-CPU IAR trace（R2-6：消除共享单字段的跨核覆写竞态）。
 * wrapper 注入"读本核逻辑 CPU 号"的实现（TPIDR_EL1 槽）；hosttest 注入
 * mock。gic_ack 在 hook 就位时把原始 IAR 写 trace_iar[cpu]（单槽字段照写）；
 * gic_driver_trace_get(cpu) 读指定槽。  Storage is sized by
 * gic_prepare_targets(candidate_cpus), so the evidence table follows the
 * admitted topology instead of a fixed 8-slot cap (spec §3.4.3). */
void gic_driver_set_cpu_index(uint32_t (*fn)(void));
void gic_driver_set_mpidr_lookup(uint64_t (*fn)(uint32_t cpu));
void gic_driver_set_v2_target_byte(uint8_t (*fn)(uint32_t cpu));
void gic_driver_set_sgi1r_writer(void (*fn)(uint64_t value)); /* host capture */
uint32_t gic_driver_trace_get(uint32_t cpu);
uint32_t gic_driver_trace_capacity(void);

/* handler 注册表 —— 模块级全局（Phase 1 非 per-CPU, spec §4.1） */
int  gic_register_handler(uint32_t intid, gic_handler_fn fn, uint64_t param,
                          const char *name);       /* 0 / -1 越界 / -2 已注册 */
int  gic_unregister_handler(uint32_t intid);       /* 0 / -1 越界 / -3 未注册 */
gic_handler_fn gic_get_handler(uint32_t intid, uint64_t *param_out);

/* 通用 dispatch —— 由 ARM 中断后端 kernel/arch/aarch64/intr/dispatch.c 的
 * arch_intr_handle_irq() 调用一次（trap.c 的 el1_irq 不再直接调用它：
 * el1_irq 现在构造事件并走 arch_intr_dispatch）。 */
void gic_dev_dispatch(struct gic_dev *dev, pt_regs_t *regs);

/* 生产 wrapper（gic.c）—— 基址来自 DTB */
struct gic_dev *gic_dev_current(void);
int  gic_irq_configure(uint32_t intid, bool enable, uint8_t prio, uint8_t targets);
int  gic_irq_configure_cpu(uint32_t intid, bool enable, uint8_t prio, uint32_t cpu);
bool gic_is_v3(void);
void gic_force_pending(uint32_t intid);            /* 探针注入 wrapper */
void gic_clear_pending_irq(uint32_t intid);        /* 探针拆除 wrapper (R1-2) */
uint32_t gic_dbg_last_iar(void);                   /* R1-9: handler 上下文读取无竞态 */

/* Task 11 ordering contract (spec §3.4.3 point 1/2):
 *   gic_prepare_targets(candidate_cpus) runs in arch_boot_controllers()
 *     after topology/controller admission and BEFORE gic_init(); it sizes
 *     the logical-CPU -> MPIDR/redistributor table and the per-CPU IAR
 *     evidence storage, and fails closed for a GICv2 topology > 8.
 *   gic_init() explicitly registers the BSP (cpu 0); APs call
 *     gic_cpu_init_for(entry-validated cpu_id) before percpu_init(). */
int  gic_prepare_targets(uint32_t candidate_cpus);
bool gic_targets_prepared(void);
void gic_cpu_init_for(uint32_t cpu_id);
void gic_init(void);

/* M3 (Task 10): SGI 3 = TLB shootdown (intr/ipi.c maps IPI_VECTOR_TLB
 * → SGI 3). Handler defined in intr/trap.c, registered once by
 * gic_init(); the banked enable happens per-CPU in gic_cpu_init_for(). */
void aarch64_tlb_sgi_handler(uint32_t intid, uint64_t param,
                             pt_regs_t *regs);
#endif
