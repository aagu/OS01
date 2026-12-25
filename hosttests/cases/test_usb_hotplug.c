/* @os01-test
 * id: test_usb_hotplug
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: nightly
 * link: usb-hotplug
 * framework: none
 * scenarios: [drivers.usb.hotplug]
 */
/* hosttests/cases/test_usb_hotplug.c — USBHP-1 M1 hotplug engine & devfs lifecycle unit tests */
#include "test_framework.h"
#include <driver/xhci.h>
#include <driver/xhci_hotplug.h>
#include <driver/xhci_hid.h>
#include <driver/usb_devfs.h>
#include <fs/devfs.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_CASE(name) printf("\n  [TEST] %s\n", name)

/* ── Hosttest runtime stubs ──────────────────────────────────────── */

static volatile uint32_t *s_last_write_addr = NULL;
static uint32_t s_last_write_val = 0;
static bool s_mock_raw_mmio = false;

void mock_xhci_write32(volatile void *addr, uint32_t val)
{
    s_last_write_addr = (volatile uint32_t *)addr;
    s_last_write_val = val;
    if (s_mock_raw_mmio) {
        *(volatile uint32_t *)addr = val;
        return;
    }
    /* Emulate W1C for PORTSC change bits when writing to our fake MMIO buffer */
    uint32_t cur = *(volatile uint32_t *)addr;
    uint32_t w1c = val & XHCI_PORTSC_RW1C_MASK;
    *(volatile uint32_t *)addr = (cur & ~w1c) | (val & ~XHCI_PORTSC_RW1C_MASK);
}

#define MAX_MOCK_PAGES 64
static void *s_mock_page_ptrs[MAX_MOCK_PAGES];
static int s_mock_page_count = 0;

uint64_t alloc_4k_page(void)
{
    if (s_mock_page_count >= MAX_MOCK_PAGES) return 0;
    void *p = aligned_alloc(4096, 4096);
    if (!p) return 0;
    memset(p, 0, 4096);
    s_mock_page_ptrs[s_mock_page_count++] = p;
    return (uint64_t)(uintptr_t)p;
}

void free_4k_page(uint64_t phys)
{
    void *ptr = (void *)(uintptr_t)phys;
    for (int i = 0; i < s_mock_page_count; i++) {
        if (s_mock_page_ptrs[i] == ptr) {
            free(ptr);
            s_mock_page_ptrs[i] = s_mock_page_ptrs[--s_mock_page_count];
            return;
        }
    }
}

void *kmalloc(size_t size) { return calloc(1, size); }
size_t kfree(void *ptr)
{
    free(ptr);
    return 1;
}

/* Kernel thread stub for xhci_hotplug_start_worker() */
static int s_kthread_spawn_count = 0;
int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, unsigned cpu)
{
    (void)fn;
    (void)arg;
    (void)cpu;
    s_kthread_spawn_count++;
    return 100 + s_kthread_spawn_count;
}

/* Keyboard / mouse input routing stubs needed by xhci_hid.c */
void keyboard_enqueue_scancode(uint8_t scancode) { (void)scancode; }
void mouse_enqueue_delta(int32_t dx, int32_t dy, uint8_t buttons)
{
    (void)dx; (void)dy; (void)buttons;
}
void mouse_enqueue_wheel(int32_t dz) { (void)dz; }
void input_route_keyboard_usb_frames(const void *frames, size_t count)
{
    (void)frames; (void)count;
}
void input_route_mouse_usb_event(int32_t dx, int32_t dy, int32_t dz, uint8_t buttons)
{
    (void)dx; (void)dy; (void)dz; (void)buttons;
}

/* ── Minimal mock devfs registry supporting register/unregister + release_node ── */

struct mock_devfs_entry {
    bool active;
    char path[128];
    void *priv;
    const struct devfs_ops *ops;
};

#define MAX_MOCK_DEVFS 256
static struct mock_devfs_entry s_devfs_entries[MAX_MOCK_DEVFS];

