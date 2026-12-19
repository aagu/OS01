/* @os01-test
 * id: test_virtio_net_instances
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: nightly
 * link: virtio-net-instances
 * framework: none
 * scenarios: []
 */
/* hosttests/cases/test_virtio_net_instances.c — virtio-net private instance, polling mode and
 * shared protocol core tests.
 *
 * The fixture owns a fake physical address space: the driver sees a
 * low, 4 KiB aligned fake PA that is independent of the host virtual
 * address, so the legacy PFN checks and the DMA ownership rules are
 * exercised for real.
 */
#include "test_framework.h"
#include <device/device.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <net/device.h>
#include <driver/virtio-net.h>
#include <driver/virtio_net_core.h>
#include <intr/interrupt.h>
#include <arch/pci.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

#define TEST_CASE(name) printf("\n  [TEST] %s\n", name)

/* ── Memory and slab stubs ────────────────────────────────────────── */
void *kmalloc(size_t sz) { return malloc(sz); }
void kfree(void *ptr) { free(ptr); }
void *kzalloc(size_t sz) { return calloc(1, sz); }

void arch_irq_install(void) {}
void softirq_init(void) {}

/* The VFS bootstrap window: the driver may only take a published net
 * device back while this is true. */
bool fake_vfs_bootstrap_active = true;
bool vfs_bootstrap_active(void) { return fake_vfs_bootstrap_active; }

/* The boot-CPU answer the driver asks for: the fixture owns it, so both
 * the BSP and the AP control context are reachable from a host test. */
bool virtio_net_test_on_boot_cpu = true;

/* ── Global mock variables ────────────────────────────────────────── */
uint32_t fake_free_pages_count = 0;
uint32_t fake_free_4k_count = 0;
uint32_t fake_alloc_pages_count = 0;
uint32_t fake_alloc_4k_count = 0;
uint32_t fake_modern_device_io_writes = 0;
uint32_t fake_other_instance_queue_mutations = 0;
uint32_t fake_sys_mbox_wake_count = 0;
uint32_t fake_free_pages_count_mismatch = 0;

void sys_mbox_wake(void)
{
    fake_sys_mbox_wake_count++;
}

bool s_inject_alloc_pages_fail = false;
int s_inject_alloc_4k_fail_after = -1;
bool s_inject_net_register_fail = false;
uint64_t s_inject_alloc_pages_pa = 0;
/* Makes the copy into the pbuf fail so that the drop path is covered. */
bool s_inject_pbuf_take_fail = false;

/* ── Containment order log ──────────────────────────────────────────── */
enum { EV_RESET = 1, EV_CMD_WRITE, EV_CMD_READ };
static int s_order_log[256];
static int s_order_len;

static void order_record(int ev)
{
    if (s_order_len < (int)(sizeof(s_order_log) / sizeof(s_order_log[0])))
        s_order_log[s_order_len++] = ev;
}

static int order_next(int ev, int from)
{
    for (int i = from; i < s_order_len; i++)
        if (s_order_log[i] == ev)
            return i;
    return -1;
}

/* ── Net runtime fake definitions ─────────────────────────────────── */
unsigned fake_poll_budget = 0;
int fake_tcpip_init_calls = 0;
tcpip_init_done_fn fake_tcpip_done_cb = NULL;
void *fake_tcpip_done_arg = NULL;
bool fake_tcpip_auto_callback = true;

int fake_netif_add_calls = 0;
bool fake_netif_add_fail_all = false;

int fake_dhcp_start_calls = 0;
struct netif *fake_dhcp_last_netif = NULL;

int fake_ethernet_input_calls = 0;
struct pbuf *fake_last_rx_pbuf = NULL;
struct netif *fake_last_rx_netif = NULL;

int fake_tcpip_input_calls = 0;
int fake_etharp_output_calls = 0;
int fake_pbuf_free_calls = 0;
int fake_mailbox_lock_held = 0;

/* Set by the fixture to make the RX stack hand-off call back into the
 * driver (a remove during an in-flight delivery). */
struct pci_device *fake_remove_during_rx = NULL;
int fake_remove_during_rx_calls = 0;

err_t ethernet_input(struct pbuf *p, struct netif *netif)
{
    fake_ethernet_input_calls++;
    fake_last_rx_pbuf = p;
    fake_last_rx_netif = netif;
    if (p) {
        fake_pbuf_free_calls++;
        if (p->ref > 0) p->ref--;
        if (p->ref == 0) free(p);
    }
    if (fake_remove_during_rx) {
        struct pci_device *pdev = fake_remove_during_rx;
        fake_remove_during_rx = NULL;
        fake_remove_during_rx_calls++;
        virtio_net_remove(pdev);
    }
    return ERR_OK;
}

err_t etharp_output(struct netif *netif, struct pbuf *q, const ip4_addr_t *ipaddr)
{
    (void)netif; (void)q; (void)ipaddr;
    fake_etharp_output_calls++;
    return ERR_OK;
}

err_t tcpip_input(struct pbuf *p, struct netif *inp)
{
    (void)p; (void)inp;
    fake_tcpip_input_calls++;
    return ERR_OK;
}

/* ── Fake physical address pool (this translation unit only) ─────── */
uint8_t *s_fake_pa_map = NULL;
uint64_t s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
bool    s_fake_pa_ready = false;

void virtio_fake_pa_init(void)
{
    if (s_fake_pa_ready)
        return;
    void *p = mmap(NULL, (size_t)VIRTIO_FAKE_PA_SPAN,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        s_fake_pa_map = NULL;
        s_fake_pa_ready = true;
        return;
    }
    s_fake_pa_map = (uint8_t *)p;
    s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
    s_fake_pa_ready = true;
}

static void fake_pa_reset(void)
{
    virtio_fake_pa_init();
    s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
}

/* ── Simulated Page Allocator ─────────────────────────────────────── */
#define MAX_MOCK_PAGES 64
static struct Page s_mock_pages[MAX_MOCK_PAGES];
static uint64_t    s_mock_page_pa[MAX_MOCK_PAGES];
static int         s_mock_page_count[MAX_MOCK_PAGES];
static bool        s_mock_page_in_use[MAX_MOCK_PAGES];

#define MAX_MOCK_4K 4096
static uint64_t s_mock_4k_pa[MAX_MOCK_4K];
static bool     s_mock_4k_in_use[MAX_MOCK_4K];

struct Page *alloc_pages(int zone, int count, int flags)
{
    (void)zone; (void)flags;
    if (s_inject_alloc_pages_fail) return NULL;
    virtio_fake_pa_init();
    if (!s_fake_pa_map) return NULL;
    if (count < 1) count = 1;

    uint64_t pa;
    if (s_inject_alloc_pages_pa != 0) {
        pa = s_inject_alloc_pages_pa;
    } else {
        uint64_t need = (uint64_t)count * VIRTIO_FAKE_PA_CHUNK;
        pa = (s_fake_pa_next + VIRTIO_FAKE_PA_CHUNK - 1) &
             ~(VIRTIO_FAKE_PA_CHUNK - 1);
        if (pa + need > VIRTIO_FAKE_PA_BASE + VIRTIO_FAKE_PA_SPAN)
            return NULL;
        s_fake_pa_next = pa + need;
    }

    for (int i = 0; i < MAX_MOCK_PAGES; i++) {
        if (s_mock_page_in_use[i]) continue;
        s_mock_page_in_use[i] = true;
        s_mock_pages[i].phy_address = pa;
        s_mock_pages[i].virt_address = virtio_fake_phy_to_virt(pa);
        s_mock_page_pa[i] = pa;
        s_mock_page_count[i] = count;
        fake_alloc_pages_count++;
        return &s_mock_pages[i];
    }
    return NULL;
}

