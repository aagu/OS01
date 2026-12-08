/* kernel/bus/pci/msi.c — Architecture-neutral PCI MSI / MSI-X core */
#include <bus/pci/pci.h>
#include <bus/pci/msi.h>
#include <arch/pci_msi.h>
#include <memory/slab.h>
#include <errno.h>
#include <string.h>

#define PCI_REG_COMMAND         0x04U
#define PCI_REG_CAP_PTR         0x34U
#define PCI_STATUS_CAP_LIST     (1U << 20)
#define PCI_CMD_MEMORY_SPACE    (1U << 1)
#define PCI_CMD_INTX_DISABLE    (1U << 10)

#define PCI_CAP_ID_MSI          0x05U
#define PCI_CAP_ID_MSIX         0x11U

#define PCI_MSI_CTRL_ENABLE     (1U << 0)
#define PCI_MSI_CTRL_MMC_SHIFT  1U
#define PCI_MSI_CTRL_MMC_MASK   0x7U
#define PCI_MSI_CTRL_MME_SHIFT  4U
#define PCI_MSI_CTRL_MME_MASK   0x7U
#define PCI_MSI_CTRL_64BIT      (1U << 7)
#define PCI_MSI_CTRL_PVM        (1U << 8)

#define PCI_MSIX_CTRL_TBL_MASK  0x07FFU
#define PCI_MSIX_CTRL_FUNC_MASK (1U << 14)
#define PCI_MSIX_CTRL_ENABLE    (1U << 15)
#define PCI_MSIX_VEC_MASKED     1U

#define PCI_CONFIG_STD_LIMIT    0x100U

struct pci_msi_caps {
    bool     has_msi;
    uint8_t  msi_cap;
    uint16_t msi_max;
    bool     msi_64bit;
    bool     msi_pvm;
    bool     msi_valid;

    bool     has_msix;
    uint8_t  msix_cap;
    uint16_t msix_max;
    uint8_t  msix_bir;
    uint32_t msix_tbl_off;
    bool     msix_valid;
};

static inline uint32_t pci_cap_set_ctrl(uint32_t dword, uint16_t ctrl)
{
    return (dword & 0xFFFFU) | ((uint32_t)ctrl << 16);
}

static inline uint16_t pci_cap_get_ctrl(uint32_t dword)
{
    return (uint16_t)(dword >> 16);
}

static int pci_cmd_update_bits(struct pci_device *pdev, uint16_t set_bits, uint16_t clear_bits)
{
    uint32_t cmd_status = 0;
    int rc = pci_config_read32(pdev, PCI_REG_COMMAND, &cmd_status);
    if (rc != 0) {
        return rc;
    }
    /* Clear upper 16 bits (PCI_STATUS W1C bits) when writing PCI_COMMAND. */
    uint32_t cmd = (cmd_status & 0xFFFFU);
    cmd = (cmd & ~(uint32_t)clear_bits) | (uint32_t)set_bits;
    return pci_config_write32(pdev, PCI_REG_COMMAND, cmd);
}

