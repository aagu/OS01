/* @os01-test
 * id: test_virtio_pci_net
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: virtio-pci-net
 * scenarios: [net.virtio.pci_modern]
 */
#include "test_framework.h"
#include <arch/irq.h>
#include <arch/pci.h>
#include <arch/pci_msi.h>
#include <bus/pci/driver.h>
#include <bus/pci/msi.h>
#include <bus/pci/pci.h>
#include <bus/virtio/virtio_pci.h>
#include <driver/virtio_net_core.h>
#include <net/device.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern void pci_core_reset_for_test(void);
extern void device_core_reset_for_test(void);
extern const struct pci_driver virtio_net_modern_pci_driver;
const struct pci_driver *__pci_drivers_start[1] = { NULL };
extern const struct pci_driver *__pci_drivers_end[1] __attribute__((alias("__pci_drivers_start")));

/* ── Required stubs/counters for virtio_runtime.h / net_runtime.h ───── */
void *kmalloc(size_t sz) { return calloc(1, sz ? sz : 1); }
void kfree(void *p) { free(p); }
void *kzalloc(size_t sz) { return calloc(1, sz ? sz : 1); }

bool fake_vfs_bootstrap_active = true;
bool vfs_bootstrap_active(void) { return fake_vfs_bootstrap_active; }
bool virtio_net_test_on_boot_cpu = true;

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
unsigned fake_poll_budget = 0;
int fake_core_mailbox_msg_count = 0;
int fake_app_mailbox_msg_count = 0;
int fake_core_fetch_rx_sweeps = 0;
int fake_core_mailbox_lock_check = 0;
int fake_pci_drivers_count = 0;

uint32_t fake_free_pages_count = 0;
uint32_t fake_free_4k_count = 0;
uint32_t fake_alloc_pages_count = 0;
uint32_t fake_alloc_4k_count = 0;
uint32_t fake_modern_device_io_writes = 0;
uint32_t fake_other_instance_queue_mutations = 0;
uint32_t fake_sys_mbox_wake_count = 0;
uint32_t fake_free_pages_count_mismatch = 0;

bool s_inject_alloc_pages_fail = false;
int s_inject_alloc_4k_fail_after = -1;
bool s_inject_net_register_fail = false;
uint64_t s_inject_alloc_pages_pa = 0;
bool s_inject_pbuf_take_fail = false;

uint8_t *s_fake_pa_map = NULL;
uint64_t s_fake_pa_next = 0x100000ULL;
bool s_fake_pa_ready = false;

void sys_mbox_wake(void) { fake_sys_mbox_wake_count++; }

int net_lwip_init(void) { return 0; }
int net_lwip_attach(struct net_device *dev) { (void)dev; return 0; }
int net_lwip_detach(struct net_device *dev) { (void)dev; return 0; }
void net_lwip_receive(struct net_device *dev, struct pbuf *p)
{
    (void)dev;
    if (p) pbuf_free(p);
}

static void init_fake_pa_arena(void)
{
    if (!s_fake_pa_map) {
        s_fake_pa_map = (uint8_t *)calloc(1, VIRTIO_FAKE_PA_SPAN);
        assert_not_null(s_fake_pa_map);
    }
    s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
    s_fake_pa_ready = true;
}

uint64_t alloc_4k_page(void)
{
    if (!s_fake_pa_ready ||
        s_fake_pa_next < VIRTIO_FAKE_PA_BASE ||
        s_fake_pa_next - VIRTIO_FAKE_PA_BASE + 4096ULL > VIRTIO_FAKE_PA_SPAN) {
        return 0ULL;
    }
    uint64_t pa = s_fake_pa_next;
    s_fake_pa_next += 4096ULL;
    memset(s_fake_pa_map + (pa - VIRTIO_FAKE_PA_BASE), 0, 4096U);
    fake_alloc_4k_count++;
    return pa;
}

void free_4k_page(uint64_t phys)
{
    if (!phys) return;
    fake_free_4k_count++;
}

/* ── Mock Modern VirtIO PCI device + BAR4 MMIO ──────────────────────── */
#define MOCK_BAR4_SIZE 0x4000U
static uint32_t s_cfg[64];
static uint8_t s_bar4[MOCK_BAR4_SIZE];