void free_pages(struct Page *page, int count)
{
    if (!page) return;
    int idx = (int)(page - s_mock_pages);
    if (idx < 0 || idx >= MAX_MOCK_PAGES) return;
    if (!s_mock_page_in_use[idx]) return;
    /* The driver must give back exactly the count it took. */
    if (s_mock_page_count[idx] != count)
        fake_free_pages_count_mismatch++;
    s_mock_page_in_use[idx] = false;
    s_mock_page_pa[idx] = 0;
    s_mock_page_count[idx] = 0;
    fake_free_pages_count++;
}

uint64_t alloc_4k_page(void)
{
    if (s_inject_alloc_4k_fail_after == 0) return 0;
    if (s_inject_alloc_4k_fail_after > 0) s_inject_alloc_4k_fail_after--;
    virtio_fake_pa_init();
    if (!s_fake_pa_map) return 0;

    for (uint32_t i = 0; i < MAX_MOCK_4K; i++) {
        if (s_mock_4k_in_use[i]) continue;
        uint64_t pa = (s_fake_pa_next + 4095ULL) & ~4095ULL;
        if (pa + 4096ULL > VIRTIO_FAKE_PA_BASE + VIRTIO_FAKE_PA_SPAN)
            return 0;
        s_fake_pa_next = pa + 4096ULL;
        s_mock_4k_in_use[i] = true;
        s_mock_4k_pa[i] = pa;
        void *va = virtio_fake_phy_to_virt(pa);
        if (va) memset(va, 0, 4096);
        fake_alloc_4k_count++;
        return pa;
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    for (uint32_t i = 0; i < MAX_MOCK_4K; i++) {
        if (s_mock_4k_in_use[i] && s_mock_4k_pa[i] == phys) {
            s_mock_4k_in_use[i] = false;
            s_mock_4k_pa[i] = 0;
            fake_free_4k_count++;
            return;
        }
    }
}

/* ── Mock IRQ Controller ─────────────────────────────────────────── */
static void mock_ctrl_enable(uint64_t irq) { (void)irq; }
static void mock_ctrl_disable(uint64_t irq) { (void)irq; }
static uint64_t mock_ctrl_install(uint64_t irq, void *arg) { (void)irq; (void)arg; return 0; }
static void mock_ctrl_uninstall(uint64_t irq) { (void)irq; }
static void mock_ctrl_ack(uint64_t irq) { (void)irq; }

static hw_int_controller_t s_mock_controller = {
    .enable = mock_ctrl_enable,
    .disable = mock_ctrl_disable,
    .install = mock_ctrl_install,
    .uninstall = mock_ctrl_uninstall,
    .ack = mock_ctrl_ack,
};

hw_int_controller_t *arch_irq_select_controller(uint32_t gsi)
{
    if (gsi >= MAX_GSI) return NULL;
    return &s_mock_controller;
}

uint64_t arch_irq_gsi_to_vector(uint32_t gsi)
{
    return 0x20 + gsi;
}

int arch_irq_route_prepare(uint32_t gsi, uint64_t *vector)
{
    if (!vector)
        return -EINVAL;
    *vector = arch_irq_gsi_to_vector(gsi);
    return 0;
}

/* ── Mock PCI backend & Fake VirtIO Hardware ──────────────────────── */
#define MAX_CONFIG_DEVS 8
static uint32_t s_config_spaces[MAX_CONFIG_DEVS][64];

/* Injection points for the containment rules. */
static bool s_inject_pci_command_write_fail = false;  /* the write fails */
static bool s_inject_pci_master_stuck = false;        /* the readback keeps 1 */
static bool s_inject_pci_decode_write_fail = false;   /* the decode refuses to close */

static int fake_pci_read32(uint16_t d, uint8_t b, uint8_t s, uint8_t f, uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    (void)d; (void)b; (void)f; (void)scope;
    if (!out) return -EINVAL;
    uint8_t idx = s < MAX_CONFIG_DEVS ? s : 0;
    if (offset == 0x04)
        order_record(EV_CMD_READ);
    if (offset / 4 < 64) {
        *out = s_config_spaces[idx][offset / 4];
    } else {
        *out = 0;
    }
    return 0;
}

static int fake_pci_write32(uint16_t d, uint8_t b, uint8_t s, uint8_t f, uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    (void)d; (void)b; (void)f; (void)scope;
    uint8_t idx = s < MAX_CONFIG_DEVS ? s : 0;
    if (offset == 0x04) {
        order_record(EV_CMD_WRITE);
        if (s_inject_pci_command_write_fail)
            return -EIO;
        if (s_inject_pci_master_stuck && !(value & (1u << 2))) {
            /* keep the bus master bit set: the readback still reports 1 */
            value |= (1u << 2);
        }
        if (s_inject_pci_decode_write_fail &&
            !(value & 1u) && !(value & (1u << 2)))
            return -EIO;   /* the I/O decode refuses to be closed */
    }
    if (offset / 4 < 64) {
        s_config_spaces[idx][offset / 4] = value;
    }
    return 0;
}

static int fake_route_gsi(const struct pci_device *pdev, uint32_t *out)
{
    if (!out) return -EINVAL;
    *out = pdev ? (pdev->slot + 10) : 11;
    return 0;
}

static struct pci_backend s_fake_backend = {
    .roots = NULL,
    .root_count = 0,
    .read32 = fake_pci_read32,
    .write32 = fake_pci_write32,
    .route_gsi = fake_route_gsi,
};

const struct pci_backend *arch_pci_backend(void)
{
    return &s_fake_backend;
}

#define MAX_FAKE_VIRTIO 4
struct fake_virtio_hw {
    uint16_t io_base;
    uint32_t host_features;
    uint32_t guest_features;
    uint8_t  status;
    uint8_t  isr;
    uint8_t  mac[6];
    uint16_t selected_queue;
    uint16_t qsize[2];
    uint32_t q_pfn[2];
    uint16_t q_notify[2];
    bool     is_modern_or_invalid;
    bool     reject_features;
    bool     reset_unconfirmed;
    /* Observability of the containment order. */
    int      reset_writes;
    int      irq_releases;
    int      command_writes;
    int      command_readbacks;
};

static struct fake_virtio_hw s_fake_hws[MAX_FAKE_VIRTIO];

static struct fake_virtio_hw *find_hw_by_port(uint16_t port)
{
    for (int i = 0; i < MAX_FAKE_VIRTIO; i++) {
        if (s_fake_hws[i].io_base != 0 &&
            port >= s_fake_hws[i].io_base &&
            port < s_fake_hws[i].io_base + 0x40) {
            if (s_fake_hws[i].is_modern_or_invalid) {
                fake_modern_device_io_writes++;
            }
            return &s_fake_hws[i];
        }
    }
    fake_modern_device_io_writes++;
    return NULL;
}

uint8_t vio_in8(uint16_t port)
{
    struct fake_virtio_hw *hw = find_hw_by_port(port);
    if (!hw) return 0xFF;
    uint16_t reg = port - hw->io_base;
    if (reg == 0x12) return hw->status; /* VIRTIO_LEGACY_DEVICE_STATUS */
    if (reg == 0x13) {                  /* VIRTIO_LEGACY_ISR_STATUS */
        uint8_t isr = hw->isr;
        hw->isr = 0;
        return isr;
    }
    if (reg >= 0x14 && reg <= 0x19) {
        return hw->mac[reg - 0x14];
    }
    return 0;
}

void vio_out8(uint16_t port, uint8_t v)
{
    struct fake_virtio_hw *hw = find_hw_by_port(port);
    if (!hw) return;
    uint16_t reg = port - hw->io_base;
    if (reg == 0x12) { /* VIRTIO_LEGACY_DEVICE_STATUS */
        if (v == 0) {
            hw->reset_writes++;
            order_record(EV_RESET);
            if (hw->reset_unconfirmed) {
                hw->status = 0x01; /* refuse to settle to 0 */
                return;
            }
        }
        hw->status = v;
        if (hw->reject_features && (v & 0x08)) {
            hw->status &= ~0x08; /* reject FEATURES_OK */
        }
    }
}

uint16_t vio_in16(uint16_t port)
{
    struct fake_virtio_hw *hw = find_hw_by_port(port);
    if (!hw) return 0xFFFF;
    uint16_t reg = port - hw->io_base;
    if (reg == 0x0C) { /* VIRTIO_LEGACY_QUEUE_SIZE */
        if (hw->selected_queue < 2) return hw->qsize[hw->selected_queue];
    }
    return 0;
}

void vio_out16(uint16_t port, uint16_t v)
{
    struct fake_virtio_hw *hw = find_hw_by_port(port);
    if (!hw) return;
    uint16_t reg = port - hw->io_base;
    if (reg == 0x0E) { /* VIRTIO_LEGACY_QUEUE_SELECT */
        hw->selected_queue = v;
    } else if (reg == 0x0C) { /* VIRTIO_LEGACY_QUEUE_SIZE */
        if (hw->selected_queue < 2) hw->qsize[hw->selected_queue] = v;
    } else if (reg == 0x10) { /* VIRTIO_LEGACY_QUEUE_NOTIFY */
        if (v < 2) hw->q_notify[v]++;
    }
}

uint32_t vio_in32(uint16_t port)
{
    struct fake_virtio_hw *hw = find_hw_by_port(port);
    if (!hw) return 0xFFFFFFFF;
    uint16_t reg = port - hw->io_base;
    if (reg == 0x00) return hw->host_features; /* VIRTIO_LEGACY_HOST_FEATURES */
    if (reg == 0x08) {                         /* VIRTIO_LEGACY_QUEUE_PFN */
        if (hw->selected_queue < 2) return hw->q_pfn[hw->selected_queue];
    }
    return 0;
}

void vio_out32(uint16_t port, uint32_t v)
{
    struct fake_virtio_hw *hw = find_hw_by_port(port);
    if (!hw) return;
    uint16_t reg = port - hw->io_base;
    if (reg == 0x04) hw->guest_features = v; /* VIRTIO_LEGACY_GUEST_FEATURES */
    if (reg == 0x08) {                       /* VIRTIO_LEGACY_QUEUE_PFN */
        if (hw->selected_queue < 2) hw->q_pfn[hw->selected_queue] = v;
    }
}

/* ── Fixture Helpers ──────────────────────────────────────────────── */
struct fake_virtio_fixture {
    struct pci_device pdev;
    struct fake_virtio_hw *hw;
    int hw_index;
};

static void setup_virtio_fixture(struct fake_virtio_fixture *fix, int hw_index,
                                 uint16_t io_base, uint8_t slot, const uint8_t *mac)
{
    memset(fix, 0, sizeof(*fix));
    fix->hw_index = hw_index;
    fix->hw = &s_fake_hws[hw_index];
    memset(fix->hw, 0, sizeof(*fix->hw));

    fix->hw->io_base = io_base;
    fix->hw->host_features = (1ULL << 5) | (1ULL << 16); /* VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS */
    fix->hw->qsize[0] = 64;
    fix->hw->qsize[1] = 64;
    memcpy(fix->hw->mac, mac, 6);

    fix->pdev.dev.id = device_alloc_id();
    snprintf(fix->pdev.dev.name, sizeof(fix->pdev.dev.name), "pci-0000:00:%02x.0", slot);
    fix->pdev.bus = 0;
    fix->pdev.slot = slot;
    fix->pdev.fn = 0;
    fix->pdev.vendor = 0x1af4;
    fix->pdev.device = 0x1000;
    fix->pdev.class_code = (PCI_CLASS_NETWORK << 16) | (PCI_SUBCLASS_ETHERNET << 8);

    fix->pdev.bars[0].kind = PCI_BAR_IO;
    fix->pdev.bars[0].valid = true;
    fix->pdev.bars[0].address = io_base;
}

static void reset_test_environment(void)
{
    pci_core_reset_for_test();
    for (int g = 0; g < MAX_GSI; g++) {
        irq_table[g].handler = NULL;
        irq_table[g].controller = NULL;
        irq_table[g].parameter = 0;
    }
    fake_net_runtime_reset();

    memset(s_fake_hws, 0, sizeof(s_fake_hws));
    memset(s_config_spaces, 0, sizeof(s_config_spaces));
    fake_modern_device_io_writes = 0;
    fake_other_instance_queue_mutations = 0;
    fake_alloc_pages_count = 0;
    fake_free_pages_count = 0;
    fake_alloc_4k_count = 0;
    fake_free_4k_count = 0;
    fake_free_pages_count_mismatch = 0;

    memset(s_mock_page_in_use, 0, sizeof(s_mock_page_in_use));
    memset(s_mock_page_count, 0, sizeof(s_mock_page_count));
    memset(s_mock_page_pa, 0, sizeof(s_mock_page_pa));
    memset(s_mock_4k_in_use, 0, sizeof(s_mock_4k_in_use));
    memset(s_mock_4k_pa, 0, sizeof(s_mock_4k_pa));
    fake_pa_reset();

    s_inject_alloc_pages_fail = false;
    s_inject_alloc_4k_fail_after = -1;
    s_inject_net_register_fail = false;
    s_inject_alloc_pages_pa = 0;
    s_inject_pci_command_write_fail = false;
    s_inject_pci_master_stuck = false;
    s_inject_pci_decode_write_fail = false;
    s_inject_pbuf_take_fail = false;
    s_order_len = 0;
    fake_vfs_bootstrap_active = true;
    virtio_net_test_on_boot_cpu = true;
    fake_remove_during_rx = NULL;
    fake_remove_during_rx_calls = 0;
}

/* Attach a fake netif so that the RX hand-off reaches the stack. */
static void attach_stack(struct virtio_net_instance *inst)
{
    static struct netif fake_adapter;
    memset(&fake_adapter, 0, sizeof(fake_adapter));
    inst->ndev->adapter = &fake_adapter;
}

/* ── Test 1: test_success_remove_one_of_two ────────────────────────── */
static void test_success_remove_one_of_two(void)
{
    TEST_CASE("virtio-net: removing one instance preserves other instance and queues");
    reset_test_environment();

    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x01};
    uint8_t mac2[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x02};

    struct fake_virtio_fixture fix1, fix2;
    setup_virtio_fixture(&fix1, 0, 0xC000, 1, mac1);
    setup_virtio_fixture(&fix2, 1, 0xD000, 2, mac2);

    int rc = virtio_net_probe(&fix1.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_eq(0, rc);
    assert_true(fix1.pdev.driver_data != NULL);

    rc = virtio_net_probe(&fix2.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_eq(0, rc);
    assert_true(fix2.pdev.driver_data != NULL);

    struct virtio_net_instance *inst1 = (struct virtio_net_instance *)fix1.pdev.driver_data;
    struct virtio_net_instance *inst2 = (struct virtio_net_instance *)fix2.pdev.driver_data;

    uint32_t gsi1 = inst1->gsi;
    uint32_t gsi2 = inst2->gsi;
    assert_true(gsi1 != gsi2);
    assert_true(irq_table[gsi1].handler != NULL);
    assert_true(irq_table[gsi2].handler != NULL);

    uint32_t free_pages_before = fake_free_pages_count;
    uint32_t free_4k_before = fake_free_4k_count;

    /* Remove instance 1 */
    virtio_net_remove(&fix1.pdev);

    assert_eq(NULL, fix1.pdev.driver_data);
    assert_eq(NULL, irq_table[gsi1].handler);
    assert_true(fake_free_pages_count > free_pages_before);
    assert_true(fake_free_4k_count > free_4k_before);
    /* The 2 MiB regions are given back with the count they took. */
    assert_eq(0, fake_free_pages_count_mismatch);

    /* Verify instance 2 is completely intact and operational */
    assert_true(fix2.pdev.driver_data == inst2);
    assert_true(irq_table[gsi2].handler != NULL);
    assert_true(inst2->ndev != NULL);

    /* Test transmit on instance 2 */
    struct pbuf *tx_pbuf = fake_pbuf_alloc(64);
    assert_true(tx_pbuf != NULL);
    rc = inst2->ndev->ops->xmit(inst2->ndev, tx_pbuf);
    assert_eq(0, rc);
    free(tx_pbuf);

    virtio_net_remove(&fix2.pdev);
    assert_eq(NULL, fix2.pdev.driver_data);
}

/* ── Test 2: test_two_virtio_instances ────────────────────────────── */
static void test_two_virtio_instances(void)
{
    TEST_CASE("virtio-net: two instances operate without queue cross-mutation");
    reset_test_environment();

    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x11};
    uint8_t mac2[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x22};

    struct fake_virtio_fixture fix1, fix2;
    setup_virtio_fixture(&fix1, 0, 0xC000, 1, mac1);
    setup_virtio_fixture(&fix2, 1, 0xD000, 2, mac2);

    assert_eq(0, virtio_net_probe(&fix1.pdev, &virtio_net_pci_driver.id_table[0]));
    assert_eq(0, virtio_net_probe(&fix2.pdev, &virtio_net_pci_driver.id_table[0]));

    struct virtio_net_instance *inst1 = (struct virtio_net_instance *)fix1.pdev.driver_data;
    struct virtio_net_instance *inst2 = (struct virtio_net_instance *)fix2.pdev.driver_data;
    struct virtio_net_core *core1 = &inst1->core;
    struct virtio_net_core *core2 = &inst2->core;

    assert_true(inst1->io_base != inst2->io_base);
    assert_true(core1->rx.desc != core2->rx.desc);
    assert_true(core1->tx.desc != core2->tx.desc);
    /* The published object exposes the real core. */
    assert_true(inst1->ndev->priv == core1);

    /* Take snapshot of inst2 */
    uint16_t snap_rx_avail = core2->rx.avail->idx;
    uint16_t snap_rx_used = core2->rx_last_used_idx;
    uint16_t snap_tx_avail = core2->tx.avail->idx;
    uint16_t snap_tx_used = core2->tx_last_used_idx;

    /* Operate heavily on inst1: transmit 5 packets */
    for (int i = 0; i < 5; i++) {
        struct pbuf *p = fake_pbuf_alloc(128);
        assert_true(p != NULL);
        assert_eq(0, inst1->ndev->ops->xmit(inst1->ndev, p));
        free(p);
    }

    /* Simulate an RX packet arrival on inst1 */
    uint16_t di = core1->rx.avail->ring[0];
    uint8_t *buf = core1->rx_buf_va[di];
    memset(buf, 0, 10 + 64);
    core1->rx.used->elem[0].id = di;
    core1->rx.used->elem[0].len = 10 + 64;
    core1->rx.used->idx = 1;
    attach_stack(inst1);

    unsigned polled = inst1->ndev->ops->poll_rx(inst1->ndev, 64);
    assert_eq(1, polled);

    /* Verify inst2 was not mutated */
    if (core2->rx.avail->idx != snap_rx_avail ||
        core2->rx_last_used_idx != snap_rx_used ||
        core2->tx.avail->idx != snap_tx_avail ||
        core2->tx_last_used_idx != snap_tx_used) {
        fake_other_instance_queue_mutations++;
    }

    assert_eq(0, fake_other_instance_queue_mutations);

    virtio_net_remove(&fix1.pdev);
    virtio_net_remove(&fix2.pdev);
}

/* ── Test 3: test_transport_validation ────────────────────────────── */
static void test_transport_validation(void)
{
    TEST_CASE("virtio-net: modern devices and non-I/O BARs rejected without I/O writes");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x33};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    fix.hw->is_modern_or_invalid = true;

    /* 1. Modern device ID (0x1041) */
    fix.pdev.device = 0x1041;
    int rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(0, fake_modern_device_io_writes);
    assert_eq(NULL, fix.pdev.driver_data);

    /* 2. Device 0x1000 but BAR0 is MMIO32 */
    fix.pdev.device = 0x1000;
    fix.pdev.bars[0].kind = PCI_BAR_MMIO32;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(0, fake_modern_device_io_writes);
    assert_eq(NULL, fix.pdev.driver_data);

    /* 3. Device 0x1000 but BAR0 is MMIO64 */
    fix.pdev.bars[0].kind = PCI_BAR_MMIO64;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(0, fake_modern_device_io_writes);
    assert_eq(NULL, fix.pdev.driver_data);

    /* 4. Device 0x1000 but BAR0 is invalid */
    fix.pdev.bars[0].kind = PCI_BAR_IO;
    fix.pdev.bars[0].valid = false;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(0, fake_modern_device_io_writes);
    assert_eq(NULL, fix.pdev.driver_data);
}