static void mock_devfs_reset(void)
{
    for (int i = 0; i < MAX_MOCK_DEVFS; i++) {
        if (s_devfs_entries[i].active &&
            s_devfs_entries[i].ops &&
            s_devfs_entries[i].ops->release_node) {
            s_devfs_entries[i].ops->release_node(s_devfs_entries[i].priv);
        }
        memset(&s_devfs_entries[i], 0, sizeof(s_devfs_entries[i]));
    }
}

static struct mock_devfs_entry *mock_devfs_find(const char *path)
{
    for (int i = 0; i < MAX_MOCK_DEVFS; i++) {
        if (s_devfs_entries[i].active && strcmp(s_devfs_entries[i].path, path) == 0)
            return &s_devfs_entries[i];
    }
    return NULL;
}

static int mock_devfs_count_active(void)
{
    int n = 0;
    for (int i = 0; i < MAX_MOCK_DEVFS; i++) {
        if (s_devfs_entries[i].active) n++;
    }
    return n;
}

void *devfs_get_private(struct vfs_node *node)
{
    return node ? node->fs_data : NULL;
}

int devfs_register_path(const char *path, void *priv, const struct devfs_ops *ops)
{
    if (!path || mock_devfs_find(path))
        return -EEXIST;
    for (int i = 0; i < MAX_MOCK_DEVFS; i++) {
        if (!s_devfs_entries[i].active) {
            s_devfs_entries[i].active = true;
            strncpy(s_devfs_entries[i].path, path, sizeof(s_devfs_entries[i].path) - 1);
            s_devfs_entries[i].priv = priv;
            s_devfs_entries[i].ops = ops;
            return 0;
        }
    }
    return -ENOSPC;
}

int devfs_unregister_path(const char *path)
{
    struct mock_devfs_entry *e = mock_devfs_find(path);
    if (!e) return -ENOENT;
    void *priv = e->priv;
    const struct devfs_ops *ops = e->ops;
    e->active = false;
    e->priv = NULL;
    e->ops = NULL;
    if (ops && ops->release_node)
        ops->release_node(priv);
    return 0;
}

int devfs_unregister(const char *name)
{
    return devfs_unregister_path(name);
}

int devfs_register_publisher(const char *name, devfs_publisher_fn fn)
{
    (void)name; (void)fn;
    return 0;
}

/* ── Test 1: PSC Port ID extraction (xHCI §6.4.2.3) ──────────────── */

static void test_psc_port_id_extraction(void)
{
    TEST_CASE("xHCI PSC event Port ID extraction from DW0 bits 31:24");

    assert_eq(0, xhci_extract_psc_port_id(NULL));

    struct xhci_trb evt;
    memset(&evt, 0, sizeof(evt));
    /* Put port 7 in parameter[31:24] and a decoy 0x55 in control[31:24]. */
    evt.parameter = ((uint64_t)7U << 24) | 0x00AABBCCULL;
    evt.control = ((uint32_t)0x55U << 24) | (XHCI_TRB_TYPE_PORT_STATUS_EVT << 10);
    assert_eq(7, xhci_extract_psc_port_id(&evt));

    evt.parameter = ((uint64_t)15U << 24);
    evt.control = (XHCI_TRB_TYPE_PORT_STATUS_EVT << 10);
    assert_eq(15, xhci_extract_psc_port_id(&evt));
}

/* ── Test 2: Bounded PSC queue debounce, coalescing, overflow ────── */

