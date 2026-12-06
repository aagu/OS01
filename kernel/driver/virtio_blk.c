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
#include <arch/virtio_mmio.h>
#include <arch/cpu.h>          // arch_cpu_pause
#include <arch/spinlock.h>
#include <block/blockdev.h>
#include <bus/virtio/virtio.h>
#include <device/class.h>
#include <device/device.h>
#include <memory/pmm.h>
#include <memory/memory.h>     // Phy_To_Virt, Virt_To_Phy, PAGE_*
#include <subsys/subsys.h>
#include <log/log.h>
#include <core/debug.h>        // debug_vfs
#include <stdlib.h>            // calloc/free
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Register map, status/feature constants, vring layout and the weak arch
// facade defaults now live in <driver/virtio_mmio.h> / driver/virtio_mmio.c.
#define VIRTIO_BLK_T_IN          0u      // device writes the data buffer
#define VIRTIO_BLK_T_OUT         1u      // device reads the data buffer
#define VIRTIO_BLK_S_OK          0u

// Descriptor chains need 3 descriptors each (hdr|data|status), so the
// queue must hold 3x the in-flight chains: 64 descriptors = 21 chains.
#define VIRTIO_BLK_QUEUE_SIZE    64u
#define VIRTIO_BLK_SECTOR        512u
#define VIRTIO_BLK_POLL_LIMIT    20000000u
#define VIRTIO_BLK_MAX_SECTORS   64u

struct virtio_blk_dev {
    struct virtio_mmio_dev  mmio;    // registers + slot PA + version/id
    struct virtio_mmio_ring ring;    // desc/avail/used + last_used_idx
    uint8_t           *hdr;          // [chains][16]
    uint8_t           *status;       // [chains][1]  (device-writable byte)
    uint64_t           hdr_pa, status_pa;
    spinlock_T         lock;
    bool               ready;
};

#define VIRTIO_BLK_MAX_DEVS 4
#define VIRTIO_BLK_RESET_SPIN_LIMIT 100000u

struct virtio_blk_udm_slot {
    struct virtio_device   vdev;
    struct virtio_blk_dev *blk;
    block_device_t        *bdev;
    char                   dev_name[8];
    bool                   in_use;
    bool                   bound;
    bool                   quarantined;
    uint32_t               seq;
    int                    last_probe_rc;
};

static struct virtio_blk_dev *s_devs[VIRTIO_BLK_MAX_DEVS];
static uint32_t s_dev_count;
static struct virtio_blk_udm_slot s_udm_slots[VIRTIO_BLK_MAX_DEVS];
static uint32_t s_slot_seq;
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

    volatile struct vmmio_vring_desc *desc = (volatile void *)d->ring.desc;
    desc[d0].addr  = hdr_pa;        desc[d0].len  = 16;
    desc[d0].flags = VRING_DESC_F_NEXT; desc[d0].next = d1;
    desc[d1].addr  = data_pa;       desc[d1].len  = bytes;
    desc[d1].flags = (type == VIRTIO_BLK_T_IN ? VRING_DESC_F_WRITE : 0)
                   | VRING_DESC_F_NEXT;
    desc[d1].next  = d2;
    desc[d2].addr  = st_pa;         desc[d2].len  = 1;
    desc[d2].flags = VRING_DESC_F_WRITE;
    desc[d2].next  = 0;

    volatile struct vmmio_vring_avail *avail = (volatile void *)d->ring.avail;
    uint16_t aidx = avail->idx;
    vring_store16(&avail->ring[aidx % d->ring.size], d0);
    __atomic_store_n(&avail->idx, (uint16_t)(aidx + 1), __ATOMIC_RELEASE);
    virtio_mmio_queue_notify(&d->mmio, 0);

    volatile struct vmmio_vring_used *used = (volatile void *)d->ring.used;
    uint32_t spins = 0;
    while (__atomic_load_n(&used->idx, __ATOMIC_ACQUIRE) ==
           (uint16_t)(d->ring.last_used_idx)) {
        if (++spins > VIRTIO_BLK_POLL_LIMIT) {
            log_err("virtio-blk: TIMEOUT avail.idx=%u used.idx=%u "
                    "last=%u chain=%u data_pa=%lx intstatus=%x\n",
                    (unsigned)avail->idx, (unsigned)used->idx,
                    (unsigned)d->ring.last_used_idx, (unsigned)chain,
                    (unsigned long)desc[chain * 3 + 1].addr,
                    virtio_mmio_irq_status(&d->mmio));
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
    uint32_t ist = virtio_mmio_irq_status(&d->mmio);
    if (ist)
        virtio_mmio_irq_ack(&d->mmio, ist);
    return rc;
}

static int virtio_blk_read(block_device_t *dev, uint64_t lba, uint32_t count,
                           void *buffer)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)dev->private_data;
    if (!d || !d->ready) return -ENODEV;
    if (count == 0 || count > VIRTIO_BLK_MAX_SECTORS) return -EINVAL;
    if (lba + count > dev->sector_count) return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&d->lock);
    int rc = virtio_blk_transfer(d, VIRTIO_BLK_T_IN, lba, buffer,
                                 count * VIRTIO_BLK_SECTOR);
    spin_unlock_irqrestore(&d->lock, flags);
    return rc;
}

