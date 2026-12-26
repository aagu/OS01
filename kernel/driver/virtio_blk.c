// kernel/driver/virtio_blk.c — architecture-neutral virtio-blk over virtio-mmio.
//
// Platform slot discovery and early MMIO window mapping go through the
// <arch/virtio_mmio.h> facade (e.g. aarch64 DTB + TTBR1 2 MiB Device
// block; architectures without virtio-mmio use the weak no-op defaults).
//
// Queue setup and transfers follow virtio 1.0 split-virtqueue semantics
// with modern (v2) and legacy (v1) virtio-mmio register layouts;
// completion is polled on the used ring.
//
// Logging policy: operational paths use log_info/log_warn/log_err
// (docs/log/log.md).

#include <driver/virtio_blk.h>
#include <driver/virtio_mmio.h>
#include <arch/cpu.h>          // arch_cpu_pause
#include <arch/spinlock.h>
#include <block/blockdev.h>
#include <bus/virtio/virtio.h>
#include <device/class.h>
#include <device/device.h>
#include <device/devres.h>
#include <memory/pmm.h>
#include <memory/memory.h>     // Phy_To_Virt, Virt_To_Phy, PAGE_*
#include <subsys/subsys.h>
#include <log/log.h>
#include <core/debug.h>        // debug_vfs
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Register map, status/feature constants, vring layout and the weak arch
// facade defaults now live in <driver/virtio_mmio.h> / driver/virtio_mmio.c.
#define VIRTIO_BLK_T_IN          0u      // device writes the data buffer
#define VIRTIO_BLK_T_OUT         1u      // device reads the data buffer
#define VIRTIO_BLK_S_OK          0u
#define VIRTIO_BLK_F_RO_BIT      5u      // device feature bit 5: read-only medium
#define VIRTIO_BLK_F_RO          (1u << VIRTIO_BLK_F_RO_BIT)

// Descriptor chains need 3 descriptors each (hdr|data|status), so the
// queue must hold 3x the in-flight chains: 64 descriptors = 21 chains.
#define VIRTIO_BLK_QUEUE_SIZE    64u
#define VIRTIO_BLK_SECTOR        512u
#define VIRTIO_BLK_POLL_LIMIT    100000000u
#define VIRTIO_BLK_TIMEOUT_NS    5000000000ULL
#define VIRTIO_BLK_MAX_SECTORS   64u

__attribute__((weak)) uint64_t arch_clocksource_read_ns(void) { return 0; }

struct virtio_blk_dev {
    struct virtio_mmio_dev *mmio;    // borrowed from UDM MMIO adapter
    struct virtio_mmio_ring ring;    // desc/avail/used + last_used_idx
    uint8_t           *hdr;          // [chains][16]
    uint8_t           *status;       // [chains][1]  (device-writable byte)
    uint64_t           hdr_pa, status_pa;
    spinlock_T         lock;
    bool               ready;
    bool               read_only;    // device advertised VIRTIO_BLK_F_RO
};

#define VIRTIO_BLK_MAX_DEVS 4
#define VIRTIO_BLK_RESET_SPIN_LIMIT 100000u

static struct virtio_blk_dev s_blk_slots[VIRTIO_BLK_MAX_DEVS];
static uint32_t s_dev_count;
static bool s_blk_initialized;
static bool s_blk_drv_registered;

// Allocate one zeroed 4 KiB page; returns the VA and records the PA.
static void *alloc_ring_page(uint64_t *pa_out)
{
    uint64_t pa = alloc_4k_page();
    if (!pa) return NULL;
    void *va = Phy_To_Virt((void *)(uintptr_t)pa);
    if (!va) return NULL;
    memset(va, 0, PAGE_4K_SIZE);
    *pa_out = pa;
    return va;
}

static int virtio_blk_read(block_device_t *dev, uint64_t lba, uint32_t count,
                           void *buffer);
static int virtio_blk_write(block_device_t *dev, uint64_t lba, uint32_t count,
                            const void *buffer);
static int virtio_blk_flush(block_device_t *dev);

static const struct block_device_ops virtio_blk_ops = {
    .read  = virtio_blk_read,
    .write = virtio_blk_write,
    .flush = virtio_blk_flush,
};