static int pci_msi_scan_caps(struct pci_device *pdev, struct pci_msi_caps *out)
{
    memset(out, 0, sizeof(*out));
    if (!pdev) {
        return -EINVAL;
    }

    uint32_t cmd_status = 0;
    int rc = pci_config_read32(pdev, PCI_REG_COMMAND, &cmd_status);
    if (rc != 0) {
        return rc;
    }
    if (!(cmd_status & PCI_STATUS_CAP_LIST)) {
        return 0;
    }

    uint32_t cap_reg = 0;
    rc = pci_config_read32(pdev, PCI_REG_CAP_PTR, &cap_reg);
    if (rc != 0) {
        return rc;
    }
    uint8_t cap_ptr = (uint8_t)(cap_reg & 0xFFU);

    uint64_t visited[4] = {0, 0, 0, 0};
    unsigned int steps = 0;

    while (cap_ptr != 0) {
        if (cap_ptr < 0x40U || (cap_ptr & 3U) != 0 || cap_ptr > 0xFCU) {
            return -EINVAL;
        }
        uint64_t bit = 1ULL << (cap_ptr & 63U);
        if (visited[cap_ptr >> 6] & bit) {
            return -ELOOP;
        }
        visited[cap_ptr >> 6] |= bit;
        if (++steps > 48U) {
            return -ELOOP;
        }

        uint32_t dword = 0;
        rc = pci_config_read32(pdev, cap_ptr, &dword);
        if (rc != 0) {
            return rc;
        }

        uint8_t cap_id = (uint8_t)(dword & 0xFFU);
        uint16_t ctrl = pci_cap_get_ctrl(dword);

        if (cap_id == PCI_CAP_ID_MSI && !out->has_msi) {
            out->has_msi = true;
            out->msi_cap = cap_ptr;
            uint16_t mmc = (uint16_t)((ctrl >> PCI_MSI_CTRL_MMC_SHIFT) & PCI_MSI_CTRL_MMC_MASK);
            bool is_64 = (ctrl & PCI_MSI_CTRL_64BIT) != 0;
            bool has_pvm = (ctrl & PCI_MSI_CTRL_PVM) != 0;
            uint32_t req_len = is_64 ? (has_pvm ? 0x18U : 0x10U)
                                     : (has_pvm ? 0x14U : 0x0CU);

            if (mmc <= 5U && (uint32_t)cap_ptr + req_len <= PCI_CONFIG_STD_LIMIT) {
                out->msi_max = (uint16_t)(1U << mmc);
                out->msi_64bit = is_64;
                out->msi_pvm = has_pvm;
                out->msi_valid = true;
            }
        } else if (cap_id == PCI_CAP_ID_MSIX && !out->has_msix) {
            out->has_msix = true;
            out->msix_cap = cap_ptr;
            if ((uint32_t)cap_ptr + 0x0CU <= PCI_CONFIG_STD_LIMIT) {
                uint32_t table_reg = 0;
                rc = pci_config_read32(pdev, (uint16_t)(cap_ptr + 4U), &table_reg);
                if (rc != 0) {
                    return rc;
                }
                out->msix_max = (uint16_t)((ctrl & PCI_MSIX_CTRL_TBL_MASK) + 1U);
                out->msix_bir = (uint8_t)(table_reg & 0x07U);
                out->msix_tbl_off = table_reg & ~0x07U;
                out->msix_valid = true;
            }
        }

        cap_ptr = (uint8_t)((dword >> 8) & 0xFFU);
    }

    return 0;
}

static uint16_t round_down_pow2_u16(uint16_t v)
{
    uint16_t p = 1;
    while ((uint32_t)p * 2U <= (uint32_t)v) {
        p = (uint16_t)(p * 2U);
    }
    return p;
}

static uint8_t log2_pow2_u16(uint16_t v)
{
    uint8_t shift = 0;
    while (v > 1U) {
        v >>= 1;
        shift++;
    }
    return shift;
}

static int pci_msi_set_enable_hw(struct pci_device *pdev, uint8_t cap_off, bool enable)
{
    uint32_t dword = 0;
    int rc = pci_config_read32(pdev, cap_off, &dword);
    if (rc != 0) {
        return rc;
    }
    uint16_t ctrl = pci_cap_get_ctrl(dword);
    if (enable) {
        ctrl |= PCI_MSI_CTRL_ENABLE;
    } else {
        ctrl &= (uint16_t)~PCI_MSI_CTRL_ENABLE;
    }
    return pci_config_write32(pdev, cap_off, pci_cap_set_ctrl(dword, ctrl));
}