static int virtio_blk_write(block_device_t *dev, uint64_t lba, uint32_t count,
                            const void *buffer)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)dev->private_data;
    if (!d || !d->ready) return -ENODEV;
    if (count == 0 || count > VIRTIO_BLK_MAX_SECTORS) return -EINVAL;
    if (lba + count > dev->sector_count) return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&d->lock);
    int rc = virtio_blk_transfer(d, VIRTIO_BLK_T_OUT, lba,
                                 (void *)(uintptr_t)buffer,
                                 count * VIRTIO_BLK_SECTOR);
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
    if (virtio_mmio_queue_limit(&d->mmio, 0, &num_max) != 0) return -ENODEV;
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

    rc = virtio_mmio_queue_program(&d->mmio, 0, &ring);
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
    if (virtio_mmio_queue_limit(&d->mmio, 0, &num_max) != 0) return -ENODEV;
    uint32_t qsz = num_max < VIRTIO_BLK_QUEUE_SIZE ? num_max : VIRTIO_BLK_QUEUE_SIZE;
    if (qsz < 3) return -ENODEV;

    /* legacy keeps the original order: publish the two-page ring through
     * QueuePFN first, then take the two private blk pages. */
    struct virtio_mmio_ring ring;
    memset(&ring, 0, sizeof(ring));
    int rc = virtio_mmio_ring_alloc(&ring, (uint16_t)qsz, true);
    if (rc != 0) return rc;

    rc = virtio_mmio_queue_program(&d->mmio, 0, &ring);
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
        virtio_mmio_write32(&d->mmio, VMMIO_QUEUE_SEL, 0);
        virtio_mmio_write32(&d->mmio, VMMIO_QUEUE_PFN, 0);
        virtio_mmio_ring_free(&ring);
        return -ENOMEM;
    }
    d->ring = ring;
    d->hdr = hdr;       d->hdr_pa    = hdr_pa;
    d->status = status; d->status_pa = status_pa;
    return 0;
}

static uint64_t virtio_blk_mmio_get_features(struct virtio_device *vdev)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d) return 0;
    virtio_mmio_write32(&d->mmio, VMMIO_DEVICE_FEATURES_SEL, 0);
    uint64_t lo = virtio_mmio_read32(&d->mmio, VMMIO_DEVICE_FEATURES);
    virtio_mmio_write32(&d->mmio, VMMIO_DEVICE_FEATURES_SEL, 1);
    uint64_t hi = virtio_mmio_read32(&d->mmio, VMMIO_DEVICE_FEATURES);
    return lo | (hi << 32);
}

static int virtio_blk_mmio_finalize_features(struct virtio_device *vdev, uint64_t features)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d) return -EINVAL;
    virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES_SEL, 0);
    virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES, (uint32_t)(features & 0xFFFFFFFFu));
    if (d->mmio.version >= 2) {
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES_SEL, 1);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES, (uint32_t)(features >> 32));
        virtio_mmio_write_status(&d->mmio,
            virtio_mmio_read_status(&d->mmio) | VIRTIO_S_FEATURES_OK);
        if (!(virtio_mmio_read_status(&d->mmio) & VIRTIO_S_FEATURES_OK))
            return -ENODEV;
    }
    return 0;
}

static uint8_t virtio_blk_mmio_get_status(struct virtio_device *vdev)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d) return 0;
    return (uint8_t)virtio_mmio_read_status(&d->mmio);
}

static void virtio_blk_mmio_set_status(struct virtio_device *vdev, uint8_t status)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d) return;
    virtio_mmio_write_status(&d->mmio, status);
}

static void virtio_blk_mmio_reset(struct virtio_device *vdev)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d) return;
    virtio_mmio_write_status(&d->mmio, 0);
}

