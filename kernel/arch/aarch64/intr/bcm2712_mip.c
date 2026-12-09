/* kernel/arch/aarch64/intr/bcm2712_mip.c — BCM2712 MSI-X Input Peripheral (MIP) slot allocator */
#include <arch/aarch64/bcm2712_mip.h>
#include <arch/aarch64/ipi.h>
#include <log/log.h>
#include <errno.h>
#include <string.h>

#if defined(OS01_HOST_TEST)
#define MIP_LOCK_IRQ(flags)   do { (void)(flags); } while (0)
#define MIP_UNLOCK_IRQ(flags) do { (void)(flags); } while (0)
#else
#include <arch/spinlock.h>
static spinlock_T s_mip_lock = { .lock = 1UL };
#define MIP_LOCK_IRQ(flags)   do { (flags) = spin_lock_irqsave(&s_mip_lock); } while (0)
#define MIP_UNLOCK_IRQ(flags) spin_unlock_irqrestore(&s_mip_lock, (flags))
#endif

#define MIP_INT_CFGL_HOST    0x20U
#define MIP_INT_CFGH_HOST    0x30U
#define MIP_INT_MASKL_HOST   0x40U
#define MIP_INT_MASKH_HOST   0x50U
#define MIP_INT_MASKL_VPU    0x60U
#define MIP_INT_MASKH_VPU    0x70U
#define MIP_INT_STATUSL_HOST 0x80U
#define MIP_INT_STATUSH_HOST 0x90U
#define MIP_INT_STATUSL_VPU  0xa0U
#define MIP_INT_STATUSH_VPU  0xb0U

#define MIP_MAX_SLOTS 64U

struct bcm2712_mip_saved_slot {
    bool valid;
    struct gic_spi_state gic;
    bool mip_edge;
    bool mip_host_mask;
    bool mip_vpu_mask;
};

static bool s_slot_in_use[MIP_MAX_SLOTS];
static bool s_slot_quarantined[MIP_MAX_SLOTS];
static struct bcm2712_mip_saved_slot s_slot_saved[MIP_MAX_SLOTS];

static int mip_reg_read_bit(const struct aarch64_rp1_irq_platform *p,
                            uint32_t lo_off, uint32_t hw_slot, bool *bit_out)
{
    uint32_t off = lo_off + (hw_slot >= 32U ? 0x10U : 0U);
    uint32_t v = 0U;
    int rc = aarch64_rp1_mmio_read32(p, RP1_MMIO_MIP, off, &v);
    if (rc != 0)
        return rc;
    *bit_out = (v & (1U << (hw_slot % 32U))) != 0U;
    return 0;
}

static int mip_reg_write_bit(const struct aarch64_rp1_irq_platform *p,
                             uint32_t lo_off, uint32_t hw_slot, bool set)
{
    uint32_t off = lo_off + (hw_slot >= 32U ? 0x10U : 0U);
    uint32_t bit = 1U << (hw_slot % 32U);
    uint32_t v = 0U;
    int rc = aarch64_rp1_mmio_read32(p, RP1_MMIO_MIP, off, &v);
    if (rc != 0)
        return rc;
    if (set) v |= bit;
    else     v &= ~bit;
    rc = aarch64_rp1_mmio_write32(p, RP1_MMIO_MIP, off, v);
    if (rc != 0)
        return rc;
    uint32_t rb = 0U;
    rc = aarch64_rp1_mmio_read32(p, RP1_MMIO_MIP, off, &rb);
    if (rc != 0)
        return rc;
    return ((rb & bit) != 0U) == set ? 0 : -EIO;
}

static int mip_restore_hw_slot(const struct aarch64_rp1_irq_platform *p,
                               uint32_t hw_slot, bool edge,
                               bool host_mask, bool vpu_mask)
{
    if (mip_reg_write_bit(p, MIP_INT_MASKL_HOST, hw_slot, host_mask) != 0 ||
        mip_reg_write_bit(p, MIP_INT_MASKL_VPU, hw_slot, vpu_mask) != 0 ||
        mip_reg_write_bit(p, MIP_INT_CFGL_HOST, hw_slot, edge) != 0)
        return -EIO;
    return 0;
}