static void test_psc_queue_debounce_coalesce_and_overflow(void)
{
    TEST_CASE("PSC queue debounce (100ms), coalescing, and 32-entry overflow rescan");

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    xhci_psc_queue_init(&ctrl);

    const uint64_t MS = 1000000ULL;
    uint8_t port_id = 0;
    bool overflow = false;

    /* Enqueue port 2 at t=10ms */
    xhci_psc_enqueue(&ctrl, 2, 10 * MS);
    assert_eq(1, ctrl.psc_queue.count);
    assert_false(xhci_psc_dequeue_ready(&ctrl, 50 * MS, &port_id, &overflow));

    /* Coalesce same port 2 at t=60ms — count remains 1, timestamp refreshes to 60ms */
    xhci_psc_enqueue(&ctrl, 2, 60 * MS);
    assert_eq(1, ctrl.psc_queue.count);
    assert_false(xhci_psc_dequeue_ready(&ctrl, 120 * MS, &port_id, &overflow));

    /* At t=160ms (>= 60ms + 100ms), port 2 becomes ready */
    assert_true(xhci_psc_dequeue_ready(&ctrl, 160 * MS, &port_id, &overflow));
    assert_false(overflow);
    assert_eq(2, port_id);
    assert_eq(0, ctrl.psc_queue.count);

    /* Fill all 32 slots with distinct ports 1..32 at t=200ms */
    for (uint8_t p = 1; p <= XHCI_PSC_QUEUE_CAP; p++) {
        xhci_psc_enqueue(&ctrl, p, 200 * MS);
    }
    assert_eq(XHCI_PSC_QUEUE_CAP, ctrl.psc_queue.count);
    assert_false(ctrl.psc_queue.overflow_rescan);

    /* 33rd distinct port at t=205ms triggers overflow_rescan fallback */
    xhci_psc_enqueue(&ctrl, 33, 205 * MS);
    assert_true(ctrl.psc_queue.overflow_rescan);

    /* Overflow rescan triggers immediate full-port rescan and clears the queue */
    assert_true(xhci_psc_dequeue_ready(&ctrl, 205 * MS, &port_id, &overflow));
    assert_true(overflow);
    assert_eq(0, port_id);
    assert_eq(0, ctrl.psc_queue.count);
    assert_false(ctrl.psc_queue.overflow_rescan);
}

/* ── Test 3: Recursive root-port slot reclaim (deepest-first) ────── */

static struct xhci_slot *alloc_fake_slot(uint8_t slot_id, uint8_t root_port, uint8_t depth)
{
    struct xhci_slot *s = kmalloc(sizeof(*s));
    assert_not_null(s);
    s->slot_id = slot_id;
    s->port_num = root_port;
    s->loc.root_port = root_port;
    s->loc.depth = depth;
    s->desc.bLength = 18;
    s->desc.bDescriptorType = 1;
    s->desc.idVendor = 0x1234;
    s->desc.idProduct = (uint16_t)(0x5600U + slot_id);
    return s;
}

static void test_reclaim_root_port_slots_depth_first(void)
{
    TEST_CASE("Root-port slot reclaim frees descendants deepest-first without touching other ports");

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    xhci_psc_queue_init(&ctrl);

    ctrl.slots[1] = alloc_fake_slot(1, 3, 0); /* root hub on port 3 */
    ctrl.slots[2] = alloc_fake_slot(2, 3, 1); /* child hub on port 3 */
    ctrl.slots[3] = alloc_fake_slot(3, 3, 2); /* leaf device on port 3 */
    ctrl.slots[4] = alloc_fake_slot(4, 1, 0); /* unrelated device on port 1 */

    uint8_t reclaimed[XHCI_MAX_MANAGED_SLOTS];
    uint8_t reclaimed_cnt = 0;
    xhci_reclaim_root_port_slots_locked(&ctrl, 3, reclaimed, &reclaimed_cnt,
                                        XHCI_MAX_MANAGED_SLOTS);

    assert_eq(3, reclaimed_cnt);
    assert_eq(3, reclaimed[0]); /* depth 2 first */
    assert_eq(2, reclaimed[1]); /* depth 1 second */
    assert_eq(1, reclaimed[2]); /* depth 0 last */

    assert_null(ctrl.slots[1]);
    assert_null(ctrl.slots[2]);
    assert_null(ctrl.slots[3]);
    assert_not_null(ctrl.slots[4]);

    /* Cleanup remaining slot */
    xhci_free_slot_locked(&ctrl, 4);
    assert_null(ctrl.slots[4]);
}

/* ── Test 4: usb_devfs immutable snapshot survives xhci_free_slot ── */

