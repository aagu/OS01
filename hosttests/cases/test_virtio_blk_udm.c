/* @os01-test
 * id: test_virtio_blk_udm
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: virtio-blk-udm
 * scenarios: [drivers.udm.virtio_blk]
 */
#include "test_framework.h"
#include <device/device.h>
#include <device/devres.h>
#include <device/class.h>
#include <bus/virtio/virtio.h>
#include <driver/virtio_blk.h>
#include <driver/virtio_mmio.h>
#include <arch/virtio_mmio.h>
#include <block/blockdev.h>
#include <subsys/subsys.h>
#include <memory/pmm.h>
#include <memory/memory.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── Minimal allocator stubs for devres ─────────────────────────────── */
void *kmalloc(size_t size)
{
    return calloc(1, size ? size : 1);
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 0;
}

/* ── Mock MMIO slots & hardware state ─────────────────────────────── */
struct mock_mmio_slot {
    uint32_t regs[0x200 / 4u];
    uint32_t irq;
    uint32_t trigger;
    bool dma_coherent;
    bool qemu_virt;
    bool refuse_features_ok;
    bool notify_seen;
    uint32_t last_status_written;
    bool reset_seen;
};

#define MAX_MOCK_SLOTS 8
static struct mock_mmio_slot s_slots[MAX_MOCK_SLOTS];
static uint32_t s_slot_count = 0;

/* Track 4K page allocations & frees */
#define MAX_MOCK_PAGES 64
static uint8_t s_page_pool[MAX_MOCK_PAGES][PAGE_4K_SIZE] __attribute__((aligned(4096)));
static bool s_page_used[MAX_MOCK_PAGES];
static uint32_t s_pages_free_count = 0;
static bool s_fail_next_alloc = false;
static bool s_free_before_reset = false;
static int s_watch_reset_slot = -1;

uint32_t __real_virtio_mmio_read_status(const struct virtio_mmio_dev *d);
uint32_t __wrap_virtio_mmio_read_status(const struct virtio_mmio_dev *d)
{
    uint32_t st = __real_virtio_mmio_read_status(d);
    if (d) {
        for (uint32_t i = 0; i < s_slot_count && i < MAX_MOCK_SLOTS; i++) {
            if (d->base == (uint64_t)(uintptr_t)&s_slots[i].regs[0] &&
                s_slots[i].refuse_features_ok) {
                st &= ~VIRTIO_S_FEATURES_OK;
                break;
            }
        }
    }
    return st;
}

static struct Page s_page_structs[MAX_MOCK_PAGES];
uint32_t ZONE_NORMAL_INDEX = 0;

void free_4k_page(uint64_t pa);

struct Page *alloc_pages(int32_t zone_index, uint64_t number, uint64_t page_flags)
{
    (void)zone_index;
    (void)page_flags;
    if (s_fail_next_alloc || number == 0 || number > MAX_MOCK_PAGES)
        return NULL;
    for (uint32_t i = 0; i + (uint32_t)number <= MAX_MOCK_PAGES; i++) {
        bool ok = true;
        for (uint64_t j = 0; j < number; j++) {
            if (s_page_used[i + (uint32_t)j]) {
                ok = false;
                break;
            }
        }
        if (ok) {
            for (uint64_t j = 0; j < number; j++) {
                s_page_used[i + (uint32_t)j] = true;
                memset(s_page_pool[i + (uint32_t)j], 0, PAGE_4K_SIZE);
                s_page_structs[i + (uint32_t)j].phy_address =
                    (uint64_t)(uintptr_t)s_page_pool[i + (uint32_t)j];
            }
            return &s_page_structs[i];
        }
    }
    return NULL;
}

void free_pages(struct Page *page, int32_t number)
{
    if (!page || number <= 0)
        return;
    for (int32_t j = 0; j < number; j++) {
        free_4k_page(page[j].phy_address);
    }
}

uint64_t alloc_4k_page(void)
{
    if (s_fail_next_alloc) {
        return 0;
    }
    for (uint32_t i = 0; i < MAX_MOCK_PAGES; i++) {
        if (!s_page_used[i]) {
            s_page_used[i] = true;
            memset(s_page_pool[i], 0, PAGE_4K_SIZE);
            return (uint64_t)(uintptr_t)s_page_pool[i];
        }
    }
    return 0;
}

void free_4k_page(uint64_t pa)
{
    for (uint32_t i = 0; i < MAX_MOCK_PAGES; i++) {
        if ((uint64_t)(uintptr_t)s_page_pool[i] == pa) {
            if (s_page_used[i]) {
                s_page_used[i] = false;
                s_pages_free_count++;
            }
            if (s_watch_reset_slot >= 0 &&
                (uint32_t)s_watch_reset_slot < s_slot_count &&
                s_slots[s_watch_reset_slot].regs[VMMIO_STATUS / 4u] != 0u) {
                s_free_before_reset = true;
            }
            return;
        }
    }
}

static int s_map_early_rc = 0;
static uint32_t s_map_early_calls = 0;
static uint32_t s_slot_get_calls = 0;
static int s_slot_get_fail_at = -1;
static int s_slot_get_fail_rc = -ENOENT;

uint32_t arch_virtio_mmio_slot_count(void)
{
    return s_slot_count;
}

int arch_virtio_mmio_slot_get(uint32_t index, struct arch_virtio_mmio_slot *out)
{
    s_slot_get_calls++;
    if (s_slot_get_fail_at >= 0 && (int)index == s_slot_get_fail_at)
        return s_slot_get_fail_rc;
    if (index >= s_slot_count || !out)
        return -ENOENT;
    out->base = (uint64_t)(uintptr_t)&s_slots[index].regs[0];
    out->irq = s_slots[index].irq;
    out->trigger = s_slots[index].trigger;
    out->dma_coherent = s_slots[index].dma_coherent;
    out->qemu_virt = s_slots[index].qemu_virt;
    return 0;
}

