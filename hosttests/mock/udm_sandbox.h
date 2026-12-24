/* hosttests/mock/udm_sandbox.h — Architecture-neutral UDM Mock PCI/IRQ/DMA Driver Sandbox */
#ifndef _HOSTTESTS_UDM_SANDBOX_H
#define _HOSTTESTS_UDM_SANDBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <device/device.h>
#include <bus/pci/pci.h>
#include <arch/irq.h>

#define UDM_SANDBOX_MAX_PCI_DEVS 16
#define UDM_SANDBOX_MAX_GSIS     64
#define UDM_SANDBOX_MAX_MSI_VECS 8

struct udm_sandbox_pci_dev {
    bool     used;
    uint16_t domain;
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  fn;
    uint32_t cfg[64];         /* 256-byte PCI config space */
    uint32_t gsi;
    uint64_t bar0_phys;
    size_t   bar0_size;
    uint8_t *bar0_virt;       /* host heap-allocated (ASan-protected) */
    bool     msi_enabled;
    bool     intx_enabled;
    bool     fail_msi_alloc;
    bool     fail_msix_alloc;
    bool     fail_intx_route;
    uint32_t msi_vec_count;
    arch_gsi_handler_fn msi_handlers[UDM_SANDBOX_MAX_MSI_VECS];
    void               *msi_ctxs[UDM_SANDBOX_MAX_MSI_VECS];
};

struct udm_sandbox_stats {
    int64_t  live_allocs;
    uint64_t total_allocs;
    uint64_t total_frees;
    int64_t  active_gsi_count;
    int64_t  active_msi_count;
    int64_t  active_dma_pages;
    uint64_t invalid_irq_unreg_count;
    uint64_t irq_fire_count;
    uint64_t lockdep_violations;
    int64_t  active_mmio_maps;
    uint64_t total_mmio_maps;
    uint64_t total_mmio_unmaps;
};

/* Lifecycle */
void udm_sandbox_reset(void);
void udm_sandbox_teardown(void);
void udm_sandbox_reclaim_retained_for_test(void);
void udm_sandbox_get_stats(struct udm_sandbox_stats *out);

/* Fault injection */
void udm_sandbox_fail_kmalloc_after(int count); /* <0 disables OOM injection */
void udm_sandbox_clear_kmalloc_fail(void);
void udm_sandbox_set_clock_step_ns(uint64_t step_ns);

/* Mock PCI device creation & inspection */
struct udm_sandbox_pci_dev *udm_sandbox_pci_add_device(
    uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
    uint16_t vendor, uint16_t device_id, uint32_t class_code,
    uint32_t gsi, size_t bar0_size);

struct udm_sandbox_pci_dev *udm_sandbox_pci_find(
    uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn);

/* Synthetic IRQ firing (wraps handler in lockdep_irq_enter / lockdep_irq_exit) */
int udm_sandbox_fire_gsi(uint32_t gsi);
int udm_sandbox_fire_msi(struct pci_device *pdev, uint32_t vec);
bool udm_sandbox_gsi_is_registered(uint32_t gsi);

/* Mock DMA helper for synthetic drivers */
void *udm_sandbox_dma_alloc(size_t pages, uint64_t *out_pa);
void  udm_sandbox_dma_free(void *va, size_t pages);

#endif /* _HOSTTESTS_UDM_SANDBOX_H */