/* ── Test 4: test_intx_conflict_poll ──────────────────────────────── */
static bool s_dummy_irq_fired = false;
static void dummy_irq_handler(uint64_t nr, uint64_t param, pt_regs_t *regs)
{
    (void)nr; (void)param; (void)regs;
    s_dummy_irq_fired = true;
}

static void test_intx_conflict_poll(void)
{
    TEST_CASE("virtio-net: GSI conflict falls back to NIC_POLL without stealing IRQ");
    reset_test_environment();
    s_dummy_irq_fired = false;

    /* Pre-register GSI 11 with another dummy driver */
    int irq_rc = register_irq(11, NULL, dummy_irq_handler, 0x1234, IRQF_TRIGGER_LEVEL, "dummy-dev");
    assert_eq(1, irq_rc);

    /* Setup virtio device on slot 1 (route_gsi maps slot 1 -> GSI 11) */
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x44};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    int rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_eq(0, rc);
    assert_true(fix.pdev.driver_data != NULL);

    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;
    /* The REAL mode is NIC_POLL ... */
    assert_eq(NIC_POLL, inst->irq_mode);
    assert_eq(NIC_POLL, core->irq_mode);
    assert_eq(false, inst->irq_owned);
    /* ... while the published object keeps the historical PCI value so
     * that /proc/netstat does not change. */
    assert_eq(NIC_MSIX, inst->ndev->irq_mode);

    /* Verify GSI 11 is STILL owned by dummy driver and not overwritten */
    assert_true(irq_table[11].handler == dummy_irq_handler);

    /* Trigger dummy IRQ */
    irq_table[11].handler(11, irq_table[11].parameter, NULL);
    assert_true(s_dummy_irq_fired);

    /* Both devices can operate: virtio transmits and polls successfully */
    struct pbuf *p = fake_pbuf_alloc(64);
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    free(p);

    /* Simulate RX and poll */
    attach_stack(inst);

    uint16_t di = core->rx.avail->ring[0];
    uint8_t *buf = core->rx_buf_va[di];
    memset(buf, 0, 10 + 64);
    core->rx.used->elem[0].id = di;
    core->rx.used->elem[0].len = 10 + 64;
    core->rx.used->idx = 1;

    unsigned n = inst->ndev->ops->poll_rx(inst->ndev, 64);
    assert_eq(1, n);

    /* Removing virtio instance does NOT unregister GSI 11 */
    virtio_net_remove(&fix.pdev);
    assert_true(irq_table[11].handler == dummy_irq_handler);

    unregister_irq(11);
    assert_eq(NULL, irq_table[11].handler);
}