int arch_virtio_mmio_map_early(void)
{
    s_map_early_calls++;
    return s_map_early_rc;
}

/* ── Mock blockdev registry ───────────────────────────────────────── */
#define MAX_MOCK_BLKDEVS 8
static struct block_device s_blkdevs[MAX_MOCK_BLKDEVS];
static uint32_t s_blkdev_count = 0;
static int s_fail_blk_register_rc = 0;
static int s_fail_blk_register_once_rc = 0;
static bool s_swap_stuck_on_blk_register = false;
static const char *s_swap_stuck_dev_name = NULL;
static const struct virtio_transport_ops *s_saved_transport = NULL;
static const struct virtio_transport_ops s_stuck_transport;

void block_device_init(void)
{
    memset(s_blkdevs, 0, sizeof(s_blkdevs));
    s_blkdev_count = 0;
}

int block_device_register(const struct block_device_desc *desc, block_device_t **out)
{
    if (out)
        *out = NULL;
    if (s_swap_stuck_on_blk_register && s_swap_stuck_dev_name) {
        struct device *dev = device_find_by_name(s_swap_stuck_dev_name);
        if (dev) {
            struct virtio_device *vd = to_virtio_device(dev);
            s_saved_transport = vd->transport;
            vd->transport = &s_stuck_transport;
            device_put(dev);
        }
        s_swap_stuck_on_blk_register = false;
        return -EIO;
    }
    if (s_fail_blk_register_once_rc != 0) {
        int rc = s_fail_blk_register_once_rc;
        s_fail_blk_register_once_rc = 0;
        return rc;
    }
    if (s_fail_blk_register_rc != 0) {
        return s_fail_blk_register_rc;
    }
    if (!desc || !desc->name || s_blkdev_count >= MAX_MOCK_BLKDEVS)
        return -EINVAL;
    for (uint32_t i = 0; i < s_blkdev_count; i++) {
        if (strcmp(s_blkdevs[i].name, desc->name) == 0)
            return -EEXIST;
    }
    block_device_t *b = &s_blkdevs[s_blkdev_count++];
    memset(b, 0, sizeof(*b));
    strncpy(b->name, desc->name, BLOCKDEV_NAME_MAX - 1);
    b->sector_count = desc->sector_count;
    b->sector_size = desc->sector_size;
    b->kind = desc->kind;
    b->ops = desc->ops;
    b->private_data = desc->private_data;
    b->present = 1;
    b->read_only = desc->read_only;
    if (out)
        *out = b;
    return 0;
}

int block_alloc_disk_name(const char *prefix, char *out_name, size_t max_len)
{
    if (!prefix || !out_name || max_len == 0)
        return -EINVAL;
    size_t plen = strlen(prefix);
    if (plen == 0 || plen + 2 > max_len || plen + 2 > BLOCKDEV_NAME_MAX)
        return -ENOSPC;
    char candidate[BLOCKDEV_NAME_MAX];
    memcpy(candidate, prefix, plen);
    candidate[plen + 1] = '\0';
    for (char c = 'a'; c <= 'z'; c++) {
        candidate[plen] = c;
        bool exists = false;
        for (uint32_t i = 0; i < s_blkdev_count; i++) {
            if (strcmp(s_blkdevs[i].name, candidate) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            memcpy(out_name, candidate, plen + 2);
            return 0;
        }
    }
    return -ENOSPC;
}

/* ── Mock subsys registration capture ─────────────────────────────── */
static char s_subsys_name[32];
static int s_subsys_phase = -1;
static char s_subsys_deps[4][32];
static unsigned s_subsys_dep_count = 0;

int register_subsys_deps(const char *name, int (*init)(void),
                         int phase, uint32_t flags,
                         const char *const *requires, unsigned require_count)
{
    (void)init;
    (void)flags;
    strncpy(s_subsys_name, name ? name : "", sizeof(s_subsys_name) - 1);
    s_subsys_phase = phase;
    s_subsys_dep_count = require_count;
    for (unsigned i = 0; i < require_count && i < 4; i++) {
        strncpy(s_subsys_deps[i], requires[i] ? requires[i] : "", 31);
    }
    return 0;
}

/* ── Helpers to populate mock MMIO slots ──────────────────────────── */
static void setup_slot_v2(uint32_t idx, uint64_t sectors, bool has_version_1)
{
    struct mock_mmio_slot *s = &s_slots[idx];
    memset(s, 0, sizeof(*s));
    s->irq = 32u + idx;
    s->regs[VMMIO_MAGIC / 4u] = VIRTIO_MMIO_MAGIC_VALUE;
    s->regs[VMMIO_VERSION / 4u] = 2u;
    s->regs[VMMIO_DEVICE_ID / 4u] = 2u;
    s->regs[0x00cu / 4u] = 0x554D4551u;
    s->regs[VMMIO_DEVICE_FEATURES / 4u] = has_version_1 ? VMMIO_F_VERSION_1_WORD : 0u;
    s->regs[VMMIO_QUEUE_NUM_MAX / 4u] = 128u;
    s->regs[VMMIO_CONFIG / 4u] = (uint32_t)(sectors & 0xFFFFFFFFu);
    s->regs[(VMMIO_CONFIG + 4u) / 4u] = (uint32_t)(sectors >> 32);
}

static void setup_slot_v1(uint32_t idx, uint64_t sectors)
{
    struct mock_mmio_slot *s = &s_slots[idx];
    memset(s, 0, sizeof(*s));
    s->irq = 40u + idx;
    s->regs[VMMIO_MAGIC / 4u] = VIRTIO_MMIO_MAGIC_VALUE;
    s->regs[VMMIO_VERSION / 4u] = 1u;
    s->regs[VMMIO_DEVICE_ID / 4u] = 2u;
    s->regs[0x00cu / 4u] = 0x554D4551u;
    s->regs[VMMIO_QUEUE_NUM_MAX / 4u] = 128u;
    s->regs[VMMIO_CONFIG / 4u] = (uint32_t)(sectors & 0xFFFFFFFFu);
    s->regs[(VMMIO_CONFIG + 4u) / 4u] = (uint32_t)(sectors >> 32);
}

static int unregister_each_dev_cb(struct device *dev, void *ctx)
{
    (void)ctx;
    if (dev) {
        dev->quarantined = false;
        device_unregister(dev);
    }
    return 0;
}

static void reset_env(void)
{
    device_for_each(unregister_each_dev_cb, NULL);
    device_core_reset_for_test();
    device_classes_reset_for_test();
    virtio_blk_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, virtio_bus_init());
    memset(s_slots, 0, sizeof(s_slots));
    s_slot_count = 0;
    s_map_early_rc = 0;
    s_map_early_calls = 0;
    s_slot_get_calls = 0;
    s_slot_get_fail_at = -1;
    s_slot_get_fail_rc = -ENOENT;
    memset(s_page_used, 0, sizeof(s_page_used));
    s_pages_free_count = 0;
    s_fail_next_alloc = false;
    s_free_before_reset = false;
    s_watch_reset_slot = -1;
    s_fail_blk_register_rc = 0;
    s_fail_blk_register_once_rc = 0;
    s_swap_stuck_on_blk_register = false;
    s_swap_stuck_dev_name = NULL;
    s_saved_transport = NULL;
    block_device_init();
}