static uint64_t s_dma_offset = 0x1000000000ULL;
static bool s_fail_dma_map = false;
static bool s_msix_supported = true;
static bool s_intx_supported = true;

/* Mock MSI-X & GSI tracking */
static uint32_t s_gsi_reg_calls = 0;
static uint32_t s_gsi_unreg_calls = 0;
static uint32_t s_last_gsi = 0;
static arch_gsi_handler_fn s_gsi_handler = NULL;
static void *s_gsi_ctx = NULL;
static pci_irq_handler_fn s_msix_handler = NULL;
static void *s_msix_ctx = NULL;

int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn handler,
                          void *ctx, const char *name)
{
    (void)name;
    if (!s_intx_supported) return -ENOTSUP;
    s_gsi_reg_calls++;
    s_last_gsi = gsi;
    s_gsi_handler = handler;
    s_gsi_ctx = ctx;
    return 0;
}

int arch_irq_unregister_gsi(uint32_t gsi)
{
    (void)gsi;
    s_gsi_unreg_calls++;
    s_gsi_handler = NULL;
    s_gsi_ctx = NULL;
    return 0;
}

static bool mock_msi_supported(const struct pci_device *pdev)
{
    (void)pdev;
    return s_msix_supported;
}

static int mock_msi_alloc(const struct pci_device *pdev, uint16_t count,
                          bool msix, struct pci_msi_vector *vecs)
{
    (void)pdev; (void)msix;
    if (!s_msix_supported) return -ENOTSUP;
    for (uint16_t i = 0; i < count; i++) {
        vecs[i].arch_irq = 80U + i;
        vecs[i].msg.address = 0x08020040ULL;
        vecs[i].msg.data = 80U + i;
    }
    return 0;
}

static void mock_msi_free(const struct pci_device *pdev,
                          struct pci_msi_vector *vecs, uint16_t count)
{
    (void)pdev; (void)vecs; (void)count;
}

static int mock_msi_bind(const struct pci_device *pdev,
                         struct pci_msi_vector *vec,
                         pci_irq_handler_fn handler, void *ctx, const char *name)
{
    (void)pdev; (void)vec; (void)name;
    s_msix_handler = handler;
    s_msix_ctx = ctx;
    return 0;
}

static int mock_msi_unbind(const struct pci_device *pdev, struct pci_msi_vector *vec)
{
    (void)pdev; (void)vec;
    s_msix_handler = NULL;
    s_msix_ctx = NULL;
    return 0;
}

static int mock_msi_map_table(const struct pci_device *pdev,
                              uint64_t table_phys, uint64_t length, void **out_virt)
{
    (void)pdev;
    if (table_phys >= 0x8000000000ULL &&
        table_phys + length <= 0x8000000000ULL + MOCK_BAR4_SIZE) {
        *out_virt = (void *)(s_bar4 + (table_phys - 0x8000000000ULL));
        return 0;
    }
    return -ENOENT;
}

static void mock_msi_unmap_table(const struct pci_device *pdev, void *virt, uint64_t length)
{
    (void)pdev; (void)virt; (void)length;
}

static const struct pci_msi_domain_ops s_mock_msi_ops = {
    .supported = mock_msi_supported,
    .alloc_vectors = mock_msi_alloc,
    .free_vectors = mock_msi_free,
    .bind_handler = mock_msi_bind,
    .unbind_handler = mock_msi_unbind,
    .map_msix_table = mock_msi_map_table,
    .unmap_msix_table = mock_msi_unmap_table,
};

const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)
{
    (void)pdev;
    return s_msix_supported ? &s_mock_msi_ops : NULL;
}

/* Mock PCI backend */
static int mock_pci_read32(uint16_t dom, uint8_t bus, uint8_t slot, uint8_t fn,
                           uint16_t off, uint32_t *out, enum pci_error_scope *scope)
{
    (void)dom; (void)scope;
    if (bus != 0 || slot != 1 || fn != 0 || off >= 256U || (off & 3U) != 0U) {
        *out = 0xFFFFFFFFU;
        return 0;
    }
    *out = s_cfg[off / 4U];
    return 0;
}