/* ── Test 5: test_queue_feature_failure ───────────────────────────── */
static void test_queue_feature_failure(void)
{
    TEST_CASE("virtio-net: feature/queue/net failure unwinds cleanly");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x55};
    struct fake_virtio_fixture fix;

    /* 1. Host features lacks MAC */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    fix.hw->host_features = 0; /* no MAC */
    int rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);

    /* 2. Device rejects FEATURES_OK */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    fix.hw->reject_features = true;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);

    /* 3. alloc_pages fails during queue initialization */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_alloc_pages_fail = true;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);
    s_inject_alloc_pages_fail = false;

    /* 4. alloc_4k_page fails during RX buffer allocation */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_alloc_4k_fail_after = 5; /* fail after 5 pages */
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);
    s_inject_alloc_4k_fail_after = -1;

    /* 5. net_device_register fails */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_net_register_fail = true;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);
    assert_eq(NULL, irq_table[11].handler);
    s_inject_net_register_fail = false;
}

/* ── Test 6: test_reset_unconfirmed_quarantines ───────────────────── */
static void test_reset_unconfirmed_quarantines(void)
{
    TEST_CASE("virtio-net: unconfirmed reset quarantines device DMA pages");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x66};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    assert_true(inst != NULL);
    uint32_t gsi = inst->gsi;

    /* Invalidate reset confirmation: status stays non-zero */
    fix.hw->reset_unconfirmed = true;

    uint32_t free_pages_before = fake_free_pages_count;
    uint32_t free_4k_before = fake_free_4k_count;

    /* Remove device */
    virtio_net_remove(&fix.pdev);

    /* Device must be quarantined, and DMA pages NOT freed */
    assert_true(fix.pdev.dev.quarantined);
    assert_eq(free_pages_before, fake_free_pages_count);
    assert_eq(free_4k_before, fake_free_4k_count);

    /* The interrupt callback is KEPT: a device that did not settle may
     * still raise interrupts, so the owner, the handler and its
     * parameter survive. */
    assert_true(irq_table[gsi].handler != NULL);
    assert_true((struct virtio_net_instance *)(uintptr_t)irq_table[gsi].parameter == inst);

    /* The BAR0 decode stays enabled for the read-to-clear. */
    uint32_t cmd = 0;
    assert_eq(0, pci_config_read32(&fix.pdev, 0x04, &cmd));
    assert_true((cmd & 1u) != 0u);

    /* A queue interrupt that arrives now is acknowledged but does not
     * wake the stack: the data plane gate is closed. */
    fix.hw->isr = VIRTIO_ISR_QUEUE_INTR;
    fake_sys_mbox_wake_count = 0;
    irq_table[gsi].handler(0x30, (uint64_t)(uintptr_t)inst, NULL);
    assert_eq(0, fix.hw->isr);          /* the ISR was read to clear */
    assert_eq(0, fake_sys_mbox_wake_count); /* but nobody was woken */
}