static int pci_msix_set_ctrl_hw(struct pci_device *pdev, uint8_t cap_off,
                                bool enable, bool func_mask)
{
    uint32_t dword = 0;
    int rc = pci_config_read32(pdev, cap_off, &dword);
    if (rc != 0) {
        return rc;
    }
    uint16_t ctrl = pci_cap_get_ctrl(dword);
    if (enable) {
        ctrl |= PCI_MSIX_CTRL_ENABLE;
    } else {
        ctrl &= (uint16_t)~PCI_MSIX_CTRL_ENABLE;
    }
    if (func_mask) {
        ctrl |= PCI_MSIX_CTRL_FUNC_MASK;
    } else {
        ctrl &= (uint16_t)~PCI_MSIX_CTRL_FUNC_MASK;
    }
    return pci_config_write32(pdev, cap_off, pci_cap_set_ctrl(dword, ctrl));
}

static inline uint16_t msi_mask_reg_offset(const struct pci_msi_state *st)
{
    return (uint16_t)(st->cap_offset + (st->is_64bit ? 0x10U : 0x0CU));
}

static int pci_msi_mask_vec_hw(struct pci_device *pdev, uint16_t vec_idx, bool mask)
{
    struct pci_msi_state *st = &pdev->msi;

    if (st->mode == PCI_IRQ_MODE_MSIX) {
        if (!st->msix_tbl_virt) {
            return -EINVAL;
        }
        volatile uint32_t *entry = (volatile uint32_t *)st->msix_tbl_virt;
        uint32_t idx = (uint32_t)vec_idx * 4U + 3U;
        uint32_t val = entry[idx];
        if (mask) {
            val |= PCI_MSIX_VEC_MASKED;
        } else {
            val &= ~PCI_MSIX_VEC_MASKED;
        }
        entry[idx] = val;
        /* Read back to flush posted MMIO write before continuing. */
        (void)entry[idx];
        st->vectors[vec_idx].masked = mask;
        return 0;
    }

    if (st->mode == PCI_IRQ_MODE_MSI) {
        if (!st->has_pvm) {
            return -ENOTSUP;
        }
        uint16_t mask_off = msi_mask_reg_offset(st);
        uint32_t bits = 0;
        int rc = pci_config_read32(pdev, mask_off, &bits);
        if (rc != 0) {
            return rc;
        }
        uint32_t bit = 1U << vec_idx;
        if (mask) {
            bits |= bit;
        } else {
            bits &= ~bit;
        }
        rc = pci_config_write32(pdev, mask_off, bits);
        if (rc != 0) {
            return rc;
        }
        st->vectors[vec_idx].masked = mask;
        return 0;
    }

    return -EINVAL;
}

int pci_msi_cap_info(struct pci_device *pdev, uint16_t *out_msi_max, uint16_t *out_msix_max)
{
    if (out_msi_max) {
        *out_msi_max = 0;
    }
    if (out_msix_max) {
        *out_msix_max = 0;
    }
    if (!pdev) {
        return -EINVAL;
    }

    struct pci_msi_caps caps;
    int rc = pci_msi_scan_caps(pdev, &caps);
    if (rc != 0) {
        return rc;
    }

    if (out_msi_max) {
        *out_msi_max = caps.msi_valid ? caps.msi_max : 0;
    }
    if (out_msix_max) {
        *out_msix_max = caps.msix_valid ? caps.msix_max : 0;
    }
    return 0;
}