static int virtio_blk_mmio_read_config(struct virtio_device *vdev, uint32_t offset,
                                       void *buf, size_t len)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d || !d->mmio.regs || !buf) return -EINVAL;
    const volatile uint8_t *cfg =
        (const volatile uint8_t *)d->mmio.regs + VMMIO_CONFIG + offset;
    uint8_t *dst = (uint8_t *)buf;
    for (size_t i = 0; i < len; i++)
        dst[i] = cfg[i];
    return 0;
}

static int virtio_blk_mmio_write_config(struct virtio_device *vdev, uint32_t offset,
                                        const void *buf, size_t len)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d || !d->mmio.regs || !buf) return -EINVAL;
    volatile uint8_t *cfg =
        (volatile uint8_t *)d->mmio.regs + VMMIO_CONFIG + offset;
    const uint8_t *src = (const uint8_t *)buf;
    for (size_t i = 0; i < len; i++)
        cfg[i] = src[i];
    return 0;
}

static int virtio_blk_mmio_notify_queue(struct virtio_device *vdev, uint16_t queue_index)
{
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (!d) return -EINVAL;
    virtio_mmio_queue_notify(&d->mmio, queue_index);
    return 0;
}

static const struct virtio_transport_ops s_virtio_mmio_transport_ops = {
    .get_features      = virtio_blk_mmio_get_features,
    .finalize_features = virtio_blk_mmio_finalize_features,
    .get_status        = virtio_blk_mmio_get_status,
    .set_status        = virtio_blk_mmio_set_status,
    .reset             = virtio_blk_mmio_reset,
    .read_config       = virtio_blk_mmio_read_config,
    .write_config      = virtio_blk_mmio_write_config,
    .notify_queue      = virtio_blk_mmio_notify_queue,
};

static struct virtio_blk_udm_slot *find_udm_slot(struct virtio_device *vdev)
{
    for (uint32_t i = 0; i < VIRTIO_BLK_MAX_DEVS; i++) {
        if (s_udm_slots[i].in_use && &s_udm_slots[i].vdev == vdev)
            return &s_udm_slots[i];
    }
    return NULL;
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

static int virtio_blk_udm_probe(struct virtio_device *vdev)
{
    if (!vdev) return -EINVAL;
    struct virtio_blk_udm_slot *slot = find_udm_slot(vdev);
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    int rc = 0;

    if (d) {
        uint32_t version = d->mmio.version;
        rc = (version == 1) ? virtio_blk_setup_queue_legacy(d)
                            : virtio_blk_setup_queue(d);
        if (rc != 0) {
            log_err("virtio-blk: %lx queue setup failed (%d)\n",
                    (unsigned long)d->mmio.base, rc);
            if (slot) slot->last_probe_rc = rc;
            return rc;
        }
        virtio_mmio_set_driver_ok(&d->mmio);
        d->ready = true;
    }

    if (s_dev_count >= VIRTIO_BLK_MAX_DEVS) {
        if (slot) slot->last_probe_rc = -ENOSPC;
        return -ENOSPC;
    }

    uint64_t capacity = 0;
    if (vdev->transport && vdev->transport->read_config) {
        (void)vdev->transport->read_config(vdev, 0, &capacity, sizeof(capacity));
    }

    static char dev_name[VIRTIO_BLK_MAX_DEVS][8];
    uint32_t idx = s_dev_count;
    dev_name[idx][0] = 'h';
    dev_name[idx][1] = 'd';
    dev_name[idx][2] = (char)('a' + idx);
    dev_name[idx][3] = '\0';

    struct block_device_desc desc = {
        .name         = dev_name[idx],
        .sector_count = capacity,
        .sector_size  = VIRTIO_BLK_SECTOR,
        .ops          = &virtio_blk_ops,
        .private_data = d,
        .parent       = NULL,
        .kind         = BLOCK_DISK,
    };

    block_device_t *bdev = NULL;
    rc = block_device_register(&desc, &bdev);
    if (rc != 0) {
        log_err("virtio-blk: register %s failed (%d)\n", desc.name, rc);
        if (d) d->ready = false;
        if (bounded_transport_reset(vdev) != 0) {
            /* Reset confirmation failed: quarantine DMA pages and mark unsafe */
            if (slot) {
                slot->quarantined = true;
                slot->last_probe_rc = DEVICE_UNSAFE;
            }
            vdev->dev.quarantined = true;
            vdev->dev.state = DEV_FAILED;
            vdev->dev.last_error = DEVICE_UNSAFE;
            return DEVICE_UNSAFE;
        }
        if (d) {
            free_blk_dma_pages(d);
        }
        if (slot) slot->last_probe_rc = rc;
        return rc;
    }

    struct device_class_node cnode;
    memset(&cnode, 0, sizeof(cnode));
    cnode.kind = DEV_NODE_BLKDEV;
    strncpy(cnode.devfs_path, dev_name[idx], sizeof(cnode.devfs_path) - 1);
    cnode.blk_dev = bdev;
    (void)device_class_bind_node(&vdev->dev, DEVICE_CLASS_BLOCK, &cnode);

    s_devs[s_dev_count++] = d;
    if (slot) {
        slot->bdev = bdev;
        slot->bound = true;
        slot->last_probe_rc = 0;
        strncpy(slot->dev_name, dev_name[idx], sizeof(slot->dev_name) - 1);
    }
    if (d) {
        log_info("virtio-blk: %s @ %lx sectors=%lu\n",
                 dev_name[idx], (unsigned long)d->mmio.base,
                 (unsigned long)capacity);
    }
    return 0;
}

static void virtio_blk_udm_remove(struct virtio_device *vdev)
{
    if (!vdev) return;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)vdev->transport_priv;
    if (d) {
        d->ready = false;
        if (bounded_transport_reset(vdev) == 0) {
            free_blk_dma_pages(d);
        } else {
            vdev->dev.quarantined = true;
            vdev->dev.state = DEV_FAILED;
        }
    }
}