// Submit one 3-descriptor chain and poll the used ring.  Caller holds
// d->lock; type is VIRTIO_BLK_T_IN (data device-writable) or _OUT.
static int virtio_blk_transfer(struct virtio_blk_dev *d, uint32_t type,
                               uint64_t sector, void *data, uint32_t bytes)
{
    if (!d->ready) return -ENODEV;
    if (bytes > VIRTIO_BLK_MAX_SECTORS * VIRTIO_BLK_SECTOR) return -EINVAL;

    static uint32_t chain_seq;
    uint32_t chains = d->ring.size / 3;
    uint32_t chain = chain_seq++ % chains;
    uint16_t d0 = (uint16_t)(chain * 3), d1 = (uint16_t)(d0 + 1),
             d2 = (uint16_t)(d0 + 2);

    uint8_t *hdr = d->hdr + (size_t)chain * 16;
    uint32_t t   = type;
    uint64_t sec = sector;
    __builtin_memcpy(hdr, &t, 4);
    __builtin_memcpy(hdr + 4, &(uint32_t){0}, 4);
    __builtin_memcpy(hdr + 8, &sec, 8);
    uint64_t hdr_pa = d->hdr_pa + (size_t)chain * 16;

    uint64_t data_pa = Virt_To_Phy(data);
    uint64_t st_pa   = d->status_pa + chain;
    d->status[chain] = 0x99;    // sentinel: device must overwrite it

    volatile struct vring_desc *desc = (volatile void *)d->ring.desc;
    desc[d0].addr  = hdr_pa;        desc[d0].len  = 16;
    desc[d0].flags = VRING_DESC_F_NEXT; desc[d0].next = d1;
    desc[d1].addr  = data_pa;       desc[d1].len  = bytes;
    desc[d1].flags = (type == VIRTIO_BLK_T_IN ? VRING_DESC_F_WRITE : 0)
                   | VRING_DESC_F_NEXT;
    desc[d1].next  = d2;
    desc[d2].addr  = st_pa;         desc[d2].len  = 1;
    desc[d2].flags = VRING_DESC_F_WRITE;
    desc[d2].next  = 0;

    volatile struct vring_avail *avail = (volatile void *)d->ring.avail;
    uint16_t aidx = avail->idx;
    vring_store16(&avail->ring[aidx % d->ring.size], d0);
    __atomic_store_n(&avail->idx, (uint16_t)(aidx + 1), __ATOMIC_RELEASE);
    /* Ensure avail->idx is globally visible before the MMIO doorbell write. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    virtio_mmio_queue_notify(d->mmio, 0);

    volatile struct vring_used *used = (volatile void *)d->ring.used;
    uint64_t start_ns = arch_clocksource_read_ns();
    uint32_t spins = 0;
    while (__atomic_load_n(&used->idx, __ATOMIC_ACQUIRE) ==
           (uint16_t)(d->ring.last_used_idx)) {
        bool timed_out;
        if (start_ns != 0) {
            uint64_t now_ns = arch_clocksource_read_ns();
            timed_out = (now_ns > start_ns && (now_ns - start_ns) >= VIRTIO_BLK_TIMEOUT_NS);
        } else {
            timed_out = (++spins > VIRTIO_BLK_POLL_LIMIT);
        }
        if (timed_out) {
            log_err("virtio-blk: TIMEOUT avail.idx=%u used.idx=%u "
                    "last=%u chain=%u data_pa=%lx intstatus=%x\n",
                    (unsigned)avail->idx, (unsigned)used->idx,
                    (unsigned)d->ring.last_used_idx, (unsigned)chain,
                    (unsigned long)desc[chain * 3 + 1].addr,
                    virtio_mmio_irq_status(d->mmio));
            return -ETIMEDOUT;
        }
        arch_cpu_pause();
    }

    int rc = -EIO;
    while (used->idx != d->ring.last_used_idx) {
        uint16_t u = d->ring.last_used_idx;
        uint32_t id = vring_load32(&used->elem[u % d->ring.size].id);
        d->ring.last_used_idx = (uint16_t)(u + 1);
        (void)id;
        rc = (d->status[chain] == VIRTIO_BLK_S_OK) ? 0 : -EIO;
    }

    // Acknowledge the device interrupt so the line does not stay asserted.
    // The shared helper writes back only the defined bits.
    uint32_t ist = virtio_mmio_irq_status(d->mmio);
    if (ist)
        virtio_mmio_irq_ack(d->mmio, ist);
    return rc;
}

static int virtio_blk_read(block_device_t *dev, uint64_t lba, uint32_t count,
                           void *buffer)
{
    if (!dev || !dev->private_data) return -ENODEV;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)dev->private_data;
    if (count == 0 || !buffer) return -EINVAL;
    if (lba + count < lba || lba + count > dev->sector_count) return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&d->lock);
    if (!d->ready || !d->mmio) {
        spin_unlock_irqrestore(&d->lock, flags);
        return -ENODEV;
    }
    int rc = 0;
    uint32_t done = 0;
    uint8_t *dst = (uint8_t *)buffer;
    while (done < count) {
        uint32_t chunk = count - done;
        if (chunk > VIRTIO_BLK_MAX_SECTORS) chunk = VIRTIO_BLK_MAX_SECTORS;
        rc = virtio_blk_transfer(d, VIRTIO_BLK_T_IN, lba + done,
                                 dst + (size_t)done * VIRTIO_BLK_SECTOR,
                                 chunk * VIRTIO_BLK_SECTOR);
        if (rc != 0) break;
        done += chunk;
    }
    spin_unlock_irqrestore(&d->lock, flags);
    return rc;
}

static int virtio_blk_write(block_device_t *dev, uint64_t lba, uint32_t count,
                            const void *buffer)
{
    if (!dev || !dev->private_data) return -ENODEV;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)dev->private_data;
    if (count == 0 || !buffer) return -EINVAL;
    if (d->read_only) return -EROFS;
    if (lba + count < lba || lba + count > dev->sector_count) return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&d->lock);
    if (!d->ready || !d->mmio) {
        spin_unlock_irqrestore(&d->lock, flags);
        return -ENODEV;
    }
    int rc = 0;
    uint32_t done = 0;
    const uint8_t *src = (const uint8_t *)buffer;
    while (done < count) {
        uint32_t chunk = count - done;
        if (chunk > VIRTIO_BLK_MAX_SECTORS) chunk = VIRTIO_BLK_MAX_SECTORS;
        rc = virtio_blk_transfer(d, VIRTIO_BLK_T_OUT, lba + done,
                                 (void *)(uintptr_t)(src + (size_t)done * VIRTIO_BLK_SECTOR),
                                 chunk * VIRTIO_BLK_SECTOR);
        if (rc != 0) break;
        done += chunk;
    }
    spin_unlock_irqrestore(&d->lock, flags);
    return rc;
}

static int virtio_blk_flush(block_device_t *dev)
{
    (void)dev;
    return 0;
}

static int virtio_blk_setup_queue(struct virtio_blk_dev *d)
{
    uint32_t num_max = 0;
    if (virtio_mmio_queue_limit(d->mmio, 0, &num_max) != 0) return -ENODEV;
    uint32_t qsz = num_max < VIRTIO_BLK_QUEUE_SIZE ? num_max : VIRTIO_BLK_QUEUE_SIZE;
    if (qsz < 3) return -ENODEV;

    /* All five pages (three ring pages plus the two private blk pages) are
     * taken before the queue is published; a failure — including a queue the
     * device already marked ready — returns every page taken here. */
    uint64_t hdr_pa = 0, status_pa = 0;
    void *hdr = NULL, *status = NULL;
    struct virtio_mmio_ring ring;
    memset(&ring, 0, sizeof(ring));

    int rc = virtio_mmio_ring_alloc(&ring, (uint16_t)qsz, false);
    if (rc != 0) return rc;
    hdr    = alloc_ring_page(&hdr_pa);
    status = alloc_ring_page(&status_pa);
    if (!hdr || !status) { rc = -ENOMEM; goto fail; }

    rc = virtio_mmio_queue_program(d->mmio, 0, &ring);
    if (rc != 0) goto fail;

    d->ring = ring;
    d->hdr = hdr;       d->hdr_pa    = hdr_pa;
    d->status = status; d->status_pa = status_pa;
    return 0;

fail:
    if (hdr_pa)    free_4k_page(hdr_pa);
    if (status_pa) free_4k_page(status_pa);
    virtio_mmio_ring_free(&ring);
    return rc;
}