static int pci_alloc_msix_locked(struct pci_device *pdev,
                                 const struct pci_msi_domain_ops *domain,
                                 const struct pci_msi_caps *caps,
                                 uint16_t min_vecs,
                                 uint16_t max_vecs)
{
    if (!caps->has_msix || !caps->msix_valid) {
        return -ENOTSUP;
    }
    if (!domain->map_msix_table || !domain->unmap_msix_table) {
        return -ENOTSUP;
    }

    uint16_t want = max_vecs;
    if (want > caps->msix_max) {
        want = caps->msix_max;
    }
    if (want < min_vecs) {
        return -ENOSPC;
    }

    if (caps->msix_bir >= 6U) {
        return -EINVAL;
    }
    enum pci_bar_kind kind = pdev->bars[caps->msix_bir].kind;
    if (kind != PCI_BAR_MMIO32 && kind != PCI_BAR_MMIO64) {
        return -EINVAL;
    }

    uint64_t tbl_bytes = (uint64_t)caps->msix_max * 16ULL;
    if (tbl_bytes == 0 || (uint64_t)caps->msix_tbl_off > UINT64_MAX - tbl_bytes) {
        return -EINVAL;
    }

    uint64_t table_phys = 0;
    int rc = pci_bar_window(pdev, caps->msix_bir, kind,
                            caps->msix_tbl_off, tbl_bytes, &table_phys);
    if (rc != 0) {
        return rc;
    }

    /* Ensure Memory Space decode is enabled so MSI-X Table BAR writes land. */
    rc = pci_cmd_update_bits(pdev, PCI_CMD_MEMORY_SPACE, 0);
    if (rc != 0) {
        return rc;
    }

    /* Keep MSI-X disabled and Function Mask set while programming the table. */
    rc = pci_msix_set_ctrl_hw(pdev, caps->msix_cap, false, true);
    if (rc != 0) {
        return rc;
    }

    void *table_virt = NULL;
    rc = domain->map_msix_table(pdev, table_phys, tbl_bytes, &table_virt);
    if (rc != 0 || !table_virt) {
        (void)pci_msix_set_ctrl_hw(pdev, caps->msix_cap, false, false);
        return (rc != 0) ? rc : -ENOMEM;
    }

    struct pci_msi_vector *vecs = (struct pci_msi_vector *)kmalloc(
        (size_t)want * sizeof(struct pci_msi_vector));
    if (!vecs) {
        domain->unmap_msix_table(pdev, table_virt, tbl_bytes);
        (void)pci_msix_set_ctrl_hw(pdev, caps->msix_cap, false, false);
        return -ENOMEM;
    }
    memset(vecs, 0, (size_t)want * sizeof(struct pci_msi_vector));

    rc = domain->alloc_vectors(pdev, want, false, vecs);
    if (rc != 0) {
        kfree(vecs);
        domain->unmap_msix_table(pdev, table_virt, tbl_bytes);
        (void)pci_msix_set_ctrl_hw(pdev, caps->msix_cap, false, false);
        return rc;
    }

    /* Pre-mask every hardware table entry so stale entries cannot fire. */
    volatile uint32_t *entry = (volatile uint32_t *)table_virt;
    for (uint16_t i = 0; i < caps->msix_max; i++) {
        entry[(uint32_t)i * 4U + 3U] = PCI_MSIX_VEC_MASKED;
    }

    /* Program allocated entries with per-vector mask still set. */
    for (uint16_t i = 0; i < want; i++) {
        uint64_t addr = vecs[i].msg.address;
        entry[(uint32_t)i * 4U + 0U] = (uint32_t)(addr & 0xFFFFFFFFULL);
        entry[(uint32_t)i * 4U + 1U] = (uint32_t)(addr >> 32);
        entry[(uint32_t)i * 4U + 2U] = vecs[i].msg.data;
        entry[(uint32_t)i * 4U + 3U] = PCI_MSIX_VEC_MASKED;
        vecs[i].allocated = true;
        vecs[i].registered = false;
        vecs[i].masked = true;
    }

    /* Read back last programmed vector control to flush posted writes. */
    (void)entry[(uint32_t)(want - 1U) * 4U + 3U];

    /* Disable competing MSI capability if present, then disable INTx. */
    if (caps->has_msi) {
        rc = pci_msi_set_enable_hw(pdev, caps->msi_cap, false);
        if (rc != 0) {
            goto fail;
        }
    }

    rc = pci_cmd_update_bits(pdev, PCI_CMD_INTX_DISABLE, 0);
    if (rc != 0) {
        goto fail;
    }

    /* Enable MSI-X and clear Function Mask (all vectors remain per-vector masked). */
    rc = pci_msix_set_ctrl_hw(pdev, caps->msix_cap, true, false);
    if (rc != 0) {
        goto fail;
    }

    pdev->msi.mode = PCI_IRQ_MODE_MSIX;
    pdev->msi.cap_offset = caps->msix_cap;
    pdev->msi.is_64bit = true;
    pdev->msi.has_pvm = true;
    pdev->msi.hw_max_vecs = caps->msix_max;
    pdev->msi.nr_vectors = want;
    pdev->msi.msix_bir = caps->msix_bir;
    pdev->msi.msix_tbl_off = caps->msix_tbl_off;
    pdev->msi.msix_tbl_phys = table_phys;
    pdev->msi.msix_tbl_virt = table_virt;
    pdev->msi.msix_tbl_bytes = tbl_bytes;
    pdev->msi.vectors = vecs;
    return (int)want;

fail:
    (void)pci_msix_set_ctrl_hw(pdev, caps->msix_cap, false, false);
    if (domain->free_vectors) {
        domain->free_vectors(pdev, vecs, want);
    }
    kfree(vecs);
    domain->unmap_msix_table(pdev, table_virt, tbl_bytes);
    return rc;
}