static int mock_pci_write32(uint16_t dom, uint8_t bus, uint8_t slot, uint8_t fn,
                            uint16_t off, uint32_t val, enum pci_error_scope *scope)
{
    (void)dom; (void)scope;
    if (bus != 0 || slot != 1 || fn != 0 || off >= 256U || (off & 3U) != 0U) {
        return 0;
    }
    if (off == 0x04U) {
        /* Preserve upper 16-bit Status (including CapList bit 20) */
        s_cfg[1] = (s_cfg[1] & 0xFFFF0000U) | (val & 0x0000FFFFU);
        return 0;
    }
    s_cfg[off / 4U] = val;
    return 0;
}

static int mock_pci_route_gsi(const struct pci_device *pdev, uint32_t *out)
{
    (void)pdev;
    if (!s_intx_supported) return -ENOTSUP;
    *out = 36U;
    return 0;
}

static int mock_pci_translate_resource(uint16_t dom, uint8_t space,
                                       uint64_t pci_addr, uint64_t size,
                                       uint64_t *out_cpu)
{
    (void)dom; (void)space; (void)size;
    *out_cpu = pci_addr;
    return 0;
}

static int mock_pci_translate_dma(uint16_t dom, uint64_t cpu_pa,
                                  uint64_t size, uint64_t *out_dma)
{
    (void)dom; (void)size;
    if (s_fail_dma_map) return -ERANGE;
    *out_dma = cpu_pa + s_dma_offset;
    return 0;
}

static int mock_pci_map_mmio(uint16_t dom, uint64_t cpu_phys, uint64_t len, void **out_virt)
{
    (void)dom;
    if (cpu_phys >= 0x8000000000ULL && cpu_phys + len <= 0x8000000000ULL + MOCK_BAR4_SIZE) {
        *out_virt = (void *)(s_bar4 + (cpu_phys - 0x8000000000ULL));
        return 0;
    }
    return -ENOENT;
}

static uint64_t mock_pci_prepared_bar_size(struct pci_bdf bdf, unsigned int idx, uint64_t raw)
{
    (void)bdf; (void)raw;
    return (idx == 4U) ? MOCK_BAR4_SIZE : 0ULL;
}

static struct pci_root s_mock_roots[1] = { { .domain = 0, .bus = 0 } };
static const struct pci_backend s_mock_backend = {
    .roots = s_mock_roots,
    .root_count = 1,
    .read32 = mock_pci_read32,
    .write32 = mock_pci_write32,
    .route_gsi = mock_pci_route_gsi,
    .max_config_offset = 252U,
    .translate_resource = mock_pci_translate_resource,
    .translate_dma = mock_pci_translate_dma,
    .map_mmio = mock_pci_map_mmio,
    .prepared_bar_size = mock_pci_prepared_bar_size,
};

const struct pci_backend *arch_pci_backend(void) { return &s_mock_backend; }

