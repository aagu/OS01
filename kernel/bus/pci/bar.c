/* kernel/bus/pci/bar.c — Shared heapless PCI BAR size probing helper */
#include <bus/pci/pci.h>
#include <arch/pci.h>
#include <device/device.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

static bool is_power_of_two_u64(uint64_t v)
{
    return v != 0ULL && (v & (v - 1ULL)) == 0ULL;
}

static int restore_bar_and_cmd(const struct pci_backend *backend, struct pci_bdf bdf,
                               uint16_t off0, uint32_t orig_lo,
                               bool is_64, uint16_t off1, uint32_t orig_hi,
                               bool wrote_bar, uint16_t orig_cmd,
                               enum pci_error_scope *scope)
{
    enum pci_error_scope local_scope = PCI_ERROR_FUNCTION;
    if (wrote_bar) {
        if (backend->write32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                             off0, orig_lo, &local_scope) != 0) {
            if (scope) *scope = local_scope;
            return DEVICE_UNSAFE;
        }
        if (is_64 &&
            backend->write32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                             off1, orig_hi, &local_scope) != 0) {
            if (scope) *scope = local_scope;
            return DEVICE_UNSAFE;
        }
        uint32_t rb_lo = 0U, rb_hi = 0U;
        if (backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                            off0, &rb_lo, &local_scope) != 0 ||
            rb_lo != orig_lo) {
            if (scope) *scope = local_scope;
            return DEVICE_UNSAFE;
        }
        if (is_64 &&
            (backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                             off1, &rb_hi, &local_scope) != 0 ||
             rb_hi != orig_hi)) {
            if (scope) *scope = local_scope;
            return DEVICE_UNSAFE;
        }
    }

    if (backend->write32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                         0x04U, (uint32_t)orig_cmd, &local_scope) != 0) {
        if (scope) *scope = local_scope;
        return DEVICE_UNSAFE;
    }
    uint32_t rb_cmd = 0U;
    if (backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                        0x04U, &rb_cmd, &local_scope) != 0 ||
        (uint16_t)(rb_cmd & 0xFFFFU) != orig_cmd) {
        if (scope) *scope = local_scope;
        return DEVICE_UNSAFE;
    }
    return 0;
}