/* Returns 1 if clean, 0 if busy/in-use, -EIO on MIP MMIO read failure. */
static int mip_probe_slot_clean(const struct aarch64_rp1_irq_platform *p,
                                struct gic_dev *dev,
                                uint32_t hw_slot,
                                uint32_t intid,
                                struct gic_spi_state *st_out)
{
    if (s_slot_in_use[hw_slot] || s_slot_quarantined[hw_slot])
        return 0;
    if (gic_get_handler(intid, NULL) != NULL)
        return 0;

    struct gic_spi_state st;
    if (gic_spi_get_state(dev, intid, &st) != 0)
        return 0;
    if (st.enable || st.active || st.pending)
        return 0;

    bool host_pend = false, vpu_pend = false;
    if (mip_reg_read_bit(p, MIP_INT_STATUSL_HOST, hw_slot, &host_pend) != 0 ||
        mip_reg_read_bit(p, MIP_INT_STATUSL_VPU, hw_slot, &vpu_pend) != 0)
        return -EIO;
    if (host_pend || vpu_pend)
        return 0;

    if (st_out)
        *st_out = st;
    return 1;
}

static int mip_rollback_slot_locked(const struct aarch64_rp1_irq_platform *p,
                                    struct gic_dev *dev,
                                    uint32_t hw_slot,
                                    uint32_t intid)
{
    struct bcm2712_mip_saved_slot *sv = &s_slot_saved[hw_slot];
    (void)gic_spi_disable_sync(dev, intid);
    gic_clear_pending(dev, intid);

    if (sv->valid) {
        if (mip_restore_hw_slot(p, hw_slot, sv->mip_edge,
                                sv->mip_host_mask, sv->mip_vpu_mask) != 0 ||
            gic_spi_restore_state(dev, intid, &sv->gic) != 0) {
            (void)mip_reg_write_bit(p, MIP_INT_MASKL_HOST, hw_slot, true);
            s_slot_quarantined[hw_slot] = true;
            sv->valid = false;
            return -EIO;
        }
        sv->valid = false;
    }

    s_slot_in_use[hw_slot] = false;
    return 0;
}

