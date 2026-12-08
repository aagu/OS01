/* kernel/include/bus/pci/msi.h — Architecture-neutral PCI MSI / MSI-X API */
#ifndef _BUS_PCI_MSI_H
#define _BUS_PCI_MSI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct pci_device;
struct pt_regs;
typedef struct pt_regs pt_regs_t;

enum pci_irq_mode {
    PCI_IRQ_MODE_NONE = 0,
    PCI_IRQ_MODE_INTX = 1,
    PCI_IRQ_MODE_MSI  = 2,
    PCI_IRQ_MODE_MSIX = 3,
};

#define PCI_IRQ_FLAG_MSI   (1U << 0)
#define PCI_IRQ_FLAG_MSIX  (1U << 1)
#define PCI_IRQ_FLAG_INTX  (1U << 2) /* Caller-side fallback hint; core handles MSI/MSI-X */

#define PCI_MSI_MAX_VECTORS_PER_DEV 32U

struct pci_msi_msg {
    uint64_t address; /* Doorbell physical address (x86 LAPIC / GICv2m SETSPI_NS / future ITS) */
    uint32_t data;    /* Architecture-encoded payload (x86 vector / GICv2m SPI INTID / future EventID) */
};

typedef void (*pci_irq_handler_fn)(uint32_t irq_id, void *ctx, pt_regs_t *regs);

struct pci_msi_vector {
    uint32_t           arch_irq;   /* Architecture logical IRQ (x86 vector / aarch64 INTID) */
    struct pci_msi_msg msg;
    pci_irq_handler_fn handler;
    void              *ctx;
    bool               allocated;
    bool               registered;
    bool               masked;
};

struct pci_msi_state {
    enum pci_irq_mode      mode;
    uint8_t                cap_offset;   /* MSI (0x05) or MSI-X (0x11) config offset */
    bool                   is_64bit;     /* MSI 64-bit address capable */
    bool                   has_pvm;      /* MSI Per-Vector Masking capable */
    uint16_t               hw_max_vecs;  /* Hardware-advertised max vectors */
    uint16_t               nr_vectors;   /* Allocated vector count */
    uint8_t                msix_bir;     /* MSI-X Table BAR index */
    uint32_t               msix_tbl_off; /* MSI-X Table offset within BAR */
    uint64_t               msix_tbl_phys;
    void                  *msix_tbl_virt;
    uint64_t               msix_tbl_bytes;
    struct pci_msi_vector *vectors;      /* Heap-allocated array of length nr_vectors */
};

int  pci_msi_cap_info(struct pci_device *pdev, uint16_t *out_msi_max, uint16_t *out_msix_max);
int  pci_alloc_irq_vectors(struct pci_device *pdev, uint16_t min_vecs, uint16_t max_vecs, uint32_t flags);
int  pci_irq_request(struct pci_device *pdev, uint16_t vec_idx, pci_irq_handler_fn handler, void *ctx, const char *name);
int  pci_irq_free(struct pci_device *pdev, uint16_t vec_idx);
void pci_free_irq_vectors(struct pci_device *pdev);
int  pci_irq_mask(struct pci_device *pdev, uint16_t vec_idx);
int  pci_irq_unmask(struct pci_device *pdev, uint16_t vec_idx);
int  pci_irq_vector_info(const struct pci_device *pdev, uint16_t vec_idx,
                         uint32_t *out_arch_irq, struct pci_msi_msg *out_msg);

#endif /* _BUS_PCI_MSI_H */