static int virtio_blk_setup_queue_legacy(struct virtio_blk_dev *d)
{
    uint32_t num_max = 0;
    if (virtio_mmio_queue_limit(d->mmio, 0, &num_max) != 0) return -ENODEV;
    uint32_t qsz = num_max < VIRTIO_BLK_QUEUE_SIZE ? num_max : VIRTIO_BLK_QUEUE_SIZE;
    if (qsz < 3) return -ENODEV;

    /* legacy keeps the original order: publish the two-page ring through
     * QueuePFN first, then take the two private blk pages. */
    struct virtio_mmio_ring ring;
    memset(&ring, 0, sizeof(ring));
    int rc = virtio_mmio_ring_alloc(&ring, (uint16_t)qsz, true);
    if (rc != 0) return rc;

    rc = virtio_mmio_queue_program(d->mmio, 0, &ring);
    if (rc != 0) {
        virtio_mmio_ring_free(&ring);
        return rc;
    }

    uint64_t hdr_pa = 0, status_pa = 0;
    void *hdr    = alloc_ring_page(&hdr_pa);
    void *status = alloc_ring_page(&status_pa);
    if (!hdr || !status) {
        if (hdr_pa)    free_4k_page(hdr_pa);
        if (status_pa) free_4k_page(status_pa);
        /* Withdraw the published ring before returning the region. */
        virtio_mmio_write32(d->mmio, VMMIO_QUEUE_SEL, 0);
        virtio_mmio_write32(d->mmio, VMMIO_QUEUE_PFN, 0);
        virtio_mmio_ring_free(&ring);
        return -ENOMEM;
    }
    d->ring = ring;
    d->hdr = hdr;       d->hdr_pa    = hdr_pa;
    d->status = status; d->status_pa = status_pa;
    return 0;
}