static int pci_alloc_msi_locked(struct pci_device *pdev,
                                const struct pci_msi_domain_ops *domain,
                                const struct pci_msi_caps *caps,
                                uint16_t min_vecs,
                                uint16_t max_vecs)
{
    if (!caps->has_msi) {
        return -ENOTSUP;
    }
    if (!caps->msi_valid) {
        return -EINVAL;
    }

    uint16_t limit = max_vecs;
    if (limit > caps->msi_max) {
        limit = caps->msi_max;
    }
    uint16_t want = round_down_pow2_u16(limit);
    if (want < min_vecs) {
        return -ENOSPC;
    }

    struct pci_msi_vector *vecs = (struct pci_msi_vector *)kmalloc(
        (size_t)want * sizeof(struct pci_msi_vector));
    if (!vecs) {
        return -ENOMEM;
    }
    memset(vecs, 0, (size_t)want * sizeof(struct pci_msi_vector));

    bool need_contig = (want > 1U);
    int rc = domain->alloc_vectors(pdev, want, need_contig, vecs);
    if (rc != 0) {
        kfree(vecs);
        return rc;
    }

    /* Validate 32-bit address limit when device lacks 64-bit MSI address support. */
    if (!caps->msi_64bit && vecs[0].msg.address > 0xFFFFFFFFULL) {
        rc = -EOVERFLOW;
        goto fail;
    }

    /* Validate contiguous power-of-2 MSI invariant when want > 1. */
    if (need_contig) {
        uint64_t base_addr = vecs[0].msg.address;
        uint32_t base_data = vecs[0].msg.data;
        if ((base_data & ((uint32_t)want - 1U)) != 0) {
            rc = -EINVAL;
            goto fail;
        }
        for (uint16_t i = 1; i < want; i++) {
            if (vecs[i].msg.address != base_addr || vecs[i].msg.data != base_data + i) {
                rc = -EINVAL;
                goto fail;
            }
        }
    }

    /* Disable MSI while programming registers. */
    rc = pci_msi_set_enable_hw(pdev, caps->msi_cap, false);
    if (rc != 0) {
        goto fail;
    }

    /* Mask all vectors via PVM if supported. */
    if (caps->msi_pvm) {
        uint16_t mask_off = (uint16_t)(caps->msi_cap + (caps->msi_64bit ? 0x10U : 0x0CU));
        rc = pci_config_write32(pdev, mask_off, 0xFFFFFFFFU);
        if (rc != 0) {
            goto fail;
        }
    }

    /* Write Message Address (32 or 64 bit) and Message Data (16-bit). */
    uint64_t addr = vecs[0].msg.address;
    rc = pci_config_write32(pdev, (uint16_t)(caps->msi_cap + 0x04U),
                            (uint32_t)(addr & 0xFFFFFFFFULL));
    if (rc != 0) {
        goto fail;
    }
    if (caps->msi_64bit) {
        rc = pci_config_write32(pdev, (uint16_t)(caps->msi_cap + 0x08U),
                                (uint32_t)(addr >> 32));
        if (rc != 0) {
            goto fail;
        }
        rc = pci_config_write32(pdev, (uint16_t)(caps->msi_cap + 0x0CU),
                                vecs[0].msg.data & 0xFFFFU);
        if (rc != 0) {
            goto fail;
        }
    } else {
        rc = pci_config_write32(pdev, (uint16_t)(caps->msi_cap + 0x08U),
                                vecs[0].msg.data & 0xFFFFU);
        if (rc != 0) {
            goto fail;
        }
    }

    /* Disable competing MSI-X capability if present, then disable INTx. */
    if (caps->has_msix) {
        rc = pci_msix_set_ctrl_hw(pdev, caps->msix_cap, false, false);
        if (rc != 0) {
            goto fail;
        }
    }

    rc = pci_cmd_update_bits(pdev, PCI_CMD_INTX_DISABLE, 0);
    if (rc != 0) {
        goto fail;
    }

    /* Program MME; set MSI Enable now only when PVM masks all vectors. */
    uint32_t dword = 0;
    rc = pci_config_read32(pdev, caps->msi_cap, &dword);
    if (rc != 0) {
        goto fail;
    }
    uint16_t ctrl = pci_cap_get_ctrl(dword);
    ctrl &= (uint16_t)~((uint16_t)PCI_MSI_CTRL_MME_MASK << PCI_MSI_CTRL_MME_SHIFT);
    ctrl |= (uint16_t)((uint16_t)log2_pow2_u16(want) << PCI_MSI_CTRL_MME_SHIFT);
    if (caps->msi_pvm) {
        ctrl |= PCI_MSI_CTRL_ENABLE;
    } else {
        ctrl &= (uint16_t)~PCI_MSI_CTRL_ENABLE;
    }
    rc = pci_config_write32(pdev, caps->msi_cap, pci_cap_set_ctrl(dword, ctrl));
    if (rc != 0) {
        goto fail;
    }

    for (uint16_t i = 0; i < want; i++) {
        vecs[i].allocated = true;
        vecs[i].registered = false;
        vecs[i].masked = true;
    }

    pdev->msi.mode = PCI_IRQ_MODE_MSI;
    pdev->msi.cap_offset = caps->msi_cap;
    pdev->msi.is_64bit = caps->msi_64bit;
    pdev->msi.has_pvm = caps->msi_pvm;
    pdev->msi.hw_max_vecs = caps->msi_max;
    pdev->msi.nr_vectors = want;
    pdev->msi.msix_bir = 0;
    pdev->msi.msix_tbl_off = 0;
    pdev->msi.msix_tbl_phys = 0;
    pdev->msi.msix_tbl_virt = NULL;
    pdev->msi.msix_tbl_bytes = 0;
    pdev->msi.vectors = vecs;
    return (int)want;

fail:
    (void)pci_msi_set_enable_hw(pdev, caps->msi_cap, false);
    if (domain->free_vectors) {
        domain->free_vectors(pdev, vecs, want);
    }
    kfree(vecs);
    return rc;
}