static void test_usb_devfs_snapshot_survives_slot_free(void)
{
    TEST_CASE("usb_devfs immutable snapshot remains readable after xhci_free_slot");

    mock_devfs_reset();
    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));

    struct xhci_slot *slot = alloc_fake_slot(2, 4, 0);
    slot->desc.idVendor = 0x0627;
    slot->desc.idProduct = 0x0001;
    slot->raw_descriptors = kmalloc(24);
    assert_not_null(slot->raw_descriptors);
    memcpy(slot->raw_descriptors, &slot->desc, sizeof(slot->desc));
    slot->raw_descriptors_len = 24;
    ctrl.slots[2] = slot;

    usb_devfs_slot_t *snap = usb_devfs_snapshot_create(1, slot);
    assert_not_null(snap);
    assert_eq(10, usb_devfs_register_snapshot(snap));
    usb_devfs_slot_put(snap);

    assert_true(mock_devfs_count_active() > 0);
    struct mock_devfs_entry *vid_entry = mock_devfs_find("usb/1-4/vendor");
    assert_not_null(vid_entry);

    /* Free the underlying xhci_slot while devfs nodes are still published. */
    xhci_free_slot(&ctrl, 2);
    assert_null(ctrl.slots[2]);

    /* Reading idVendor must still succeed from the immutable refcounted snapshot. */
    struct vfs_node fake_vnode;
    memset(&fake_vnode, 0, sizeof(fake_vnode));
    fake_vnode.fs_data = vid_entry->priv;
    char buf[32];
    memset(buf, 0, sizeof(buf));
    int n = vid_entry->ops->read(&fake_vnode, 0, sizeof(buf) - 1, buf);
    assert_true(n > 0);
    assert_true(strncmp(buf, "0x0627", 6) == 0);

    /* Unregister slot removes all devfs entries and drops snapshot refs cleanly. */
    usb_devfs_unregister_slot(1, 4);
    assert_eq(0, mock_devfs_count_active());
}

/* ── Test 5: Worker startup with 0 HID devices + full detach cycle ─ */

static void test_hotplug_worker_starts_without_hid_and_reconciles_detach(void)
{
    TEST_CASE("Hotplug worker starts with 0 HID devices and reconciles debounced detach");

    mock_devfs_reset();
    xhci_hotplug__test_reset();
    s_kthread_spawn_count = 0;

    static uint8_t fake_mmio[0x1000];
    memset(fake_mmio, 0, sizeof(fake_mmio));

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.op_regs = fake_mmio;
    ctrl.max_ports = 4;
    ctrl.running = true;
    mutex_init(&ctrl.io_lock);
    ctrl.io_lock_init = true;
    xhci_psc_queue_init(&ctrl);

    xhci_publish_controller(&ctrl);
    assert_true(xhci_controller_count() >= 1);

    /* Find the bus number assigned to our published controller. */
    uint8_t bus_num = 0;
    for (uint8_t i = 0; i < xhci_controller_count(); i++) {
        if (xhci_controller_get(i) == &ctrl) {
            bus_num = (uint8_t)(i + 1U);
            break;
        }
    }
    assert_true(bus_num >= 1);

    /* Start worker with 0 bound HID devices — must succeed and spawn BSP kthread. */
    assert_eq(0, xhci_hotplug_start_worker());
    assert_true(xhci_hotplug_worker_started());
    assert_eq(1, s_kthread_spawn_count);
    /* Second call is idempotent. */
    assert_eq(0, xhci_hotplug_start_worker());
    assert_eq(1, s_kthread_spawn_count);

    /* Attach a synthetic slot (slot_id=3 on root port 2, so slot_id != port_num). */
    struct xhci_slot *slot = alloc_fake_slot(3, 2, 0);
    ctrl.slots[3] = slot;
    usb_devfs_slot_t *snap = usb_devfs_snapshot_create(bus_num, slot);
    assert_not_null(snap);
    assert_eq(10, usb_devfs_register_snapshot(snap));
    usb_devfs_slot_put(snap);

    char expected_path[64];
    snprintf(expected_path, sizeof(expected_path), "usb/%u-2/vendor", bus_num);
    assert_not_null(mock_devfs_find(expected_path));

    /* Simulate disconnect on root port 2: CCS=0, CSC=1, PP=1. */
    volatile uint32_t *portsc2 = (volatile uint32_t *)(fake_mmio + XHCI_OP_PORTSC(2));
    *portsc2 = XHCI_PORTSC_PP | XHCI_PORTSC_CSC;

    const uint64_t MS = 1000000ULL;
    xhci_psc_enqueue(&ctrl, 2, 1000 * MS);

    /* Before 100ms debounce expires, slot and devfs node stay alive. */
    xhci_hotplug_service_once(1050 * MS);
    assert_not_null(ctrl.slots[3]);
    assert_not_null(mock_devfs_find(expected_path));

    /* At 1100ms (debounce complete), worker W1C-acks CSC, reclaims slot 3, unregisters usb/bus-2 nodes. */
    xhci_hotplug_service_once(1100 * MS);
    assert_null(ctrl.slots[3]);
    assert_null(mock_devfs_find(expected_path));
    assert_eq(0, (*portsc2) & XHCI_PORTSC_CSC);
    assert_true(((*portsc2) & XHCI_PORTSC_PP) != 0);

    xhci_unpublish_controller(&ctrl);
    mock_devfs_reset();
}