static int virtio_blk_negotiate(struct virtio_mmio_dev *mmio, bool *read_only)
{
    if (!mmio)
        return -EINVAL;
    if (read_only)
        *read_only = false;
    uint32_t version = mmio->version;
    if (version != 1u && version != 2u)
        return -ENODEV;

    /* blk keeps its original handshake: status = 0 and then
     * ACKNOWLEDGE|DRIVER in one write, with no wait for the read-back. */
    virtio_mmio_write_status(mmio, 0);
    virtio_mmio_write_status(mmio, VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER);

    if (version == 1u) {
        virtio_mmio_write32(mmio, VMMIO_DEVICE_FEATURES_SEL, 0);
        uint32_t lo = virtio_mmio_read32(mmio, VMMIO_DEVICE_FEATURES);
        bool ro = (lo & VIRTIO_BLK_F_RO) != 0;
        if (read_only)
            *read_only = ro;
        virtio_mmio_write32(mmio, VMMIO_DEVICE_FEATURES_SEL, 0);
        virtio_mmio_write32(mmio, VMMIO_DRIVER_FEATURES_SEL, 0);
        virtio_mmio_write32(mmio, VMMIO_DRIVER_FEATURES, ro ? VIRTIO_BLK_F_RO : 0u);
        return 0;
    }

    virtio_mmio_write32(mmio, VMMIO_DEVICE_FEATURES_SEL, 1);
    uint32_t hi = virtio_mmio_read32(mmio, VMMIO_DEVICE_FEATURES);
    if (!(hi & VMMIO_F_VERSION_1_WORD)) {
        log_err("virtio-blk: %lx does not offer VIRTIO_F_VERSION_1\n",
                (unsigned long)mmio->base);
        return -ENODEV;
    }
    virtio_mmio_write32(mmio, VMMIO_DEVICE_FEATURES_SEL, 0);
    uint32_t lo = virtio_mmio_read32(mmio, VMMIO_DEVICE_FEATURES);
    bool ro = (lo & VIRTIO_BLK_F_RO) != 0;
    if (read_only)
        *read_only = ro;
    virtio_mmio_write32(mmio, VMMIO_DRIVER_FEATURES_SEL, 0);
    virtio_mmio_write32(mmio, VMMIO_DRIVER_FEATURES, ro ? VIRTIO_BLK_F_RO : 0u);
    virtio_mmio_write32(mmio, VMMIO_DRIVER_FEATURES_SEL, 1);
    virtio_mmio_write32(mmio, VMMIO_DRIVER_FEATURES, VMMIO_F_VERSION_1_WORD);
    virtio_mmio_write_status(mmio,
        virtio_mmio_read_status(mmio) | VIRTIO_S_FEATURES_OK);
    if (!(virtio_mmio_read_status(mmio) & VIRTIO_S_FEATURES_OK)) {
        log_err("virtio-blk: %lx FEATURES_OK refused\n",
                (unsigned long)mmio->base);
        return -ENODEV;
    }
    return 0;
}