int pci_alloc_irq_vectors(struct pci_device *pdev, uint16_t min_vecs,
                          uint16_t max_vecs, uint32_t flags)
{
    if (!pdev || min_vecs == 0 || min_vecs > max_vecs) {
        return -EINVAL;
    }
    if ((flags & (PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_MSIX)) == 0) {
        return -EINVAL;
    }
    if (pdev->msi.mode != PCI_IRQ_MODE_NONE) {
        return -EBUSY;
    }
    if (max_vecs > PCI_MSI_MAX_VECTORS_PER_DEV) {
        max_vecs = PCI_MSI_MAX_VECTORS_PER_DEV;
    }
    if (min_vecs > max_vecs) {
        return -ENOSPC;
    }

    const struct pci_msi_domain_ops *domain = arch_pci_msi_domain(pdev);
    if (!domain || !domain->supported || !domain->alloc_vectors || !domain->supported(pdev)) {
        return -ENOTSUP;
    }

    struct pci_msi_caps caps;
    int rc = pci_msi_scan_caps(pdev, &caps);
    if (rc != 0) {
        return rc;
    }

    int last_err = -ENOTSUP;
    if (flags & PCI_IRQ_FLAG_MSIX) {
        rc = pci_alloc_msix_locked(pdev, domain, &caps, min_vecs, max_vecs);
        if (rc > 0) {
            return rc;
        }
        last_err = rc;
    }

    if (flags & PCI_IRQ_FLAG_MSI) {
        rc = pci_alloc_msi_locked(pdev, domain, &caps, min_vecs, max_vecs);
        if (rc > 0) {
            return rc;
        }
        last_err = rc;
    }

    return last_err;
}