/* ── Test 6: Multi-level Hub cascading bottom-up subtree reclaim ── */

static void test_reclaim_multilevel_hub_subtree_bottom_up(void)
{
    TEST_CASE("Multi-level Hub subtree reclaim frees deepest leaves before parent Hub without touching siblings");

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    xhci_psc_queue_init(&ctrl);

    /* Root Port 3 -> Hub1 (slot 1, depth 0) -> Hub2 (slot 2, depth 1, port 2) -> Leaf (slot 3, depth 2, port 1)
     *                                       -> Sibling (slot 4, depth 1, port 3) */
    struct xhci_slot *hub1 = alloc_fake_slot(1, 3, 0);
    hub1->is_hub = true;
    hub1->hub_nports = 4;
    ctrl.slots[1] = hub1;

    struct xhci_slot *hub2 = alloc_fake_slot(2, 3, 1);
    hub2->is_hub = true;
    hub2->hub_nports = 4;
    hub2->loc.parent_slot = 1;
    hub2->loc.parent_port = 2;
    hub2->loc.route = 0x2U;
    ctrl.slots[2] = hub2;

    struct xhci_slot *leaf = alloc_fake_slot(3, 3, 2);
    leaf->loc.parent_slot = 2;
    leaf->loc.parent_port = 1;
    leaf->loc.route = 0x12U;
    ctrl.slots[3] = leaf;

    struct xhci_slot *sibling = alloc_fake_slot(4, 3, 1);
    sibling->loc.parent_slot = 1;
    sibling->loc.parent_port = 3;
    sibling->loc.route = 0x3U;
    ctrl.slots[4] = sibling;

    assert_eq(2, xhci_find_child_slot_locked(&ctrl, 1, 2));
    assert_eq(4, xhci_find_child_slot_locked(&ctrl, 1, 3));
    assert_eq(3, xhci_find_child_slot_locked(&ctrl, 2, 1));
    assert_true(xhci_slot_is_descendant_of(&ctrl, 3, 2));
    assert_true(xhci_slot_is_descendant_of(&ctrl, 3, 1));
    assert_false(xhci_slot_is_descendant_of(&ctrl, 4, 2));

    uint8_t reclaimed[XHCI_MAX_MANAGED_SLOTS];
    uint8_t reclaimed_cnt = 0;
    xhci_reclaim_subtree_locked(&ctrl, 2, reclaimed, &reclaimed_cnt, XHCI_MAX_MANAGED_SLOTS);

    assert_eq(2, reclaimed_cnt);
    assert_eq(3, reclaimed[0]); /* depth 2 leaf first */
    assert_eq(2, reclaimed[1]); /* depth 1 Hub2 second */
    assert_null(ctrl.slots[3]);
    assert_null(ctrl.slots[2]);
    assert_not_null(ctrl.slots[1]); /* Hub1 preserved */
    assert_not_null(ctrl.slots[4]); /* Sibling on Hub1 port 3 preserved */

    /* Now unplugging Hub1 reclaims Sibling (depth 1) before Hub1 (depth 0). */
    xhci_reclaim_subtree_locked(&ctrl, 1, reclaimed, &reclaimed_cnt, XHCI_MAX_MANAGED_SLOTS);
    assert_eq(2, reclaimed_cnt);
    assert_eq(4, reclaimed[0]);
    assert_eq(1, reclaimed[1]);
    assert_null(ctrl.slots[4]);
    assert_null(ctrl.slots[1]);
}

