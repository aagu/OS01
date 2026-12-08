/* kernel/bus/pci/msi_selftest.c — Boot-time qemu-xhci PCI MSI / MSI-X E2E selftest.
 *
 * Compiled ONLY when OS01_PCI_MSI_SELFTEST=1. Runs right before pci_bind_all()
 * so it can exercise MSI-X delivery, MSI-X mask/unmask, and MSI delivery on a
 * real QEMU qemu-xhci controller, then halt + reset the controller cleanly so
 * the production xhci_pci driver can bind afterward without interference.
 */
#include <arch/irq.h>
#include <arch/pci.h>
#include <bus/pci/msi.h>
#include <bus/pci/pci.h>
#include <errno.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Minimal self-contained xHCI register definitions (keeps bus/pci decoupled from driver/). */
#define XHCI_CAP_CAPLENGTH   0x00U
#define XHCI_CAP_DBOFF       0x14U
#define XHCI_CAP_RTSOFF      0x18U

#define XHCI_OP_USBCMD       0x00U
#define XHCI_OP_USBSTS       0x04U
#define XHCI_OP_CRCR         0x18U
#define XHCI_OP_DCBAAP       0x30U
#define XHCI_OP_CONFIG       0x38U

#define XHCI_USBCMD_RS       (1U << 0)
#define XHCI_USBCMD_HCRST    (1U << 1)
#define XHCI_USBCMD_INTE     (1U << 2)
#define XHCI_USBSTS_HCH      (1U << 0)
#define XHCI_USBSTS_EINT     (1U << 3)
#define XHCI_USBSTS_CNR      (1U << 11)

#define XHCI_IR0_IMAN        0x20U
#define XHCI_IR0_IMOD        0x24U
#define XHCI_IR0_ERSTSZ      0x28U
#define XHCI_IR0_ERSTBA      0x30U
#define XHCI_IR0_ERDP        0x38U

#define XHCI_IMAN_IP         (1U << 0)
#define XHCI_IMAN_IE         (1U << 1)
#define XHCI_ERDP_EHB        (1ULL << 3)

#define XHCI_TRB_TYPE_NOOP_CMD 23U
#define XHCI_RING_TRBS         64U

struct xhci_trb {
    uint64_t param;
    uint32_t status;
    uint32_t ctrl;
} __attribute__((packed));

struct xhci_erst_entry {
    uint64_t addr;
    uint32_t size;
    uint32_t rsvd;
} __attribute__((packed));

struct xhci_selftest_ctx {
    volatile uint8_t *mmio;
    volatile uint8_t *op;
    volatile uint8_t *rt;
    volatile uint8_t *db;
    uint64_t dcbaa_pa;
    uint64_t cmd_pa;
    uint64_t evt_pa;
    uint64_t erst_pa;
    struct xhci_trb *cmd_ring;
    struct xhci_trb *evt_ring;
    struct xhci_erst_entry *erst;
    uint32_t cmd_idx;
    uint32_t evt_idx;
    volatile uint32_t isr_count;
    volatile uint32_t last_irq;
};

static struct xhci_selftest_ctx s_xhci_ctx;

static inline void selftest_mb(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}

static inline void selftest_cpu_relax(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __asm__ __volatile__("pause" ::: "memory");
#endif
}

static inline uint8_t mmio_r8(volatile uint8_t *p)
{
    return *p;
}

static inline uint32_t mmio_r32(volatile uint8_t *p)
{
    return *(volatile uint32_t *)p;
}

static inline void mmio_w32(volatile uint8_t *p, uint32_t v)
{
    *(volatile uint32_t *)p = v;
}

static inline void mmio_w64(volatile uint8_t *p, uint64_t v)
{
    *(volatile uint32_t *)p = (uint32_t)(v & 0xFFFFFFFFULL);
    *(volatile uint32_t *)(p + 4U) = (uint32_t)(v >> 32);
}

static bool xhci_wait_bits(volatile uint8_t *reg, uint32_t mask, uint32_t want)
{
    for (uint32_t i = 0; i < 2000000U; i++) {
        if ((mmio_r32(reg) & mask) == want) {
            return true;
        }
        selftest_cpu_relax();
    }
    return false;
}

