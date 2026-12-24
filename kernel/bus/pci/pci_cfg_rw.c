#include <bus/pci/pci_cfg_rw.h>
#include <arch/pci.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <stddef.h>

static spinlock_T s_pci_rmw_lock = { .lock = 1L };

static int pci_raw_validate(const struct pci_backend *be, uint16_t segment,
                            uint8_t slot, uint8_t fn, uint16_t offset,
                            uint16_t width)
{
    if (slot >= 32U || fn >= 8U)
        return -EINVAL;

    if (width == 2U && (offset & 1U) != 0U)
        return -EINVAL;
    if (width == 4U && (offset & 3U) != 0U)
        return -EINVAL;

    if (!be)
        return -ENODEV;

    if (be->max_config_offset > 252U && be->max_config_offset <= 4092U) {
        /* Extended ECAM config space across valid segments. */
        uint16_t max_bytes = (uint16_t)(be->max_config_offset + 4U);
        if (offset > (uint16_t)(max_bytes - width))
            return -ENOTSUP;
    } else {
        /*
         * Legacy CF8/CFC path supports segment 0 and offsets 0..255.
         * Extended config space (offset >= 0x100) or non-zero segments
         * return -ENOTSUP until MCFG ECAM is wired on x86_64.
         */
        if (segment != 0U || offset > (uint16_t)(256U - width))
            return -ENOTSUP;
    }

    return 0;
}

int pci_raw_cfg_read32(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint32_t *out)
{
    if (!out)
        return -EINVAL;

    const struct pci_backend *be = arch_pci_backend();
    int rc = pci_raw_validate(be, segment, slot, fn, offset, 4U);
    if (rc != 0)
        return rc;

    if (!be->read32)
        return -ENODEV;

    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    return be->read32(segment, bus, slot, fn, offset, out, &scope);
}

int pci_raw_cfg_read16(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint16_t *out)
{
    if (!out)
        return -EINVAL;

    const struct pci_backend *be = arch_pci_backend();
    int rc = pci_raw_validate(be, segment, slot, fn, offset, 2U);
    if (rc != 0)
        return rc;

    if (!be->read32)
        return -ENODEV;

    uint16_t aligned = (uint16_t)(offset & ~3U);
    uint32_t shift = (uint32_t)(offset & 3U) * 8U;
    uint32_t dword = 0;
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;

    rc = be->read32(segment, bus, slot, fn, aligned, &dword, &scope);
    if (rc != 0)
        return rc;

    *out = (uint16_t)((dword >> shift) & 0xFFFFU);
    return 0;
}

int pci_raw_cfg_read8(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                      uint16_t offset, uint8_t *out)
{
    if (!out)
        return -EINVAL;

    const struct pci_backend *be = arch_pci_backend();
    int rc = pci_raw_validate(be, segment, slot, fn, offset, 1U);
    if (rc != 0)
        return rc;

    if (!be->read32)
        return -ENODEV;

    uint16_t aligned = (uint16_t)(offset & ~3U);
    uint32_t shift = (uint32_t)(offset & 3U) * 8U;
    uint32_t dword = 0;
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;

    rc = be->read32(segment, bus, slot, fn, aligned, &dword, &scope);
    if (rc != 0)
        return rc;

    *out = (uint8_t)((dword >> shift) & 0xFFU);
    return 0;
}

int pci_raw_cfg_write32(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint32_t value)
{
    const struct pci_backend *be = arch_pci_backend();
    int rc = pci_raw_validate(be, segment, slot, fn, offset, 4U);
    if (rc != 0)
        return rc;

    if (!be->write32)
        return -ENODEV;

    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    return be->write32(segment, bus, slot, fn, offset, value, &scope);
}

int pci_raw_cfg_write16(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint16_t value)
{
    const struct pci_backend *be = arch_pci_backend();
    int rc = pci_raw_validate(be, segment, slot, fn, offset, 2U);
    if (rc != 0)
        return rc;

    if (!be->read32 || !be->write32)
        return -ENODEV;

    uint16_t aligned = (uint16_t)(offset & ~3U);
    uint32_t shift = (uint32_t)(offset & 3U) * 8U;
    uint32_t mask = 0xFFFFU << shift;
    uint32_t dword = 0;
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;

    uint64_t flags = spin_lock_irqsave(&s_pci_rmw_lock);
    rc = be->read32(segment, bus, slot, fn, aligned, &dword, &scope);
    if (rc == 0) {
        dword = (dword & ~mask) | (((uint32_t)value << shift) & mask);
        rc = be->write32(segment, bus, slot, fn, aligned, dword, &scope);
    }
    spin_unlock_irqrestore(&s_pci_rmw_lock, flags);

    return rc;
}

int pci_raw_cfg_write8(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint8_t value)
{
    const struct pci_backend *be = arch_pci_backend();
    int rc = pci_raw_validate(be, segment, slot, fn, offset, 1U);
    if (rc != 0)
        return rc;

    if (!be->read32 || !be->write32)
        return -ENODEV;

    uint16_t aligned = (uint16_t)(offset & ~3U);
    uint32_t shift = (uint32_t)(offset & 3U) * 8U;
    uint32_t mask = 0xFFU << shift;
    uint32_t dword = 0;
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;

    uint64_t flags = spin_lock_irqsave(&s_pci_rmw_lock);
    rc = be->read32(segment, bus, slot, fn, aligned, &dword, &scope);
    if (rc == 0) {
        dword = (dword & ~mask) | (((uint32_t)value << shift) & mask);
        rc = be->write32(segment, bus, slot, fn, aligned, dword, &scope);
    }
    spin_unlock_irqrestore(&s_pci_rmw_lock, flags);

    return rc;
}