/* ── Test 7: usb_devfs multi-level Hub topology paths ───────────── */

static void test_usb_devfs_multilevel_topology_paths(void)
{
    TEST_CASE("usb_devfs publishes distinct topology paths (1-3, 1-3.2, 1-3.2.1) without collision");

    mock_devfs_reset();

    struct xhci_slot *hub1 = alloc_fake_slot(1, 3, 0);
    hub1->desc.idVendor = 0x0409;
    struct xhci_slot *hub2 = alloc_fake_slot(2, 3, 1);
    hub2->loc.route = 0x2U;
    hub2->desc.idVendor = 0x05E3;
    struct xhci_slot *leaf = alloc_fake_slot(3, 3, 2);
    leaf->loc.route = 0x12U;
    leaf->desc.idVendor = 0x0627;

    assert_eq(10, usb_devfs_register_slot(1, hub1));
    assert_eq(10, usb_devfs_register_slot(1, hub2));
    assert_eq(10, usb_devfs_register_slot(1, leaf));
    assert_eq(30, mock_devfs_count_active());

    assert_not_null(mock_devfs_find("usb/1-3/vendor"));
    assert_not_null(mock_devfs_find("usb/1-3.2/vendor"));
    assert_not_null(mock_devfs_find("usb/1-3.2.1/vendor"));

    /* Unregister nested subtree leaves Hub1 (1-3) intact. */
    assert_eq(10, usb_devfs_unregister_location(1, 3, 2, 0x12U));
    assert_eq(10, usb_devfs_unregister_location(1, 3, 1, 0x2U));
    assert_null(mock_devfs_find("usb/1-3.2.1/vendor"));
    assert_null(mock_devfs_find("usb/1-3.2/vendor"));
    assert_not_null(mock_devfs_find("usb/1-3/vendor"));
    assert_eq(10, mock_devfs_count_active());

    assert_eq(10, usb_devfs_unregister_slot(1, 3));
    assert_eq(0, mock_devfs_count_active());

    kfree(hub1);
    kfree(hub2);
    kfree(leaf);
}


/* ── Test 8 (USBHP-4): IRQ enable/disable, ISR ack & shared INTx filter ─ */

static void test_xhci_irq_enable_disable_and_isr_ack(void)
{
    TEST_CASE("xHCI IRQ enable/disable, ISR W1C ack, and shared INTx filtering");

    xhci_hotplug__test_reset();
    s_mock_raw_mmio = true;

    static uint8_t fake_op[0x100];
    static uint8_t fake_rt[0x100];
    memset(fake_op, 0, sizeof(fake_op));
    memset(fake_rt, 0, sizeof(fake_rt));

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.op_regs = fake_op;
    ctrl.rt_regs = fake_rt;
    ctrl.running = true;
    ctrl.irq_mode = XHCI_IRQ_MODE_MSIX;
    ctrl.irq_vector = 48;

    volatile uint32_t *usbcmd = (volatile uint32_t *)(fake_op + XHCI_OP_USBCMD);
    volatile uint32_t *usbsts = (volatile uint32_t *)(fake_op + XHCI_OP_USBSTS);
    volatile uint32_t *iman   = (volatile uint32_t *)(fake_rt + 0x20 + XHCI_INTR_IMAN);
    volatile uint32_t *imod   = (volatile uint32_t *)(fake_rt + 0x20 + XHCI_INTR_IMOD);

    *usbcmd = XHCI_CMD_RS;
    assert_eq(0, xhci_irq_enable(&ctrl));
    assert_true(ctrl.irq_enabled);
    assert_true((*usbcmd & (XHCI_CMD_RS | XHCI_CMD_INTE)) == (XHCI_CMD_RS | XHCI_CMD_INTE));
    assert_true((*iman & XHCI_IMAN_IE) != 0);
    assert_eq(XHCI_IMOD_DEFAULT, *imod);

    /* Fire an MSI-X interrupt with EINT + IMAN.IP set. */
    *usbsts = XHCI_STS_EINT;
    *iman   = XHCI_IMAN_IP | XHCI_IMAN_IE;
    assert_true(xhci_irq_handle(&ctrl));
    assert_eq(1ULL, ctrl.irq_count);
    assert_eq(1U, ctrl.irq_pending);
    assert_true((*iman & XHCI_IMAN_IE) != 0);

    struct xhci_hotplug_stats st = {0};
    xhci_hotplug_stats_get(&st);
    assert_eq(1ULL, st.irq_events);

    /* Shared INTx with neither EINT nor IMAN.IP set must be ignored. */
    ctrl.irq_mode = XHCI_IRQ_MODE_INTX;
    *usbsts = 0;
    *iman   = XHCI_IMAN_IE;
    assert_false(xhci_irq_handle(&ctrl));
    assert_eq(1ULL, ctrl.irq_count);

    /* Shared INTx with IMAN.IP set must be claimed and acked. */
    *iman = XHCI_IMAN_IP | XHCI_IMAN_IE;
    assert_true(xhci_irq_handle(&ctrl));
    assert_eq(2ULL, ctrl.irq_count);

    /* Disable clears INTE and IE. */
    xhci_irq_disable(&ctrl);
    assert_false(ctrl.irq_enabled);
    assert_eq(0U, *usbcmd & XHCI_CMD_INTE);
    assert_eq(0U, *iman & XHCI_IMAN_IE);
    s_mock_raw_mmio = false;
}