int bcm2712_mip_alloc_slots(const struct aarch64_rp1_irq_platform *p,
                            uint16_t count,
                            bool contiguous_pow2,
                            uint32_t *out_hw_slots,
                            uint32_t *out_intids)
{
    if (!p || !p->valid || !p->desc.valid || !out_hw_slots || !out_intids ||
        count == 0U || count > MIP_MAX_SLOTS)
        return -EINVAL;
    if (contiguous_pow2 && (count & (count - 1U)) != 0U)
        return -EINVAL;

    struct gic_dev *dev = gic_dev_current();
    uint8_t bsp_target = gic_target_bit_get(0U);
    if (!dev || dev->is_v3 || bsp_target == 0U)
        return -ENODEV;

    uint32_t base_spi = p->desc.base_spi;
    uint32_t offset = p->desc.offset;
    uint32_t desc_count = p->desc.count;
    if (desc_count == 0U || offset >= MIP_MAX_SLOTS ||
        desc_count > MIP_MAX_SLOTS - offset)
        return -EINVAL;

    uint32_t hw_cap = dev->nr_intids;
    if (hw_cap > GIC_HANDLER_MAX)
        hw_cap = GIC_HANDLER_MAX;
    if ((uint64_t)GIC_INTID_SPI_FIRST + base_spi + offset + desc_count > hw_cap)
        return -ERANGE;
    if ((uint32_t)count > desc_count)
        return -ENOSPC;

    uint32_t chosen[MIP_MAX_SLOTS];
    uint16_t found = 0U;
    uint64_t flags = 0;

    MIP_LOCK_IRQ(flags);

    if (contiguous_pow2) {
        for (uint32_t slot = 0U; slot + count <= desc_count; slot++) {
            uint32_t start_hw = offset + slot;
            if ((start_hw & ((uint32_t)count - 1U)) != 0U)
                continue;
            bool ok = true;
            for (uint16_t i = 0U; i < count; i++) {
                uint32_t hw_slot = start_hw + i;
                uint32_t intid = GIC_INTID_SPI_FIRST + base_spi + hw_slot;
                int probe = mip_probe_slot_clean(p, dev, hw_slot, intid, NULL);
                if (probe < 0) {
                    MIP_UNLOCK_IRQ(flags);
                    return -EIO;
                }
                if (probe == 0) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                for (uint16_t i = 0U; i < count; i++)
                    chosen[i] = start_hw + i;
                found = count;
                break;
            }
        }
    } else {
        for (uint32_t slot = 0U; slot < desc_count && found < count; slot++) {
            uint32_t hw_slot = offset + slot;
            uint32_t intid = GIC_INTID_SPI_FIRST + base_spi + hw_slot;
            int probe = mip_probe_slot_clean(p, dev, hw_slot, intid, NULL);
            if (probe < 0) {
                MIP_UNLOCK_IRQ(flags);
                return -EIO;
            }
            if (probe > 0)
                chosen[found++] = hw_slot;
        }
    }

    if (found < count) {
        MIP_UNLOCK_IRQ(flags);
        return -ENOSPC;
    }

    for (uint16_t i = 0U; i < count; i++) {
        uint32_t hw_slot = chosen[i];
        uint32_t intid = GIC_INTID_SPI_FIRST + base_spi + hw_slot;
        struct gic_spi_state st;
        bool saved_edge = false, saved_hmask = false, saved_vmask = false;

        if (gic_spi_get_state(dev, intid, &st) != 0 ||
            mip_reg_read_bit(p, MIP_INT_CFGL_HOST, hw_slot, &saved_edge) != 0 ||
            mip_reg_read_bit(p, MIP_INT_MASKL_HOST, hw_slot, &saved_hmask) != 0 ||
            mip_reg_read_bit(p, MIP_INT_MASKL_VPU, hw_slot, &saved_vmask) != 0) {
            for (uint16_t j = 0U; j < i; j++) {
                (void)mip_rollback_slot_locked(p, dev, chosen[j],
                                               GIC_INTID_SPI_FIRST + base_spi + chosen[j]);
            }
            MIP_UNLOCK_IRQ(flags);
            return -EIO;
        }

        s_slot_in_use[hw_slot] = true;
        s_slot_saved[hw_slot].valid = true;
        s_slot_saved[hw_slot].gic = st;
        s_slot_saved[hw_slot].mip_edge = saved_edge;
        s_slot_saved[hw_slot].mip_host_mask = saved_hmask;
        s_slot_saved[hw_slot].mip_vpu_mask = saved_vmask;

        if (mip_reg_write_bit(p, MIP_INT_CFGL_HOST, hw_slot, true) != 0 ||
            mip_reg_write_bit(p, MIP_INT_MASKL_VPU, hw_slot, true) != 0 ||
            mip_reg_write_bit(p, MIP_INT_MASKL_HOST, hw_slot, false) != 0 ||
            gic_spi_set_edge(dev, intid, true) != 0 ||
            gic_irq_config(dev, intid, false, 0xA0U, bsp_target) != 0) {
            for (uint16_t j = 0U; j <= i; j++) {
                (void)mip_rollback_slot_locked(p, dev, chosen[j],
                                               GIC_INTID_SPI_FIRST + base_spi + chosen[j]);
            }
            MIP_UNLOCK_IRQ(flags);
            return -EIO;
        }

        out_hw_slots[i] = hw_slot;
        out_intids[i] = intid;
    }

    MIP_UNLOCK_IRQ(flags);
    return 0;
}

int bcm2712_mip_free_slot(const struct aarch64_rp1_irq_platform *p,
                          uint32_t hw_slot,
                          uint32_t intid)
{
    if (!p || !p->valid || hw_slot >= MIP_MAX_SLOTS)
        return -EINVAL;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || dev->is_v3 || !dev->gicd)
        return -ENODEV;

    uint64_t flags = 0;
    MIP_LOCK_IRQ(flags);
    if (!s_slot_in_use[hw_slot]) {
        MIP_UNLOCK_IRQ(flags);
        return 0;
    }
    int rc = mip_rollback_slot_locked(p, dev, hw_slot, intid);
    MIP_UNLOCK_IRQ(flags);
    return rc;
}

