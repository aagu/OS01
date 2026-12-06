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

/* ── Mock MMIO slots & hardware state ─────────────────────────────── */
struct mock_mmio_slot {
    uint32_t regs[0x120 / 4u];
    uint32_t irq;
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
            /* Check if any active slot still has non-zero status when freeing */
            for (uint32_t s = 0; s < s_slot_count; s++) {
                if (s_slots[s].regs[VMMIO_MAGIC / 4u] == VIRTIO_MMIO_MAGIC_VALUE &&
                    s_slots[s].regs[VMMIO_DEVICE_ID / 4u] == 2u &&
                    s_slots[s].regs[VMMIO_STATUS / 4u] != 0u &&
                    s_slots[s].regs[VMMIO_QUEUE_NOTIFY / 4u] == 0u) {
                    /* Heuristic: if status was set and never reset before free */
                    if (s_slots[s].reset_seen == false &&
                        (s_slots[s].regs[VMMIO_STATUS / 4u] & VIRTIO_S_DRIVER_OK)) {
                        s_free_before_reset = true;
                    }
                }
            }
            return;
        }
    }
}

uint32_t arch_virtio_mmio_slot_count(void)
{
    return s_slot_count;
}

int arch_virtio_mmio_slot_get(uint32_t index, struct arch_virtio_mmio_slot *out)
{
    if (index >= s_slot_count || !out)
        return -ENOENT;
    out->base = (uint64_t)(uintptr_t)&s_slots[index].regs[0];
    out->irq = s_slots[index].irq;
    return 0;
}

int arch_virtio_mmio_map_early(void)
{
    return 0;
}

/* ── Mock blockdev registry ───────────────────────────────────────── */
#define MAX_MOCK_BLKDEVS 8
static struct block_device s_blkdevs[MAX_MOCK_BLKDEVS];
static uint32_t s_blkdev_count = 0;
static int s_fail_blk_register_rc = 0;
static int s_fail_blk_register_once_rc = 0;

void block_device_init(void)
{
    memset(s_blkdevs, 0, sizeof(s_blkdevs));
    s_blkdev_count = 0;
}

int block_device_register(const struct block_device_desc *desc, block_device_t **out)
{
    if (out)
        *out = NULL;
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
    block_device_t *b = &s_blkdevs[s_blkdev_count++];
    memset(b, 0, sizeof(*b));
    strncpy(b->name, desc->name, BLOCKDEV_NAME_MAX - 1);
    b->sector_count = desc->sector_count;
    b->sector_size = desc->sector_size;
    b->kind = desc->kind;
    b->ops = desc->ops;
    b->private_data = desc->private_data;
    b->present = 1;
    if (out)
        *out = b;
    return 0;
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

static void reset_env(void)
{
    device_core_reset_for_test();
    device_classes_reset_for_test();
    virtio_blk_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, virtio_bus_init());
    memset(s_slots, 0, sizeof(s_slots));
    s_slot_count = 0;
    memset(s_page_used, 0, sizeof(s_page_used));
    s_pages_free_count = 0;
    s_fail_next_alloc = false;
    s_free_before_reset = false;
    s_fail_blk_register_rc = 0;
    s_fail_blk_register_once_rc = 0;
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

    /* Fatal -ENOMEM stops probe */
    reset_env();
    s_slot_count = 2;
    setup_slot_v2(0, 1024, true);
    setup_slot_v2(1, 2048, true);
    s_fail_next_alloc = true;
    int rc = virtio_blk_init();
    assert_true(rc < 0);
    assert_eq(0u, s_blkdev_count);
}

static void test_register_fail_resets_before_free_and_reclaims(void)
{
    reset_env();
    /* 5 slots: slot 0 fails block_device_register -> reset & free & reclaimable;
     * slots 1..4 all succeed (total 4 bound devices = VIRTIO_BLK_MAX_DEVS). */
    s_slot_count = 5;
    for (uint32_t i = 0; i < 5; i++) {
        setup_slot_v2(i, 1000u + i, true);
    }
    s_fail_blk_register_once_rc = -EIO;

    assert_eq(0, virtio_blk_init());
    assert_eq(4u, s_blkdev_count);
    assert_false(s_free_before_reset);
    /* Slot 0's status must have been reset to 0 */
    assert_eq(0u, s_slots[0].regs[VMMIO_STATUS / 4u]);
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
    assert_eq(0, virtio_blk_init()); /* register virtio_blk_udm_driver */

    /* Register a virtio_device with stuck transport and force block_device_register failure */
    struct virtio_blk_dev *fake_d = (struct virtio_blk_dev *)calloc(1, 256);
    assert_true(fake_d != NULL);
    struct virtio_device vdev;
    memset(&vdev, 0, sizeof(vdev));
    device_init(&vdev.dev, "virtio_stuck0", NULL);
    vdev.device_id = VIRTIO_DEV_BLK;
    vdev.transport = &s_stuck_transport;
    vdev.transport_priv = NULL;

    s_fail_blk_register_rc = -EIO;
    uint32_t frees_before = s_pages_free_count;
    int rc = virtio_device_register(&vdev);
    if (rc == 0)
        rc = bus_bind_all(virtio_bus_type_get());
    /* Probe fails and marks device quarantined/DEV_FAILED without freeing pages */
    assert_true(rc != 0 || vdev.dev.quarantined);
    assert_true(vdev.dev.quarantined);
    assert_eq(DEV_FAILED, vdev.dev.state);
    assert_eq(frees_before, s_pages_free_count);

    free(fake_d);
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

int main(void)
{
    TEST_SUITE("VirtIO MMIO Block UDM Binding");
    test_empty_and_legacy_modern_probe();
    test_feature_refusal_and_fatal_stop();
    test_register_fail_resets_before_free_and_reclaims();
    test_reset_confirm_fail_quarantines_and_marks_unsafe();
    test_subsys_dependency();
    TEST_RESULTS();
}