static int bounded_transport_reset(struct virtio_device *vdev)
{
    if (!vdev || !vdev->transport || !vdev->transport->reset)
        return -ENODEV;
    vdev->transport->reset(vdev);
    if (!vdev->transport->get_status)
        return 0;
    for (uint32_t i = 0; i < VIRTIO_BLK_RESET_SPIN_LIMIT; i++) {
        if (vdev->transport->get_status(vdev) == 0)
            return 0;
        arch_cpu_pause();
    }
    return -ETIMEDOUT;
}

static void free_blk_dma_pages(struct virtio_blk_dev *d)
{
    if (!d) return;
    if (d->hdr_pa) {
        free_4k_page(d->hdr_pa);
        d->hdr_pa = 0;
        d->hdr = NULL;
    }
    if (d->status_pa) {
        free_4k_page(d->status_pa);
        d->status_pa = 0;
        d->status = NULL;
    }
    virtio_mmio_ring_free(&d->ring);
}

static void virtio_blk_devres_release_dma(void *data)
{
    struct virtio_device *vdev = (struct virtio_device *)data;
    if (!vdev)
        return;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->dev.driver_data;
    if (!d)
        return;
    free_blk_dma_pages(d);
    d->mmio = NULL;
    vdev->dev.driver_data = NULL;
}

static int virtio_blk_udm_probe(struct virtio_device *vdev)
{
    if (!vdev) return -EINVAL;
    struct virtio_mmio_dev *mmio = virtio_mmio_from_device(vdev);
    if (!mmio)
        return -ENODEV;
    if (s_dev_count >= VIRTIO_BLK_MAX_DEVS)
        return -ENOSPC;

    uint64_t capacity = 0;
    int rc = virtio_read_config(vdev, 0, &capacity, sizeof(capacity));
    if (rc != 0)
        return rc;

    bool read_only = false;
    rc = virtio_blk_negotiate(mmio, &read_only);
    if (rc != 0)
        return rc;

    struct virtio_blk_dev *d = &s_blk_slots[s_dev_count];
    memset(d, 0, sizeof(*d));
    spin_init(&d->lock);
    d->mmio = mmio;
    d->read_only = read_only;
    vdev->dev.driver_data = d;

    rc = (mmio->version == 1u) ? virtio_blk_setup_queue_legacy(d)
                               : virtio_blk_setup_queue(d);
    if (rc != 0) {
        log_err("virtio-blk: %lx queue setup failed (%d)\n",
                (unsigned long)mmio->base, rc);
        d->mmio = NULL;
        vdev->dev.driver_data = NULL;
        return rc;
    }

    rc = devm_add_action(&vdev->dev, virtio_blk_devres_release_dma, vdev);
    if (rc != 0) {
        if (bounded_transport_reset(vdev) != 0) {
            device_quarantine(&vdev->dev, d);
            vdev->dev.state = DEV_FAILED;
            vdev->dev.last_error = DEVICE_UNSAFE;
            return DEVICE_UNSAFE;
        }
        /* DMA pages and driver_data are released by UDM devres_release_all(). */
        return rc;
    }
    (void)devm_quarantine_retain_action(&vdev->dev,
                                        virtio_blk_devres_release_dma, vdev);

    virtio_mmio_set_driver_ok(mmio);
    d->ready = true;

    static char dev_name[VIRTIO_BLK_MAX_DEVS][8];
    uint32_t idx = s_dev_count;
    rc = block_alloc_disk_name("hd", dev_name[idx], sizeof(dev_name[idx]));

    struct block_device_desc desc = {
        .name         = dev_name[idx],
        .sector_count = capacity,
        .sector_size  = VIRTIO_BLK_SECTOR,
        .ops          = &virtio_blk_ops,
        .private_data = d,
        .parent       = NULL,
        .kind         = BLOCK_DISK,
        .read_only    = d->read_only ? 1u : 0u,
    };

    block_device_t *bdev = NULL;
    if (rc == 0) {
        rc = block_device_register(&desc, &bdev);
    }
    if (rc != 0) {
        log_err("virtio-blk: register %s failed (%d)\n", desc.name, rc);
        uint64_t flags = spin_lock_irqsave(&d->lock);
        d->ready = false;
        spin_unlock_irqrestore(&d->lock, flags);
        if (bounded_transport_reset(vdev) != 0) {
            device_quarantine(&vdev->dev, d);
            vdev->dev.state = DEV_FAILED;
            vdev->dev.last_error = DEVICE_UNSAFE;
            return DEVICE_UNSAFE;
        }
        free_blk_dma_pages(d);
        d->mmio = NULL;
        vdev->dev.driver_data = NULL;
        return rc;
    }

    struct device_class_node cnode;
    memset(&cnode, 0, sizeof(cnode));
    cnode.kind = DEV_NODE_BLKDEV;
    strncpy(cnode.devfs_path, dev_name[idx], sizeof(cnode.devfs_path) - 1);
    cnode.blk_dev = bdev;
    int crc = device_class_bind_node(&vdev->dev, DEVICE_CLASS_BLOCK, &cnode);
    if (crc != 0) {
        log_warn("virtio-blk: %s class bind failed (%d)\n", dev_name[idx], crc);
    }

    s_dev_count++;
    log_info("virtio-blk: %s @ %lx sectors=%lu\n",
             dev_name[idx], (unsigned long)mmio->base,
             (unsigned long)capacity);
    return 0;
}

