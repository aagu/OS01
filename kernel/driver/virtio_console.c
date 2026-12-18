/* kernel/driver/virtio_console.c — Minimal virtio-mmio console backend
 *
 * Supports modern (v2) and legacy (v1) virtio-mmio VIRTIO_ID_CONSOLE (3)
 * devices in single-port mode (declining VIRTIO_CONSOLE_F_MULTIPORT).
 * Uses port 0 TX virtqueue (queue index 1) in synchronous polled mode so
 * testchan events work both normally and in panic context.
 */
#include <arch/virtio_mmio.h>
#include <driver/testchan.h>
#include <driver/virtio_mmio.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VIRTIO_ID_CONSOLE     3u
#define VMMIO_GUEST_PAGE_SIZE 0x028u
#define VCON_TX_QUEUE         1u
#define VCON_TX_BUF_SIZE      1024u

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct vq_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));

struct vq_used_elem {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct vq_used {
    uint16_t flags;
    uint16_t idx;
    struct vq_used_elem ring[];
} __attribute__((packed));

static struct virtio_mmio_dev g_vcon_dev;
static struct virtio_mmio_ring g_vcon_tx;
static uint8_t *g_vcon_tx_buf = NULL;
static uint64_t g_vcon_tx_pa = 0u;
static int g_vcon_ready = 0;

static int vcon_write_bytes(const void *buf, size_t len)
{
    if (!g_vcon_ready || !g_vcon_tx_buf || !buf || len == 0u)
        return -1;

    const uint8_t *p = (const uint8_t *)buf;
    volatile struct vq_desc *desc = (volatile struct vq_desc *)g_vcon_tx.desc;
    volatile struct vq_avail *avail = (volatile struct vq_avail *)g_vcon_tx.avail;
    volatile struct vq_used *used = (volatile struct vq_used *)g_vcon_tx.used;

    while (len > 0u) {
        size_t chunk = (len > VCON_TX_BUF_SIZE) ? VCON_TX_BUF_SIZE : len;
        memcpy(g_vcon_tx_buf, p, chunk);

        desc[0].addr  = g_vcon_tx_pa;
        desc[0].len   = (uint32_t)chunk;
        desc[0].flags = 0u;
        desc[0].next  = 0u;

        uint16_t aidx = avail->idx;
        avail->ring[aidx % g_vcon_tx.size] = 0u;
        __sync_synchronize();
        avail->idx = (uint16_t)(aidx + 1u);
        __sync_synchronize();

        virtio_mmio_queue_notify(&g_vcon_dev, VCON_TX_QUEUE);

        uint16_t want = (uint16_t)(g_vcon_tx.last_used_idx + 1u);
        uint32_t spin = 0u;
        while (used->idx != want && spin < 2000000u) {
            __sync_synchronize();
            spin++;
        }
        g_vcon_tx.last_used_idx = used->idx;

        p += chunk;
        len -= chunk;
    }
    return 0;
}

static const struct testchan_backend g_vcon_backend = {
    .name        = "virtio-console",
    .write_bytes = vcon_write_bytes,
    .write_panic = vcon_write_bytes,
};

void virtio_console_init(void)
{
    if (g_vcon_ready)
        return;

    if (arch_virtio_mmio_map_early() != 0)
        return;

    uint32_t count = arch_virtio_mmio_slot_count();
    int found = 0;
    for (uint32_t i = 0u; i < count; i++) {
        struct arch_virtio_mmio_slot slot;
        if (arch_virtio_mmio_slot_get(i, &slot) != 0)
            continue;
        if (virtio_mmio_probe(&g_vcon_dev, slot.base, VIRTIO_ID_CONSOLE)) {
            found = 1;
            break;
        }
    }
    if (!found)
        return;

    if (g_vcon_dev.version != 1u && g_vcon_dev.version != 2u)
        return;
    bool legacy = (g_vcon_dev.version == 1u);

    if (virtio_mmio_reset_and_ack(&g_vcon_dev, 100000u) != 0)
        return;

    /* Decline MULTIPORT (want_lo = 0) so port 0 uses TX queue 1 directly. */
    uint32_t got_lo = 0u, got_hi = 0u;
    if (virtio_mmio_negotiate(&g_vcon_dev, 0u, VMMIO_F_VERSION_1_WORD,
                              &got_lo, &got_hi) != 0)
        return;

    if (legacy)
        virtio_mmio_write32(&g_vcon_dev, VMMIO_GUEST_PAGE_SIZE, PAGE_4K_SIZE);

    uint32_t qsize = 0u;
    if (virtio_mmio_queue_limit(&g_vcon_dev, VCON_TX_QUEUE, &qsize) != 0 ||
        qsize == 0u)
        return;
    if (qsize > 8u)
        qsize = 8u;

    if (virtio_mmio_ring_alloc(&g_vcon_tx, (uint16_t)qsize, legacy) != 0)
        return;

    struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
    if (!pg) {
        virtio_mmio_ring_free(&g_vcon_tx);
        return;
    }
    uint64_t tx_pa = pg->phy_address;
    uint8_t *tx_va = (uint8_t *)Phy_To_Virt((void *)(uintptr_t)tx_pa);
    if (!tx_va) {
        free_pages(pg, 1);
        virtio_mmio_ring_free(&g_vcon_tx);
        return;
    }

    if (virtio_mmio_queue_program(&g_vcon_dev, VCON_TX_QUEUE, &g_vcon_tx) != 0) {
        free_pages(pg, 1);
        virtio_mmio_ring_free(&g_vcon_tx);
        return;
    }

    virtio_mmio_set_driver_ok(&g_vcon_dev);

    g_vcon_tx_pa = tx_pa;
    g_vcon_tx_buf = tx_va;
    g_vcon_ready = 1;
    (void)testchan_register_backend(&g_vcon_backend);
}