/* ── Test 7: test_budget_and_ownership ────────────────────────────── */
static void test_budget_and_ownership(void)
{
    TEST_CASE("virtio-net: poll_rx respects 64-packet budget and pbuf ownership");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x77};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;
    attach_stack(inst);

    /* Simulate 64 completed RX packets in used ring */
    for (int i = 0; i < 64; i++) {
        uint32_t di = i;
        uint8_t *buf = core->rx_buf_va[di];
        memset(buf, 0, 10 + 64);
        core->rx.used->elem[i].id = di;
        core->rx.used->elem[i].len = 10 + 64;
    }
    core->rx.used->idx = 64;

    /* Budget requested: 30 (the local batch holds 16, so the poll runs
     * two batches) */
    fake_ethernet_input_calls = 0;
    unsigned n = inst->ndev->ops->poll_rx(inst->ndev, 30);
    assert_eq(30, n);
    assert_eq(30, fake_ethernet_input_calls);

    /* Budget requested: 100 (must be clamped to <= 64, here 34 remain) */
    fake_ethernet_input_calls = 0;
    n = inst->ndev->ops->poll_rx(inst->ndev, 100);
    assert_eq(34, n);
    assert_eq(34, fake_ethernet_input_calls);

    /* Verify pbuf ownership when net_receive fails (adapter set to NULL) */
    inst->ndev->adapter = NULL;
    int pbuf_free_before = fake_pbuf_free_calls;

    uint32_t di = core->rx.avail->ring[0];
    uint8_t *buf = core->rx_buf_va[di];
    memset(buf, 0, 10 + 64);
    uint16_t uidx = core->rx.used->idx;
    core->rx.used->elem[uidx % core->rx.size].id = di;
    core->rx.used->elem[uidx % core->rx.size].len = 10 + 64;
    core->rx.used->idx = uidx + 1;

    n = inst->ndev->ops->poll_rx(inst->ndev, 10);
    assert_eq(1, n);
    assert_true(fake_pbuf_free_calls > pbuf_free_before);

    virtio_net_remove(&fix.pdev);
}

/* ── Test 8: test_handler_ack_wake_without_ring_consumption ────────── */
static void test_handler_ack_wake_without_ring_consumption(void)
{
    TEST_CASE("virtio-net: IRQ handler only acks/wakes, never consumes the ring");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x88};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;
    assert_true(inst != NULL);
    attach_stack(inst);

    /* Stage an RX packet in the used ring */
    uint32_t di = 0;
    uint8_t *buf = core->rx_buf_va[di];
    memset(buf, 0xAB, 10 + 64);
    core->rx.used->elem[0].id = di;
    core->rx.used->elem[0].len = 10 + 64;
    core->rx.used->idx = 1;

    /* Set ISR to indicate queue interrupt */
    fix.hw->isr = VIRTIO_ISR_QUEUE_INTR;
    fake_sys_mbox_wake_count = 0;

    /* Fire interrupt handler */
    assert_true(irq_table[inst->gsi].handler != NULL);
    irq_table[inst->gsi].handler(0x30, (uint64_t)(uintptr_t)inst, NULL);

    /* Verify handler acknowledged ISR and called sys_mbox_wake, but DID NOT consume RX ring */
    assert_eq(1, fake_sys_mbox_wake_count);
    assert_eq(0, fix.hw->isr);
    assert_eq(0, core->rx_last_used_idx);
    /* PCI keeps the diagnostic counter at zero. */
    assert_eq(0, inst->ndev->ops->get_irq_count(inst->ndev));

    /* Now invoke poll_rx in thread context: consumes descriptor and replenishes */
    uint16_t notify_before = fix.hw->q_notify[VIRTIO_NET_RX_QUEUE];
    unsigned consumed = inst->ndev->ops->poll_rx(inst->ndev, 64);
    assert_eq(1, consumed);
    assert_eq(1, core->rx_last_used_idx);
    assert_true(fix.hw->q_notify[VIRTIO_NET_RX_QUEUE] > notify_before);

    /* Verify TX completion reclamation under virtio_instance_xmit */
    struct pbuf fake_p;
    memset(&fake_p, 0, sizeof(fake_p));
    char payload[32] = "hello";
    fake_p.payload = payload;
    fake_p.len = 5;
    fake_p.tot_len = 5;

    /* Transmit a packet */
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, &fake_p));
    assert_eq(0, core->tx_last_used_idx);
    assert_eq(1, core->tx_inflight);
    assert_eq(1, core->tx.avail->idx);

    /* Simulate device completing the TX descriptor */
    core->tx.used->elem[0].id = 0;
    core->tx.used->elem[0].len = 0;
    core->tx.used->idx = 1;

    /* Next transmit should reclaim completed TX descriptors before enqueue */
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, &fake_p));
    assert_eq(1, core->tx_last_used_idx);
    assert_eq(1, core->tx_inflight);   /* the reclaimed frame, plus the new one */
    assert_eq(2, core->tx.avail->idx);

    virtio_net_remove(&fix.pdev);
}

