/* 生产 wrapper：driver 核心(gic_driver.c) + DTB/ACPI 平台数据 + PL011 日志。
 * gic_init() 显式注册 BSP(0)；AP 在 percpu_init() 前调用
 * gic_cpu_init_for(入口已校验的 cpu_id)。 */
#include <stdint.h>
#include <stddef.h>
#include <arch/aarch64/boot_log.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/smp.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/ipi.h>    /* aarch64_resched_sgi_handler (P2) */
#include <percpu/percpu.h>
#include <arch/mmu.h>
#include <memory/slab.h>
#include <arch/irq.h>
#include <errno.h>

static struct gic_dev g_gic;
struct gic_dev *gic_dev_current(void) { return &g_gic; }

static void log_unexpected(uint32_t intid)            /* driver 回调 → PL011 */
{
    kputs("[gic] unexpected IRQ intid=");
    kputu(intid);
    kputs("\n");
}

static uint32_t k_cpu_index(void)                      /* Runtime per-CPU state via arch accessor. */
{
    return cpu_id();
}

/* ── Strong platform seams for the host-testable driver core ────────
 * (weak defaults live in gic_driver.c; hosttests override them). */
int gic_platform_describe(struct gic_platform_desc *out)
{
    if (!out) return -1;
    for (size_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    out->is_v3 = (dtb_gic_version() == 3u && dtb_gicr_region_count() > 0u);
    out->gicr_stride = dtb_gicr_stride();
    out->cntp_ppi = dtb_cntp_ppi();
    uint32_t n = dtb_gicr_region_count();
    if (n > GIC_PLATFORM_MAX_REDIST_REGIONS) n = GIC_PLATFORM_MAX_REDIST_REGIONS;
    out->gicr_region_count = n;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t phys = dtb_gicr_region_base(i);
        out->gicr_region[i].base = phys + ARCH_PAGE_OFFSET;
        out->gicr_region[i].phys_base = phys;
        out->gicr_region[i].size = dtb_gicr_region_size(i);
        out->gicr_region[i].from_gicc = dtb_gicr_region_from_gicc(i);
    }
    return 0;
}

uint64_t gic_platform_mpidr(uint32_t cpu) { return dtb_mpidr(cpu); }

uint64_t gic_platform_self_mpidr(void)
{
    uint64_t mpidr = 0;
    __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(mpidr));
    return mpidr & AARCH64_MPIDR_AFFINITY_MASK;
}

void *gic_platform_alloc(size_t bytes) { return kzalloc(bytes); }
void gic_platform_free(void *ptr) { kfree(ptr); }
uint32_t gic_platform_cntp_ppi(void) { return dtb_cntp_ppi(); }

void gic_init_fatal(uint32_t cpu_id)
{
    uint64_t mpidr = 0;
    __asm__ __volatile__("msr daifset, #0xf\n\tisb\n\tmrs %0, mpidr_el1"
                         : "=r"(mpidr) :: "memory");
    log_err("[gic] FATAL: CPU interface init blocked cpu=");
    kputu(cpu_id);
    kputs(" mpidr=0x");
    kputx(mpidr);
    kputs("\n");
    for (;;) __asm__ __volatile__("wfi" ::: "memory");
}

bool gic_is_v3(void) { return g_gic.is_v3; }

#if defined(AARCH64_AP_SCHED_WAKE_TEST) || defined(AARCH64_SCHED_TICK_TEST)
/* P2 wake variant / per-CPU tick variant: the gic_driver SGI4 trace
 * needs the logical CPU in the dispatch path (the production trace
 * accessor is file-static). */
uint32_t gic_trace_cpu(void) { return cpu_id(); }
#endif

void ipi_fatal_itargets(uint32_t cpu_id, uint8_t byte)
{
    __asm__ __volatile__("msr daifset, #0xf\n\tisb" ::: "memory");
    log_err("[gic] FATAL: invalid/duplicate GIC target cpu=");
    kputu(cpu_id);
    kputs(" target=0x");
    kputx(byte);
    kputs("\n");
    for (;;) __asm__ __volatile__("wfi" ::: "memory");
}