static void test_empty_and_legacy_modern_probe(void)
{
    reset_env();
    /* Slot 0: empty, Slot 1: v1 legacy, Slot 2: v2 modern */
    s_slot_count = 3;
    memset(&s_slots[0], 0, sizeof(s_slots[0]));
    setup_slot_v1(1, 2048);
    setup_slot_v2(2, 4096, true);

    assert_eq(0, virtio_blk_init());
    assert_eq(2u, s_blkdev_count);
    assert_eq(0, strcmp(s_blkdevs[0].name, "hda"));
    assert_eq(2048u, (unsigned)s_blkdevs[0].sector_count);
    assert_eq(0, strcmp(s_blkdevs[1].name, "hdb"));
    assert_eq(4096u, (unsigned)s_blkdevs[1].sector_count);

    /* Both must be registered on virtio_bus and bound to DEVICE_CLASS_BLOCK */
    struct device *d0 = device_find_by_name("virtio_blk0");
    struct device *d1 = device_find_by_name("virtio_blk1");
    assert_true(d0 != NULL);
    assert_true(d1 != NULL);
    assert_true(d0->bus == virtio_bus_type_get());
    assert_true(d0->driver != NULL);
    const struct device_class_node *n0 = device_class_get_node(d0);
    const struct device_class_node *n1 = device_class_get_node(d1);
    assert_true(n0 != NULL && n0->kind == DEV_NODE_BLKDEV);
    assert_eq(0, strcmp(n0->devfs_path, "hda"));
    assert_true(n1 != NULL && n1->kind == DEV_NODE_BLKDEV);
    assert_eq(0, strcmp(n1->devfs_path, "hdb"));

    /* Transport ops notify_queue writes VMMIO_QUEUE_NOTIFY */
    struct virtio_device *vd1 = (struct virtio_device *)((char *)d1 - offsetof(struct virtio_device, dev));
    assert_true(vd1->transport != NULL && vd1->transport->notify_queue != NULL);
    assert_eq(0, vd1->transport->notify_queue(vd1, 0));

    /* Calling virtio_blk_init() again is a no-op and does not re-bind */
    assert_eq(0, virtio_blk_init());
    assert_eq(2u, s_blkdev_count);

    device_put(d0);
    device_put(d1);
}

static void test_feature_refusal_and_fatal_stop(void)
{
    reset_env();
    /* Slot 0: v2 missing VERSION_1, Slot 1: v2 valid */
    s_slot_count = 2;
    setup_slot_v2(0, 1024, false);
    setup_slot_v2(1, 8192, true);

    assert_eq(0, virtio_blk_init());
    assert_eq(1u, s_blkdev_count);
    assert_eq(8192u, (unsigned)s_blkdevs[0].sector_count);

    /* Fatal -ENOMEM stops probe, leaves no failed device, and leaves slot 1 untouched */
    reset_env();
    s_slot_count = 2;
    setup_slot_v2(0, 1024, true);
    setup_slot_v2(1, 2048, true);
    s_fail_next_alloc = true;
    int rc = virtio_blk_init();
    assert_eq(-ENOMEM, rc);
    assert_eq(0u, s_blkdev_count);
    assert_true(device_find_by_name("virtio_blk0") == NULL);
    assert_eq(0u, s_slots[1].regs[VMMIO_STATUS / 4u]);
}

static int fail_devfs_register_blkdev(const char *path, struct block_device *blk)
{
    (void)path;
    (void)blk;
    return -EIO;
}

static void test_devfs_publish_failure_keeps_bound_device(void)
{
    reset_env();
    static const struct device_class_devfs_hooks hooks = {
        .register_blkdev = fail_devfs_register_blkdev,
    };
    device_class_set_devfs_hooks_for_test(&hooks);
    device_class_set_devfs_ready(true);

    s_slot_count = 2;
    setup_slot_v2(0, 1024, true);
    setup_slot_v2(1, 2048, true);

    assert_eq(0, virtio_blk_init());
    assert_eq(2u, s_blkdev_count);
    assert_eq(0, strcmp(s_blkdevs[0].name, "hda"));
    assert_eq(0, strcmp(s_blkdevs[1].name, "hdb"));
    struct device *d0 = device_find_by_name("virtio_blk0");
    assert_true(d0 != NULL);
    assert_eq(DEV_BOUND, d0->state);
    device_put(d0);

    device_class_set_devfs_hooks_for_test(NULL);
}