static int xhci_halt_and_reset(struct xhci_selftest_ctx *c)
{
    uint32_t cmd = mmio_r32(c->op + XHCI_OP_USBCMD);
    cmd &= ~(XHCI_USBCMD_RS | XHCI_USBCMD_INTE);
    mmio_w32(c->op + XHCI_OP_USBCMD, cmd);
    if (!xhci_wait_bits(c->op + XHCI_OP_USBSTS, XHCI_USBSTS_HCH, XHCI_USBSTS_HCH)) {
        return -ETIMEDOUT;
    }

    mmio_w32(c->op + XHCI_OP_USBCMD, XHCI_USBCMD_HCRST);
    if (!xhci_wait_bits(c->op + XHCI_OP_USBCMD, XHCI_USBCMD_HCRST, 0U)) {
        return -ETIMEDOUT;
    }
    if (!xhci_wait_bits(c->op + XHCI_OP_USBSTS, XHCI_USBSTS_CNR, 0U)) {
        return -ETIMEDOUT;
    }
    return 0;
}

static int xhci_program_and_start(struct xhci_selftest_ctx *c)
{
    int rc = xhci_halt_and_reset(c);
    if (rc != 0) {
        return rc;
    }

    memset(Phy_To_Virt(c->dcbaa_pa), 0, 4096U);
    memset(c->cmd_ring, 0, 4096U);
    memset(c->evt_ring, 0, 4096U);
    memset(c->erst, 0, 4096U);
    c->cmd_idx = 0;
    c->evt_idx = 0;

    c->erst[0].addr = c->evt_pa;
    c->erst[0].size = XHCI_RING_TRBS;
    c->erst[0].rsvd = 0;
    selftest_mb();

    mmio_w32(c->op + XHCI_OP_CONFIG, 1U);
    mmio_w64(c->op + XHCI_OP_DCBAAP, c->dcbaa_pa);
    mmio_w64(c->op + XHCI_OP_CRCR, c->cmd_pa | 1ULL);

    mmio_w32(c->rt + XHCI_IR0_ERSTSZ, 1U);
    mmio_w64(c->rt + XHCI_IR0_ERSTBA, c->erst_pa);
    mmio_w64(c->rt + XHCI_IR0_ERDP, c->evt_pa | XHCI_ERDP_EHB);
    mmio_w32(c->rt + XHCI_IR0_IMOD, 0U);
    mmio_w32(c->rt + XHCI_IR0_IMAN, XHCI_IMAN_IP | XHCI_IMAN_IE);

    selftest_mb();
    mmio_w32(c->op + XHCI_OP_USBCMD, XHCI_USBCMD_RS | XHCI_USBCMD_INTE);
    if (!xhci_wait_bits(c->op + XHCI_OP_USBSTS, XHCI_USBSTS_HCH, 0U)) {
        return -ETIMEDOUT;
    }
    return 0;
}

static void xhci_ring_noop_cmd(struct xhci_selftest_ctx *c)
{
    uint32_t idx = c->cmd_idx % (XHCI_RING_TRBS - 1U);
    c->cmd_ring[idx].param = 0;
    c->cmd_ring[idx].status = 0;
    selftest_mb();
    c->cmd_ring[idx].ctrl = (XHCI_TRB_TYPE_NOOP_CMD << 10) | 1U;
    c->cmd_idx++;
    selftest_mb();
    mmio_w32(c->db, 0U);
}

static void xhci_selftest_isr(uint32_t irq, void *ctx, pt_regs_t *regs)
{
    (void)regs;
    struct xhci_selftest_ctx *c = (struct xhci_selftest_ctx *)ctx;
    if (!c) {
        return;
    }
    c->last_irq = irq;
    c->isr_count++;

    /* Acknowledge xHCI status + Interrupter 0 pending + advance ERDP. */
    mmio_w32(c->op + XHCI_OP_USBSTS, XHCI_USBSTS_EINT);
    mmio_w32(c->rt + XHCI_IR0_IMAN, XHCI_IMAN_IP | XHCI_IMAN_IE);
    c->evt_idx = (c->evt_idx + 1U) % XHCI_RING_TRBS;
    mmio_w64(c->rt + XHCI_IR0_ERDP,
             (c->evt_pa + (uint64_t)c->evt_idx * sizeof(struct xhci_trb)) | XHCI_ERDP_EHB);
}

static bool wait_isr_gt(struct xhci_selftest_ctx *c, uint32_t target, uint32_t spins)
{
    for (uint32_t i = 0; i < spins; i++) {
        if (c->isr_count > target) {
            return true;
        }
        selftest_cpu_relax();
    }
    return c->isr_count > target;
}

