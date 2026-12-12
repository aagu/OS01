/* kernel/arch/aarch64/intr/gicv3_its.c — AArch64 GICv3 LPI & ITS driver + PCI MSI/MSI-X backend
 *
 * Implements:
 *   1. GICv3 LPI infrastructure (GICR_PROPBASER / GICR_PENDBASER / EnableLPIs,
 *      firmware pre-enable fail-closed, coherency readback probe + NC downgrade,
 *      PoC cache maintenance, 1024-LPI pool 8192..9215, LPI dispatch).
 *   2. GICv3 ITS core driver (GITS_TYPER, quiesce, single-level & 2-level
 *      indirect GITS_BASER<0..7>, 64 KiB GITS_CBASER command queue, 32-byte
 *      ARM IHI 0069H command encoders, SMP-safe BSP + per-AP MAPC/INVALL/SYNC).
 *   3. pci_msi_domain_ops backend (DTB msi-map / ACPI IORT / msi-parent routing,
 *      MAPD/MAPTI/INV/DISCARD/SYNC, clean rollback on failure).
 */
#include <arch/aarch64/gicv3_its.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/pcie.h>
#include <arch/pci_msi.h>
#include <bus/pci/pci.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#if defined(OS01_HOST_TEST)
#include <stdlib.h>

static struct gic_dev *s_test_gic_dev = NULL;
static const struct aarch64_pcie_topology *s_test_topo = NULL;
static gicv3_its_redist_lookup_fn s_test_redist_lookup = NULL;
static gicv3_its_mmio_map_fn s_test_mmio_map = NULL;
static gicv3_its_cache_hook_fn s_test_flush_fn = NULL;
static gicv3_its_cache_hook_fn s_test_flush_inval_fn = NULL;
static gicv3_its_cwriter_hook_fn s_test_cwriter_fn = NULL;
static gicv3_its_read64_hook_fn s_test_read64_fn = NULL;

static struct gic_dev *its_gic_dev(void)
{
    return s_test_gic_dev;
}

static const struct aarch64_pcie_topology *its_get_topology(void)
{
    return s_test_topo;
}

static int its_get_redist_info(uint32_t cpu, struct gicv3_redist_info *out)
{
    if (s_test_redist_lookup) {
        return s_test_redist_lookup(cpu, out);
    }
    return gicv3_get_redist_info(cpu, out);
}