static void test_v2_features_ok_refusal(void)
{
    reset_env();
    s_slot_count = 2;
    setup_slot_v2(0, 1024, true);
    s_slots[0].refuse_features_ok = true;
    setup_slot_v2(1, 4096, true);

    assert_eq(0, virtio_blk_init());
    assert_eq(1u, s_blkdev_count);
    assert_eq(0, strcmp(s_blkdevs[0].name, "hda"));
    assert_eq(4096u, (unsigned)s_blkdevs[0].sector_count);
    /* Slot 0 had no queue programmed */
    assert_eq(0u, s_slots[0].regs[VMMIO_QUEUE_READY / 4u]);
    assert_eq(0u, s_slots[0].regs[VMMIO_QUEUE_DESC_LOW / 4u]);
    struct device *d0 = device_find_by_name("virtio_blk0");
    assert_true(d0 != NULL);
    struct virtio_mmio_dev *m0 = virtio_mmio_from_device(to_virtio_device(d0));
    assert_true(m0 != NULL);
    assert_eq((uint64_t)(uintptr_t)&s_slots[1].regs[0], m0->base);
    device_put(d0);
}

static void test_register_fail_resets_before_free_and_reclaims(void)
{
    reset_env();
    /* 6 slots: slot 0 fails block_device_register -> reset & free & reclaimable;
     * slots 1..4 all succeed (total 4 bound devices = VIRTIO_BLK_MAX_DEVS);
     * slot 5 exceeds max_bound=4 and must remain untouched. */
    s_slot_count = 6;
    for (uint32_t i = 0; i < 6; i++) {
        setup_slot_v2(i, 1000u + i, true);
    }
    uint32_t saved_slot5[0x200 / 4u];
    memcpy(saved_slot5, s_slots[5].regs, sizeof(saved_slot5));

    s_watch_reset_slot = 0;
    s_fail_blk_register_once_rc = -EIO;

    assert_eq(0, virtio_blk_init());
    assert_eq(4u, s_blkdev_count);
    assert_false(s_free_before_reset);
    assert_eq(5u, s_pages_free_count);
    /* Slot 0's status must have been reset to 0 */
    assert_eq(0u, s_slots[0].regs[VMMIO_STATUS / 4u]);
    /* Bound devices start at virtio_blk0 and hda */
    struct device *d0 = device_find_by_name("virtio_blk0");
    assert_true(d0 != NULL);
    device_put(d0);
    assert_eq(0, strcmp(s_blkdevs[0].name, "hda"));
    /* Slot 5 untouched */
    assert_eq(0, memcmp(saved_slot5, s_slots[5].regs, sizeof(saved_slot5)));
}

/* Mock transport whose get_status stays non-zero after reset() */
static uint64_t mock_get_features(struct virtio_device *vdev) { (void)vdev; return 0; }
static int mock_finalize_features(struct virtio_device *vdev, uint64_t f) { (void)vdev; (void)f; return 0; }
static uint8_t mock_stuck_get_status(struct virtio_device *vdev) { (void)vdev; return VIRTIO_S_DRIVER_OK; }
static void mock_stuck_set_status(struct virtio_device *vdev, uint8_t s) { (void)vdev; (void)s; }
static void mock_stuck_reset(struct virtio_device *vdev) { (void)vdev; }

static const struct virtio_transport_ops s_stuck_transport = {
    .get_features = mock_get_features,
    .finalize_features = mock_finalize_features,
    .get_status = mock_stuck_get_status,
    .set_status = mock_stuck_set_status,
    .reset = mock_stuck_reset,
};

static void test_reset_confirm_fail_quarantines_and_marks_unsafe(void)
{
    reset_env();
    s_slot_count = 2;
    setup_slot_v2(0, 1024, true);
    setup_slot_v2(1, 2048, true);

    s_swap_stuck_on_blk_register = true;
    s_swap_stuck_dev_name = "virtio_blk0";
    uint32_t frees_before = s_pages_free_count;
    int rc = virtio_blk_init();
    assert_eq(DEVICE_UNSAFE, rc);
    assert_eq(frees_before, s_pages_free_count);

    struct device *d0 = device_find_by_name("virtio_blk0");
    assert_true(d0 != NULL);
    assert_true(d0->quarantined);
    assert_eq(DEV_FAILED, d0->state);
    assert_eq(DEVICE_UNSAFE, d0->last_error);
    assert_eq((size_t)0, devres_count(d0));
    assert_eq((size_t)1, devres_quarantined_count(d0));
    /* Next slot was never touched */
    assert_eq(0u, s_slots[1].regs[VMMIO_STATUS / 4u]);

    /* Restore transport and clean up */
    devres_reclaim_quarantined_for_test(d0);
    struct virtio_device *vd0 = to_virtio_device(d0);
    vd0->transport = s_saved_transport;
    d0->quarantined = false;
    device_unregister(d0);
    device_put(d0);
}

static void test_unregister_resets_frees_and_fails_io(void)
{
    reset_env();
    s_slot_count = 1;
    setup_slot_v2(0, 4096, true);
    assert_eq(0, virtio_blk_init());
    assert_eq(1u, s_blkdev_count);
    block_device_t *bdev = &s_blkdevs[0];

    struct device *d0 = device_find_by_name("virtio_blk0");
    assert_true(d0 != NULL);
    struct virtio_device *vd0 = to_virtio_device(d0);
    assert_eq((size_t)1, devres_count(d0));
    uint32_t frees_before = s_pages_free_count;

    virtio_device_unregister(vd0);
    assert_eq((size_t)0, devres_count(d0));
    assert_eq((size_t)0, devres_quarantined_count(d0));
    device_put(d0);

    assert_eq(0u, s_slots[0].regs[VMMIO_STATUS / 4u]);
    assert_eq(5u, s_pages_free_count - frees_before);

    uint8_t buf[512];
    memset(buf, 0, sizeof(buf));
    assert_eq(-ENODEV, bdev->ops->read(bdev, 0, 1, buf));
    assert_eq(-ENODEV, bdev->ops->write(bdev, 0, 1, buf));
}