static struct pci_device *find_xhci_device(void)
{
    unsigned count = pci_device_count();
    for (unsigned i = 0; i < count; i++) {
        struct pci_device *pdev = pci_device_get(i);
        if (!pdev) {
            continue;
        }
        /* Match qemu-xhci (1b36:000d) or any xHCI USB 3.0 controller (0x0C/0x03/0x30). */
        if ((pdev->vendor == 0x1B36U && pdev->device == 0x000DU) ||
            pdev->class_code == 0x0C0330U) {
            return pdev;
        }
    }
    return NULL;
}

void pci_msi_selftest_run(void)
{
    struct pci_device *pdev = find_xhci_device();
    if (!pdev) {
        extern bool arch_pci_msi_selftest_fallback(void) __attribute__((weak));
        if (arch_pci_msi_selftest_fallback && arch_pci_msi_selftest_fallback()) {
            return;
        }
        log_err("[PCI-MSI-TEST] FAIL: no xHCI PCI device found\n");
        return;
    }

    log_info("[PCI-MSI-TEST] probing xHCI %02x:%02x.%u (vid=%04x did=%04x)\n",
             pdev->bus, pdev->slot, pdev->fn, pdev->vendor, pdev->device);

    uint32_t orig_cmd_sts = 0;
    if (pci_config_read32(pdev, 0x04U, &orig_cmd_sts) != 0) {
        log_err("[PCI-MSI-TEST] FAIL: cannot read PCI command\n");
        return;
    }
    uint16_t orig_cmd = (uint16_t)(orig_cmd_sts & 0xFFFFU);
    uint16_t safe_cmd = (uint16_t)(orig_cmd & ~0x0004U);

    /* Enable Memory Space + Bus Master for xHCI DMA + MSI/MSI-X writes. */
    (void)pci_config_write32(pdev, 0x04U, (uint32_t)(orig_cmd | 0x0006U));

    uint64_t mmio_phys = 0;
    void *mmio_virt = NULL;
    uint64_t mmio_len = 0;
    int rc = pci_map_bar_mmio(pdev, 0U, 0x1000ULL, &mmio_phys, &mmio_virt, &mmio_len);
    if (rc != 0 || !mmio_virt) {
        log_err("[PCI-MSI-TEST] FAIL: pci_map_bar_mmio rc=%d\n", rc);
        (void)pci_config_write32(pdev, 0x04U, (uint32_t)safe_cmd);
        return;
    }

    struct xhci_selftest_ctx *c = &s_xhci_ctx;
    memset(c, 0, sizeof(*c));
    c->mmio = (volatile uint8_t *)mmio_virt;
    uint8_t caplen = mmio_r8(c->mmio + XHCI_CAP_CAPLENGTH);
    uint32_t rtsoff = mmio_r32(c->mmio + XHCI_CAP_RTSOFF) & ~0x1FU;
    uint32_t dboff = mmio_r32(c->mmio + XHCI_CAP_DBOFF) & ~0x3U;
    c->op = c->mmio + caplen;
    c->rt = c->mmio + rtsoff;
    c->db = c->mmio + dboff;

    c->dcbaa_pa = alloc_4k_page();
    c->cmd_pa = alloc_4k_page();
    c->evt_pa = alloc_4k_page();
    c->erst_pa = alloc_4k_page();
    if (!c->dcbaa_pa || !c->cmd_pa || !c->evt_pa || !c->erst_pa) {
        log_err("[PCI-MSI-TEST] FAIL: DMA page alloc failed\n");
        goto cleanup;
    }
    c->cmd_ring = (struct xhci_trb *)Phy_To_Virt(c->cmd_pa);
    c->evt_ring = (struct xhci_trb *)Phy_To_Virt(c->evt_pa);
    c->erst = (struct xhci_erst_entry *)Phy_To_Virt(c->erst_pa);

    /* ── Phase A: MSI-X delivery + mask/unmask ───────────────── */
    /* Enable MSI-X BEFORE writing xHCI IMAN.IE so QEMU marks msix_used=true. */
    int nvec = pci_alloc_irq_vectors(pdev, 1U, 2U, PCI_IRQ_FLAG_MSIX);
    if (nvec < 1 || pdev->msi.mode != PCI_IRQ_MODE_MSIX) {
        log_err("[PCI-MSI-TEST] FAIL: MSI-X alloc nvec=%d mode=%d\n", nvec, (int)pdev->msi.mode);
        goto cleanup;
    }

    c->isr_count = 0;
    rc = pci_irq_request(pdev, 0U, xhci_selftest_isr, c, "xhci-msix-selftest");
    if (rc != 0) {
        log_err("[PCI-MSI-TEST] FAIL: MSI-X request_irq rc=%d\n", rc);
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }

    rc = xhci_program_and_start(c);
    if (rc != 0) {
        log_err("[PCI-MSI-TEST] FAIL: xhci start phase A rc=%d\n", rc);
        pci_irq_free(pdev, 0U);
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }

    arch_irq_state_t saved = arch_local_irq_save();
    arch_local_irq_enable();

    xhci_ring_noop_cmd(c);
    if (!wait_isr_gt(c, 0U, 20000000U)) {
        arch_local_irq_restore(saved);
        log_err("[PCI-MSI-TEST] FAIL: MSI-X delivery timeout\n");
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }
    log_info("[PCI-MSI-TEST] MSIX_DELIVERY PASS irq=%u count=%u\n", c->last_irq, c->isr_count);

    /* Mask vector 0, issue No-Op, confirm ISR does not fire while masked. */
    uint32_t before_mask = c->isr_count;
    rc = pci_irq_mask(pdev, 0U);
    if (rc != 0) {
        arch_local_irq_restore(saved);
        log_err("[PCI-MSI-TEST] FAIL: pci_irq_mask rc=%d\n", rc);
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }

    xhci_ring_noop_cmd(c);
    if (wait_isr_gt(c, before_mask, 500000U)) {
        arch_local_irq_restore(saved);
        log_err("[PCI-MSI-TEST] FAIL: MSI-X fired while masked\n");
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }

    /* Unmask vector 0 and verify pending interrupt is delivered. */
    rc = pci_irq_unmask(pdev, 0U);
    if (rc != 0 || !wait_isr_gt(c, before_mask, 20000000U)) {
        arch_local_irq_restore(saved);
        log_err("[PCI-MSI-TEST] FAIL: MSI-X unmask delivery failed rc=%d count=%u\n", rc, c->isr_count);
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }
    log_info("[PCI-MSI-TEST] MSIX_MASK PASS irq=%u count=%u\n", c->last_irq, c->isr_count);

    arch_local_irq_restore(saved);
    pci_irq_free(pdev, 0U);
    pci_free_irq_vectors(pdev);

    /* ── Phase B: MSI delivery ───────────────────────────────── */
    nvec = pci_alloc_irq_vectors(pdev, 1U, 1U, PCI_IRQ_FLAG_MSI);
    if (nvec != 1 || pdev->msi.mode != PCI_IRQ_MODE_MSI) {
        log_err("[PCI-MSI-TEST] FAIL: MSI alloc nvec=%d mode=%d\n", nvec, (int)pdev->msi.mode);
        goto cleanup;
    }

    c->isr_count = 0;
    rc = pci_irq_request(pdev, 0U, xhci_selftest_isr, c, "xhci-msi-selftest");
    if (rc != 0) {
        log_err("[PCI-MSI-TEST] FAIL: MSI request_irq rc=%d\n", rc);
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }

    rc = xhci_program_and_start(c);
    if (rc != 0) {
        log_err("[PCI-MSI-TEST] FAIL: xhci start phase B rc=%d\n", rc);
        pci_irq_free(pdev, 0U);
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }

    saved = arch_local_irq_save();
    arch_local_irq_enable();

    xhci_ring_noop_cmd(c);
    if (!wait_isr_gt(c, 0U, 20000000U)) {
        arch_local_irq_restore(saved);
        log_err("[PCI-MSI-TEST] FAIL: MSI delivery timeout\n");
        pci_free_irq_vectors(pdev);
        goto cleanup;
    }
    log_info("[PCI-MSI-TEST] MSI_DELIVERY PASS irq=%u count=%u\n", c->last_irq, c->isr_count);

    arch_local_irq_restore(saved);
    pci_irq_free(pdev, 0U);
    pci_free_irq_vectors(pdev);

    /* Strict handback: halt + reset xHCI before production xhci_pci binds. */
    rc = xhci_halt_and_reset(c);
    if (rc != 0) {
        log_err("[PCI-MSI-TEST] FAIL: xhci handback reset rc=%d\n", rc);
        goto cleanup;
    }

    log_info("[PCI-MSI-TEST] ALL PASS\n");

cleanup:
    (void)xhci_halt_and_reset(c);
    (void)pci_config_write32(pdev, 0x04U, (uint32_t)safe_cmd);
    if (c->dcbaa_pa) free_4k_page(c->dcbaa_pa);
    if (c->cmd_pa) free_4k_page(c->cmd_pa);
    if (c->evt_pa) free_4k_page(c->evt_pa);
    if (c->erst_pa) free_4k_page(c->erst_pa);
}