static const uint32_t s_virtio_blk_ids[] = { VIRTIO_DEV_BLK };

static struct virtio_driver s_virtio_blk_udm_driver = {
    .driver = {
        .name = "virtio-blk",
    },
    .id_table = s_virtio_blk_ids,
    .id_count = 1,
    .probe    = virtio_blk_udm_probe,
    .remove   = virtio_blk_udm_remove,
};

static struct virtio_blk_udm_slot *claim_udm_slot(void)
{
    for (uint32_t i = 0; i < VIRTIO_BLK_MAX_DEVS; i++) {
        if (!s_udm_slots[i].in_use)
            return &s_udm_slots[i];
    }
    /* Reclaim the earliest non-quarantined failed slot */
    struct virtio_blk_udm_slot *best = NULL;
    for (uint32_t i = 0; i < VIRTIO_BLK_MAX_DEVS; i++) {
        if (s_udm_slots[i].in_use && !s_udm_slots[i].bound && !s_udm_slots[i].quarantined) {
            if (!best || s_udm_slots[i].seq < best->seq)
                best = &s_udm_slots[i];
        }
    }
    if (best) {
        if (best->blk) {
            free(best->blk);
            best->blk = NULL;
        }
        memset(best, 0, sizeof(*best));
    }
    return best;
}