static void test_non_mmio_blk_device_rejected(void)
{
    reset_env();
    s_slot_count = 0;
    assert_eq(0, virtio_blk_init());

    struct virtio_device vdev;
    memset(&vdev, 0, sizeof(vdev));
    device_init(&vdev.dev, "virtio_pci_blk0", NULL);
    vdev.device_id = VIRTIO_DEV_BLK;
    vdev.transport = &s_stuck_transport;
    vdev.transport_priv = NULL;

    assert_eq(0, virtio_device_register(&vdev));
    int rc = bus_bind_device(&vdev.dev);
    assert_eq(-ENODEV, rc);
    assert_eq(0u, s_blkdev_count);
    device_unregister(&vdev.dev);
}

static void test_subsys_dependency(void)
{
    memset(s_subsys_name, 0, sizeof(s_subsys_name));
    s_subsys_dep_count = 0;
    assert_eq(0, virtio_blk_subsys_register());
    assert_eq(0, strcmp(s_subsys_name, "virtio-blk"));
    assert_eq(SUBSYS_PHASE_STORAGE, s_subsys_phase);
    assert_eq(1u, s_subsys_dep_count);
    assert_eq(0, strcmp(s_subsys_deps[0], "device-boot"));
}

/* ── Shared MMIO adapter & scan tests (DUP-8 Task 1) ──────────────── */
static uint32_t s_test_net_probe_count = 0;
static int s_test_net_probe_rc = 0;
static bool s_test_net_hold_ref = false;
static struct device *s_test_net_held_dev = NULL;
static bool s_test_net_quarantine_on_fail = false;
static void *s_test_net_retained_owner = (void *)0x12345678UL;

static int test_net_probe(struct virtio_device *vdev)
{
    s_test_net_probe_count++;
    if (s_test_net_hold_ref && !s_test_net_held_dev) {
        s_test_net_held_dev = device_get(&vdev->dev);
        int rc = s_test_net_probe_rc;
        s_test_net_probe_rc = 0;
        return rc;
    }
    if (s_test_net_quarantine_on_fail) {
        device_quarantine(&vdev->dev, s_test_net_retained_owner);
    }
    return s_test_net_probe_rc;
}

static const uint32_t s_test_net_ids[] = { VIRTIO_DEV_NET };
static struct virtio_driver s_test_net_driver = {
    .driver = { .name = "virtio-test-net" },
    .id_table = s_test_net_ids,
    .id_count = 1,
    .probe = test_net_probe,
};

static void setup_slot_generic(uint32_t idx, uint32_t magic, uint32_t version,
                               uint32_t device_id, uint32_t irq)
{
    struct mock_mmio_slot *s = &s_slots[idx];
    memset(s, 0, sizeof(*s));
    s->irq = irq;
    s->regs[VMMIO_MAGIC / 4u] = magic;
    s->regs[VMMIO_VERSION / 4u] = version;
    s->regs[VMMIO_DEVICE_ID / 4u] = device_id;
    s->regs[0x00cu / 4u] = 0x554D4551u;
}

static void test_mmio_scan_mixed_slots_and_zero_irq(void)
{
    reset_env();
    s_test_net_probe_count = 0;
    s_test_net_probe_rc = 0;
    s_test_net_hold_ref = false;
    s_test_net_held_dev = NULL;
    s_test_net_quarantine_on_fail = false;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));

    /* 0: empty, 1: bad magic, 2: v3, 3: valid blk, 4: valid net, 5: second valid net */
    s_slot_count = 6;
    memset(&s_slots[0], 0, sizeof(s_slots[0]));
    setup_slot_generic(1, 0xdeadbeefu, 2u, VIRTIO_DEV_NET, 33u);
    setup_slot_generic(2, VIRTIO_MMIO_MAGIC_VALUE, 3u, VIRTIO_DEV_NET, 34u);
    setup_slot_v2(3, 2048, true);
    setup_slot_generic(4, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 48u);
    s_slots[4].trigger = ARCH_VIRTIO_MMIO_TRIGGER_LEVEL;
    s_slots[4].dma_coherent = true;
    s_slots[4].qemu_virt = true;
    setup_slot_generic(5, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 49u);

    uint32_t saved_regs[6][0x200 / 4u];
    for (uint32_t i = 0; i < 6; i++)
        memcpy(saved_regs[i], s_slots[i].regs, sizeof(saved_regs[i]));

    assert_eq(0, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 1u));
    assert_eq(1u, s_test_net_probe_count);

    struct device *d0 = device_find_by_name("virtio_test0");
    struct device *d1 = device_find_by_name("virtio_test1");
    assert_true(d0 != NULL);
    assert_true(d1 == NULL);

    struct virtio_device *vd0 = to_virtio_device(d0);
    assert_eq(0x554d4551u, vd0->vendor_id);
    const struct resource *mmio_res = device_get_resource(d0, RESOURCE_MMIO, 0);
    assert_true(mmio_res != NULL);
    assert_eq(0x200ULL, (unsigned long long)resource_size(mmio_res));
    const struct resource *irq_res = device_get_resource(d0, RESOURCE_IRQ, 0);
    assert_true(irq_res != NULL);
    assert_eq(48ULL, (unsigned long long)irq_res->start);
    assert_true((irq_res->flags & RESOURCE_F_IRQ_LEVEL) != 0);

    const struct arch_virtio_mmio_slot *slot_meta = virtio_mmio_slot_from_device(vd0);
    assert_true(slot_meta != NULL);
    assert_eq(48u, slot_meta->irq);
    assert_eq(ARCH_VIRTIO_MMIO_TRIGGER_LEVEL, slot_meta->trigger);
    assert_true(slot_meta->dma_coherent);
    assert_true(slot_meta->qemu_virt);

    /* Unbound slots (0,1,2,3,5) must be completely untouched */
    for (uint32_t i = 0; i < 6; i++) {
        if (i == 4) continue;
        assert_eq(0, memcmp(saved_regs[i], s_slots[i].regs, sizeof(saved_regs[i])));
    }
    device_put(d0);

    /* Valid net slot with irq == 0 publishes no IRQ resource */
    reset_env();
    s_test_net_probe_count = 0;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 1;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 1u, VIRTIO_DEV_NET, 0u);
    assert_eq(0, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 1u));
    d0 = device_find_by_name("virtio_test0");
    assert_true(d0 != NULL);
    assert_eq(0u, device_resource_count(d0, RESOURCE_IRQ));
    device_put(d0);
}