int pci_irq_request(struct pci_device *pdev, uint16_t vec_idx,
                    pci_irq_handler_fn handler, void *ctx, const char *name)
{
    if (!pdev || !handler) {
        return -EINVAL;
    }
    struct pci_msi_state *st = &pdev->msi;
    if (st->mode != PCI_IRQ_MODE_MSI && st->mode != PCI_IRQ_MODE_MSIX) {
        return -EINVAL;
    }
    if (!st->vectors || vec_idx >= st->nr_vectors) {
        return -EINVAL;
    }
    struct pci_msi_vector *vec = &st->vectors[vec_idx];
    if (!vec->allocated) {
        return -EINVAL;
    }
    if (vec->registered) {
        return -EBUSY;
    }

    const struct pci_msi_domain_ops *domain = arch_pci_msi_domain(pdev);
    if (!domain || !domain->bind_handler) {
        return -ENOTSUP;
    }

    /* Bind handler in interrupt controller first, then barrier, then unmask device. */
    int rc = domain->bind_handler(pdev, vec, handler, ctx, name);
    if (rc != 0) {
        return rc;
    }
    vec->handler = handler;
    vec->ctx = ctx;
    vec->registered = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    if (st->mode == PCI_IRQ_MODE_MSIX || st->has_pvm) {
        rc = pci_msi_mask_vec_hw(pdev, vec_idx, false);
    } else {
        /* Non-PVM MSI: enable device-level MSI on first handler registration. */
        rc = pci_msi_set_enable_hw(pdev, st->cap_offset, true);
        if (rc == 0) {
            vec->masked = false;
        }
    }

    if (rc != 0) {
        vec->registered = false;
        vec->handler = NULL;
        vec->ctx = NULL;
        if (domain->unbind_handler) {
            (void)domain->unbind_handler(pdev, vec);
        }
        return rc;
    }

    return 0;
}

int pci_irq_free(struct pci_device *pdev, uint16_t vec_idx)
{
    if (!pdev) {
        return -EINVAL;
    }
    struct pci_msi_state *st = &pdev->msi;
    if (st->mode != PCI_IRQ_MODE_MSI && st->mode != PCI_IRQ_MODE_MSIX) {
        return -EINVAL;
    }
    if (!st->vectors || vec_idx >= st->nr_vectors) {
        return -EINVAL;
    }
    struct pci_msi_vector *vec = &st->vectors[vec_idx];
    if (!vec->registered) {
        return -EINVAL;
    }

    /* Mask at device first so no new interrupts are generated during unbind. */
    if (st->mode == PCI_IRQ_MODE_MSIX || st->has_pvm) {
        (void)pci_msi_mask_vec_hw(pdev, vec_idx, true);
    } else {
        uint16_t remaining = 0;
        for (uint16_t i = 0; i < st->nr_vectors; i++) {
            if (i != vec_idx && st->vectors[i].registered) {
                remaining++;
            }
        }
        if (remaining == 0) {
            (void)pci_msi_set_enable_hw(pdev, st->cap_offset, false);
        }
        vec->masked = true;
    }

    const struct pci_msi_domain_ops *domain = arch_pci_msi_domain(pdev);
    int rc = 0;
    if (domain && domain->unbind_handler) {
        rc = domain->unbind_handler(pdev, vec);
    }
    vec->registered = false;
    vec->handler = NULL;
    vec->ctx = NULL;
    return rc;
}