/* ── Test 9: test_pci_depth256_layout ─────────────────────────────── */
static void test_pci_depth256_layout(void)
{
    TEST_CASE("virtio-net: depth 256 covers 10244 bytes and publishes the fake PFN");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x01};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    fix.hw->qsize[0] = 256;
    fix.hw->qsize[1] = 256;

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;

    assert_eq(256, core->rx.size);
    assert_eq(256, core->tx.size);

    /* The used ring starts on the next 4 KiB boundary of the shared
     * region: 16 * 256 + 4 + 2 * 256 == 4612 -> 8192. */
    uint8_t *desc = (uint8_t *)core->rx.desc;
    uint8_t *used = (uint8_t *)core->rx.used;
    assert_eq((uint32_t)8192, (uint32_t)(used - desc));
    /* The region ends after used_offset + 4 + 8 * qsize. */
    assert_eq((uint32_t)10244, (uint32_t)(used - desc) + 4u + 8u * 256u);

    /* The published PFN is the frame number of the fake PA. */
    assert_eq((uint32_t)(inst->rx_phys >> 12), fix.hw->q_pfn[VIRTIO_NET_RX_QUEUE]);
    assert_eq((uint32_t)(inst->tx_phys >> 12), fix.hw->q_pfn[VIRTIO_NET_TX_QUEUE]);
    /* The fake PA is 4 KiB aligned and is NOT the host VA. */
    assert_eq((uint64_t)0, inst->rx_phys & 0xFFFULL);
    assert_true((uint64_t)(uintptr_t)core->rx.desc != inst->rx_phys);

    virtio_net_remove(&fix.pdev);
    /* The 2 MiB regions are released with the count they took. */
    assert_eq(0, fake_free_pages_count_mismatch);
}

/* ── Test 10: test_pci_unrepresentable_pa_rejected ────────────────── */
static void test_pci_unrepresentable_pa_rejected(void)
{
    TEST_CASE("virtio-net: an unrepresentable or unaligned frame number is never published");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x02};
    struct fake_virtio_fixture fix;

    /* A physical address whose frame number does not fit in 32 bits. */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_alloc_pages_pa = (UINT64_C(1) << 44);
    int rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);
    assert_eq((uint32_t)0, fix.hw->q_pfn[VIRTIO_NET_RX_QUEUE]);
    assert_eq((uint32_t)0, fix.hw->q_pfn[VIRTIO_NET_TX_QUEUE]);

    /* A physical address that is not 4 KiB aligned. */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_alloc_pages_pa = VIRTIO_FAKE_PA_BASE + 1ULL;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    assert_true(rc != 0);
    assert_eq(NULL, fix.pdev.driver_data);
    assert_eq((uint32_t)0, fix.hw->q_pfn[VIRTIO_NET_RX_QUEUE]);
    assert_eq((uint32_t)0, fix.hw->q_pfn[VIRTIO_NET_TX_QUEUE]);

    s_inject_alloc_pages_pa = 0;
}

/* ── Test 11: test_tx_wrap_and_ownership ──────────────────────────── */
static void test_tx_wrap_and_ownership(void)
{
    TEST_CASE("virtio-net: TX completion wraps the 16-bit cursor and reclaims by id");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x03};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;

    struct pbuf *p = fake_pbuf_alloc(64);
    assert_true(p != NULL);

    /* Two frames in flight. */
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    assert_eq(2, core->tx_inflight);
    assert_eq(2, core->tx.avail->idx);

    uint32_t free_before = fake_free_4k_count;

    /* The device completes them out of order across the 16-bit wrap:
     * used index 65535 then 0 leaves the cursor at 1 again. */
    uint16_t qsize = core->tx.size;
    volatile struct vring_used *used = core->tx.used;
    used->elem[(uint16_t)(65535u % qsize)].id = 1;   /* the second frame */
    used->elem[(uint16_t)(65535u % qsize)].len = 0;
    used->elem[0].id = 0;                             /* the first frame */
    used->elem[0].len = 0;
    used->idx = 1;
    core->tx_last_used_idx = 65535;

    /* The next transmit reclaims first: exactly the two owned pages. */
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    assert_eq(2, fake_free_4k_count - free_before);
    assert_eq(1, core->tx_inflight);       /* the two pages went, one new frame */
    assert_eq(1, core->tx_last_used_idx);   /* 65535 + 2 wrapped to 1 */

    /* The 16-bit available index wraps as well. */
    core->tx.avail->idx = 65535;
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    assert_eq((uint16_t)0, core->tx.avail->idx);

    /* Fill the ring: one slot stays reserved, the next submit fails. */
    uint32_t capacity = (uint32_t)(core->tx.size - 1);
    uint32_t before_inflight = core->tx_inflight;
    uint32_t submitted = 0;
    for (int i = 0; i < 200; i++) {
        int rc = inst->ndev->ops->xmit(inst->ndev, p);
        if (rc == -ENOMEM)
            break;
        assert_eq(0, rc);
        submitted++;
    }
    assert_eq(capacity - before_inflight, submitted);
    assert_eq(capacity, core->tx_inflight);
    assert_eq(-ENOMEM, inst->ndev->ops->xmit(inst->ndev, p));

    free(p);
    virtio_net_remove(&fix.pdev);
}

/* ── Test 11b: test_tx_page_capacity_and_short_copy ──────────────── */
static void test_tx_page_capacity_and_short_copy(void)
{
    TEST_CASE("virtio-net: the TX page capacity and a short copy keep the queue untouched");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x0A};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;

    /* A DMA total of 4087 bytes (the 10 byte header plus a 4077 byte
     * payload) still fits one 4 KiB page. */
    struct pbuf *big = fake_pbuf_alloc(4077);
    assert_true(big != NULL);
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, big));
    assert_eq(1, core->tx_inflight);
    assert_eq((uint32_t)(10 + 4077), core->tx.desc[0].len);
    free(big);

    /* One byte more does not fit and is refused before a page is taken. */
    uint32_t alloc_before = fake_alloc_4k_count;
    struct pbuf *too_big = fake_pbuf_alloc(4087);
    assert_true(too_big != NULL);
    assert_eq(-EMSGSIZE, inst->ndev->ops->xmit(inst->ndev, too_big));
    assert_eq(alloc_before, fake_alloc_4k_count);
    free(too_big);

    /* A frame spread over two pbuf nodes is copied across the chain. */
    struct pbuf head;
    struct pbuf tail;
    memset(&head, 0, sizeof(head));
    memset(&tail, 0, sizeof(tail));
    char head_bytes[16] = "0123456789abcdef";
    char tail_bytes[16] = "fedcba9876543210";
    head.payload = head_bytes;
    head.len = 16;
    head.tot_len = 32;
    head.next = &tail;
    tail.payload = tail_bytes;
    tail.len = 16;
    tail.tot_len = 16;
    tail.next = NULL;

    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, &head));
    assert_eq(2, core->tx_inflight);
    assert_eq((uint32_t)(10 + 32), core->tx.desc[1].len);

    /* A short copy releases the unpublished page and leaves the avail
     * ring and the doorbell untouched. */
    uint16_t avail_before = core->tx.avail->idx;
    uint16_t notify_before = fix.hw->q_notify[VIRTIO_NET_TX_QUEUE];
    uint32_t free_4k_before = fake_free_4k_count;

    head.tot_len = 64;      /* the chain only carries 32 bytes */
    assert_eq(-EIO, inst->ndev->ops->xmit(inst->ndev, &head));
    assert_eq(avail_before, core->tx.avail->idx);
    assert_eq(notify_before, fix.hw->q_notify[VIRTIO_NET_TX_QUEUE]);
    assert_eq(1, fake_free_4k_count - free_4k_before);
    assert_eq(2, core->tx_inflight);   /* only the two accepted frames */

    virtio_net_remove(&fix.pdev);
}

/* ── Test 12: test_tx_fault_on_unowned_completion ─────────────────── */
static void test_tx_fault_on_unowned_completion(void)
{
    TEST_CASE("virtio-net: an unowned TX completion or too many completions faults the queue");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x04};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;

    struct pbuf *p = fake_pbuf_alloc(64);
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    assert_eq(1, core->tx_inflight);

    /* More completions than submissions: the queue faults. */
    core->tx.used->idx = (uint16_t)(core->tx_last_used_idx + core->tx_inflight + 1);
    int rc = inst->ndev->ops->xmit(inst->ndev, p);
    assert_eq(-EIO, rc);
    /* The fault is sticky: no further frame is published. */
    assert_eq(-EIO, inst->ndev->ops->xmit(inst->ndev, p));

    free(p);
    virtio_net_remove(&fix.pdev);

    /* A completion without an owner faults the queue as well. */
    reset_test_environment();
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    core = &inst->core;
    p = fake_pbuf_alloc(64);
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    core->tx.used->elem[0].id = 42;      /* nobody owns this descriptor */
    core->tx.used->elem[0].len = 0;
    core->tx.used->idx = 1;
    rc = inst->ndev->ops->xmit(inst->ndev, p);
    assert_eq(-EIO, rc);
    free(p);
    virtio_net_remove(&fix.pdev);
}