static void setup_mock_virtio_device(void)
{
    init_fake_pa_arena();
    memset(s_cfg, 0, sizeof(s_cfg));
    memset(s_bar4, 0, sizeof(s_bar4));
    s_dma_offset = 0x1000000000ULL;
    s_fail_dma_map = false;
    s_msix_supported = true;
    s_intx_supported = true;
    s_gsi_reg_calls = 0;
    s_gsi_unreg_calls = 0;
    s_gsi_handler = NULL;
    s_msix_handler = NULL;
    fake_free_4k_count = 0;
    fake_alloc_4k_count = 0;

    /* PCI Header: 0x1af4:0x1041, Status.CapList=1, Type 0, BAR4 = 0x80_00000000 (64-bit) */
    s_cfg[0x00U / 4U] = 0x10411AF4U;
    s_cfg[0x04U / 4U] = (1U << 20);
    s_cfg[0x08U / 4U] = 0x02000001U;
    s_cfg[0x20U / 4U] = 0x00000004U;
    s_cfg[0x24U / 4U] = 0x00000080U;
    s_cfg[0x34U / 4U] = 0x00000040U;
    s_cfg[0x3CU / 4U] = 0x00000100U;

    /* Cap 0x40: COMMON_CFG (type=1, bar=4, off=0x0000, len=0x100) -> next 0x50 */
    s_cfg[0x40U / 4U] = (1U << 24) | (16U << 16) | (0x50U << 8) | 0x09U;
    s_cfg[0x44U / 4U] = 4U;
    s_cfg[0x48U / 4U] = 0x0000U;
    s_cfg[0x4CU / 4U] = 0x0100U;

    /* Cap 0x50: NOTIFY_CFG (type=2, bar=4, off=0x1000, len=0x100, mult=4) -> next 0x64 */
    s_cfg[0x50U / 4U] = (2U << 24) | (20U << 16) | (0x64U << 8) | 0x09U;
    s_cfg[0x54U / 4U] = 4U;
    s_cfg[0x58U / 4U] = 0x1000U;
    s_cfg[0x5CU / 4U] = 0x0100U;
    s_cfg[0x60U / 4U] = 4U;

    /* Cap 0x64: ISR_CFG (type=3, bar=4, off=0x2000, len=0x10) -> next 0x74 */
    s_cfg[0x64U / 4U] = (3U << 24) | (16U << 16) | (0x74U << 8) | 0x09U;
    s_cfg[0x68U / 4U] = 4U;
    s_cfg[0x6CU / 4U] = 0x2000U;
    s_cfg[0x70U / 4U] = 0x0010U;

    /* Cap 0x74: DEVICE_CFG (type=4, bar=4, off=0x2100, len=0x20) -> next 0x84 */
    s_cfg[0x74U / 4U] = (4U << 24) | (16U << 16) | (0x84U << 8) | 0x09U;
    s_cfg[0x78U / 4U] = 4U;
    s_cfg[0x7CU / 4U] = 0x2100U;
    s_cfg[0x80U / 4U] = 0x0020U;

    /* Cap 0x84: MSI-X (id=0x11, table_size=2 (N-1=1), table BIR=4 off=0x3000, pba BIR=4 off=0x3800) */
    s_cfg[0x84U / 4U] = (1U << 16) | (0x00U << 8) | 0x11U;
    s_cfg[0x88U / 4U] = 0x00003004U;
    s_cfg[0x8CU / 4U] = 0x00003804U;

    *(uint32_t *)(s_bar4 + VIRTIO_PCI_COMMON_DF) = 0x00010021U;
    *(uint16_t *)(s_bar4 + VIRTIO_PCI_COMMON_NUMQ) = 2U;
    *(uint16_t *)(s_bar4 + VIRTIO_PCI_COMMON_Q_SIZE) = 16U;
    *(uint16_t *)(s_bar4 + VIRTIO_PCI_COMMON_Q_NOFF) = 0U;

    s_bar4[0x2100] = 0x52U; s_bar4[0x2101] = 0x54U; s_bar4[0x2102] = 0x00U;
    s_bar4[0x2103] = 0xAAU; s_bar4[0x2104] = 0xBBU; s_bar4[0x2105] = 0xCCU;
    *(uint16_t *)(s_bar4 + 0x2106) = 0x0001U;
}

static struct pci_device *make_test_pdev(void)
{
    device_core_reset_for_test();
    pci_core_reset_for_test();
    net_device_init();
    assert_eq(0, pci_bus_init());
    assert_eq(0, pci_enumerate());
    struct pci_device *pdev = pci_device_lookup(0U, 0U, 1U, 0U);
    assert_not_null(pdev);
    return pdev;
}

static const struct pci_driver *find_vnp_driver(void)
{
    return &virtio_net_modern_pci_driver;
}

TEST_FUNC(test_cap_parsing_errors)
{
    setup_mock_virtio_device();
    struct pci_device *pdev = make_test_pdev();
    struct virtio_pci_modern vp;

    /* Missing ISR cap -> -ENOENT */
    s_cfg[0x50U / 4U] = (2U << 24) | (20U << 16) | (0x00U << 8) | 0x09U;
    assert_eq(-ENOENT, virtio_pci_modern_init(&vp, pdev));

    /* Capability cycle -> -ELOOP */
    setup_mock_virtio_device();
    s_cfg[0x40U / 4U] = (1U << 24) | (16U << 16) | (0x40U << 8) | 0x09U;
    assert_eq(-ELOOP, virtio_pci_modern_init(&vp, pdev));
}