/* ── Test 9 (USBHP-4): Event-driven hotplug wait policy ────────── */

static void test_xhci_hotplug_wait_policy_irq_vs_poll(void)
{
    TEST_CASE("Hotplug worker sleeps indefinitely in idle IRQ mode and bounds waits for PSC/Hub/Poll");

    xhci_hotplug__test_reset();

    static uint8_t fake_op[0x100];
    static uint8_t fake_rt[0x100];
    memset(fake_op, 0, sizeof(fake_op));
    memset(fake_rt, 0, sizeof(fake_rt));

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.op_regs = fake_op;
    ctrl.rt_regs = fake_rt;
    ctrl.max_ports = 4;
    ctrl.running = true;
    ctrl.irq_mode = XHCI_IRQ_MODE_MSIX;
    ctrl.irq_enabled = true;
    mutex_init(&ctrl.io_lock);
    ctrl.io_lock_init = true;
    xhci_psc_queue_init(&ctrl);
    xhci_publish_controller(&ctrl);

    const uint64_t MS = 1000000ULL;

    /* 1. Pure idle IRQ mode: no poll controllers, no PSC, no Hubs -> UINT64_MAX. */
    assert_eq(UINT64_MAX, xhci_hotplug_next_wait_ns(1000 * MS));

    /* 2. Pending PSC debounce -> bounded by remaining debounce time (<= 100ms). */
    xhci_psc_enqueue(&ctrl, 1, 1000 * MS);
    uint64_t w_psc = xhci_hotplug_next_wait_ns(1020 * MS);
    assert_true(w_psc > 0 && w_psc <= 80 * MS);

    /* Drain PSC once debounce expires. */
    uint8_t pid = 0;
    bool ovf = false;
    assert_true(xhci_psc_dequeue_ready(&ctrl, 1100 * MS, &pid, &ovf));
    assert_eq(UINT64_MAX, xhci_hotplug_next_wait_ns(1100 * MS));

    /* 3. Active Hub slot -> bounded by Hub poll period (<= 200ms). */
    struct xhci_slot *hub = alloc_fake_slot(2, 1, 0);
    hub->active = true;
    hub->configured = true;
    hub->is_hub = true;
    hub->hub_nports = 4;
    ctrl.slots[2] = hub;
    uint64_t w_hub = xhci_hotplug_next_wait_ns(1100 * MS);
    assert_true(w_hub <= 200 * MS);
    ctrl.slots[2] = NULL;
    kfree(hub);
    assert_eq(UINT64_MAX, xhci_hotplug_next_wait_ns(1100 * MS));

    /* 4. Pending IRQ notification -> immediate wakeup (0 ns). */
    xhci_hotplug_notify_irq(&ctrl);
    assert_eq(0ULL, xhci_hotplug_next_wait_ns(1100 * MS));

    /* Reset pending flag and verify POLL mode caps wait at 10ms. */
    xhci_hotplug__test_reset();
    ctrl.irq_mode = XHCI_IRQ_MODE_POLL;
    ctrl.irq_enabled = false;
    assert_eq(10 * MS, xhci_hotplug_next_wait_ns(1100 * MS));

    /* Cleanup */
    ctrl.running = false;
    ctrl.halted_confirmed = true;
    xhci_unpublish_controller(&ctrl);
}