static inline void its_dsb_ishst(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static inline void its_dsb_sy(void)    { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static inline void its_publish_handlers(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

static inline void its_flush_dcache(void *va, size_t len)
{
    if (s_test_flush_fn) {
        s_test_flush_fn(va, len);
    }
}

static inline void its_flush_inval_dcache(void *va, size_t len)
{
    if (s_test_flush_inval_fn) {
        s_test_flush_inval_fn(va, len);
    }
}

static inline uint64_t its_virt_to_phys(const void *va)
{
    return (uint64_t)(uintptr_t)va;
}

#define ITS_LOCK_IRQ(lock_ptr, flags)   do { (void)(lock_ptr); (void)(flags); } while (0)
#define ITS_UNLOCK_IRQ(lock_ptr, flags) do { (void)(lock_ptr); (void)(flags); } while (0)
#define ITS_LOG_INFO(...) do { } while (0)
#define ITS_LOG_WARN(...) do { } while (0)
#define ITS_LOG_ERR(...)  do { } while (0)

typedef struct { uint64_t dummy; } its_lock_t;
#define ITS_LOCK_INIT { 0ULL }

#else /* Kernel build */
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/gic_pub.h>
#include <arch/cache.h>
#include <arch/mmu.h>
#include <arch/spinlock.h>
#include <log/log.h>
#include <memory/pmm.h>

static struct gic_dev *its_gic_dev(void)
{
    return gic_dev_current();
}

static const struct aarch64_pcie_topology *its_get_topology(void)
{
    return aarch64_pcie_topology_get();
}

static int its_get_redist_info(uint32_t cpu, struct gicv3_redist_info *out)
{
    return gicv3_get_redist_info(cpu, out);
}

static inline void its_dsb_ishst(void)
{
    __asm__ __volatile__("dsb ishst" ::: "memory");
}

static inline void its_dsb_sy(void)
{
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static inline void its_publish_handlers(void)
{
    arch_publish_handler_table();
}

static inline void its_flush_dcache(void *va, size_t len)
{
    arch_flush_dcache(va, len);
}

static inline void its_flush_inval_dcache(void *va, size_t len)
{
    arch_flush_inval_dcache(va, len);
}

typedef spinlock_T its_lock_t;
#define ITS_LOCK_INIT { .lock = 1UL }
#define ITS_LOCK_IRQ(lock_ptr, flags)   do { (flags) = spin_lock_irqsave(lock_ptr); } while (0)
#define ITS_UNLOCK_IRQ(lock_ptr, flags) spin_unlock_irqrestore((lock_ptr), (flags))
#define ITS_LOG_INFO(...) log_info(__VA_ARGS__)
#define ITS_LOG_WARN(...) log_warn(__VA_ARGS__)
#define ITS_LOG_ERR(...)  log_err(__VA_ARGS__)
#endif

/* ── GICR LPI register offsets & bitfields (ARM IHI 0069H) ─────────── */
#define GICR_CTLR_OFF             0x0000U
#define GICR_CTLR_ENABLE_LPIS     (1U << 0)
#define GICR_CTLR_RWP             (1U << 3)
#define GICR_PROPBASER_OFF        0x0070U
#define GICR_PENDBASER_OFF        0x0078U

#define GICR_BASER_INNER_SHIFT    7U
#define GICR_BASER_SHARE_SHIFT    10U
#define GICR_BASER_OUTER_SHIFT    56U
#define GICR_PENDBASER_PTZ        (1ULL << 62)

#define GIC_CACHE_NC              1ULL /* 0b001: Non-cacheable */
#define GIC_CACHE_RAWAWB          7ULL /* 0b111: RaWaWb */
#define GIC_SHARE_NONE            0ULL /* 0b00: Non-shareable */
#define GIC_SHARE_INNER           1ULL /* 0b01: Inner Shareable */

/* ── GITS register offsets & bitfields (ARM IHI 0069H §12.14) ──────── */
#define GITS_CTLR_OFF             0x0000U
#define GITS_CTLR_ENABLED         (1U << 0)
#define GITS_CTLR_QUIESCENT       (1U << 31)
#define GITS_TYPER_OFF            0x0008U
#define GITS_CBASER_OFF           0x0080U
#define GITS_CWRITER_OFF          0x0088U
#define GITS_CREADR_OFF           0x0090U
#define GITS_BASER_OFF(n)         (0x0100U + ((uint32_t)(n) * 8U))
#define GITS_TRANSLATER_OFF       0x10040ULL

#define GITS_BASER_NR             8U
#define GITS_BASER_VALID          (1ULL << 63)
#define GITS_BASER_INDIRECT       (1ULL << 62)
#define GITS_BASER_INNER_SHIFT    59U
#define GITS_BASER_TYPE_SHIFT     56U
#define GITS_BASER_TYPE_MASK      7ULL
#define GITS_BASER_OUTER_SHIFT    53U
#define GITS_BASER_ESZ_SHIFT      48U
#define GITS_BASER_ESZ_MASK       0x1FULL
#define GITS_BASER_SHARE_SHIFT    10U
#define GITS_BASER_PSZ_SHIFT      8U
#define GITS_BASER_PSZ_MASK       3ULL
#define GITS_BASER_PSZ_4K         0ULL
#define GITS_BASER_PSZ_16K        1ULL
#define GITS_BASER_PSZ_64K        2ULL

#define GITS_BASER_TYPE_DEVICE    1ULL
#define GITS_BASER_TYPE_COLLECT   4ULL

#define GITS_CMD_QUEUE_BYTES      65536U /* 16 * 4 KiB = 2048 commands */
#define GITS_CMD_SIZE             32U
#define GITS_CMD_OP_SYNC          0x05ULL
#define GITS_CMD_OP_MAPD          0x08ULL
#define GITS_CMD_OP_MAPC          0x09ULL
#define GITS_CMD_OP_MAPTI         0x0AULL
#define GITS_CMD_OP_INV           0x0CULL
#define GITS_CMD_OP_INVALL        0x0DULL
#define GITS_CMD_OP_DISCARD       0x0FULL

#define GITS_POLL_LIMIT           1000000U
#define GIC_LPI_MAX_CPUS          1024U
#define GIC_LPI_ID_BITS_USED      14U    /* 8192..16383 -> 8 KiB prop table */
#define GIC_LPI_PROP_BYTES        8192U
#define GIC_LPI_PEND_BYTES        65536U /* 64 KiB aligned Pending Table */
#define GIC_LPI_DEFAULT_PRIO      0xA0U
#define GIC_LPI_PROP_ENABLE       0x01U

#define ITS_SLICE_BYTES           65536U
#define ITS_BLOCK_SLICES          32U    /* 32 * 64 KiB = 2 MiB */
#define ITS_MAX_SLAB_BLOCKS       16U
#define ITS_MAX_DEVICES           64U

/* ── MMIO helpers ──────────────────────────────────────────────────── */
static inline uint32_t mmio_read32(volatile void *base, uint32_t off)
{
    return *(volatile uint32_t *)((uintptr_t)base + off);
}

static inline void mmio_write32(volatile void *base, uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)((uintptr_t)base + off) = val;
}

static inline uint64_t mmio_read64(volatile void *base, uint32_t off)
{
    uint64_t v = *(volatile uint64_t *)((uintptr_t)base + off);
#if defined(OS01_HOST_TEST)
    if (s_test_read64_fn) {
        return s_test_read64_fn(base, off, v);
    }
#endif
    return v;
}

static inline void mmio_write64(volatile void *base, uint32_t off, uint64_t val)
{
    *(volatile uint64_t *)((uintptr_t)base + off) = val;
}

/* ── 64 KiB physically-contiguous slice allocator (backed by 2 MiB pages) */
struct its_slab_block {
    void    *virt_base;
    uint64_t phys_base;
    uint32_t used_mask;
#if !defined(OS01_HOST_TEST)
    struct Page *page;
#endif
};

static struct its_slab_block s_slab_blocks[ITS_MAX_SLAB_BLOCKS];
static uint32_t s_slab_block_count = 0U;
static its_lock_t s_slab_lock = ITS_LOCK_INIT;

static void *its_alloc_slices(size_t bytes, uint64_t *out_phys)
{
    if (bytes == 0U || bytes > (size_t)ITS_BLOCK_SLICES * ITS_SLICE_BYTES) {
        return NULL;
    }
    uint32_t need = (uint32_t)((bytes + ITS_SLICE_BYTES - 1U) / ITS_SLICE_BYTES);
    uint32_t run_mask = (need == 32U) ? 0xFFFFFFFFU : ((1U << need) - 1U);

    unsigned long flags = 0;
    ITS_LOCK_IRQ(&s_slab_lock, flags);

    for (uint32_t b = 0U; b < s_slab_block_count; b++) {
        uint32_t used = s_slab_blocks[b].used_mask;
        for (uint32_t s = 0U; s + need <= ITS_BLOCK_SLICES; s++) {
            if ((used & (run_mask << s)) == 0U) {
                s_slab_blocks[b].used_mask = used | (run_mask << s);
                void *va = (uint8_t *)s_slab_blocks[b].virt_base +
                           ((size_t)s * ITS_SLICE_BYTES);
                uint64_t pa = s_slab_blocks[b].phys_base +
                              ((uint64_t)s * ITS_SLICE_BYTES);
                ITS_UNLOCK_IRQ(&s_slab_lock, flags);
                memset(va, 0, (size_t)need * ITS_SLICE_BYTES);
                if (out_phys) {
                    *out_phys = pa;
                }
                return va;
            }
        }
    }

    if (s_slab_block_count >= ITS_MAX_SLAB_BLOCKS) {
        ITS_UNLOCK_IRQ(&s_slab_lock, flags);
        return NULL;
    }

    void *blk_va = NULL;
    uint64_t blk_pa = 0ULL;
#if defined(OS01_HOST_TEST)
    if (posix_memalign(&blk_va, ITS_SLICE_BYTES,
                       (size_t)ITS_BLOCK_SLICES * ITS_SLICE_BYTES) != 0 || !blk_va) {
        ITS_UNLOCK_IRQ(&s_slab_lock, flags);
        return NULL;
    }
    blk_pa = its_virt_to_phys(blk_va);
#else
    struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
    if (!pg) {
        ITS_UNLOCK_IRQ(&s_slab_lock, flags);
        return NULL;
    }
    blk_pa = pg->phy_address;
    blk_va = (void *)(uintptr_t)(blk_pa + ARCH_PAGE_OFFSET);
#endif

    uint32_t idx = s_slab_block_count++;
    s_slab_blocks[idx].virt_base = blk_va;
    s_slab_blocks[idx].phys_base = blk_pa;
    s_slab_blocks[idx].used_mask = run_mask;
#if !defined(OS01_HOST_TEST)
    s_slab_blocks[idx].page = pg;
#endif
    ITS_UNLOCK_IRQ(&s_slab_lock, flags);

    memset(blk_va, 0, (size_t)need * ITS_SLICE_BYTES);
    if (out_phys) {
        *out_phys = blk_pa;
    }
    return blk_va;
}

static void its_free_slices(void *va, size_t bytes)
{
    if (!va || bytes == 0U) {
        return;
    }
    uint32_t need = (uint32_t)((bytes + ITS_SLICE_BYTES - 1U) / ITS_SLICE_BYTES);
    if (need == 0U || need > ITS_BLOCK_SLICES) {
        return;
    }
    uint32_t run_mask = (need == 32U) ? 0xFFFFFFFFU : ((1U << need) - 1U);

    unsigned long flags = 0;
    ITS_LOCK_IRQ(&s_slab_lock, flags);
    for (uint32_t b = 0U; b < s_slab_block_count; b++) {
        uintptr_t base = (uintptr_t)s_slab_blocks[b].virt_base;
        uintptr_t end = base + ((size_t)ITS_BLOCK_SLICES * ITS_SLICE_BYTES);
        uintptr_t addr = (uintptr_t)va;
        if (addr >= base && addr < end && ((addr - base) % ITS_SLICE_BYTES) == 0U) {
            uint32_t s = (uint32_t)((addr - base) / ITS_SLICE_BYTES);
            if (s + need <= ITS_BLOCK_SLICES) {
                s_slab_blocks[b].used_mask &= ~(run_mask << s);
            }
            break;
        }
    }
    ITS_UNLOCK_IRQ(&s_slab_lock, flags);
}

/* ── LPI global state ──────────────────────────────────────────────── */
struct gicv3_lpi_handler_slot {
    gic_handler_fn fn;
    uint64_t       param;
};

static struct gicv3_lpi_handler_slot s_lpi_handlers[GIC_LPI_POOL_SIZE];
static uint64_t s_lpi_alloc_bitmap[GIC_LPI_POOL_SIZE / 64U];
static uint8_t *s_prop_table_va = NULL;
static uint64_t s_prop_table_pa = 0ULL;
static void    *s_pend_tables[GIC_LPI_MAX_CPUS];
static uint64_t s_pend_tables_pa[GIC_LPI_MAX_CPUS];
static bool     s_lpi_cpu_ready[GIC_LPI_MAX_CPUS];
static bool     s_lpi_ready = false;
static bool     s_lpi_non_coherent = false;
static its_lock_t s_lpi_lock = ITS_LOCK_INIT;

static int gicr_wait_rwp(volatile void *gicr_base)
{
    for (uint32_t i = 0U; i < GITS_POLL_LIMIT; i++) {
        if ((mmio_read32(gicr_base, GICR_CTLR_OFF) & GICR_CTLR_RWP) == 0U) {
            return 0;
        }
    }
    return -ETIMEDOUT;
}

int gicv3_lpi_init_cpu(uint32_t cpu_id)
{
    if (cpu_id >= GIC_LPI_MAX_CPUS) {
        return -EINVAL;
    }
    if (!s_prop_table_va) {
        return -ENODEV;
    }
    struct gicv3_redist_info ri;
    memset(&ri, 0, sizeof(ri));
    if (its_get_redist_info(cpu_id, &ri) != 0 || !ri.valid || !ri.virt_base) {
        return -ENODEV;
    }
    if (!ri.plpis) {
        ITS_LOG_WARN("[gicv3-lpi] cpu %u redistributor does not support physical LPIs\n",
                     cpu_id);
        return -ENOTSUP;
    }

    volatile void *rd = (volatile void *)ri.virt_base;

    /* Fail-closed if firmware already enabled LPIs (PROPBASER/PENDBASER are
     * architecturally UNPREDICTABLE to rewrite while EnableLPIs == 1). */
    uint32_t ctlr = mmio_read32(rd, GICR_CTLR_OFF);
    if ((ctlr & GICR_CTLR_ENABLE_LPIS) != 0U) {
        ITS_LOG_WARN("[gicv3-lpi] cpu %u EnableLPIs already set by firmware; disabling LPI/ITS\n",
                     cpu_id);
        s_lpi_cpu_ready[cpu_id] = false;
        if (cpu_id == 0U) {
            s_lpi_ready = false;
        }
        return -EBUSY;
    }

    if (!s_pend_tables[cpu_id]) {
        uint64_t pend_pa = 0ULL;
        void *pend_va = its_alloc_slices(GIC_LPI_PEND_BYTES, &pend_pa);
        if (!pend_va) {
            return -ENOMEM;
        }
        s_pend_tables[cpu_id] = pend_va;
        s_pend_tables_pa[cpu_id] = pend_pa;
    }

    uint64_t cache_attr = s_lpi_non_coherent ? GIC_CACHE_NC : GIC_CACHE_RAWAWB;
    uint64_t share_attr = s_lpi_non_coherent ? GIC_SHARE_NONE : GIC_SHARE_INNER;

    uint64_t prop_val = (s_prop_table_pa & 0x000FFFFFFFFFF000ULL) |
                        ((uint64_t)(GIC_LPI_ID_BITS_USED - 1U) & 0x1FULL) |
                        (cache_attr << GICR_BASER_INNER_SHIFT) |
                        (share_attr << GICR_BASER_SHARE_SHIFT);
    mmio_write64(rd, GICR_PROPBASER_OFF, prop_val);

    uint64_t prop_rb = mmio_read64(rd, GICR_PROPBASER_OFF);
    if (!s_lpi_non_coherent && (((prop_rb >> GICR_BASER_SHARE_SHIFT) & 3ULL) == 0ULL)) {
        s_lpi_non_coherent = true;
        prop_val = (s_prop_table_pa & 0x000FFFFFFFFFF000ULL) |
                   ((uint64_t)(GIC_LPI_ID_BITS_USED - 1U) & 0x1FULL) |
                   (GIC_CACHE_NC << GICR_BASER_INNER_SHIFT) |
                   (GIC_SHARE_NONE << GICR_BASER_SHARE_SHIFT);
        mmio_write64(rd, GICR_PROPBASER_OFF, prop_val);
    }

    cache_attr = s_lpi_non_coherent ? GIC_CACHE_NC : GIC_CACHE_RAWAWB;
    share_attr = s_lpi_non_coherent ? GIC_SHARE_NONE : GIC_SHARE_INNER;

    uint64_t pend_val = (s_pend_tables_pa[cpu_id] & 0x000FFFFFFFFF0000ULL) |
                        GICR_PENDBASER_PTZ |
                        (cache_attr << GICR_BASER_INNER_SHIFT) |
                        (share_attr << GICR_BASER_SHARE_SHIFT);
    mmio_write64(rd, GICR_PENDBASER_OFF, pend_val);

    uint64_t pend_rb = mmio_read64(rd, GICR_PENDBASER_OFF);
    if (!s_lpi_non_coherent && (((pend_rb >> GICR_BASER_SHARE_SHIFT) & 3ULL) == 0ULL)) {
        s_lpi_non_coherent = true;
        prop_val = (s_prop_table_pa & 0x000FFFFFFFFFF000ULL) |
                   ((uint64_t)(GIC_LPI_ID_BITS_USED - 1U) & 0x1FULL) |
                   (GIC_CACHE_NC << GICR_BASER_INNER_SHIFT) |
                   (GIC_SHARE_NONE << GICR_BASER_SHARE_SHIFT);
        mmio_write64(rd, GICR_PROPBASER_OFF, prop_val);
        pend_val = (s_pend_tables_pa[cpu_id] & 0x000FFFFFFFFF0000ULL) |
                   GICR_PENDBASER_PTZ |
                   (GIC_CACHE_NC << GICR_BASER_INNER_SHIFT) |
                   (GIC_SHARE_NONE << GICR_BASER_SHARE_SHIFT);
        mmio_write64(rd, GICR_PENDBASER_OFF, pend_val);
    }

    if (s_lpi_non_coherent) {
        its_flush_dcache(s_prop_table_va, GIC_LPI_PROP_BYTES);
        its_flush_inval_dcache(s_pend_tables[cpu_id], GIC_LPI_PEND_BYTES);
    }
    its_dsb_sy();

    mmio_write32(rd, GICR_CTLR_OFF, ctlr | GICR_CTLR_ENABLE_LPIS);
    int rwp_rc = gicr_wait_rwp(rd);
    if (rwp_rc != 0) {
        ITS_LOG_ERR("[gicv3-lpi] cpu %u GICR_CTLR.RWP timeout after EnableLPIs\n", cpu_id);
        return rwp_rc;
    }

    s_lpi_cpu_ready[cpu_id] = true;
    return 0;
}

int gicv3_lpi_init(void)
{
    struct gic_dev *dev = its_gic_dev();
    if (!dev || !dev->is_v3) {
        return 0; /* GICv2 or uninitialized: nothing to do */
    }
    if (!dev->lpis_supported || dev->lpi_id_bits < GIC_LPI_ID_BITS_USED) {
        ITS_LOG_INFO("[gicv3-lpi] GICD reports no LPI support (lpis=%u id_bits=%u)\n",
                     (unsigned)dev->lpis_supported, (unsigned)dev->lpi_id_bits);
        return -ENOTSUP;
    }

    if (!s_prop_table_va) {
        uint64_t pa = 0ULL;
        void *va = its_alloc_slices(GIC_LPI_PROP_BYTES, &pa);
        if (!va) {
            return -ENOMEM;
        }
        /* Default priority 0xA0, Enable = 0 for all LPIs. */
        memset(va, GIC_LPI_DEFAULT_PRIO, GIC_LPI_PROP_BYTES);
        s_prop_table_va = (uint8_t *)va;
        s_prop_table_pa = pa;
    }

    int rc = gicv3_lpi_init_cpu(0U);
    if (rc != 0) {
        s_lpi_ready = false;
        return rc;
    }
    s_lpi_ready = true;
    return 0;
}

void gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs)
{
    if (intid < GIC_INTID_LPI_FIRST ||
        intid >= GIC_INTID_LPI_FIRST + GIC_LPI_POOL_SIZE) {
        return;
    }
    uint32_t slot = intid - GIC_INTID_LPI_FIRST;
    gic_handler_fn fn = __atomic_load_n(&s_lpi_handlers[slot].fn, __ATOMIC_ACQUIRE);
    uint64_t param = __atomic_load_n(&s_lpi_handlers[slot].param, __ATOMIC_RELAXED);
    if (fn) {
        fn(intid, param, regs);
    }
}

/* ── ITS instance & device state ───────────────────────────────────── */
struct its_cmd {
    uint64_t dw[4];
};

struct gicv3_its_inst {
    bool           ready;
    bool           non_coherent;
    bool           pta;
    bool           dev_indirect;
    bool           has_coll_table;
    uint32_t       index;
    uint32_t       phandle;
    uint32_t       its_id;
    uint64_t       reg_cpu_base;
    uint64_t       reg_size;
    volatile void *reg_va;
    uint32_t       itt_entry_size;
    uint32_t       id_bits;
    uint32_t       dev_bits;
    uint32_t       hcc;
    /* Device table */
    void          *dev_table_va;
    uint64_t       dev_table_pa;
    uint32_t       dev_page_size;
    uint32_t       dev_entry_size;
    uint32_t       l1_entries;
    uint32_t       entries_per_l2;
    uint32_t       l2_alloc_count;
    /* Collection table (when Type == 4 BASER exists) */
    void          *coll_table_va;
    uint64_t       coll_table_pa;
    /* Command queue */
    uint8_t       *cmd_va;
    uint64_t       cmd_pa;
    uint64_t       cmd_write_off;
    its_lock_t     cmd_lock;
};

struct its_device {
    bool                   in_use;
    struct gicv3_its_inst *its;
    uint32_t               device_id;
    uint32_t               event_id_bits;
    uint32_t               nr_events;
    uint32_t               refcount;
    void                  *itt_va;
    uint64_t               itt_pa;
    size_t                 itt_bytes;
};

static struct gicv3_its_inst s_its[AARCH64_GIC_MAX_ITS];
static uint32_t s_its_count = 0U;
static struct its_device s_its_devices[ITS_MAX_DEVICES];
static its_lock_t s_dev_lock = ITS_LOCK_INIT;

/* ── ITS command builders (ARM IHI 0069H §5.13) ────────────────────── */
static uint64_t its_rd_target(const struct gicv3_its_inst *its,
                              const struct gicv3_redist_info *ri)
{
    if (its->pta) {
        return ri->phys_base >> 16;
    }
    return (uint64_t)ri->processor_number;
}

static void its_build_mapc(struct its_cmd *cmd, uint32_t icid,
                           uint64_t rd_target, bool valid)
{
    cmd->dw[0] = GITS_CMD_OP_MAPC;
    cmd->dw[1] = 0ULL;
    cmd->dw[2] = ((uint64_t)(icid & 0xFFFFU)) |
                 ((rd_target & 0x0000000FFFFFFFFFULL) << 16) |
                 (valid ? (1ULL << 63) : 0ULL);
    cmd->dw[3] = 0ULL;
}

static void its_build_mapd(struct its_cmd *cmd, uint32_t dev_id,
                           uint32_t event_id_bits, uint64_t itt_phys, bool valid)
{
    uint32_t sz_field = (event_id_bits > 0U) ? ((event_id_bits - 1U) & 0x1FU) : 0U;
    cmd->dw[0] = GITS_CMD_OP_MAPD | ((uint64_t)dev_id << 32);
    cmd->dw[1] = (uint64_t)sz_field;
    cmd->dw[2] = (itt_phys & 0x000FFFFFFFFFFF00ULL) | (valid ? (1ULL << 63) : 0ULL);
    cmd->dw[3] = 0ULL;
}

static void its_build_mapti(struct its_cmd *cmd, uint32_t dev_id,
                            uint32_t event_id, uint32_t p_intid, uint32_t icid)
{
    cmd->dw[0] = GITS_CMD_OP_MAPTI | ((uint64_t)dev_id << 32);
    cmd->dw[1] = (uint64_t)event_id | ((uint64_t)p_intid << 32);
    cmd->dw[2] = (uint64_t)(icid & 0xFFFFU);
    cmd->dw[3] = 0ULL;
}

static void its_build_discard(struct its_cmd *cmd, uint32_t dev_id, uint32_t event_id)
{
    cmd->dw[0] = GITS_CMD_OP_DISCARD | ((uint64_t)dev_id << 32);
    cmd->dw[1] = (uint64_t)event_id;
    cmd->dw[2] = 0ULL;
    cmd->dw[3] = 0ULL;
}

static void its_build_inv(struct its_cmd *cmd, uint32_t dev_id, uint32_t event_id)
{
    cmd->dw[0] = GITS_CMD_OP_INV | ((uint64_t)dev_id << 32);
    cmd->dw[1] = (uint64_t)event_id;
    cmd->dw[2] = 0ULL;
    cmd->dw[3] = 0ULL;
}

static void its_build_invall(struct its_cmd *cmd, uint32_t icid)
{
    cmd->dw[0] = GITS_CMD_OP_INVALL;
    cmd->dw[1] = 0ULL;
    cmd->dw[2] = (uint64_t)(icid & 0xFFFFU);
    cmd->dw[3] = 0ULL;
}

static void its_build_sync(struct its_cmd *cmd, uint64_t rd_target)
{
    cmd->dw[0] = GITS_CMD_OP_SYNC;
    cmd->dw[1] = 0ULL;
    cmd->dw[2] = (rd_target & 0x0000000FFFFFFFFFULL) << 16;
    cmd->dw[3] = 0ULL;
}

/* Submit a small batch of commands under cmd_lock and wait for CREADR == CWRITER. */
static int its_submit_batch(struct gicv3_its_inst *its,
                            const struct its_cmd *cmds, uint32_t count)
{
    if (!its || !its->cmd_va || !cmds || count == 0U || count > 8U) {
        return -EINVAL;
    }

    unsigned long flags = 0;
    ITS_LOCK_IRQ(&its->cmd_lock, flags);

    for (uint32_t i = 0U; i < count; i++) {
        uint8_t *slot = its->cmd_va + its->cmd_write_off;
        memcpy(slot, &cmds[i], GITS_CMD_SIZE);
        if (its->non_coherent) {
            its_flush_dcache(slot, GITS_CMD_SIZE);
        }
        its->cmd_write_off = (its->cmd_write_off + GITS_CMD_SIZE) % GITS_CMD_QUEUE_BYTES;
    }

    its_dsb_ishst();
    uint64_t target_off = its->cmd_write_off;
    mmio_write64(its->reg_va, GITS_CWRITER_OFF, target_off);
#if defined(OS01_HOST_TEST)
    if (s_test_cwriter_fn) {
        s_test_cwriter_fn(its->index, target_off);
    }
#endif

    int rc = -ETIMEDOUT;
    for (uint32_t poll = 0U; poll < GITS_POLL_LIMIT; poll++) {
        uint64_t creadr = mmio_read64(its->reg_va, GITS_CREADR_OFF);
        if ((creadr & 1ULL) != 0ULL) {
            /* Command queue stalled */
            rc = -ETIMEDOUT;
            break;
        }
        if ((creadr & ~1ULL) == target_off) {
            rc = 0;
            break;
        }
    }

    ITS_UNLOCK_IRQ(&its->cmd_lock, flags);
    return rc;
}

/* ── GITS_BASER helpers ────────────────────────────────────────────── */
static uint32_t its_psz_to_bytes(uint64_t psz_enc)
{
    if (psz_enc == GITS_BASER_PSZ_64K) return 65536U;
    if (psz_enc == GITS_BASER_PSZ_16K) return 16384U;
    return 4096U;
}

static uint64_t its_probe_baser_psz(struct gicv3_its_inst *its, uint32_t idx)
{
    static const uint64_t prefs[3] = {
        GITS_BASER_PSZ_64K, GITS_BASER_PSZ_16K, GITS_BASER_PSZ_4K
    };
    uint64_t orig = mmio_read64(its->reg_va, GITS_BASER_OFF(idx));
    for (uint32_t i = 0U; i < 3U; i++) {
        uint64_t probe = (orig & ~(GITS_BASER_VALID | (GITS_BASER_PSZ_MASK << GITS_BASER_PSZ_SHIFT))) |
                         (prefs[i] << GITS_BASER_PSZ_SHIFT);
        mmio_write64(its->reg_va, GITS_BASER_OFF(idx), probe);
        uint64_t rb = mmio_read64(its->reg_va, GITS_BASER_OFF(idx));
        if (((rb >> GITS_BASER_PSZ_SHIFT) & GITS_BASER_PSZ_MASK) == prefs[i]) {
            return prefs[i];
        }
    }
    return GITS_BASER_PSZ_4K;
}

static bool its_probe_baser_indirect(struct gicv3_its_inst *its, uint32_t idx)
{
    uint64_t orig = mmio_read64(its->reg_va, GITS_BASER_OFF(idx));
    uint64_t probe = (orig & ~GITS_BASER_VALID) | GITS_BASER_INDIRECT;
    mmio_write64(its->reg_va, GITS_BASER_OFF(idx), probe);
    uint64_t rb = mmio_read64(its->reg_va, GITS_BASER_OFF(idx));
    return (rb & GITS_BASER_INDIRECT) != 0ULL;
}

static void its_write_baser_with_coherency(struct gicv3_its_inst *its,
                                           uint32_t idx,
                                           uint64_t pa,
                                           uint32_t num_pages,
                                           uint64_t psz_enc,
                                           bool indirect)
{
    uint64_t cache = its->non_coherent ? GIC_CACHE_NC : GIC_CACHE_RAWAWB;
    uint64_t share = its->non_coherent ? GIC_SHARE_NONE : GIC_SHARE_INNER;
    uint64_t base_bits = (pa & 0x0000FFFFFFFFF000ULL) |
                         ((uint64_t)(num_pages - 1U) & 0xFFULL) |
                         (psz_enc << GITS_BASER_PSZ_SHIFT) |
                         (indirect ? GITS_BASER_INDIRECT : 0ULL) |
                         GITS_BASER_VALID;

    uint64_t val = base_bits |
                   (cache << GITS_BASER_INNER_SHIFT) |
                   (share << GITS_BASER_SHARE_SHIFT);
    mmio_write64(its->reg_va, GITS_BASER_OFF(idx), val);

    uint64_t rb = mmio_read64(its->reg_va, GITS_BASER_OFF(idx));
    if (!its->non_coherent && (((rb >> GITS_BASER_SHARE_SHIFT) & 3ULL) == 0ULL)) {
        its->non_coherent = true;
        val = base_bits |
              (GIC_CACHE_NC << GITS_BASER_INNER_SHIFT) |
              (GIC_SHARE_NONE << GITS_BASER_SHARE_SHIFT);
        mmio_write64(its->reg_va, GITS_BASER_OFF(idx), val);
    }
}

static int its_configure_tables(struct gicv3_its_inst *its)
{
    bool found_device_baser = false;

    for (uint32_t i = 0U; i < GITS_BASER_NR; i++) {
        uint64_t baser = mmio_read64(its->reg_va, GITS_BASER_OFF(i));
        uint64_t type = (baser >> GITS_BASER_TYPE_SHIFT) & GITS_BASER_TYPE_MASK;
        uint32_t esz = (uint32_t)(((baser >> GITS_BASER_ESZ_SHIFT) & GITS_BASER_ESZ_MASK) + 1ULL);

        if (type == GITS_BASER_TYPE_DEVICE) {
            found_device_baser = true;
            uint64_t psz_enc = its_probe_baser_psz(its, i);
            uint32_t psz = its_psz_to_bytes(psz_enc);
            uint64_t dev_cap = (its->dev_bits >= 32U) ? (1ULL << 32) : (1ULL << its->dev_bits);
            uint64_t flat_bytes = dev_cap * (uint64_t)esz;

            bool use_indirect = false;
            size_t alloc_bytes = 0U;
            uint32_t num_pages = 1U;

            if (flat_bytes <= 65536ULL) {
                num_pages = (uint32_t)((flat_bytes + psz - 1ULL) / psz);
                if (num_pages == 0U) num_pages = 1U;
                alloc_bytes = (size_t)num_pages * psz;
            } else if (its_probe_baser_indirect(its, i)) {
                use_indirect = true;
                num_pages = 1U;
                alloc_bytes = (size_t)psz;
            } else if (flat_bytes <= (2ULL * 1024ULL * 1024ULL)) {
                num_pages = (uint32_t)((flat_bytes + psz - 1ULL) / psz);
                if (num_pages > 256U) {
                    return -ENOMEM;
                }
                alloc_bytes = (size_t)num_pages * psz;
            } else {
                ITS_LOG_ERR("[gicv3-its] Device table too large without Indirect (dev_bits=%u)\n",
                            its->dev_bits);
                return -ENOMEM;
            }

            uint64_t pa = 0ULL;
            void *va = its_alloc_slices(alloc_bytes, &pa);
            if (!va) {
                return -ENOMEM;
            }
            its->dev_table_va = va;
            its->dev_table_pa = pa;
            its->dev_page_size = psz;
            its->dev_entry_size = esz;
            its->dev_indirect = use_indirect;
            its->l1_entries = use_indirect ? (psz / 8U) : 0U;
            its->entries_per_l2 = (esz > 0U) ? (psz / esz) : 0U;

            its_write_baser_with_coherency(its, i, pa, num_pages, psz_enc, use_indirect);
            if (its->non_coherent) {
                its_flush_dcache(va, alloc_bytes);
            }
        } else if (type == GITS_BASER_TYPE_COLLECT) {
            uint64_t psz_enc = its_probe_baser_psz(its, i);
            uint32_t psz = its_psz_to_bytes(psz_enc);
            uint64_t need_bytes = (uint64_t)GIC_LPI_MAX_CPUS * (uint64_t)esz;
            uint32_t num_pages = (uint32_t)((need_bytes + psz - 1ULL) / psz);
            if (num_pages == 0U) num_pages = 1U;
            if (num_pages > 256U) num_pages = 256U;
            size_t alloc_bytes = (size_t)num_pages * psz;

            uint64_t pa = 0ULL;
            void *va = its_alloc_slices(alloc_bytes, &pa);
            if (!va) {
                return -ENOMEM;
            }
            its->coll_table_va = va;
            its->coll_table_pa = pa;
            its->has_coll_table = true;

            its_write_baser_with_coherency(its, i, pa, num_pages, psz_enc, false);
            if (its->non_coherent) {
                its_flush_dcache(va, alloc_bytes);
            }
        }
    }

    if (!found_device_baser) {
        return -ENODEV;
    }
    if (!its->has_coll_table && its->hcc == 0U) {
        return -ENODEV;
    }
    return 0;
}

static int its_init_one(struct gicv3_its_inst *its,
                        const struct aarch64_its_desc *desc,
                        const struct boot_context *bootctx,
                        uint32_t idx)
{
    memset(its, 0, sizeof(*its));
    its->index = idx;
    its->phandle = desc->phandle;
    its->its_id = desc->its_id;
    its->reg_cpu_base = desc->reg_cpu_base;
    its->reg_size = (desc->reg_size >= 0x20000ULL) ? desc->reg_size : 0x20000ULL;
#if !defined(OS01_HOST_TEST)
    its->cmd_lock.lock = 1UL;
#endif

    /* Map GITS MMIO region: < 2 GiB already mapped via early_mmio; >= 2 GiB uses boot_mmio. */
#if defined(OS01_HOST_TEST)
    if (s_test_mmio_map) {
        int mrc = s_test_mmio_map(its->reg_cpu_base, its->reg_size, &its->reg_va);
        if (mrc != 0 || !its->reg_va) {
            return mrc ? mrc : -EIO;
        }
    } else {
        its->reg_va = (volatile void *)(uintptr_t)its->reg_cpu_base;
    }
#else
    if (its->reg_cpu_base + its->reg_size <= (2ULL << 30)) {
        its->reg_va = (volatile void *)(uintptr_t)(its->reg_cpu_base + ARCH_PAGE_OFFSET);
    } else {
        struct aarch64_boot_mmio_ctx mmio_ctx;
        if (!bootctx || aarch64_boot_mmio_ctx_init(bootctx, &mmio_ctx) != 0) {
            return -EIO;
        }
        int mrc = aarch64_boot_mmio_map(&mmio_ctx, its->reg_cpu_base, its->reg_size);
        if (mrc != 0) {
            return mrc;
        }
        its->reg_va = (volatile void *)(uintptr_t)(its->reg_cpu_base + ARCH_PAGE_OFFSET);
    }
#endif
    (void)bootctx;

    uint64_t typer = mmio_read64(its->reg_va, GITS_TYPER_OFF);
    if ((typer & 1ULL) == 0ULL) {
        ITS_LOG_INFO("[gicv3-its] ITS#%u does not support physical LPIs; skipping\n", idx);
        return -ENOTSUP;
    }
    its->itt_entry_size = (uint32_t)(((typer >> 4) & 0xFULL) + 1ULL);
    its->id_bits        = (uint32_t)(((typer >> 8) & 0x1FULL) + 1ULL);
    its->dev_bits       = (uint32_t)(((typer >> 13) & 0x1FULL) + 1ULL);
    its->pta            = ((typer >> 19) & 1ULL) != 0ULL;
    its->hcc            = (uint32_t)((typer >> 24) & 0xFFULL);

    /* Quiesce if previously enabled by firmware. */
    uint32_t ctlr = mmio_read32(its->reg_va, GITS_CTLR_OFF);
    if ((ctlr & GITS_CTLR_ENABLED) != 0U) {
        mmio_write32(its->reg_va, GITS_CTLR_OFF, ctlr & ~GITS_CTLR_ENABLED);
        bool quiescent = false;
        for (uint32_t p = 0U; p < GITS_POLL_LIMIT; p++) {
            if ((mmio_read32(its->reg_va, GITS_CTLR_OFF) & GITS_CTLR_QUIESCENT) != 0U) {
                quiescent = true;
                break;
            }
        }
        if (!quiescent) {
            return -ETIMEDOUT;
        }
    }

    int trc = its_configure_tables(its);
    if (trc != 0) {
        return trc;
    }

    /* Allocate 64 KiB command queue (16 * 4 KiB pages, Size field = 15). */
    uint64_t cmd_pa = 0ULL;
    void *cmd_va = its_alloc_slices(GITS_CMD_QUEUE_BYTES, &cmd_pa);
    if (!cmd_va) {
        return -ENOMEM;
    }
    its->cmd_va = (uint8_t *)cmd_va;
    its->cmd_pa = cmd_pa;
    its->cmd_write_off = 0ULL;

    uint64_t cache = its->non_coherent ? GIC_CACHE_NC : GIC_CACHE_RAWAWB;
    uint64_t share = its->non_coherent ? GIC_SHARE_NONE : GIC_SHARE_INNER;
    uint64_t cbaser_base = (cmd_pa & 0x000FFFFFFFFFF000ULL) |
                           ((uint64_t)((GITS_CMD_QUEUE_BYTES / 4096U) - 1U) & 0xFFULL) |
                           GITS_BASER_VALID;
    mmio_write64(its->reg_va, GITS_CBASER_OFF,
                 cbaser_base |
                 (cache << GITS_BASER_INNER_SHIFT) |
                 (share << GITS_BASER_SHARE_SHIFT));

    uint64_t cb_rb = mmio_read64(its->reg_va, GITS_CBASER_OFF);
    if (!its->non_coherent && (((cb_rb >> GITS_BASER_SHARE_SHIFT) & 3ULL) == 0ULL)) {
        its->non_coherent = true;
        mmio_write64(its->reg_va, GITS_CBASER_OFF,
                     cbaser_base |
                     (GIC_CACHE_NC << GITS_BASER_INNER_SHIFT) |
                     (GIC_SHARE_NONE << GITS_BASER_SHARE_SHIFT));
    }

    if (its->non_coherent) {
        its_flush_dcache(its->cmd_va, GITS_CMD_QUEUE_BYTES);
        if (its->dev_table_va) {
            its_flush_dcache(its->dev_table_va, its->dev_page_size);
        }
    }

    mmio_write64(its->reg_va, GITS_CWRITER_OFF, 0ULL);
    its_dsb_sy();
    mmio_write32(its->reg_va, GITS_CTLR_OFF, GITS_CTLR_ENABLED);
    its_dsb_sy();

    /* Map BSP (CPU 0) Collection + INVALL + SYNC now (APs map themselves on wake). */
    struct gicv3_redist_info ri0;
    memset(&ri0, 0, sizeof(ri0));
    if (its_get_redist_info(0U, &ri0) != 0 || !ri0.valid) {
        return -ENODEV;
    }
    uint64_t rd0 = its_rd_target(its, &ri0);
    struct its_cmd batch[3];
    its_build_mapc(&batch[0], 0U, rd0, true);
    its_build_invall(&batch[1], 0U);
    its_build_sync(&batch[2], rd0);
    int crc = its_submit_batch(its, batch, 3U);
    if (crc != 0) {
        mmio_write32(its->reg_va, GITS_CTLR_OFF, 0U);
        return crc;
    }

    its->ready = true;
    ITS_LOG_INFO("[gicv3-its] ready: base=0x%llx dev_bits=%u id_bits=%u pta=%u indirect=%u nc=%u\n",
                 (unsigned long long)its->reg_cpu_base,
                 its->dev_bits, its->id_bits,
                 (unsigned)its->pta, (unsigned)its->dev_indirect,
                 (unsigned)its->non_coherent);
    return 0;
}

int gicv3_its_init(const struct boot_context *bootctx)
{
    struct gic_dev *dev = its_gic_dev();
    if (!dev || !dev->is_v3 || !s_lpi_ready) {
        return 0;
    }
    const struct aarch64_pcie_topology *topo = its_get_topology();
    if (!topo || topo->its_count == 0U) {
        return 0;
    }

    uint32_t ready_count = 0U;
    uint32_t limit = topo->its_count;
    if (limit > AARCH64_GIC_MAX_ITS) {
        limit = AARCH64_GIC_MAX_ITS;
    }
    s_its_count = limit;

    for (uint32_t i = 0U; i < limit; i++) {
        if (!topo->its[i].valid || topo->its[i].reg_cpu_base == 0ULL) {
            continue;
        }
        int rc = its_init_one(&s_its[i], &topo->its[i], bootctx, i);
        if (rc == 0) {
            ready_count++;
        } else {
            ITS_LOG_WARN("[gicv3-its] ITS#%u init skipped/failed rc=%d\n", i, rc);
        }
    }
    return (ready_count > 0U) ? 0 : -ENODEV;
}

int gicv3_its_init_cpu(uint32_t cpu_id)
{
    if (!s_lpi_ready || cpu_id >= GIC_LPI_MAX_CPUS || !s_lpi_cpu_ready[cpu_id]) {
        return 0;
    }
    struct gicv3_redist_info ri;
    memset(&ri, 0, sizeof(ri));
    if (its_get_redist_info(cpu_id, &ri) != 0 || !ri.valid) {
        return -ENODEV;
    }

    int last_rc = 0;
    for (uint32_t i = 0U; i < s_its_count; i++) {
        struct gicv3_its_inst *its = &s_its[i];
        if (!its->ready) {
            continue;
        }
        if (!its->has_coll_table && cpu_id >= its->hcc) {
            last_rc = -ENOSPC;
            continue;
        }
        uint64_t rd_t = its_rd_target(its, &ri);
        struct its_cmd batch[3];
        its_build_mapc(&batch[0], cpu_id, rd_t, true);
        its_build_invall(&batch[1], cpu_id);
        its_build_sync(&batch[2], rd_t);
        int rc = its_submit_batch(its, batch, 3U);
        if (rc != 0) {
            last_rc = rc;
        }
    }
    return last_rc;
}

bool gicv3_its_ready(void)
{
    if (!s_lpi_ready) {
        return false;
    }
    for (uint32_t i = 0U; i < s_its_count; i++) {
        if (s_its[i].ready) {
            return true;
        }
    }
    return false;
}

/* ── Two-level indirect L2 allocation & DeviceID mapping ───────────── */
static int its_ensure_device_l2(struct gicv3_its_inst *its, uint32_t dev_id)
{
    if (its->dev_bits < 32U && (uint64_t)dev_id >= (1ULL << its->dev_bits)) {
        return -ERANGE;
    }
    if (!its->dev_indirect) {
        return 0;
    }
    if (its->entries_per_l2 == 0U) {
        return -ERANGE;
    }
    uint32_t l1_idx = dev_id / its->entries_per_l2;
    if (l1_idx >= its->l1_entries) {
        return -ERANGE;
    }

    uint64_t *l1 = (uint64_t *)its->dev_table_va;
    if ((l1[l1_idx] & GITS_BASER_VALID) != 0ULL) {
        return 0;
    }

    uint64_t l2_pa = 0ULL;
    void *l2_va = its_alloc_slices(its->dev_page_size, &l2_pa);
    if (!l2_va) {
        return -ENOMEM;
    }
    if (its->non_coherent) {
        its_flush_dcache(l2_va, its->dev_page_size);
    }
    l1[l1_idx] = (l2_pa & 0x0000FFFFFFFFF000ULL) | GITS_BASER_VALID;
    if (its->non_coherent) {
        its_flush_dcache(&l1[l1_idx], sizeof(uint64_t));
    }
    its_dsb_ishst();
    its->l2_alloc_count++;
    return 0;
}

/* ── PCIe RequesterID -> (ITS, DeviceID) resolution ────────────────── */
static struct gicv3_its_inst *its_find_by_phandle(uint32_t phandle)
{
    if (phandle == 0U) {
        return NULL;
    }
    for (uint32_t i = 0U; i < s_its_count; i++) {
        if (s_its[i].ready && s_its[i].phandle == phandle) {
            return &s_its[i];
        }
    }
    return NULL;
}

static struct gicv3_its_inst *its_find_by_acpi_id(uint32_t its_id)
{
    for (uint32_t i = 0U; i < s_its_count; i++) {
        if (s_its[i].ready && s_its[i].phandle == 0U && s_its[i].its_id == its_id) {
            return &s_its[i];
        }
    }
    return NULL;
}

static bool its_resolve_device(const struct pci_device *pdev,
                               struct gicv3_its_inst **out_its,
                               uint32_t *out_dev_id)
{
    struct gic_dev *gdev = its_gic_dev();
    if (!pdev || !gdev || !gdev->is_v3 || !s_lpi_ready) {
        return false;
    }
    const struct aarch64_pcie_topology *topo = its_get_topology();
    if (!topo || topo->root_count == 0U) {
        return false;
    }

    uint32_t rid = ((uint32_t)pdev->bus << 8) |
                   ((uint32_t)(pdev->slot & 0x1FU) << 3) |
                   ((uint32_t)(pdev->fn & 0x7U));

    for (uint32_t r = 0U; r < topo->root_count && r < AARCH64_PCIE_MAX_ROOTS; r++) {
        const struct aarch64_pcie_root_desc *root = &topo->roots[r];
        if (!root->valid || root->domain != pdev->domain) {
            continue;
        }
        if (pdev->bus < root->bus_start || pdev->bus > root->bus_end) {
            continue;
        }

        if (root->msi_map_count > 0U) {
            uint32_t nmaps = root->msi_map_count;
            if (nmaps > AARCH64_PCIE_MAX_MSI_MAPS) {
                nmaps = AARCH64_PCIE_MAX_MSI_MAPS;
            }
            for (uint32_t m = 0U; m < nmaps; m++) {
                const struct aarch64_pcie_msi_map *map = &root->msi_maps[m];
                if (map->is_iort) {
                    bool match = map->single_map ||
                                 (rid >= map->rid_base &&
                                  (uint64_t)rid <= (uint64_t)map->rid_base + (uint64_t)map->length);
                    if (!match) {
                        continue;
                    }
                    struct gicv3_its_inst *inst = its_find_by_acpi_id(map->msi_phandle);
                    if (!inst) {
                        continue;
                    }
                    uint32_t dev_id = map->single_map
                        ? map->out_base
                        : (map->out_base + (rid - map->rid_base));
                    if (out_its) *out_its = inst;
                    if (out_dev_id) *out_dev_id = dev_id;
                    return true;
                } else {
                    bool match = (map->length == 0U && rid >= map->rid_base) ||
                                 (rid >= map->rid_base &&
                                  (uint64_t)rid < (uint64_t)map->rid_base + (uint64_t)map->length);
                    if (!match) {
                        continue;
                    }
                    struct gicv3_its_inst *inst = its_find_by_phandle(map->msi_phandle);
                    if (!inst) {
                        continue;
                    }
                    if (out_its) *out_its = inst;
                    if (out_dev_id) *out_dev_id = map->out_base + (rid - map->rid_base);
                    return true;
                }
            }
        } else if (root->msi_phandle != 0U) {
            struct gicv3_its_inst *inst = its_find_by_phandle(root->msi_phandle);
            if (inst) {
                if (out_its) *out_its = inst;
                if (out_dev_id) *out_dev_id = rid;
                return true;
            }
        }
    }
    return false;
}

/* ── LPI bitmap helpers ────────────────────────────────────────────── */
static inline bool lpi_bit_get(uint32_t idx)
{
    return (s_lpi_alloc_bitmap[idx >> 6] & (1ULL << (idx & 63U))) != 0ULL;
}

static inline void lpi_bit_set(uint32_t idx)
{
    s_lpi_alloc_bitmap[idx >> 6] |= (1ULL << (idx & 63U));
}

static inline void lpi_bit_clear(uint32_t idx)
{
    s_lpi_alloc_bitmap[idx >> 6] &= ~(1ULL << (idx & 63U));
}

/* ── ITS device table (MAPD lifecycle) ─────────────────────────────── */
static struct its_device *its_find_device_locked(struct gicv3_its_inst *its,
                                                 uint32_t dev_id)
{
    for (uint32_t i = 0U; i < ITS_MAX_DEVICES; i++) {
        if (s_its_devices[i].in_use &&
            s_its_devices[i].its == its &&
            s_its_devices[i].device_id == dev_id) {
            return &s_its_devices[i];
        }
    }
    return NULL;
}

static uint32_t its_calc_event_id_bits(uint32_t nr_events, uint32_t max_bits)
{
    uint32_t bits = 1U;
    while (bits < max_bits && (1ULL << bits) < (uint64_t)nr_events) {
        bits++;
    }
    return bits;
}

static int its_get_or_map_device(struct gicv3_its_inst *its,
                                 uint32_t dev_id,
                                 uint32_t min_events,
                                 struct its_device **out_dev)
{
    unsigned long flags = 0;
    ITS_LOCK_IRQ(&s_dev_lock, flags);

    struct its_device *idev = its_find_device_locked(its, dev_id);
    if (idev) {
        if (min_events > idev->nr_events) {
            ITS_UNLOCK_IRQ(&s_dev_lock, flags);
            return -ENOSPC;
        }
        idev->refcount++;
        ITS_UNLOCK_IRQ(&s_dev_lock, flags);
        if (out_dev) *out_dev = idev;
        return 0;
    }

    int free_slot = -1;
    for (uint32_t i = 0U; i < ITS_MAX_DEVICES; i++) {
        if (!s_its_devices[i].in_use) {
            free_slot = (int)i;
            break;
        }
    }
    if (free_slot < 0) {
        ITS_UNLOCK_IRQ(&s_dev_lock, flags);
        return -ENOSPC;
    }
    s_its_devices[free_slot].in_use = true;
    s_its_devices[free_slot].its = its;
    s_its_devices[free_slot].device_id = dev_id;
    s_its_devices[free_slot].refcount = 1U;
    ITS_UNLOCK_IRQ(&s_dev_lock, flags);

    int l2_rc = its_ensure_device_l2(its, dev_id);
    if (l2_rc != 0) {
        goto fail_slot;
    }

    uint32_t target_events = (min_events > 32U) ? min_events : 32U;
    if (its->id_bits < 32U && (uint64_t)target_events > (1ULL << its->id_bits)) {
        target_events = (uint32_t)(1ULL << its->id_bits);
    }
    if (min_events > target_events) {
        l2_rc = -ENOSPC;
        goto fail_slot;
    }

    uint32_t ev_bits = its_calc_event_id_bits(target_events, its->id_bits);
    uint64_t raw_itt_bytes = (1ULL << ev_bits) * (uint64_t)its->itt_entry_size;
    if (raw_itt_bytes < 256ULL) {
        raw_itt_bytes = 256ULL;
    }
    uint64_t itt_pa = 0ULL;
    void *itt_va = its_alloc_slices((size_t)raw_itt_bytes, &itt_pa);
    if (!itt_va) {
        l2_rc = -ENOMEM;
        goto fail_slot;
    }
    if (its->non_coherent) {
        its_flush_dcache(itt_va, (size_t)raw_itt_bytes);
    }

    struct gicv3_redist_info ri0;
    memset(&ri0, 0, sizeof(ri0));
    if (its_get_redist_info(0U, &ri0) != 0 || !ri0.valid) {
        its_free_slices(itt_va, (size_t)raw_itt_bytes);
        l2_rc = -ENODEV;
        goto fail_slot;
    }

    struct its_cmd batch[2];
    its_build_mapd(&batch[0], dev_id, ev_bits, itt_pa, true);
    its_build_sync(&batch[1], its_rd_target(its, &ri0));
    l2_rc = its_submit_batch(its, batch, 2U);
    if (l2_rc != 0) {
        its_free_slices(itt_va, (size_t)raw_itt_bytes);
        goto fail_slot;
    }

    ITS_LOCK_IRQ(&s_dev_lock, flags);
    idev = &s_its_devices[free_slot];
    idev->event_id_bits = ev_bits;
    idev->nr_events = (uint32_t)(1ULL << ev_bits);
    idev->itt_va = itt_va;
    idev->itt_pa = itt_pa;
    idev->itt_bytes = (size_t)raw_itt_bytes;
    ITS_UNLOCK_IRQ(&s_dev_lock, flags);

    if (out_dev) *out_dev = idev;
    return 0;

fail_slot:
    ITS_LOCK_IRQ(&s_dev_lock, flags);
    memset(&s_its_devices[free_slot], 0, sizeof(s_its_devices[free_slot]));
    ITS_UNLOCK_IRQ(&s_dev_lock, flags);
    return l2_rc;
}

static void its_put_device(struct gicv3_its_inst *its, uint32_t dev_id)
{
    void *itt_va = NULL;
    size_t itt_bytes = 0U;
    uint32_t ev_bits = 1U;
    bool unmap = false;

    unsigned long flags = 0;
    ITS_LOCK_IRQ(&s_dev_lock, flags);
    struct its_device *idev = its_find_device_locked(its, dev_id);
    if (idev && idev->refcount > 0U) {
        idev->refcount--;
        if (idev->refcount == 0U) {
            itt_va = idev->itt_va;
            itt_bytes = idev->itt_bytes;
            ev_bits = idev->event_id_bits;
            memset(idev, 0, sizeof(*idev));
            unmap = true;
        }
    }
    ITS_UNLOCK_IRQ(&s_dev_lock, flags);

    if (unmap) {
        struct gicv3_redist_info ri0;
        memset(&ri0, 0, sizeof(ri0));
        if (its_get_redist_info(0U, &ri0) == 0 && ri0.valid) {
            struct its_cmd batch[2];
            its_build_mapd(&batch[0], dev_id, ev_bits, 0ULL, false);
            its_build_sync(&batch[1], its_rd_target(its, &ri0));
            (void)its_submit_batch(its, batch, 2U);
        }
        if (itt_va) {
            its_free_slices(itt_va, itt_bytes);
        }
    }
}

/* ── pci_msi_domain_ops implementation ─────────────────────────────── */
static void its_lpi_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    struct pci_msi_vector *vec = (struct pci_msi_vector *)(uintptr_t)param;
    if (vec && vec->handler) {
        vec->handler(intid, vec->ctx, regs);
    }
}

static bool gicv3_its_msi_supported(const struct pci_device *pdev)
{
    return its_resolve_device(pdev, NULL, NULL);
}

static int gicv3_its_msi_alloc_vectors(const struct pci_device *pdev,
                                       uint16_t count,
                                       bool contiguous_pow2,
                                       struct pci_msi_vector *out_vecs)
{
    if (!pdev || !out_vecs || count == 0U || count > PCI_MSI_MAX_VECTORS_PER_DEV) {
        return -EINVAL;
    }
    if (contiguous_pow2 && (count & (count - 1U)) != 0U) {
        return -EINVAL;
    }

    struct gicv3_its_inst *its = NULL;
    uint32_t dev_id = 0U;
    if (!its_resolve_device(pdev, &its, &dev_id)) {
        return -ENOTSUP;
    }

    /* Allocate `count` LPIs from the 1024-LPI pool. */
    uint32_t allocated[PCI_MSI_MAX_VECTORS_PER_DEV];
    uint16_t got = 0U;

    unsigned long flags = 0;
    ITS_LOCK_IRQ(&s_lpi_lock, flags);
    for (uint32_t idx = 0U; idx < GIC_LPI_POOL_SIZE && got < count; idx++) {
        if (!lpi_bit_get(idx)) {
            lpi_bit_set(idx);
            allocated[got++] = GIC_INTID_LPI_FIRST + idx;
        }
    }
    if (got < count) {
        for (uint16_t i = 0U; i < got; i++) {
            lpi_bit_clear(allocated[i] - GIC_INTID_LPI_FIRST);
        }
        ITS_UNLOCK_IRQ(&s_lpi_lock, flags);
        return -ENOSPC;
    }
    ITS_UNLOCK_IRQ(&s_lpi_lock, flags);

    int mrc = its_get_or_map_device(its, dev_id, count, NULL);
    if (mrc != 0) {
        ITS_LOCK_IRQ(&s_lpi_lock, flags);
        for (uint16_t i = 0U; i < count; i++) {
            lpi_bit_clear(allocated[i] - GIC_INTID_LPI_FIRST);
        }
        ITS_UNLOCK_IRQ(&s_lpi_lock, flags);
        return mrc;
    }

    uint64_t doorbell = its->reg_cpu_base + GITS_TRANSLATER_OFF;
    for (uint16_t i = 0U; i < count; i++) {
        memset(&out_vecs[i], 0, sizeof(out_vecs[i]));
        out_vecs[i].arch_irq = allocated[i];
        out_vecs[i].msg.address = doorbell;
        out_vecs[i].msg.data = (uint32_t)i; /* EventID 0..count-1 */
        out_vecs[i].allocated = true;
    }
    return 0;
}

static void gicv3_its_msi_free_vectors(const struct pci_device *pdev,
                                       struct pci_msi_vector *vecs,
                                       uint16_t count)
{
    if (!pdev || !vecs || count == 0U) {
        return;
    }
    unsigned long flags = 0;
    ITS_LOCK_IRQ(&s_lpi_lock, flags);
    for (uint16_t i = 0U; i < count; i++) {
        uint32_t lpi = vecs[i].arch_irq;
        if (lpi >= GIC_INTID_LPI_FIRST &&
            lpi < GIC_INTID_LPI_FIRST + GIC_LPI_POOL_SIZE) {
            lpi_bit_clear(lpi - GIC_INTID_LPI_FIRST);
        }
    }
    ITS_UNLOCK_IRQ(&s_lpi_lock, flags);

    struct gicv3_its_inst *its = NULL;
    uint32_t dev_id = 0U;
    if (its_resolve_device(pdev, &its, &dev_id)) {
        its_put_device(its, dev_id);
    }
}

static int gicv3_its_msi_bind_handler(const struct pci_device *pdev,
                                      struct pci_msi_vector *vec,
                                      pci_irq_handler_fn handler,
                                      void *ctx,
                                      const char *name)
{
    (void)name;
    if (!pdev || !vec || !handler) {
        return -EINVAL;
    }
    struct gicv3_its_inst *its = NULL;
    uint32_t dev_id = 0U;
    if (!its_resolve_device(pdev, &its, &dev_id)) {
        return -ENOTSUP;
    }

    uint32_t lpi = vec->arch_irq;
    if (lpi < GIC_INTID_LPI_FIRST ||
        lpi >= GIC_INTID_LPI_FIRST + GIC_LPI_POOL_SIZE) {
        return -EINVAL;
    }
    uint32_t slot = lpi - GIC_INTID_LPI_FIRST;
    uint32_t event_id = vec->msg.data;

    struct gicv3_redist_info ri0;
    memset(&ri0, 0, sizeof(ri0));
    if (its_get_redist_info(0U, &ri0) != 0 || !ri0.valid) {
        return -ENODEV;
    }

    if (__atomic_load_n(&s_lpi_handlers[slot].fn, __ATOMIC_ACQUIRE) != NULL) {
        return -EBUSY;
    }

    vec->handler = handler;
    vec->ctx = ctx;
    __atomic_store_n(&s_lpi_handlers[slot].param, (uint64_t)(uintptr_t)vec, __ATOMIC_RELAXED);
    __atomic_store_n(&s_lpi_handlers[slot].fn, its_lpi_trampoline, __ATOMIC_RELEASE);
    its_publish_handlers();

    /* Enable LPI in shared Configuration Table. */
    s_prop_table_va[slot] = (uint8_t)(GIC_LPI_DEFAULT_PRIO | GIC_LPI_PROP_ENABLE);
    if (s_lpi_non_coherent) {
        its_flush_dcache(&s_prop_table_va[slot], 1U);
    }
    its_dsb_ishst();

    struct its_cmd batch[3];
    its_build_mapti(&batch[0], dev_id, event_id, lpi, 0U);
    its_build_inv(&batch[1], dev_id, event_id);
    its_build_sync(&batch[2], its_rd_target(its, &ri0));

    int rc = its_submit_batch(its, batch, 3U);
    if (rc != 0) {
        s_prop_table_va[slot] = GIC_LPI_DEFAULT_PRIO;
        if (s_lpi_non_coherent) {
            its_flush_dcache(&s_prop_table_va[slot], 1U);
        }
        __atomic_store_n(&s_lpi_handlers[slot].fn, NULL, __ATOMIC_RELEASE);
        __atomic_store_n(&s_lpi_handlers[slot].param, 0ULL, __ATOMIC_RELAXED);
        its_publish_handlers();
        vec->handler = NULL;
        vec->ctx = NULL;
        return rc;
    }
    return 0;
}

static int gicv3_its_msi_unbind_handler(const struct pci_device *pdev,
                                        struct pci_msi_vector *vec)
{
    if (!pdev || !vec) {
        return -EINVAL;
    }
    struct gicv3_its_inst *its = NULL;
    uint32_t dev_id = 0U;
    if (!its_resolve_device(pdev, &its, &dev_id)) {
        return -ENOTSUP;
    }

    uint32_t lpi = vec->arch_irq;
    if (lpi < GIC_INTID_LPI_FIRST ||
        lpi >= GIC_INTID_LPI_FIRST + GIC_LPI_POOL_SIZE) {
        return -EINVAL;
    }
    uint32_t slot = lpi - GIC_INTID_LPI_FIRST;
    uint32_t event_id = vec->msg.data;

    /* Disable LPI in shared Configuration Table first. */
    s_prop_table_va[slot] = GIC_LPI_DEFAULT_PRIO;
    if (s_lpi_non_coherent) {
        its_flush_dcache(&s_prop_table_va[slot], 1U);
    }
    its_dsb_ishst();

    struct gicv3_redist_info ri0;
    memset(&ri0, 0, sizeof(ri0));
    if (its_get_redist_info(0U, &ri0) == 0 && ri0.valid) {
        struct its_cmd batch[3];
        its_build_inv(&batch[0], dev_id, event_id);
        its_build_discard(&batch[1], dev_id, event_id);
        its_build_sync(&batch[2], its_rd_target(its, &ri0));
        (void)its_submit_batch(its, batch, 3U);
    }

    __atomic_store_n(&s_lpi_handlers[slot].fn, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&s_lpi_handlers[slot].param, 0ULL, __ATOMIC_RELAXED);
    its_publish_handlers();
    return 0;
}

static int gicv3_its_msi_map_table(const struct pci_device *pdev,
                                   uint64_t table_phys,
                                   uint64_t table_bytes,
                                   void **out_virt)
{
    if (!its_resolve_device(pdev, NULL, NULL)) {
        if (out_virt) {
            *out_virt = NULL;
        }
        return -ENOTSUP;
    }
#if defined(OS01_HOST_TEST)
    (void)table_bytes;
    if (out_virt) {
        *out_virt = (void *)(uintptr_t)table_phys;
    }
    return 0;
#else
    return aarch64_pci_map_mmio_dev(pdev, table_phys, table_bytes, out_virt);
#endif
}

static void gicv3_its_msi_unmap_table(const struct pci_device *pdev,
                                      void *virt,
                                      uint64_t table_bytes)
{
    (void)pdev;
    (void)virt;
    (void)table_bytes;
}

static const struct pci_msi_domain_ops s_gicv3_its_msi_domain_ops = {
    .supported = gicv3_its_msi_supported,
    .alloc_vectors = gicv3_its_msi_alloc_vectors,
    .free_vectors = gicv3_its_msi_free_vectors,
    .bind_handler = gicv3_its_msi_bind_handler,
    .unbind_handler = gicv3_its_msi_unbind_handler,
    .map_msix_table = gicv3_its_msi_map_table,
    .unmap_msix_table = gicv3_its_msi_unmap_table,
};

const struct pci_msi_domain_ops *gicv3_its_msi_domain_ops(void)
{
    return &s_gicv3_its_msi_domain_ops;
}

/* ── Hosttest helpers ──────────────────────────────────────────────── */
#if defined(OS01_HOST_TEST)
void gicv3_its_reset_for_test(void)
{
    for (uint32_t b = 0U; b < s_slab_block_count; b++) {
        free(s_slab_blocks[b].virt_base);
    }
    memset(s_slab_blocks, 0, sizeof(s_slab_blocks));
    s_slab_block_count = 0U;

    memset(s_lpi_handlers, 0, sizeof(s_lpi_handlers));
    memset(s_lpi_alloc_bitmap, 0, sizeof(s_lpi_alloc_bitmap));
    s_prop_table_va = NULL;
    s_prop_table_pa = 0ULL;
    memset(s_pend_tables, 0, sizeof(s_pend_tables));
    memset(s_pend_tables_pa, 0, sizeof(s_pend_tables_pa));
    memset(s_lpi_cpu_ready, 0, sizeof(s_lpi_cpu_ready));
    s_lpi_ready = false;
    s_lpi_non_coherent = false;

    memset(s_its, 0, sizeof(s_its));
    s_its_count = 0U;
    memset(s_its_devices, 0, sizeof(s_its_devices));

    s_test_gic_dev = NULL;
    s_test_topo = NULL;
    s_test_redist_lookup = NULL;
    s_test_mmio_map = NULL;
    s_test_flush_fn = NULL;
    s_test_flush_inval_fn = NULL;
    s_test_cwriter_fn = NULL;
    s_test_read64_fn = NULL;
}

void gicv3_its_set_gic_dev_for_test(struct gic_dev *dev) { s_test_gic_dev = dev; }
void gicv3_its_set_topology_for_test(const struct aarch64_pcie_topology *topo) { s_test_topo = topo; }
void gicv3_its_set_redist_lookup_for_test(gicv3_its_redist_lookup_fn fn) { s_test_redist_lookup = fn; }
void gicv3_its_set_mmio_map_for_test(gicv3_its_mmio_map_fn fn) { s_test_mmio_map = fn; }
void gicv3_its_set_cache_hooks_for_test(gicv3_its_cache_hook_fn flush_fn,
                                        gicv3_its_cache_hook_fn flush_inval_fn)
{
    s_test_flush_fn = flush_fn;
    s_test_flush_inval_fn = flush_inval_fn;
}
void gicv3_its_set_cwriter_hook_for_test(gicv3_its_cwriter_hook_fn fn) { s_test_cwriter_fn = fn; }
void gicv3_its_set_read64_hook_for_test(gicv3_its_read64_hook_fn fn) { s_test_read64_fn = fn; }
bool gicv3_lpi_is_ready_for_test(void) { return s_lpi_ready; }
bool gicv3_lpi_is_non_coherent_for_test(void) { return s_lpi_non_coherent; }
uint8_t *gicv3_lpi_get_prop_table_for_test(void) { return s_prop_table_va; }
bool gicv3_its_is_non_coherent_for_test(uint32_t its_idx)
{
    return (its_idx < s_its_count) ? s_its[its_idx].non_coherent : false;
}
void *gicv3_its_get_cmd_queue_for_test(uint32_t its_idx)
{
    return (its_idx < s_its_count) ? (void *)s_its[its_idx].cmd_va : NULL;
}
uint32_t gicv3_its_get_l2_alloc_count_for_test(uint32_t its_idx)
{
    return (its_idx < s_its_count) ? s_its[its_idx].l2_alloc_count : 0U;
}
#endif