static void test_mmio_scan_errors_and_refcount(void)
{
    /* Zero slots -> returns 0 without calling map_early */
    reset_env();
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 0;
    assert_eq(0, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(0u, s_map_early_calls);

    /* map_early failure -> returns rc without calling slot_get */
    reset_env();
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 2;
    s_map_early_rc = -EIO;
    assert_eq(-EIO, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(0u, s_slot_get_calls);

    /* slot_get -ENOENT mid-scan -> stops cleanly and returns 0 */
    reset_env();
    s_test_net_probe_count = 0;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 3;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 40u);
    setup_slot_generic(1, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 41u);
    setup_slot_generic(2, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 42u);
    s_slot_get_fail_at = 1;
    s_slot_get_fail_rc = -ENOENT;
    assert_eq(0, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(1u, s_test_net_probe_count);

    /* Registry full (DEVICE_MAX_DEVICES) -> -ENOMEM, 0 probes, no new devices */
    reset_env();
    s_test_net_probe_count = 0;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    static struct device filler[DEVICE_MAX_DEVICES];
    for (uint32_t i = 0; i < DEVICE_MAX_DEVICES; i++) {
        device_init(&filler[i], "filler", NULL);
        assert_eq(0, device_register(&filler[i]));
    }
    s_slot_count = 1;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 40u);
    assert_eq(-ENOMEM, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(0u, s_test_net_probe_count);
    assert_eq((unsigned)DEVICE_MAX_DEVICES, device_count());

    /* Probe holds device_get() ref and fails on slot 0 -> transport stays valid until put,
     * and slot 1 reuses virtio_test0 */
    reset_env();
    s_test_net_probe_count = 0;
    s_test_net_probe_rc = -EIO;
    s_test_net_hold_ref = true;
    s_test_net_held_dev = NULL;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 2;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 51u);
    setup_slot_generic(1, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 52u);

    assert_eq(0, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(2u, s_test_net_probe_count);
    assert_true(s_test_net_held_dev != NULL);
    struct virtio_device *held_vd = to_virtio_device(s_test_net_held_dev);
    struct virtio_mmio_dev *held_mmio = virtio_mmio_from_device(held_vd);
    const struct arch_virtio_mmio_slot *held_slot = virtio_mmio_slot_from_device(held_vd);
    assert_true(held_mmio != NULL);
    assert_true(held_slot != NULL);
    assert_eq(51u, held_slot->irq);
    assert_eq((uint64_t)(uintptr_t)&s_slots[0].regs[0], held_mmio->base);
    device_put(s_test_net_held_dev);
    s_test_net_held_dev = NULL;
    s_test_net_hold_ref = false;

    struct device *reused = device_find_by_name("virtio_test0");
    assert_true(reused != NULL);
    assert_eq(52u, virtio_mmio_slot_from_device(to_virtio_device(reused))->irq);
    device_put(reused);
}

static void test_mmio_scan_quarantine_and_unsafe(void)
{
    /* Case 1: probe returns DEVICE_UNSAFE directly */
    reset_env();
    s_test_net_probe_count = 0;
    s_test_net_probe_rc = DEVICE_UNSAFE;
    s_test_net_hold_ref = false;
    s_test_net_quarantine_on_fail = false;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 2;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 60u);
    setup_slot_generic(1, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 61u);

    assert_eq(DEVICE_UNSAFE, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(1u, s_test_net_probe_count);
    struct device *d0 = device_find_by_name("virtio_test0");
    assert_true(d0 != NULL);
    assert_true(d0->quarantined);
    assert_eq(DEV_FAILED, d0->state);
    assert_eq(DEVICE_UNSAFE, d0->last_error);
    assert_true(d0->retained_owner != NULL);
    d0->quarantined = false;
    device_unregister(d0);
    device_put(d0);

    /* Case 2: probe calls device_quarantine(..., owner) and returns -EIO */
    reset_env();
    s_test_net_probe_count = 0;
    s_test_net_probe_rc = -EIO;
    s_test_net_quarantine_on_fail = true;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));
    s_slot_count = 2;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 62u);
    setup_slot_generic(1, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 63u);

    assert_eq(DEVICE_UNSAFE, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    assert_eq(1u, s_test_net_probe_count);
    d0 = device_find_by_name("virtio_test0");
    assert_true(d0 != NULL);
    assert_true(d0->quarantined);
    assert_eq(DEV_FAILED, d0->state);
    assert_eq(DEVICE_UNSAFE, d0->last_error);
    assert_true(d0->retained_owner == s_test_net_retained_owner);
    d0->quarantined = false;
    device_unregister(d0);
    device_put(d0);
}