/* ── Test 10 (USBHP-4): Silent-IRQ automatic fallback to poll ──── */

static void test_xhci_irq_silent_fallback_gate(void)
{
    TEST_CASE("Repeated silent IRQ completions automatically demote controller to polling");

    xhci_hotplug__test_reset();

    static uint8_t fake_op[0x100];
    static uint8_t fake_rt[0x100];
    memset(fake_op, 0, sizeof(fake_op));
    memset(fake_rt, 0, sizeof(fake_rt));

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.op_regs = fake_op;
    ctrl.rt_regs = fake_rt;
    ctrl.running = true;
    s_mock_raw_mmio = true;
    ctrl.irq_mode = XHCI_IRQ_MODE_MSI;
    assert_eq(0, xhci_irq_enable(&ctrl));
    xhci_publish_controller(&ctrl);

    /* First silent event stays in MSI mode. */
    assert_false(xhci_irq_note_silent_event(&ctrl));
    assert_eq(XHCI_IRQ_MODE_MSI, ctrl.irq_mode);
    assert_eq(0U, ctrl.poll_fallback_count);

    /* Second consecutive silent event triggers automatic poll fallback. */
    assert_true(xhci_irq_note_silent_event(&ctrl));
    assert_eq(XHCI_IRQ_MODE_POLL, ctrl.irq_mode);
    assert_false(ctrl.irq_enabled);
    assert_eq(1U, ctrl.poll_fallback_count);

    /* Hardware INTE and IMAN.IE must be cleared on fallback. */
    volatile uint32_t *usbcmd = (volatile uint32_t *)(fake_op + XHCI_OP_USBCMD);
    volatile uint32_t *iman   = (volatile uint32_t *)(fake_rt + 0x20 + XHCI_INTR_IMAN);
    assert_eq(0U, *usbcmd & XHCI_CMD_INTE);
    assert_eq(0U, *iman & XHCI_IMAN_IE);

    /* Cleanup */
    ctrl.running = false;
    ctrl.halted_confirmed = true;
    xhci_unpublish_controller(&ctrl);
    s_mock_raw_mmio = false;
}

HOST_CASE(usb_hotplug, test_psc_port_id_extraction, NULL, test_psc_port_id_extraction, NULL);
HOST_CASE(usb_hotplug, test_psc_queue_debounce_coalesce_and_overflow, NULL, test_psc_queue_debounce_coalesce_and_overflow, NULL);
HOST_CASE(usb_hotplug, test_reclaim_root_port_slots_depth_first, NULL, test_reclaim_root_port_slots_depth_first, NULL);
HOST_CASE(usb_hotplug, test_usb_devfs_snapshot_survives_slot_free, NULL, test_usb_devfs_snapshot_survives_slot_free, NULL);
HOST_CASE(usb_hotplug, test_hotplug_worker_starts_without_hid_and_reconciles_detach, NULL, test_hotplug_worker_starts_without_hid_and_reconciles_detach, NULL);
HOST_CASE(usb_hotplug, test_reclaim_multilevel_hub_subtree_bottom_up, NULL, test_reclaim_multilevel_hub_subtree_bottom_up, NULL);
HOST_CASE(usb_hotplug, test_usb_devfs_multilevel_topology_paths, NULL, test_usb_devfs_multilevel_topology_paths, NULL);
HOST_CASE(usb_hotplug, test_xhci_irq_enable_disable_and_isr_ack, NULL, test_xhci_irq_enable_disable_and_isr_ack, NULL);
HOST_CASE(usb_hotplug, test_xhci_hotplug_wait_policy_irq_vs_poll, NULL, test_xhci_hotplug_wait_policy_irq_vs_poll, NULL);
HOST_CASE(usb_hotplug, test_xhci_irq_silent_fallback_gate, NULL, test_xhci_irq_silent_fallback_gate, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
