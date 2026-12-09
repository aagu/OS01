/* kernel/arch/aarch64/driver/xhci_dma.c — Non-coherent AArch64 xHCI DMA ops */
#include <arch/aarch64/rp1_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <arch/barrier.h>
#include <arch/cache.h>
#include <driver/xhci_dma.h>
#include <errno.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <stdint.h>
#include <string.h>

static struct aarch64_xhci_dma_window s_rp1_dma_ctx;

static int rp1_dma_alloc(void *ctx, size_t bytes, size_t align, struct xhci_dma_buf *out)
{
    const struct aarch64_xhci_dma_window *d = (const struct aarch64_xhci_dma_window *)ctx;
    if (!d || d->min_pa >= d->limit_pa || !out || bytes == 0U)
        return -EINVAL;

    if (bytes <= 4096U && align <= 4096U) {
        uint64_t pa = alloc_4k_page_in_range(d->min_pa, d->limit_pa);
        if (!pa)
            return -ENOMEM;
        out->cpu = Phy_To_Virt(pa);
        out->phys = pa;
        out->bus = pa;
        out->size = bytes;
        out->cookie = NULL;
        return 0;
    }

    if (bytes <= 65536U && align <= 65536U) {
        struct Page *pg = alloc_pages_in_range(ZONE_NORMAL, 1, PG_Kernel,
                                               d->min_pa, d->limit_pa);
        if (!pg)
            return -ENOMEM;
        uint64_t pa = pg->phy_address;
        out->cpu = Phy_To_Virt(pa);
        out->phys = pa;
        out->bus = pa;
        out->size = bytes;
        out->cookie = pg;
        return 0;
    }

    return -EINVAL;
}

static void rp1_dma_free(void *ctx, struct xhci_dma_buf *buf)
{
    (void)ctx;
    if (!buf || !buf->phys)
        return;
    if (!buf->cookie && buf->size <= 4096U) {
        free_4k_page(buf->phys);
        return;
    }
    if (buf->cookie)
        free_pages((struct Page *)buf->cookie, 1);
}

static void rp1_dma_sync(void *ctx, void *cpu, size_t size, enum xhci_dma_sync_op op)
{
    (void)ctx;
    if (!cpu || size == 0U)
        return;

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    /* One cache operation per direction; the range helper ends each valid
     * call with a single dsb sy (arch_dma_mb). */
    switch (op) {
    case XHCI_DMA_TO_DEVICE:
        arch_flush_dcache(cpu, size);
        break;
    case XHCI_DMA_PREPARE_FROM_DEVICE:
        arch_flush_inval_dcache(cpu, size);
        break;
    case XHCI_DMA_COMPLETE_FROM_DEVICE:
        arch_inval_dcache(cpu, size);
        break;
    }
#else
    (void)op;
    arch_dma_mb();
#endif
}

static const struct xhci_dma_ops s_rp1_dma_ops = {
    .alloc = rp1_dma_alloc,
    .free = rp1_dma_free,
    .sync = rp1_dma_sync,
};

const struct xhci_dma_ops *aarch64_xhci_noncoherent_dma_ops(void)
{
    return &s_rp1_dma_ops;
}

void aarch64_rp1_xhci_dma_set_window(uint64_t min_pa, uint64_t limit_pa)
{
    s_rp1_dma_ctx.min_pa = min_pa;
    s_rp1_dma_ctx.limit_pa = limit_pa;
}

void *aarch64_rp1_xhci_dma_ctx(void)
{
    return &s_rp1_dma_ctx;
}

const struct xhci_dma_ops *aarch64_rp1_xhci_dma_ops(void)
{
    return &s_rp1_dma_ops;
}