static int virtio_blk_probe_slot(uint64_t base, uint32_t irq)
{
    if (s_dev_count >= VIRTIO_BLK_MAX_DEVS) return 0;
    struct virtio_blk_dev *d = (struct virtio_blk_dev *)
        calloc(1, sizeof(struct virtio_blk_dev));
    if (!d) return -ENOMEM;

    spin_init(&d->lock);

    /* The shared probe only reads; it fills version and device id even when
     * the slot is not a block device.  An empty slot stays silent, exactly
     * as before — only a real transport with the wrong id/version logs. */
    if (!virtio_mmio_probe(&d->mmio, base, 2 /* block */)) {
        if (d->mmio.regs &&
            virtio_mmio_read32(&d->mmio, VMMIO_MAGIC) == VIRTIO_MMIO_MAGIC_VALUE) {
            log_debug("[vfs] virtio-blk: slot %lx version=%u devid=%u — skipped\n",
                      (unsigned long)base, d->mmio.version, d->mmio.device_id);
        }
        free(d);
        return 0;
    }
    uint32_t version = d->mmio.version;
    if (version != 1 && version != 2) {
        log_debug("[vfs] virtio-blk: slot %lx version=%u devid=%u — skipped\n",
                  (unsigned long)base, version, d->mmio.device_id);
        free(d);
        return 0;
    }

    /* blk keeps its original handshake: status = 0 and then
     * ACKNOWLEDGE|DRIVER in one write, with no wait for the read-back. */
    virtio_mmio_write_status(&d->mmio, 0);
    virtio_mmio_write_status(&d->mmio, VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER);

    if (version == 1) {
        virtio_mmio_write32(&d->mmio, VMMIO_DEVICE_FEATURES_SEL, 0);
        (void)virtio_mmio_read32(&d->mmio, VMMIO_DEVICE_FEATURES);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES_SEL, 0);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES, 0);
    } else {
        virtio_mmio_write32(&d->mmio, VMMIO_DEVICE_FEATURES_SEL, 1);
        uint32_t hi = virtio_mmio_read32(&d->mmio, VMMIO_DEVICE_FEATURES);
        if (!(hi & VMMIO_F_VERSION_1_WORD)) {
            log_err("virtio-blk: %lx does not offer VIRTIO_F_VERSION_1\n",
                    (unsigned long)base);
            free(d);
            return 0;
        }
        virtio_mmio_write32(&d->mmio, VMMIO_DEVICE_FEATURES_SEL, 0);
        (void)virtio_mmio_read32(&d->mmio, VMMIO_DEVICE_FEATURES);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES_SEL, 0);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES, 0);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES_SEL, 1);
        virtio_mmio_write32(&d->mmio, VMMIO_DRIVER_FEATURES,
                            VMMIO_F_VERSION_1_WORD);
        virtio_mmio_write_status(&d->mmio,
            virtio_mmio_read_status(&d->mmio) | VIRTIO_S_FEATURES_OK);
        if (!(virtio_mmio_read_status(&d->mmio) & VIRTIO_S_FEATURES_OK)) {
            log_err("virtio-blk: %lx FEATURES_OK refused\n",
                    (unsigned long)base);
            free(d);
            return 0;
        }
    }

    struct virtio_blk_udm_slot *slot = claim_udm_slot();
    if (!slot) {
        free(d);
        return 0;
    }

    uint32_t slot_idx = (uint32_t)(slot - s_udm_slots);
    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    slot->seq = ++s_slot_seq;
    slot->blk = d;

    char vname[16] = "virtio_blk0";
    vname[10] = (char)('0' + slot_idx);
    device_init(&slot->vdev.dev, vname, NULL);
    struct resource r_mem = resource_mmio(base, 0x200u, 0, "mmio");
    (void)device_add_resource(&slot->vdev.dev, &r_mem);
    if (irq != 0) {
        struct resource r_irq = resource_irq(irq, 0, "irq");
        (void)device_add_resource(&slot->vdev.dev, &r_irq);
    }
    slot->vdev.device_id = VIRTIO_DEV_BLK;
    slot->vdev.vendor_id = virtio_mmio_read32(&d->mmio, 0x00cu);
    slot->vdev.transport = &s_virtio_mmio_transport_ops;
    slot->vdev.transport_priv = d;

    int reg_rc = virtio_device_register(&slot->vdev);
    if (reg_rc == 0) {
        int bind_rc = bus_bind_all(virtio_bus_type_get());
        if (bind_rc != 0)
            reg_rc = bind_rc;
    }
    if (!slot->bound) {
        int prc = slot->last_probe_rc ? slot->last_probe_rc : reg_rc;
        if (!slot->quarantined) {
            virtio_device_unregister(&slot->vdev);
            free(d);
            slot->blk = NULL;
            slot->in_use = false;
        }
        if (prc == -ENOMEM || prc == DEVICE_UNSAFE)
            return prc;
        return 0;
    }
    return 0;
}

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

    uint32_t n = arch_virtio_mmio_slot_count();
    if (n == 0)
        return 0;

    block_device_init();

    int rc = arch_virtio_mmio_map_early();
    if (rc != 0) {
        log_err("virtio-blk: MMIO window map failed (%d)\n", rc);
        return rc;
    }

    for (uint32_t i = 0; i < n; i++) {
        struct arch_virtio_mmio_slot slot;
        if (arch_virtio_mmio_slot_get(i, &slot) != 0)
            break;
        int prc = virtio_blk_probe_slot(slot.base, slot.irq);
        if (prc != 0) return prc;
    }
    if (s_dev_count == 0)
        log_warn("virtio-blk: no block device found in %u MMIO slots\n", n);
    return 0;
}

#ifdef OS01_HOST_TEST
void virtio_blk_reset_for_test(void)
{
    for (uint32_t i = 0; i < VIRTIO_BLK_MAX_DEVS; i++) {
        if (s_udm_slots[i].blk) {
            free(s_udm_slots[i].blk);
            s_udm_slots[i].blk = NULL;
        }
    }
    memset(s_udm_slots, 0, sizeof(s_udm_slots));
    memset(s_devs, 0, sizeof(s_devs));
    s_dev_count = 0;
    s_slot_seq = 0;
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