void gic_init(void)
{
    if (!gic_targets_prepared()) {
        log_err("[gic] FATAL: gic_prepare_targets() not run before gic_init()\n");
        for (;;) __asm__ __volatile__("wfi" ::: "memory");
    }
    uintptr_t gicd = dtb_gicd_base();
    uintptr_t gicc = dtb_gicc_base();
    uintptr_t gicr = dtb_gicr_base();
    bool is_v3 = (dtb_gic_version() == 3u && gicr != 0u);
    /* QEMU virt Device window, also mapped in TTBR1 by M1.  The high
     * alias is the only alias that survives a private user root in
     * TTBR0_EL1: the low identity map belongs to TTBR0 and disappears
     * with the user root. */
    gicd += ARCH_PAGE_OFFSET;
    gicc += ARCH_PAGE_OFFSET;
    gicr += ARCH_PAGE_OFFSET;
    int init_rc = is_v3
        ? gic_dev_init_v3(&g_gic, (volatile uint32_t *)gicd, (volatile uint32_t *)gicr)
        : gic_dev_init(&g_gic, (volatile uint32_t *)gicd, (volatile uint32_t *)gicc);
    if (init_rc != 0) {
        log_err("[gic] FATAL: GICD init failed\n");
        for (;;) __asm__ __volatile__("wfi" ::: "memory");
    }
    gic_driver_set_unexpected(log_unexpected);        /* R1-3 */
    gic_driver_set_cpu_index(k_cpu_index);            /* R2-6: per-CPU IAR trace */
    gic_driver_set_mpidr_lookup(dtb_mpidr);
    gic_driver_set_v2_target_byte(gic_target_bit_get);
    if (gic_dev_dist_enable_checked(&g_gic) != 0) {
        log_err("[gic] FATAL: GICD enable RWP timeout\n");
        for (;;) __asm__ __volatile__("wfi" ::: "memory");
    }
    gic_cpu_init_for(0);                              /* BSP id is explicit 0 */
    gic_target_bit_init(0);
    /* M3 (Task 10): SGI 3 = TLB shootdown handler. Handler 表是全局的，
     * BSP 注册一次即覆盖所有 CPU（AP 只跑 gic_cpu_init_for 的 banked enable）。 */
    if (gic_register_handler(3, aarch64_tlb_sgi_handler, 0,
                             "tlb-shootdown") != 0) {
        log_err("[gic] FATAL: register SGI 3 (tlb-shootdown)\n");
        for (;;) __asm__ __volatile__("wfi" ::: "memory");
    }
    /* P2 Task 1 (spec §5.1): the resched handler registers with the
     * TLB handler here — gic_init runs BEFORE any AP starts, so no
     * SGI 4 can arrive into an empty slot. */
    if (gic_register_handler(4, aarch64_resched_sgi_handler, 0,
                             "resched") != 0) {
        log_err("[gic] FATAL: register SGI 4 (resched)\n");
        for (;;) __asm__ __volatile__("wfi" ::: "memory");
    }
    if (gic_register_handler(5, aarch64_mm_quiesce_sgi_handler, 0,
                             "mm-quiesce") != 0) {
        log_err("[gic] FATAL: register SGI 5 (mm-quiesce)\n");
        for (;;) __asm__ __volatile__("wfi" ::: "memory");
    }
    /* R2-3: intids marker 独占一行（harness 的 --expect-gic 全行 regex
     * 要求 `^\[gic\] GICv2 driver: intids=\d+$`），CPU interface 另起一行。 */
    kputs(is_v3 ? "[gic] GICv3 driver: intids=" : "[gic] GICv2 driver: intids=");
    kputu(g_gic.nr_intids);
    kputs("\n");
    kputs("[gic] CPU interface @ 0x");
    kputx(is_v3 ? dtb_gicr_base() : dtb_gicc_base());
    kputs("\n");
}

int gic_irq_configure(uint32_t intid, bool enable, uint8_t prio, uint8_t targets)
{ return gic_irq_config(&g_gic, intid, enable, prio, targets); }

int gic_irq_configure_cpu(uint32_t intid, bool enable, uint8_t prio, uint32_t cpu)
{
    if (!g_gic.is_v3) {
        uint8_t byte = gic_target_bit_get(cpu);
        if (byte == 0u) return -1;
        return gic_irq_config(&g_gic, intid, enable, prio, byte);
    }
    return gic_irq_config_cpu(&g_gic, intid, enable, prio, cpu);
}

