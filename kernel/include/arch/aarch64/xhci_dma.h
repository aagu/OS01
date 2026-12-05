#ifndef ARCH_AARCH64_XHCI_DMA_H
#define ARCH_AARCH64_XHCI_DMA_H

#include <driver/xhci_dma.h>
#include <stdint.h>

struct aarch64_xhci_dma_window {
    uint64_t min_pa;
    uint64_t limit_pa;
};

/* Non-coherent DMA ops for AArch64 xHCI controllers.
 * `ctx` must point to a fixed `struct aarch64_xhci_dma_window` whose lifetime
 * covers the controller. */
const struct xhci_dma_ops *aarch64_xhci_noncoherent_dma_ops(void);

#endif /* ARCH_AARCH64_XHCI_DMA_H */
