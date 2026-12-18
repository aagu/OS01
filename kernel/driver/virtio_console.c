/* kernel/driver/virtio_console.c — Minimal modern virtio-mmio console backend
 *
 * Supports modern (v2) virtio-mmio VIRTIO_ID_CONSOLE (3) devices without
 * VIRTIO_CONSOLE_F_MULTIPORT. Uses port 0 TX virtqueue (queue index 1) in
 * synchronous polled mode so testchan events work both normally and in panic.
 */
#include <driver/testchan.h>
#include <driver/virtio_mmio.h>
#include <core/printk.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VIRTIO_ID_CONSOLE          3u
#define VIRTIO_CONSOLE_F_MULTIPORT (1u << 1)
#define VCON_TX_QUEUE              1u
#define VCON_TX_BUF_SIZE           1024u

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

#define VCON_MAX_SLOTS 8

static struct virtio_mmio_dev g_vcon_dev;
static struct virtio_mmio_ring g_vcon_tx;
static uint8_t g_vcon_tx_buf[VCON_TX_BUF_SIZE] __attribute__((aligned(64)));
static uint64_t g_vcon_tx_pa = 0u;
static int g_vcon_ready = 0;

extern uint64_t virt_to_phys_addr(const void *ptr) __attribute__((weak));

static int vcon_write_bytes(const void *buf, size_t len)
{
    if (!g_vcon_ready || !buf || len == 0u)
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

/* Weak hook for architectures that expose virtio-mmio slots */
extern const struct arch_virtio_mmio_slot *arch_virtio_mmio_slots(int *out_count) __attribute__((weak));

void virtio_console_init(void)
{
    if (g_vcon_ready)
        return;

    /* Probe via virtio_mmio_scan if available on this arch */
    int found = 0;
    extern int arch_virtio_console_probe(struct virtio_mmio_dev *out_dev) __attribute__((weak));
    if (arch_virtio_console_probe && arch_virtio_console_probe(&g_vcon_dev) == 0) {
        found = 1;
    }
    if (!found)
        return;

    if (g_vcon_dev.version != 2u || g_vcon_dev.device_id != VIRTIO_ID_CONSOLE)
        return;

    if (virtio_mmio_reset_and_ack(&g_vcon_dev, 100000u) != 0)
        return;

    /* Reject MULTIPORT devices; only single-port console is supported. */
    uint32_t got_lo = 0u, got_hi = 0u;
    if (virtio_mmio_negotiate(&g_vcon_dev, 0u, 1u, &got_lo, &got_hi) != 0)
        return;
    if ((got_lo & VIRTIO_CONSOLE_F_MULTIPORT) != 0u)
        return;

    uint32_t qsize = 0u;
    if (virtio_mmio_queue_limit(&g_vcon_dev, VCON_TX_QUEUE, &qsize) != 0 || qsize == 0u)
        return;
    if (qsize > 8u)
        qsize = 8u;

    if (virtio_mmio_ring_alloc(&g_vcon_tx, (uint16_t)qsize, false) != 0)
        return;

    if (virtio_mmio_queue_program(&g_vcon_dev, VCON_TX_QUEUE, &g_vcon_tx) != 0)
        return;

    virtio_mmio_set_driver_ok(&g_vcon_dev);

    g_vcon_tx_pa = virt_to_phys_addr ? virt_to_phys_addr(g_vcon_tx_buf) : (uint64_t)(uintptr_t)g_vcon_tx_buf;
    g_vcon_ready = 1;
    (void)testchan_register_backend(&g_vcon_backend);
}
