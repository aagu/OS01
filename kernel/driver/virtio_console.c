/* kernel/driver/virtio_console.c — Minimal virtio-mmio console backend
 *
 * Supports modern (v2) and legacy (v1) virtio-mmio VIRTIO_ID_CONSOLE (3)
 * devices in single-port mode (declining VIRTIO_CONSOLE_F_MULTIPORT).
 * Uses port 0 TX virtqueue (queue index 1) in synchronous polled mode and
 * port 0 RX virtqueue (queue index 0) in non-blocking polled mode for
 * host->guest interactive testd commands.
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
#define VCON_RX_QUEUE         0u
#define VCON_TX_QUEUE         1u
#define VCON_TX_BUF_SIZE      1024u
#define VCON_RX_OFFSET        2048u
#define VCON_RX_SLOTS         4u
#define VCON_RX_SLOT_SIZE     512u
#define VIRTQ_DESC_F_WRITE    2u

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
static struct virtio_mmio_ring g_vcon_rx;
static uint8_t *g_vcon_tx_buf = NULL;
static uint64_t g_vcon_tx_pa = 0u;
static int g_vcon_ready = 0;
static int g_vcon_rx_ready = 0;

static uint8_t g_vcon_rx_stash[VCON_RX_SLOT_SIZE];
static size_t g_vcon_rx_off = 0u;
static size_t g_vcon_rx_len = 0u;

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

        /* Wait for the device to consume this descriptor before the
         * single shared TX buffer/descriptor may be reused.  A timed
         * bail-out here would overwrite an in-flight frame and queue
         * the same descriptor twice, duplicating/losing testchan
         * frames under host CPU oversubscription. */
        while (used->idx == g_vcon_tx.last_used_idx)
            __sync_synchronize();
        g_vcon_tx.last_used_idx = used->idx;

        p += chunk;
        len -= chunk;
    }
    return 0;
}

static void vcon_rx_post_slot(uint16_t slot)
{
    volatile struct vq_desc *desc = (volatile struct vq_desc *)g_vcon_rx.desc;
    volatile struct vq_avail *avail = (volatile struct vq_avail *)g_vcon_rx.avail;

    desc[slot].addr  = g_vcon_tx_pa + VCON_RX_OFFSET + (uint64_t)slot * VCON_RX_SLOT_SIZE;
    desc[slot].len   = VCON_RX_SLOT_SIZE;
    desc[slot].flags = VIRTQ_DESC_F_WRITE;
    desc[slot].next  = 0u;

    uint16_t aidx = avail->idx;
    avail->ring[aidx % g_vcon_rx.size] = slot;
    __sync_synchronize();
    avail->idx = (uint16_t)(aidx + 1u);
    __sync_synchronize();
}

static int vcon_read_bytes(void *buf, size_t max_len)
{
    if (!g_vcon_ready || !g_vcon_rx_ready || !buf || max_len == 0u)
        return 0;

    uint8_t *out = (uint8_t *)buf;
    size_t copied = 0u;
    volatile struct vq_used *used = (volatile struct vq_used *)g_vcon_rx.used;

    while (copied < max_len) {
        if (g_vcon_rx_off < g_vcon_rx_len) {
            size_t avail_n = g_vcon_rx_len - g_vcon_rx_off;
            size_t take = (max_len - copied < avail_n) ? (max_len - copied) : avail_n;
            memcpy(out + copied, g_vcon_rx_stash + g_vcon_rx_off, take);
            g_vcon_rx_off += take;
            copied += take;
            continue;
        }

        __sync_synchronize();
        if (used->idx == g_vcon_rx.last_used_idx)
            break;

        uint16_t slot_idx = g_vcon_rx.last_used_idx % g_vcon_rx.size;
        uint32_t id = used->ring[slot_idx].id;
        uint32_t len = used->ring[slot_idx].len;
        g_vcon_rx.last_used_idx++;

        if (id < VCON_RX_SLOTS) {
            size_t n = (len > VCON_RX_SLOT_SIZE) ? VCON_RX_SLOT_SIZE : (size_t)len;
            if (n > 0u) {
                memcpy(g_vcon_rx_stash,
                       g_vcon_tx_buf + VCON_RX_OFFSET + (size_t)id * VCON_RX_SLOT_SIZE,
                       n);
                g_vcon_rx_off = 0u;
                g_vcon_rx_len = n;
            }
            vcon_rx_post_slot((uint16_t)id);
            virtio_mmio_queue_notify(&g_vcon_dev, VCON_RX_QUEUE);
        }
    }
    return (int)copied;
}

static const struct testchan_backend g_vcon_backend = {
    .name        = "virtio-console",
    .write_bytes = vcon_write_bytes,
    .write_panic = vcon_write_bytes,
    .read_bytes  = vcon_read_bytes,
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

    /* Decline MULTIPORT (want_lo = 0) so port 0 uses RX queue 0 / TX queue 1. */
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

    /* Optional RX queue 0 (reuses upper 2 KiB of the same 4 KiB DMA page). */
    uint32_t rx_qsize = 0u;
    int rx_ok = 0;
    if (virtio_mmio_queue_limit(&g_vcon_dev, VCON_RX_QUEUE, &rx_qsize) == 0 &&
        rx_qsize >= VCON_RX_SLOTS) {
        if (rx_qsize > 8u)
            rx_qsize = 8u;
        if (virtio_mmio_ring_alloc(&g_vcon_rx, (uint16_t)rx_qsize, legacy) == 0) {
            if (virtio_mmio_queue_program(&g_vcon_dev, VCON_RX_QUEUE, &g_vcon_rx) == 0) {
                rx_ok = 1;
            } else {
                virtio_mmio_ring_free(&g_vcon_rx);
            }
        }
    }

    virtio_mmio_set_driver_ok(&g_vcon_dev);

    g_vcon_tx_pa = tx_pa;
    g_vcon_tx_buf = tx_va;
    g_vcon_ready = 1;
    if (rx_ok) {
        for (uint16_t i = 0u; i < VCON_RX_SLOTS; i++) {
            vcon_rx_post_slot(i);
        }
        virtio_mmio_queue_notify(&g_vcon_dev, VCON_RX_QUEUE);
        g_vcon_rx_ready = 1;
    }
    (void)testchan_register_backend(&g_vcon_backend);
}