int bcm2712_mip_reserve(const struct aarch64_rp1_irq_platform *p,
                        gic_handler_fn handler, uint64_t param,
                        struct bcm2712_mip_route *out)
{
    if (!out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    if (!p || !p->valid || !p->desc.valid || !handler)
        return -EINVAL;

    struct gic_dev *dev = gic_dev_current();
    uint8_t bsp_target = gic_target_bit_get(0U);
    if (!dev || dev->is_v3 || bsp_target == 0U)
        return -ENODEV;

    uint32_t base_spi = p->desc.base_spi;
    uint32_t offset = p->desc.offset;
    uint32_t count = p->desc.count;
    if (count == 0U || offset >= MIP_MAX_SLOTS || count > MIP_MAX_SLOTS - offset)
        return -EINVAL;
    if ((uint64_t)GIC_INTID_SPI_FIRST + base_spi + offset + count > dev->nr_intids)
        return -ERANGE;

    uint64_t flags = 0;
    MIP_LOCK_IRQ(flags);

    for (uint32_t slot = 0U; slot < count; slot++) {
        uint32_t hw_slot = offset + slot;
        uint32_t intid = GIC_INTID_SPI_FIRST + base_spi + hw_slot;
        struct gic_spi_state st;
        int probe = mip_probe_slot_clean(p, dev, hw_slot, intid, &st);
        if (probe < 0) {
            MIP_UNLOCK_IRQ(flags);
            return -EIO;
        }
        if (probe == 0)
            continue;

        bool saved_edge = false, saved_hmask = false, saved_vmask = false;
        if (mip_reg_read_bit(p, MIP_INT_CFGL_HOST, hw_slot, &saved_edge) != 0 ||
            mip_reg_read_bit(p, MIP_INT_MASKL_HOST, hw_slot, &saved_hmask) != 0 ||
            mip_reg_read_bit(p, MIP_INT_MASKL_VPU, hw_slot, &saved_vmask) != 0) {
            MIP_UNLOCK_IRQ(flags);
            return -EIO;
        }

        if (gic_register_handler(intid, handler, param, "bcm2712-mip") != 0)
            continue;

        s_slot_in_use[hw_slot] = true;
        out->valid = true;
        out->plat = p;
        out->slot = slot;
        out->hw_slot = hw_slot;
        out->intid = intid;
        out->address = p->desc.msi_pci_addr;
        out->data = hw_slot;
        out->handler = handler;
        out->param = param;
        out->saved_gic = st;
        out->saved_mip_edge = saved_edge;
        out->saved_mip_host_mask = saved_hmask;
        out->saved_mip_vpu_mask = saved_vmask;

        if (mip_reg_write_bit(p, MIP_INT_CFGL_HOST, hw_slot, true) != 0 ||
            mip_reg_write_bit(p, MIP_INT_MASKL_VPU, hw_slot, true) != 0 ||
            mip_reg_write_bit(p, MIP_INT_MASKL_HOST, hw_slot, false) != 0 ||
            gic_spi_set_edge(dev, intid, true) != 0 ||
            gic_irq_config(dev, intid, false, 0x00U, bsp_target) != 0) {
            if (mip_restore_hw_slot(p, hw_slot, saved_edge, saved_hmask, saved_vmask) != 0 ||
                gic_spi_restore_state(dev, intid, &st) != 0) {
                s_slot_quarantined[hw_slot] = true;
                out->quarantined = true;
                MIP_UNLOCK_IRQ(flags);
                return -EIO;
            }
            (void)gic_unregister_handler(intid);
            s_slot_in_use[hw_slot] = false;
            memset(out, 0, sizeof(*out));
            MIP_UNLOCK_IRQ(flags);
            return -EIO;
        }
        MIP_UNLOCK_IRQ(flags);
        return 0;
    }

    MIP_UNLOCK_IRQ(flags);
    return -ENOSPC;
}

int bcm2712_mip_enable(struct bcm2712_mip_route *route)
{
    if (!route || !route->valid || route->quarantined)
        return -EINVAL;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || !dev->gicd)
        return -ENODEV;
    if (gic_irq_enable(dev, route->intid) != 0)
        return -EIO;
    struct gic_spi_state st;
    if (gic_spi_get_state(dev, route->intid, &st) != 0 || !st.enable) {
        if (gic_irq_disable(dev, route->intid) != 0 ||
            gic_spi_get_state(dev, route->intid, &st) != 0 || st.enable) {
            uint64_t flags = 0;
            MIP_LOCK_IRQ(flags);
            s_slot_quarantined[route->hw_slot] = true;
            MIP_UNLOCK_IRQ(flags);
            route->quarantined = true;
        }
        return -EIO;
    }
    return 0;
}