void pci_free_irq_vectors(struct pci_device *pdev)
{
    if (!pdev) {
        return;
    }
    struct pci_msi_state *st = &pdev->msi;
    if (st->mode == PCI_IRQ_MODE_NONE) {
        return;
    }

    const struct pci_msi_domain_ops *domain = arch_pci_msi_domain(pdev);

    if (st->vectors) {
        for (uint16_t i = 0; i < st->nr_vectors; i++) {
            if (st->vectors[i].registered) {
                (void)pci_irq_free(pdev, i);
            }
        }
    }

    if (st->mode == PCI_IRQ_MODE_MSIX) {
        (void)pci_msix_set_ctrl_hw(pdev, st->cap_offset, true, true);
        (void)pci_msix_set_ctrl_hw(pdev, st->cap_offset, false, false);
    } else if (st->mode == PCI_IRQ_MODE_MSI) {
        (void)pci_msi_set_enable_hw(pdev, st->cap_offset, false);
    }

    if (st->vectors) {
        if (domain && domain->free_vectors) {
            domain->free_vectors(pdev, st->vectors, st->nr_vectors);
        }
        kfree(st->vectors);
    }

    if (st->msix_tbl_virt && domain && domain->unmap_msix_table) {
        domain->unmap_msix_table(pdev, st->msix_tbl_virt, st->msix_tbl_bytes);
    }

    memset(st, 0, sizeof(*st));
}

int pci_irq_mask(struct pci_device *pdev, uint16_t vec_idx)
{
    if (!pdev) {
        return -EINVAL;
    }
    struct pci_msi_state *st = &pdev->msi;
    if ((st->mode != PCI_IRQ_MODE_MSI && st->mode != PCI_IRQ_MODE_MSIX) ||
        !st->vectors || vec_idx >= st->nr_vectors) {
        return -EINVAL;
    }
    return pci_msi_mask_vec_hw(pdev, vec_idx, true);
}

int pci_irq_unmask(struct pci_device *pdev, uint16_t vec_idx)
{
    if (!pdev) {
        return -EINVAL;
    }
    struct pci_msi_state *st = &pdev->msi;
    if ((st->mode != PCI_IRQ_MODE_MSI && st->mode != PCI_IRQ_MODE_MSIX) ||
        !st->vectors || vec_idx >= st->nr_vectors) {
        return -EINVAL;
    }
    return pci_msi_mask_vec_hw(pdev, vec_idx, false);
}

int pci_irq_vector_info(const struct pci_device *pdev, uint16_t vec_idx,
                        uint32_t *out_arch_irq, struct pci_msi_msg *out_msg)
{
    if (!pdev) {
        return -EINVAL;
    }
    const struct pci_msi_state *st = &pdev->msi;
    if ((st->mode != PCI_IRQ_MODE_MSI && st->mode != PCI_IRQ_MODE_MSIX) ||
        !st->vectors || vec_idx >= st->nr_vectors) {
        return -EINVAL;
    }
    if (out_arch_irq) {
        *out_arch_irq = st->vectors[vec_idx].arch_irq;
    }
    if (out_msg) {
        *out_msg = st->vectors[vec_idx].msg;
    }
    return 0;
}