static void virtio_blk_udm_remove(struct virtio_device *vdev)
{
    if (!vdev) return;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->dev.driver_data;
    if (!d) return;

    uint64_t flags = spin_lock_irqsave(&d->lock);
    d->ready = false;
    spin_unlock_irqrestore(&d->lock, flags);

    if (bounded_transport_reset(vdev) != 0) {
        device_quarantine(&vdev->dev, d);
        vdev->dev.state = DEV_FAILED;
        vdev->dev.last_error = DEVICE_UNSAFE;
    }
    /* When reset succeeded, devres_release_all() frees DMA pages & driver_data;
     * when quarantined, the tagged devres node is retained without freeing DMA. */
}

static const uint32_t s_virtio_blk_ids[] = { VIRTIO_DEV_BLK };

static void virtio_blk_udm_shutdown(struct virtio_device *vdev)
{
    if (!vdev)
        return;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (d) {
        d->ready = false;
        (void)bounded_transport_reset(vdev);
    }
}

static struct virtio_driver s_virtio_blk_udm_driver = {
    .driver = {
        .name = "virtio-blk",
    },
    .id_table = s_virtio_blk_ids,
    .id_count = 1,
    .probe    = virtio_blk_udm_probe,
    .remove   = virtio_blk_udm_remove,
    .shutdown = virtio_blk_udm_shutdown,
};

int virtio_blk_init(void)
{
    if (s_blk_initialized) return 0;
    s_blk_initialized = true;

    if (!s_blk_drv_registered) {
        int drc = virtio_register_driver(&s_virtio_blk_udm_driver);
        if (drc != 0 && drc != -EEXIST)
            return drc;
        s_blk_drv_registered = true;
    }

    int rc = virtio_mmio_scan(VIRTIO_DEV_BLK, "virtio_blk", VIRTIO_BLK_MAX_DEVS);
    if (rc != 0)
        return rc;
    if (s_dev_count == 0)
        log_warn("virtio-blk: no block device found\n");
    return 0;
}

#ifdef OS01_HOST_TEST
void virtio_blk_reset_for_test(void)
{
    memset(s_blk_slots, 0, sizeof(s_blk_slots));
    s_dev_count = 0;
    s_blk_initialized = false;
    s_blk_drv_registered = false;
}
#endif

// ── Subsys registration (SUBSYS_PHASE_STORAGE) ───────────────────────────
static int virtio_blk_subsys_init(void)
{
    return virtio_blk_init();
}

int virtio_blk_subsys_register(void)
{
    static const char *const deps[] = { "device-boot" };
    return register_subsys_deps("virtio-blk", virtio_blk_subsys_init,
                                SUBSYS_PHASE_STORAGE, 0 /* non-OPTIONAL */,
                                deps, 1);
}
#ifndef OS01_HOST_TEST
SUBSYS_INITCALL(virtio_blk_subsys_register);
#endif