TEST_FUNC(test_msix_probe_dma_translation_and_xmit_fail_clean)
{
    setup_mock_virtio_device();
    struct pci_device *pdev = make_test_pdev();
    const struct pci_driver *drv = find_vnp_driver();
    assert_not_null(drv);

    assert_eq(0, drv->probe(pdev, drv->id_table));
    assert_not_null(pdev->driver_data);
    assert_not_null(s_msix_handler);

    uint64_t desc_dma = (uint64_t)(*(uint32_t *)(s_bar4 + VIRTIO_PCI_COMMON_Q_DESCLO)) |
                        ((uint64_t)(*(uint32_t *)(s_bar4 + VIRTIO_PCI_COMMON_Q_DESCHI)) << 32);
    assert_true(desc_dma >= s_dma_offset);

    struct net_device *ndev = net_device_get(0U);
    assert_not_null(ndev);
    assert_eq(NIC_MSIX, ndev->irq_mode);
    assert_eq(0xAAU, ndev->mac[3]);
    assert_eq(0xCCU, ndev->mac[5]);

    struct virtio_net_core *core = (struct virtio_net_core *)ndev->priv;
    assert_not_null(core);
    assert_eq(core->rx_buf_pa[0] + s_dma_offset, core->rx_buf_dma[0]);
    assert_eq(core->rx_buf_dma[0], core->rx.desc[0].addr);

    struct pbuf *p = pbuf_alloc(PBUF_RAW, 64, PBUF_POOL);
    assert_not_null(p);
    assert_eq(0, ndev->ops->xmit(ndev, p));
    assert_eq(1U, core->tx_inflight);
    assert_eq(core->tx_buf_pa[0] + s_dma_offset, core->tx.desc[0].addr);

    /* Verify core_xmit() DMA translation failure does NOT leak tx_busy / tx_inflight */
    s_fail_dma_map = true;
    uint32_t free_before = fake_free_4k_count;
    assert_eq(-EIO, ndev->ops->xmit(ndev, p));
    assert_eq(1U, core->tx_inflight);
    assert_false(core->tx_busy[1]);
    assert_eq(free_before + 1U, fake_free_4k_count);
    s_fail_dma_map = false;
    pbuf_free(p);

    drv->remove(pdev);
    assert_null(pdev->driver_data);
    assert_null(s_msix_handler);
}

TEST_FUNC(test_irq_fallback_intx_and_poll)
{
    /* Tier 2: MSI-X unsupported -> INTx */
    setup_mock_virtio_device();
    s_msix_supported = false;
    struct pci_device *pdev = make_test_pdev();
    const struct pci_driver *drv = find_vnp_driver();
    assert_not_null(drv);

    assert_eq(0, drv->probe(pdev, drv->id_table));
    struct net_device *ndev = net_device_get(0U);
    assert_not_null(ndev);
    assert_eq(NIC_INTX, ndev->irq_mode);
    assert_eq(1U, s_gsi_reg_calls);
    assert_eq(36U, s_last_gsi);

    s_bar4[0x2000] = 1U;
    s_gsi_handler(36U, s_gsi_ctx, NULL);
    assert_eq(1ULL, ndev->ops->get_irq_count(ndev));

    drv->remove(pdev);
    assert_eq(1U, s_gsi_unreg_calls);

    /* Tier 3: both MSI-X and INTx unsupported -> Poll */
    setup_mock_virtio_device();
    s_msix_supported = false;
    s_intx_supported = false;
    pdev = make_test_pdev();
    assert_eq(0, drv->probe(pdev, drv->id_table));
    ndev = net_device_get(0U);
    assert_not_null(ndev);
    assert_eq(NIC_POLL, ndev->irq_mode);
    struct virtio_net_core *core = (struct virtio_net_core *)ndev->priv;
    assert_true((core->rx.avail->flags & VRING_AVAIL_F_NO_INTERRUPT) != 0U);
    drv->shutdown(pdev);
    assert_null(pdev->driver_data);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_cap_parsing_errors),
    TEST_ENTRY(test_msix_probe_dma_translation_and_xmit_fail_clean),
    TEST_ENTRY(test_irq_fallback_intx_and_poll),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