/* ── Test 13: test_rx_wrap_and_pbuf_ownership ────────────────────── */
static void test_rx_wrap_and_pbuf_ownership(void)
{
    TEST_CASE("virtio-net: RX wraps the 16-bit cursor and owns the pbuf exactly once");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x05};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;
    attach_stack(inst);

    uint16_t qsize = core->rx.size;

    /* Start the cursor at 65535 so the first completion wraps. */
    core->rx_last_used_idx = 65535;

    /* frame 1: payload 1 (valid), frame 2: payload 0 (dropped),
     * frame 3: payload 1600 (dropped), frame 4: payload 1599 (valid) */
    uint8_t *b0 = core->rx_buf_va[0];
    uint8_t *b1 = core->rx_buf_va[1];
    uint8_t *b2 = core->rx_buf_va[2];
    uint8_t *b3 = core->rx_buf_va[3];
    memset(b0, 0, 10 + 1);
    memset(b1, 0, 10);
    memset(b2, 0, 10 + 1600);
    memset(b3, 0, 10 + 1599);

    core->rx.used->elem[(uint16_t)(65535u % qsize)].id = 0;
    core->rx.used->elem[(uint16_t)(65535u % qsize)].len = 10 + 1;
    core->rx.used->elem[0].id = 1;
    core->rx.used->elem[0].len = 10;
    core->rx.used->elem[1].id = 2;
    core->rx.used->elem[1].len = 10 + 1600;
    core->rx.used->elem[2].id = 3;
    core->rx.used->elem[2].len = 10 + 1599;
    core->rx.used->idx = 3;

    fake_ethernet_input_calls = 0;
    unsigned n = inst->ndev->ops->poll_rx(inst->ndev, 64);
    /* The PCI profile returns the consumed count, not the delivered
     * one. */
    assert_eq(4, n);
    assert_eq(2, fake_ethernet_input_calls);

    /* A frame the stack refuses is released exactly once. */
    inst->ndev->adapter = NULL;
    int free_before = fake_pbuf_free_calls;
    uint16_t uidx = core->rx.used->idx;
    core->rx.used->elem[uidx % qsize].id = 4;
    core->rx.used->elem[uidx % qsize].len = 10 + 32;
    core->rx.used->idx = (uint16_t)(uidx + 1);
    memset(core->rx_buf_va[4], 0, 10 + 32);
    n = inst->ndev->ops->poll_rx(inst->ndev, 64);
    assert_eq(1, n);
    assert_eq(1, fake_pbuf_free_calls - free_before);

    /* A frame whose copy into the pbuf fails is dropped and its pbuf is
     * released exactly once. */
    attach_stack(inst);
    s_inject_pbuf_take_fail = true;
    free_before = fake_pbuf_free_calls;
    uidx = core->rx.used->idx;
    core->rx.used->elem[uidx % qsize].id = 5;
    core->rx.used->elem[uidx % qsize].len = 10 + 32;
    core->rx.used->idx = (uint16_t)(uidx + 1);
    memset(core->rx_buf_va[5], 0, 10 + 32);
    n = inst->ndev->ops->poll_rx(inst->ndev, 64);
    s_inject_pbuf_take_fail = false;
    assert_eq(1, n);
    assert_eq(1, fake_pbuf_free_calls - free_before);

    virtio_net_remove(&fix.pdev);
}

/* ── Test 14: test_pci_cleanup_containment ────────────────────────── */
static void test_pci_cleanup_containment(void)
{
    TEST_CASE("virtio-net: a failed teardown isolates the device and keeps every resource");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x06};
    struct fake_virtio_fixture fix;

    /* 1. A plain failure keeps its own errno and releases everything. */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_alloc_pages_fail = true;
    int rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    s_inject_alloc_pages_fail = false;
    assert_eq(-ENOMEM, rc);
    assert_eq(NULL, fix.pdev.driver_data);
    assert_true(!fix.pdev.dev.quarantined);

    /* 2. An unconfirmed reset isolates the device: no page is freed and
     *    the callback survives. */
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    fix.hw->reset_unconfirmed = true;
    s_inject_net_register_fail = true;
    uint32_t free_pages_before = fake_free_pages_count;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    s_inject_net_register_fail = false;
    assert_eq(-EIO, rc);
    assert_true(fix.pdev.dev.quarantined);
    assert_true(fix.pdev.driver_data != NULL);
    assert_eq(free_pages_before, fake_free_pages_count);
    assert_true(irq_table[11].handler != NULL);

    /* 3. A confirmed reset with a bus master that stays on isolates the
     *    device as well. */
    reset_test_environment();
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_pci_master_stuck = true;
    s_inject_net_register_fail = true;
    free_pages_before = fake_free_pages_count;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    s_inject_net_register_fail = false;
    s_inject_pci_master_stuck = false;
    assert_eq(-EIO, rc);
    assert_true(fix.pdev.dev.quarantined);
    assert_true(fix.pdev.driver_data != NULL);
    assert_eq(free_pages_before, fake_free_pages_count);

    /* 4. DMA exposed with neither the reset nor the bus master
     *    confirmed is a boot fatal condition. */
    reset_test_environment();
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    fix.hw->reset_unconfirmed = true;
    s_inject_pci_master_stuck = true;
    s_inject_net_register_fail = true;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    s_inject_net_register_fail = false;
    s_inject_pci_master_stuck = false;
    assert_eq(DEVICE_UNSAFE, rc);
    assert_true(fix.pdev.dev.quarantined);

    /* 5. A configuration rollback that fails before any PFN was
     *    published isolates the device as well. */
    reset_test_environment();
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);
    s_inject_alloc_pages_fail = true;
    s_inject_pci_decode_write_fail = true;
    rc = virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]);
    s_inject_alloc_pages_fail = false;
    s_inject_pci_decode_write_fail = false;
    assert_eq(-EIO, rc);
    assert_true(fix.pdev.dev.quarantined);
    assert_true(fix.pdev.driver_data != NULL);

    /* 6. The reset precedes the configuration rollback. */
    int reset_at = order_next(EV_RESET, 0);
    int write_at = order_next(EV_CMD_WRITE, reset_at + 1);
    int read_at = order_next(EV_CMD_READ, write_at + 1);
    assert_true(reset_at >= 0);
    assert_true(write_at > reset_at);
    assert_true(read_at > write_at);
}