static void test_mmio_transport_ops_and_config_bounds(void)
{
    reset_env();
    s_test_net_probe_count = 0;
    s_test_net_probe_rc = 0;
    s_test_net_hold_ref = false;
    s_test_net_quarantine_on_fail = false;
    assert_eq(0, virtio_register_driver(&s_test_net_driver));

    s_slot_count = 2;
    setup_slot_generic(0, VIRTIO_MMIO_MAGIC_VALUE, 1u, VIRTIO_DEV_NET, 70u);
    s_slots[0].regs[VMMIO_DEVICE_FEATURES / 4u] = 0x12345678u;
    s_slots[0].regs[VMMIO_DEVICE_FEATURES_SEL / 4u] = 99u;
    s_slots[0].regs[VMMIO_DRIVER_FEATURES_SEL / 4u] = 99u;
    setup_slot_generic(1, VIRTIO_MMIO_MAGIC_VALUE, 2u, VIRTIO_DEV_NET, 71u);
    s_slots[1].regs[VMMIO_DEVICE_FEATURES / 4u] = 0x13579bdfu;

    assert_eq(0, virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 4u));
    struct device *d0 = device_find_by_name("virtio_test0");
    struct device *d1 = device_find_by_name("virtio_test1");
    assert_true(d0 != NULL && d1 != NULL);
    struct virtio_device *v1 = to_virtio_device(d0);
    struct virtio_device *v2 = to_virtio_device(d1);

    /* v1 features: sel=0, high word=0, finalize does not write sel=1 or FEATURES_OK */
    uint64_t f1 = virtio_get_features(v1);
    assert_eq(0x12345678ULL, (unsigned long long)f1);
    assert_eq(0u, s_slots[0].regs[VMMIO_DEVICE_FEATURES_SEL / 4u]);
    assert_eq(0, virtio_finalize_features(v1, 0x0000000100000005ULL));
    assert_eq(0u, s_slots[0].regs[VMMIO_DRIVER_FEATURES_SEL / 4u]);
    assert_eq(5u, s_slots[0].regs[VMMIO_DRIVER_FEATURES / 4u]);
    assert_eq(0u, s_slots[0].regs[VMMIO_STATUS / 4u] & VIRTIO_S_FEATURES_OK);

    /* v2 features: reads low & high, finalize writes both and FEATURES_OK */
    uint64_t f2 = virtio_get_features(v2);
    assert_eq(0x13579bdf13579bdfULL, (unsigned long long)f2);
    assert_eq(1u, s_slots[1].regs[VMMIO_DEVICE_FEATURES_SEL / 4u]);
    assert_eq(0, virtio_finalize_features(v2, 0x0000000100000003ULL));
    assert_eq(1u, s_slots[1].regs[VMMIO_DRIVER_FEATURES_SEL / 4u]);
    assert_eq(1u, s_slots[1].regs[VMMIO_DRIVER_FEATURES / 4u]);
    assert_true((s_slots[1].regs[VMMIO_STATUS / 4u] & VIRTIO_S_FEATURES_OK) != 0);

    /* status read/set, reset, notify */
    virtio_set_status(v2, VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER);
    assert_eq(VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER, virtio_get_status(v2));
    virtio_reset(v2);
    assert_eq(0u, s_slots[1].regs[VMMIO_STATUS / 4u]);
    assert_eq(0, virtio_notify_queue(v2, 3u));
    assert_eq(3u, s_slots[1].regs[VMMIO_QUEUE_NOTIFY / 4u]);

    /* config space bounds & roundtrip at 0xff */
    uint8_t val = 0xa5u, out = 0u;
    assert_eq(0, virtio_write_config(v2, 0xffu, &val, 1u));
    assert_eq(0, virtio_read_config(v2, 0xffu, &out, 1u));
    assert_eq(0xa5u, out);

    uint8_t two[2] = { 0x11u, 0x22u };
    uint32_t saved_last_word = s_slots[1].regs[0x1fcu / 4u];
    assert_eq(-EINVAL, virtio_write_config(v2, 0xffu, two, 2u));
    assert_eq(-EINVAL, virtio_write_config(v2, UINT32_MAX, &val, 1u));
    assert_eq(-EINVAL, virtio_write_config(v2, 1u, &val, SIZE_MAX));
    assert_eq(-EINVAL, virtio_write_config(v2, 0u, NULL, 1u));
    assert_eq(saved_last_word, s_slots[1].regs[0x1fcu / 4u]);
    assert_eq(-EINVAL, virtio_read_config(v2, 0xffu, two, 2u));
    assert_eq(-EINVAL, virtio_read_config(v2, UINT32_MAX, &out, 1u));
    assert_eq(-EINVAL, virtio_read_config(v2, 1u, &out, SIZE_MAX));
    assert_eq(-EINVAL, virtio_read_config(v2, 0u, NULL, 1u));

    /* Non-MMIO virtio_device returns NULL for both accessors */
    struct virtio_device non_mmio;
    memset(&non_mmio, 0, sizeof(non_mmio));
    non_mmio.transport = &s_stuck_transport;
    assert_true(virtio_mmio_from_device(&non_mmio) == NULL);
    assert_true(virtio_mmio_slot_from_device(&non_mmio) == NULL);

    device_put(d0);
    device_put(d1);
}

static int dummy_blk_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return 0;
}

static const struct block_device_ops s_dummy_blk_ops = {
    .read = dummy_blk_read,
};