int pci_probe_bar_size(const struct pci_backend *backend, struct pci_bdf bdf,
                       unsigned int index, enum pci_bar_kind kind,
                       uint64_t *size, enum pci_error_scope *scope)
{
    if (!backend || !backend->read32 || !size || index >= 6U) {
        return -EINVAL;
    }
    *size = 0ULL;
    if (scope) {
        *scope = PCI_ERROR_FUNCTION;
    }
    if (kind != PCI_BAR_IO && kind != PCI_BAR_MMIO32 && kind != PCI_BAR_MMIO64) {
        return -EINVAL;
    }
    bool is_64 = (kind == PCI_BAR_MMIO64);
    if (is_64 && index >= 5U) {
        return -EINVAL;
    }

    if (!backend->can_size_bar || !backend->can_size_bar(bdf) || !backend->write32) {
        *size = 0ULL;
        return 0;
    }

    enum pci_error_scope local_scope = PCI_ERROR_FUNCTION;
    uint32_t cmd_status = 0U;
    int rc = backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                             0x04U, &cmd_status, &local_scope);
    if (rc != 0) {
        if (scope) *scope = local_scope;
        return rc;
    }
    /* Do not size BARs when Bus Master Enable is already active. */
    if ((cmd_status & 0x0004U) != 0U) {
        *size = 0ULL;
        return 0;
    }

    uint16_t orig_cmd = (uint16_t)(cmd_status & 0xFFFFU);
    uint16_t off0 = (uint16_t)(0x10U + index * 4U);
    uint16_t off1 = (uint16_t)(off0 + 4U);

    uint32_t orig_lo = 0U, orig_hi = 0U;
    rc = backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                         off0, &orig_lo, &local_scope);
    if (rc != 0) {
        if (scope) *scope = local_scope;
        return rc;
    }
    if (is_64) {
        rc = backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                             off1, &orig_hi, &local_scope);
        if (rc != 0) {
            if (scope) *scope = local_scope;
            return rc;
        }
    }

    /* Disable I/O & Memory decode; write high 16 bits as 0 to protect Status W1C. */
    uint16_t dis_cmd = (uint16_t)(orig_cmd & ~0x0003U);
    rc = backend->write32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                          0x04U, (uint32_t)dis_cmd, &local_scope);
    if (rc != 0) {
        int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                      orig_hi, false, orig_cmd, scope);
        if (rrc == DEVICE_UNSAFE) return DEVICE_UNSAFE;
        if (scope) *scope = local_scope;
        return rc;
    }

    uint32_t rb_dis = 0U;
    rc = backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                         0x04U, &rb_dis, &local_scope);
    if (rc != 0 || (rb_dis & 0x0003U) != 0U) {
        int err = (rc != 0) ? rc : -EIO;
        enum pci_error_scope err_scope = (rc != 0) ? local_scope : PCI_ERROR_FUNCTION;
        int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                      orig_hi, false, orig_cmd, scope);
        if (rrc == DEVICE_UNSAFE) return DEVICE_UNSAFE;
        if (scope) *scope = err_scope;
        return err;
    }

    /* Write all-1s to BAR (lower, then upper for 64-bit). */
    rc = backend->write32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                          off0, 0xFFFFFFFFU, &local_scope);
    if (rc != 0) {
        int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                      orig_hi, true, orig_cmd, scope);
        if (rrc == DEVICE_UNSAFE) return DEVICE_UNSAFE;
        if (scope) *scope = local_scope;
        return rc;
    }
    if (is_64) {
        rc = backend->write32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                              off1, 0xFFFFFFFFU, &local_scope);
        if (rc != 0) {
            int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                          orig_hi, true, orig_cmd, scope);
            if (rrc == DEVICE_UNSAFE) return DEVICE_UNSAFE;
            if (scope) *scope = local_scope;
            return rc;
        }
    }

    uint32_t mask_lo = 0U, mask_hi = 0U;
    rc = backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                         off0, &mask_lo, &local_scope);
    if (rc != 0) {
        int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                      orig_hi, true, orig_cmd, scope);
        if (rrc == DEVICE_UNSAFE) return DEVICE_UNSAFE;
        if (scope) *scope = local_scope;
        return rc;
    }
    if (is_64) {
        rc = backend->read32(bdf.domain, bdf.bus, bdf.slot, bdf.fn,
                             off1, &mask_hi, &local_scope);
        if (rc != 0) {
            int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                          orig_hi, true, orig_cmd, scope);
            if (rrc == DEVICE_UNSAFE) return DEVICE_UNSAFE;
            if (scope) *scope = local_scope;
            return rc;
        }
    }

    int rrc = restore_bar_and_cmd(backend, bdf, off0, orig_lo, is_64, off1,
                                  orig_hi, true, orig_cmd, scope);
    if (rrc == DEVICE_UNSAFE) {
        return DEVICE_UNSAFE;
    }

    if (kind == PCI_BAR_IO) {
        if ((mask_lo & 0x1U) != 0x1U) {
            return -EINVAL;
        }
        if ((mask_lo & 0xFFFF0000U) == 0U) {
            uint32_t m16 = mask_lo & 0xFFFCU;
            if (m16 == 0U) {
                *size = 0ULL;
                return 0;
            }
            uint16_t sz16 = (uint16_t)((~m16) + 1U);
            uint32_t expected_m16 = ((uint32_t)(uint16_t)(~(sz16 - 1U))) & 0xFFFCU;
            if (!is_power_of_two_u64((uint64_t)sz16) || m16 != expected_m16) {
                return -EINVAL;
            }
            *size = (uint64_t)sz16;
            return 0;
        }
        uint32_t m32 = mask_lo & 0xFFFFFFFCU;
        if (m32 == 0U) {
            *size = 0ULL;
            return 0;
        }
        uint64_t sz = (uint64_t)(~m32) + 1ULL;
        uint32_t expected_m32 = ((uint32_t)(~(sz - 1ULL))) & 0xFFFFFFFCU;
        if (!is_power_of_two_u64(sz) || m32 != expected_m32) {
            return -EINVAL;
        }
        *size = sz;
        return 0;
    }

    if (kind == PCI_BAR_MMIO32) {
        uint32_t m32 = mask_lo & 0xFFFFFFF0U;
        if (m32 == 0U) {
            *size = 0ULL;
            return 0;
        }
        uint64_t sz = (uint64_t)(~m32) + 1ULL;
        uint32_t expected_m32 = ((uint32_t)(~(sz - 1ULL))) & 0xFFFFFFF0U;
        if (!is_power_of_two_u64(sz) || m32 != expected_m32) {
            return -EINVAL;
        }
        *size = sz;
        return 0;
    }

    /* PCI_BAR_MMIO64 */
    uint64_t m64 = ((uint64_t)mask_hi << 32) | (uint64_t)(mask_lo & 0xFFFFFFF0U);
    if (m64 == 0ULL) {
        *size = 0ULL;
        return 0;
    }
    uint64_t sz = (~m64) + 1ULL;
    uint64_t expected_m64 = (~(sz - 1ULL)) & ~0xFULL;
    if (!is_power_of_two_u64(sz) || m64 != expected_m64) {
        return -EINVAL;
    }
    *size = sz;
    return 0;
}