void gic_force_pending(uint32_t intid)
{ gic_set_pending(&g_gic, intid); }

void gic_clear_pending_irq(uint32_t intid)
{ gic_clear_pending(&g_gic, intid); }

uint32_t gic_dbg_last_iar(void)
{ return gic_driver_trace_get(k_cpu_index()); }       /* R2-6: 本 CPU 槽 */

uint32_t unregister_irq(uint32_t gsi)
{
    (void)gic_irq_configure(gsi, false, 0x00, 0x00);
    return 0;
}

#define AARCH64_GSI_SLOTS 32u

struct aarch64_gsi_slot {
    bool in_use;
    uint32_t gsi;
    arch_gsi_handler_fn handler;
    void *ctx;
};

static struct aarch64_gsi_slot s_aarch64_gsi_slots[AARCH64_GSI_SLOTS];

static void aarch64_gsi_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    struct aarch64_gsi_slot *slot = (struct aarch64_gsi_slot *)(uintptr_t)param;
    if (slot != NULL && slot->in_use && slot->handler != NULL) {
        slot->handler(intid, slot->ctx, regs);
    }
}

int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn handler,
                          void *ctx, const char *name)
{
    if (handler == NULL || name == NULL || name[0] == '\0') {
        return -EINVAL;
    }
    struct gic_dev *dev = gic_dev_current();
    if (dev == NULL || gsi < GIC_INTID_SPI_FIRST || gsi > GIC_INTID_SPI_LAST ||
        gsi >= dev->nr_intids) {
        return -EINVAL;
    }

    arch_irq_state_t flags = arch_local_irq_save();
    struct aarch64_gsi_slot *free_slot = NULL;
    for (uint32_t i = 0; i < AARCH64_GSI_SLOTS; i++) {
        if (s_aarch64_gsi_slots[i].in_use) {
            if (s_aarch64_gsi_slots[i].gsi == gsi) {
                arch_local_irq_restore(flags);
                return -EBUSY;
            }
        } else if (free_slot == NULL) {
            free_slot = &s_aarch64_gsi_slots[i];
        }
    }
    if (free_slot == NULL) {
        arch_local_irq_restore(flags);
        return -ENOSPC;
    }

    free_slot->in_use = true;
    free_slot->gsi = gsi;
    free_slot->handler = handler;
    free_slot->ctx = ctx;
    arch_local_irq_restore(flags);

    if (gic_register_handler(gsi, aarch64_gsi_trampoline,
                             (uint64_t)(uintptr_t)free_slot, name) != 0) {
        flags = arch_local_irq_save();
        free_slot->in_use = false;
        free_slot->gsi = 0;
        free_slot->handler = NULL;
        free_slot->ctx = NULL;
        arch_local_irq_restore(flags);
        return -EBUSY;
    }

    if (gic_spi_set_edge(dev, gsi, false) != 0 ||
        gic_irq_configure_cpu(gsi, true, 0x00, 0u) != 0) {
        (void)gic_irq_configure_cpu(gsi, false, 0x00, 0u);
        (void)gic_unregister_handler(gsi);
        flags = arch_local_irq_save();
        free_slot->in_use = false;
        free_slot->gsi = 0;
        free_slot->handler = NULL;
        free_slot->ctx = NULL;
        arch_local_irq_restore(flags);
        return -EIO;
    }

    return 0;
}

int arch_irq_unregister_gsi(uint32_t gsi)
{
    arch_irq_state_t flags = arch_local_irq_save();
    struct aarch64_gsi_slot *found = NULL;
    for (uint32_t i = 0; i < AARCH64_GSI_SLOTS; i++) {
        if (s_aarch64_gsi_slots[i].in_use && s_aarch64_gsi_slots[i].gsi == gsi) {
            found = &s_aarch64_gsi_slots[i];
            break;
        }
    }
    if (found == NULL) {
        arch_local_irq_restore(flags);
        return -ENOENT;
    }
    found->handler = NULL;
    arch_local_irq_restore(flags);

    (void)gic_irq_configure_cpu(gsi, false, 0x00, 0u);
    (void)gic_unregister_handler(gsi);

    flags = arch_local_irq_save();
    found->in_use = false;
    found->gsi = 0;
    found->ctx = NULL;
    arch_local_irq_restore(flags);
    return 0;
}