/* ── Test 15: test_pci_stop_context ──────────────────────────────── */
static void test_pci_stop_context(void)
{
    TEST_CASE("virtio-net: a remove during the stack hand-off keeps the object");
    reset_test_environment();

    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x07};
    uint8_t mac2[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x08};
    struct fake_virtio_fixture fix1, fix2;
    setup_virtio_fixture(&fix1, 0, 0xC000, 1, mac1);
    setup_virtio_fixture(&fix2, 1, 0xD000, 2, mac2);

    assert_eq(0, virtio_net_probe(&fix1.pdev, &virtio_net_pci_driver.id_table[0]));
    assert_eq(0, virtio_net_probe(&fix2.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst1 = (struct virtio_net_instance *)fix1.pdev.driver_data;
    struct virtio_net_instance *inst2 = (struct virtio_net_instance *)fix2.pdev.driver_data;
    struct virtio_net_core *core1 = &inst1->core;
    attach_stack(inst1);

    /* Stage a frame and remove the device while it is handed over. */
    uint16_t di = core1->rx.avail->ring[0];
    memset(core1->rx_buf_va[di], 0, 10 + 64);
    core1->rx.used->elem[0].id = di;
    core1->rx.used->elem[0].len = 10 + 64;
    core1->rx.used->idx = 1;

    fake_remove_during_rx = &fix1.pdev;
    unsigned n = inst1->ndev->ops->poll_rx(inst1->ndev, 64);
    assert_eq(1, fake_remove_during_rx_calls);
    assert_eq(1, n);

    /* The in-flight hand-off kept the object: the device is isolated and
     * the instance is retained. */
    assert_true(fix1.pdev.dev.quarantined);
    assert_true(fix1.pdev.driver_data != NULL);
    assert_true(core1->retired);

    /* The other card still works. */
    attach_stack(inst2);
    struct pbuf *p = fake_pbuf_alloc(64);
    assert_eq(0, inst2->ndev->ops->xmit(inst2->ndev, p));
    uint16_t di2 = inst2->core.rx.avail->ring[0];
    memset(inst2->core.rx_buf_va[di2], 0, 10 + 64);
    inst2->core.rx.used->elem[0].id = di2;
    inst2->core.rx.used->elem[0].len = 10 + 64;
    inst2->core.rx.used->idx = 1;
    assert_eq(1, inst2->ndev->ops->poll_rx(inst2->ndev, 64));
    free(p);

    virtio_net_remove(&fix2.pdev);
}

/* ── Test 16: test_pci_remove_retains_published_ndev ──────────────── */
static void test_pci_remove_retains_published_ndev(void)
{
    TEST_CASE("virtio-net: a runtime remove keeps the published object and the owner");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x09};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct net_device *ndev = inst->ndev;
    assert_true(ndev != NULL);

    /* A runtime reader keeps the pointer it already holds. */
    fake_vfs_bootstrap_active = false;
    virtio_net_remove(&fix.pdev);

    /* The object, the registry entry and the owner survive. */
    assert_true(fix.pdev.driver_data != NULL);
    assert_true(fix.pdev.dev.quarantined);
    assert_true(ndev->present == 1);
    assert_true(ndev->ops != NULL);

    /* The old pointer sees a stopped device. */
    struct pbuf *p = fake_pbuf_alloc(64);
    assert_true(ndev->ops->xmit(ndev, p) != 0);
    assert_eq(0, ndev->ops->poll_rx(ndev, 64));
    free(p);

    /* A boot-time unregister that fails keeps the object as well. */
    fake_vfs_bootstrap_active = true;
    ndev->present = 0;   /* the unregister refuses this object */
    virtio_net_remove(&fix.pdev);
    assert_true(fix.pdev.driver_data != NULL);
    assert_true(fix.pdev.dev.quarantined);
    assert_true(ndev->ops != NULL);

    /* Clean up: restore the object and take it back. */
    ndev->present = 1;
    virtio_net_remove(&fix.pdev);
    assert_eq(NULL, fix.pdev.driver_data);
}

/* ── Test 18: test_pci_ap_stop_context ────────────────────────────── */
static void test_pci_ap_stop_context(void)
{
    TEST_CASE("virtio-net: an AP stop on an IRQ owner changes nothing");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x0a};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;
    assert_true(inst != NULL);
    assert_true(inst->irq_owned);      /* the INTx fallback owns the line */
    attach_stack(inst);

    uint32_t free_4k_before = fake_free_4k_count;
    uint32_t free_pages_before = fake_free_pages_count;
    uint8_t  status_before = fix.hw->status;
    uint32_t gsi = inst->gsi;

    /* An AP caller may not tear down an instance that owns an IRQ. */
    virtio_net_test_on_boot_cpu = false;
    assert_eq(-EPERM, inst->ndev->ops->stop(inst->ndev));

    /* Nothing changed: the owner, the callback and the DMA all stay. */
    assert_true(inst->irq_owned);
    assert_true(core->ready);
    assert_true(irq_table[gsi].handler != NULL);
    assert_eq(status_before, fix.hw->status);
    assert_eq(free_4k_before, fake_free_4k_count);
    assert_eq(free_pages_before, fake_free_pages_count);

    /* The device is still usable from the AP. */
    struct pbuf *p = fake_pbuf_alloc(64);
    assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
    free(p);

    /* An MSI-X-owned instance is guarded the same way. */
    inst->irq_owned = false;
    inst->msix_owned = true;
    assert_eq(-EPERM, inst->ndev->ops->stop(inst->ndev));
    inst->msix_owned = false;
    inst->irq_owned = true;

    /* Back on the BSP the same call succeeds and core clears ready. */
    virtio_net_test_on_boot_cpu = true;
    assert_eq(0, inst->ndev->ops->stop(inst->ndev));
    assert_false(core->ready);

    virtio_net_remove(&fix.pdev);
}

/* ── Test 19: test_tx_reclaim_on_poll_rx ──────────────────────────── */
static void test_tx_reclaim_on_poll_rx(void)
{
    TEST_CASE("virtio-net: poll_rx reclaims completed TX pages without another xmit");
    reset_test_environment();

    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x35, 0x0b};
    struct fake_virtio_fixture fix;
    setup_virtio_fixture(&fix, 0, 0xC000, 1, mac);

    assert_eq(0, virtio_net_probe(&fix.pdev, &virtio_net_pci_driver.id_table[0]));
    struct virtio_net_instance *inst = (struct virtio_net_instance *)fix.pdev.driver_data;
    struct virtio_net_core *core = &inst->core;
    assert_true(inst != NULL);
    attach_stack(inst);

    uint16_t ids[3];
    for (unsigned i = 0u; i < 3u; i++) {
        struct pbuf *p = fake_pbuf_alloc(64);
        assert_true(p != NULL);
        assert_eq(0, inst->ndev->ops->xmit(inst->ndev, p));
        ids[i] = core->tx.avail->ring[(uint16_t)(core->tx.avail->idx - 1u) %
                                      core->tx.size];
        free(p);
    }
    assert_eq(3u, core->tx_inflight);

    uint32_t frees_before = fake_free_4k_count;
    for (unsigned i = 0u; i < 3u; i++) {
        uint16_t u = core->tx.used->idx;
        core->tx.used->elem[u % core->tx.size].id = ids[i];
        core->tx.used->elem[u % core->tx.size].len = 0;
        core->tx.used->idx = (uint16_t)(u + 1u);
    }

    /* No RX frames and no subsequent xmit(): poll_rx() still frees all 3 pages. */
    assert_eq(0, inst->ndev->ops->poll_rx(inst->ndev, 64));
    assert_eq(0u, core->tx_inflight);
    assert_eq(frees_before + 3u, fake_free_4k_count);

    virtio_net_remove(&fix.pdev);
}

/* ── Main Runner ─────────────────────────────────────────────────── */
int main(void)
{
    printf("\n=== virtio-net instance, polling and protocol core test suite ===\n");

    test_success_remove_one_of_two();
    test_two_virtio_instances();
    test_transport_validation();
    test_intx_conflict_poll();
    test_queue_feature_failure();
    test_reset_unconfirmed_quarantines();
    test_budget_and_ownership();
    test_handler_ack_wake_without_ring_consumption();
    test_pci_depth256_layout();
    test_pci_unrepresentable_pa_rejected();
    test_tx_wrap_and_ownership();
    test_tx_page_capacity_and_short_copy();
    test_tx_fault_on_unowned_completion();
    test_rx_wrap_and_pbuf_ownership();
    test_pci_cleanup_containment();
    test_pci_stop_context();
    test_pci_remove_retains_published_ndev();
    test_pci_ap_stop_context();
    test_tx_reclaim_on_poll_rx();

    TEST_RESULTS();
    if (__test_stats.failed == 0)
        printf("\nAll virtio-net tests passed successfully!\n\n");
    return __test_stats.failed ? 1 : 0;
}