static void test_remove_reset_fail_preserves_dev_failed(void)
{
    reset_env();
    s_slot_count = 1;
    setup_slot_v2(0, 4096, true);
    assert_eq(0, virtio_blk_init());

    struct device *d0 = device_find_by_name("virtio_blk0");
    assert_true(d0 != NULL);
    struct virtio_device *vd0 = to_virtio_device(d0);
    const struct virtio_transport_ops *saved_transport = vd0->transport;
    vd0->transport = &s_stuck_transport;

    uint32_t frees_before = s_pages_free_count;
    virtio_device_unregister(vd0);

    assert_true(d0->quarantined);
    assert_eq(DEV_FAILED, d0->state);
    assert_eq(DEVICE_UNSAFE, d0->last_error);
    assert_true(d0->driver == NULL);
    assert_eq(frees_before, s_pages_free_count);
    assert_eq((size_t)0, devres_count(d0));
    assert_eq((size_t)1, devres_quarantined_count(d0));

    devres_reclaim_quarantined_for_test(d0);
    vd0->transport = saved_transport;
    d0->quarantined = false;
    device_put(d0);
}

static void test_disk_name_skips_existing_hda(void)
{
    reset_env();
    struct block_device_desc pre = {
        .name = "hda",
        .sector_count = 128,
        .sector_size = 512,
        .ops = &s_dummy_blk_ops,
        .kind = BLOCK_DISK,
    };
    assert_eq(0, block_device_register(&pre, NULL));

    s_slot_count = 1;
    setup_slot_v2(0, 2048, true);
    assert_eq(0, virtio_blk_init());
    assert_eq(2u, s_blkdev_count);
    assert_eq(0, strcmp(s_blkdevs[0].name, "hda"));
    assert_eq(0, strcmp(s_blkdevs[1].name, "hdb"));
}

static void test_readonly_feature_marks_blockdev_ro(void)
{
    reset_env();
    s_slot_count = 2;
    /* Slot 0: legacy v1 advertising VIRTIO_BLK_F_RO (bit 5). */
    setup_slot_v1(0, 1024);
    s_slots[0].regs[VMMIO_DEVICE_FEATURES / 4u] = (1u << 5);
    /* Slot 1: modern v2; the mock shares one feature word for sel 0/1,
     * so keep VERSION_1 (bit 0) alongside VIRTIO_BLK_F_RO. */
    setup_slot_v2(1, 2048, true);
    s_slots[1].regs[VMMIO_DEVICE_FEATURES / 4u] = VMMIO_F_VERSION_1_WORD | (1u << 5);

    assert_eq(0, virtio_blk_init());
    assert_eq(2u, s_blkdev_count);
    assert_eq(1u, (unsigned)s_blkdevs[0].read_only);
    assert_eq(1u, (unsigned)s_blkdevs[1].read_only);
    /* The driver acknowledged the RO feature in the legacy word. */
    assert_eq((1u << 5), s_slots[0].regs[VMMIO_DRIVER_FEATURES / 4u]);

    /* Driver-level write rejects with -EROFS before touching the queue. */
    uint8_t sector[512] = {0};
    assert_eq(-EROFS, s_blkdevs[0].ops->write(&s_blkdevs[0], 0, 1, sector));
    assert_eq(-EROFS, s_blkdevs[1].ops->write(&s_blkdevs[1], 0, 1, sector));

    /* A device without F_RO stays writable. */
    reset_env();
    s_slot_count = 1;
    setup_slot_v2(0, 1024, true);
    assert_eq(0, virtio_blk_init());
    assert_eq(1u, s_blkdev_count);
    assert_eq(0u, (unsigned)s_blkdevs[0].read_only);
}

HOST_CASE(virtio_blk_udm, test_empty_and_legacy_modern_probe, NULL, test_empty_and_legacy_modern_probe, NULL);
HOST_CASE(virtio_blk_udm, test_feature_refusal_and_fatal_stop, NULL, test_feature_refusal_and_fatal_stop, NULL);
HOST_CASE(virtio_blk_udm, test_devfs_publish_failure_keeps_bound_device, NULL, test_devfs_publish_failure_keeps_bound_device, NULL);
HOST_CASE(virtio_blk_udm, test_v2_features_ok_refusal, NULL, test_v2_features_ok_refusal, NULL);
HOST_CASE(virtio_blk_udm, test_register_fail_resets_before_free_and_reclaims, NULL, test_register_fail_resets_before_free_and_reclaims, NULL);
HOST_CASE(virtio_blk_udm, test_reset_confirm_fail_quarantines_and_marks_unsafe, NULL, test_reset_confirm_fail_quarantines_and_marks_unsafe, NULL);
HOST_CASE(virtio_blk_udm, test_unregister_resets_frees_and_fails_io, NULL, test_unregister_resets_frees_and_fails_io, NULL);
HOST_CASE(virtio_blk_udm, test_non_mmio_blk_device_rejected, NULL, test_non_mmio_blk_device_rejected, NULL);
HOST_CASE(virtio_blk_udm, test_subsys_dependency, NULL, test_subsys_dependency, NULL);
HOST_CASE(virtio_blk_udm, test_mmio_scan_mixed_slots_and_zero_irq, NULL, test_mmio_scan_mixed_slots_and_zero_irq, NULL);
HOST_CASE(virtio_blk_udm, test_mmio_scan_errors_and_refcount, NULL, test_mmio_scan_errors_and_refcount, NULL);
HOST_CASE(virtio_blk_udm, test_mmio_scan_quarantine_and_unsafe, NULL, test_mmio_scan_quarantine_and_unsafe, NULL);
HOST_CASE(virtio_blk_udm, test_mmio_transport_ops_and_config_bounds, NULL, test_mmio_transport_ops_and_config_bounds, NULL);
HOST_CASE(virtio_blk_udm, test_remove_reset_fail_preserves_dev_failed, NULL, test_remove_reset_fail_preserves_dev_failed, NULL);
HOST_CASE(virtio_blk_udm, test_disk_name_skips_existing_hda, NULL, test_disk_name_skips_existing_hda, NULL);
HOST_CASE(virtio_blk_udm, test_readonly_feature_marks_blockdev_ro, NULL, test_readonly_feature_marks_blockdev_ro, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