int bcm2712_mip_disable(struct bcm2712_mip_route *route)
{
    if (!route || !route->valid)
        return -EINVAL;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || !dev->gicd)
        return -ENODEV;
    if (gic_irq_disable(dev, route->intid) != 0)
        return -EIO;
    struct gic_spi_state st;
    if (gic_spi_get_state(dev, route->intid, &st) != 0 || st.enable)
        return -EIO;
    return 0;
}

bool bcm2712_mip_pending(const struct bcm2712_mip_route *route)
{
    if (!route || !route->valid)
        return false;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || !dev->gicd)
        return false;
    struct gic_spi_state st;
    if (gic_spi_get_state(dev, route->intid, &st) != 0)
        return false;
    return st.pending;
}

bool bcm2712_mip_is_quiescent(const struct bcm2712_mip_route *route)
{
    if (!route || !route->valid)
        return false;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || !dev->gicd)
        return false;
    struct gic_spi_state st;
    if (gic_spi_get_state(dev, route->intid, &st) != 0)
        return false;
    return !st.pending && !st.active;
}

int bcm2712_mip_clear_probe(struct bcm2712_mip_route *route)
{
    if (!route || !route->valid || !route->plat)
        return -EINVAL;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || !dev->gicd)
        return -ENODEV;

    gic_clear_pending(dev, route->intid);
    struct gic_spi_state st;
    if (gic_spi_get_state(dev, route->intid, &st) != 0 || st.pending || st.active) {
        log_warn("[bcm2712-mip] clear_probe gic_pending=%u active=%u en=%u\n",
                 (unsigned)st.pending, (unsigned)st.active, (unsigned)st.enable);
        return -EIO;
    }

    bool host_pend = true;
    if (mip_reg_read_bit(route->plat, MIP_INT_STATUSL_HOST, route->hw_slot, &host_pend) != 0)
        return -EIO;
    if (host_pend) {
        log_warn("[bcm2712-mip] clear_probe host_pend=%u\n", (unsigned)host_pend);
        return -EIO;
    }
    return 0;
}

int bcm2712_mip_release(struct bcm2712_mip_route *route, bool quiescent)
{
    if (!route || !route->valid || !route->plat)
        return -EINVAL;
    struct gic_dev *dev = gic_dev_current();
    if (!dev || !dev->gicd)
        return -ENODEV;

    uint64_t flags = 0;
    MIP_LOCK_IRQ(flags);

    if (bcm2712_mip_disable(route) != 0 || !quiescent) {
        (void)mip_reg_write_bit(route->plat, MIP_INT_MASKL_HOST, route->hw_slot, true);
        s_slot_quarantined[route->hw_slot] = true;
        route->quarantined = true;
        MIP_UNLOCK_IRQ(flags);
        return -EIO;
    }

    if (mip_restore_hw_slot(route->plat, route->hw_slot,
                            route->saved_mip_edge,
                            route->saved_mip_host_mask,
                            route->saved_mip_vpu_mask) != 0 ||
        gic_spi_restore_state(dev, route->intid, &route->saved_gic) != 0) {
        (void)mip_reg_write_bit(route->plat, MIP_INT_MASKL_HOST, route->hw_slot, true);
        s_slot_quarantined[route->hw_slot] = true;
        route->quarantined = true;
        MIP_UNLOCK_IRQ(flags);
        return -EIO;
    }

    (void)gic_unregister_handler(route->intid);
    s_slot_in_use[route->hw_slot] = false;
    route->valid = false;
    MIP_UNLOCK_IRQ(flags);
    return 0;
}

#ifdef OS01_HOST_TEST
void bcm2712_mip_reset_for_test(void)
{
    memset(s_slot_in_use, 0, sizeof(s_slot_in_use));
    memset(s_slot_quarantined, 0, sizeof(s_slot_quarantined));
    memset(s_slot_saved, 0, sizeof(s_slot_saved));
}
#endif
