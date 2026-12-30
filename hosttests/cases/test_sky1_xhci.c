/* @os01-test
 * id: test_sky1_xhci
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: sky1-xhci
 * scenarios: [driver.aarch64.sky1_xhci]
 */
#include "test_framework.h"
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/ram.h>
#include <arch/aarch64/sky1_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <arch/irq.h>
#include <bus/platform/platform.h>
#include <core/bootinfo.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/devres.h>
#include <device/pm.h>
#include <device/resource.h>
#include <driver/xhci.h>
#include <driver/xhci_platform.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <subsys/subsys.h>

/* ---- Host test runtime stubs ---- */

static uint64_t s_fake_clock_ns = 1000ULL;

uint64_t arch_clocksource_read_ns(void)
{
    s_fake_clock_ns += 1000ULL;
    return s_fake_clock_ns;
}

void *kmalloc(size_t size) { return malloc(size ? size : 1U); }
void *kzalloc(size_t size) { return calloc(1U, size ? size : 1U); }
int g_log_level = 3;
uint32_t num_cpus = 1U;
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void boot_failure_warn(const char *phase, const char *detail) { (void)phase; (void)detail; }
void boot_failure_stop(const char *phase, const char *detail) { (void)phase; (void)detail; abort(); }
void device_fail_unsafe(struct device *dev, const char *reason)
{
    (void)dev;
    (void)reason;
}
size_t kfree(void *ptr) { free(ptr); return 0U; }

void mock_xhci_write32(volatile void *addr, uint32_t val)
{
    *(volatile uint32_t *)addr = val;
}

uint64_t alloc_4k_page(void) { return 0ULL; }
void free_4k_page(uint64_t phys) { (void)phys; }
uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa)
{
    (void)min_pa;
    (void)limit_pa;
    return 0ULL;
}
struct Page *alloc_pages_in_range(int zone, int order, uint64_t flags,
                                  uint64_t min_pa, uint64_t limit_pa)
{
    (void)zone;
    (void)order;
    (void)flags;
    (void)min_pa;
    (void)limit_pa;
    return NULL;
}
void free_pages(struct Page *page, int order) { (void)page; (void)order; }

static struct aarch64_ram_map s_ram_map;
const struct aarch64_ram_map *aarch64_ram_map_get(void) { return &s_ram_map; }

/* ---- boot_mmio mocks ---- */

static int      s_mmio_ctx_init_rc = 0;
static int      s_mmio_map_fail_on_base_active = 0;
static uint64_t s_mmio_map_fail_base = 0ULL;
static int      s_mmio_map_fail_rc = -EFAULT;
static uint32_t s_mmio_map_calls = 0U;

int aarch64_boot_mmio_ctx_init(const struct boot_context *boot,
                               struct aarch64_boot_mmio_ctx *out)
{
    (void)boot;
    if (out)
        memset(out, 0, sizeof(*out));
    return s_mmio_ctx_init_rc;
}

int aarch64_boot_mmio_map(const struct aarch64_boot_mmio_ctx *ctx,
                          uint64_t phys, uint64_t size)
{
    (void)ctx;
    (void)size;
    s_mmio_map_calls++;
    if (s_mmio_map_fail_on_base_active && phys == s_mmio_map_fail_base)
        return s_mmio_map_fail_rc;
    return 0;
}

/* ---- GIC SPI IRQ mocks ---- */

struct mock_gsi_slot {
    bool             active;
    uint32_t         gsi;
    arch_gsi_handler_fn handler;
    void            *ctx;
    const char      *name;
};

static struct mock_gsi_slot s_gsi_slots[16];
static int      s_irq_register_rc = 0;
static uint32_t s_irq_register_calls = 0U;
static uint32_t s_irq_unregister_calls = 0U;

int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn handler,
                          void *ctx, const char *name)
{
    s_irq_register_calls++;
    if (s_irq_register_rc != 0)
        return s_irq_register_rc;
    for (uint32_t i = 0U; i < 16U; i++) {
        if (!s_gsi_slots[i].active) {
            s_gsi_slots[i].active = true;
            s_gsi_slots[i].gsi = gsi;
            s_gsi_slots[i].handler = handler;
            s_gsi_slots[i].ctx = ctx;
            s_gsi_slots[i].name = name;
            return 0;
        }
    }
    return -ENOSPC;
}

int arch_irq_unregister_gsi(uint32_t gsi)
{
    s_irq_unregister_calls++;
    for (uint32_t i = 0U; i < 16U; i++) {
        if (s_gsi_slots[i].active && s_gsi_slots[i].gsi == gsi) {
            memset(&s_gsi_slots[i], 0, sizeof(s_gsi_slots[i]));
            return 0;
        }
    }
    return -ENOENT;
}

static struct mock_gsi_slot *find_gsi_slot(uint32_t gsi)
{
    for (uint32_t i = 0U; i < 16U; i++) {
        if (s_gsi_slots[i].active && s_gsi_slots[i].gsi == gsi)
            return &s_gsi_slots[i];
    }
    return NULL;
}

/* ---- xHCI core mocks (linked with real xhci_platform.c + sky1_xhci.c) ---- */

static bool     s_mock_ac64 = false;
static int      s_mock_stop_rc = 0;
static int      s_mock_reset_rc = 0;
static int      s_mock_alloc_dma_rc = 0;
static int      s_mock_program_rings_rc = 0;
static int      s_mock_run_rc = 0;
static int      s_mock_publish_rc = 0;
static int      s_mock_irq_enable_rc = 0;
static uint32_t s_mock_parse_calls = 0U;
static uint32_t s_mock_publish_calls = 0U;
static uint32_t s_mock_unpublish_calls = 0U;
static uint32_t s_mock_irq_enable_calls = 0U;
static uint32_t s_mock_irq_disable_calls = 0U;
static uint32_t s_mock_irq_handle_calls = 0U;
static uint32_t s_mock_free_dma_calls = 0U;
static struct xhci_controller *s_published[16];
static uint32_t s_published_count = 0U;
static int      s_fail_stop_on_slot = -1;
static int      s_fail_publish_on_slot = -1;
static int      s_fail_publish_rc_override = -ENOSPC;
static uint32_t s_probe_seq = 0U;

const char *xhci_irq_mode_name(enum xhci_irq_mode mode)
{
    switch (mode) {
    case XHCI_IRQ_MODE_POLL:     return "poll";
    case XHCI_IRQ_MODE_PLATFORM: return "platform";
    case XHCI_IRQ_MODE_MSI:      return "msi";
    case XHCI_IRQ_MODE_MSIX:     return "msix";
    case XHCI_IRQ_MODE_INTX:     return "intx";
    }
    return "unknown";
}

void xhci_psc_queue_init(struct xhci_controller *ctrl)
{
    if (ctrl)
        memset(&ctrl->psc_queue, 0, sizeof(ctrl->psc_queue));
}

int xhci_parse_capabilities(struct xhci_controller *ctrl)
{
    s_mock_parse_calls++;
    ctrl->op_regs = ctrl->mmio_virt + 0x20U;
    ctrl->ac64 = s_mock_ac64;
    ctrl->max_slots = 32U;
    ctrl->max_ports = 4U;
    return 0;
}

int xhci_stop(struct xhci_controller *ctrl)
{
    uint32_t seq = s_probe_seq++;
    if (s_fail_stop_on_slot >= 0 && (int)seq == s_fail_stop_on_slot)
        return -ETIMEDOUT;
    if (s_mock_stop_rc != 0)
        return s_mock_stop_rc;
    ctrl->halted_confirmed = true;
    return 0;
}

int xhci_reset(struct xhci_controller *ctrl)
{
    (void)ctrl;
    return s_mock_reset_rc;
}

int xhci_alloc_dma(struct xhci_controller *ctrl)
{
    (void)ctrl;
    return s_mock_alloc_dma_rc;
}

void xhci_free_dma(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_mock_free_dma_calls++;
}

int xhci_program_rings(struct xhci_controller *ctrl)
{
    (void)ctrl;
    return s_mock_program_rings_rc;
}

int xhci_run(struct xhci_controller *ctrl)
{
    (void)ctrl;
    return s_mock_run_rc;
}

void xhci_probe_ports(struct xhci_controller *ctrl)
{
    (void)ctrl;
}

void xhci_delay_ms(uint32_t ms)
{
    (void)ms;
}

int xhci_publish_controller(struct xhci_controller *ctrl)
{
    s_mock_publish_calls++;
    if (s_fail_publish_on_slot >= 0 &&
        (int)s_published_count == s_fail_publish_on_slot) {
        return s_fail_publish_rc_override;
    }
    if (s_mock_publish_rc != 0)
        return s_mock_publish_rc;
    if (s_published_count < 16U)
        s_published[s_published_count++] = ctrl;
    return 0;
}

void xhci_unpublish_controller(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_mock_unpublish_calls++;
}

int xhci_irq_enable(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_mock_irq_enable_calls++;
    return s_mock_irq_enable_rc;
}

void xhci_irq_disable(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_mock_irq_disable_calls++;
}

bool xhci_irq_handle(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_mock_irq_handle_calls++;
    return true;
}

/* ---- Shared reset helper ---- */

static void reset_mocks(void)
{
    sky1_xhci__test_reset();
    memset(&s_ram_map, 0, sizeof(s_ram_map));
    s_mmio_ctx_init_rc = 0;
    s_mmio_map_fail_on_base_active = 0;
    s_mmio_map_fail_base = 0ULL;
    s_mmio_map_fail_rc = -EFAULT;
    s_mmio_map_calls = 0U;
    memset(s_gsi_slots, 0, sizeof(s_gsi_slots));
    s_irq_register_rc = 0;
    s_irq_register_calls = 0U;
    s_irq_unregister_calls = 0U;
    s_mock_ac64 = false;
    s_mock_stop_rc = 0;
    s_mock_reset_rc = 0;
    s_mock_alloc_dma_rc = 0;
    s_mock_program_rings_rc = 0;
    s_mock_run_rc = 0;
    s_mock_publish_rc = 0;
    s_mock_irq_enable_rc = 0;
    s_mock_parse_calls = 0U;
    s_mock_publish_calls = 0U;
    s_mock_unpublish_calls = 0U;
    s_mock_irq_enable_calls = 0U;
    s_mock_irq_disable_calls = 0U;
    s_mock_irq_handle_calls = 0U;
    s_mock_free_dma_calls = 0U;
    memset(s_published, 0, sizeof(s_published));
    s_published_count = 0U;
    s_fail_stop_on_slot = -1;
    s_fail_publish_on_slot = -1;
    s_fail_publish_rc_override = -ENOSPC;
    s_probe_seq = 0U;
}

static void init_fake_mmio(uint8_t *buf, size_t len, uint32_t cap0)
{
    memset(buf, 0, len);
    *(uint32_t *)(buf + XHCI_CAP_CAPLENGTH) = cap0;
    *(uint32_t *)(buf + 0x20U + XHCI_OP_USBSTS) = XHCI_STS_HCH;
}

/* ---- Test 1: DSDT-verified 10-controller table ---- */

static void test_sky1_default_table_matches_dsdt(void)
{
    uint32_t count = 0U;
    const struct sky1_xhci_desc *tbl = sky1_xhci_default_table(&count);
    assert_true(tbl != NULL);
    assert_eq(AARCH64_SKY1_MAX_XHCI, count);

    static const struct {
        const char *name;
        uint32_t    uid;
        uint64_t    base;
        uint32_t    gsiv;
    } expected[AARCH64_SKY1_MAX_XHCI] = {
        { "XHC0", 0U, 0x09018000ULL, 294U },
        { "XHC1", 1U, 0x09088000ULL, 300U },
        { "XHC2", 2U, 0x090F8000ULL, 306U },
        { "XHC3", 3U, 0x09168000ULL, 312U },
        { "XHC4", 4U, 0x091D8000ULL, 284U },
        { "XHC5", 5U, 0x091E8000ULL, 289U },
        { "USB0", 6U, 0x09268000ULL, 272U },
        { "USB1", 7U, 0x09298000ULL, 275U },
        { "USB2", 8U, 0x092C8000ULL, 278U },
        { "USB3", 9U, 0x092F8000ULL, 281U },
    };

    for (uint32_t i = 0U; i < AARCH64_SKY1_MAX_XHCI; i++) {
        assert_eq(0, strcmp(expected[i].name, tbl[i].acpi_name));
        assert_eq(expected[i].uid, tbl[i].uid);
        assert_eq(expected[i].base, tbl[i].mmio_base);
        assert_eq(AARCH64_SKY1_XHCI_MMIO_LEN, tbl[i].mmio_size);
        assert_eq(expected[i].gsiv, tbl[i].gsiv);
        assert_false(tbl[i].coherent);
    }
}

/* ---- Test 2: Early boot MMIO preparation & validation ---- */

static void test_sky1_prepare_table_and_validation(void)
{
    struct boot_context boot;
    memset(&boot, 0, sizeof(boot));

    /* NULL boot context rejected */
    uint32_t count = 0U;
    const struct sky1_xhci_desc *tbl = sky1_xhci_default_table(&count);
    assert_eq(-EINVAL, sky1_xhci_prepare_table(NULL, tbl, count));
    assert_eq(0U, sky1_xhci_prepared_count());

    /* Empty table succeeds with 0 prepared */
    assert_eq(0, sky1_xhci_prepare_table(&boot, NULL, 0U));
    assert_eq(0U, sky1_xhci_prepared_count());

    /* Invalid UEFI memory map propagates error */
    s_mmio_ctx_init_rc = -EINVAL;
    assert_eq(-EINVAL, sky1_xhci_prepare_table(&boot, tbl, count));
    assert_eq(0U, sky1_xhci_prepared_count());
    s_mmio_ctx_init_rc = 0;

    /* Valid map prepares all 10 onboard controllers */
    assert_eq(0, sky1_xhci_prepare_table(&boot, tbl, count));
    assert_eq(10U, sky1_xhci_prepared_count());
    assert_eq(10U, s_mmio_map_calls);

    /* Mixed valid + invalid + failed-map entries skip bad ones cleanly */
    const struct sky1_xhci_desc mixed[5] = {
        { "BAD0", 0U, 0ULL,          0x8000ULL, 294U, false }, /* zero base */
        { "BAD1", 1U, 0x09018000ULL, 0x1000ULL, 295U, false }, /* short len */
        { "FAIL", 2U, 0x09088000ULL, 0x8000ULL, 300U, false }, /* map fails */
        { "OK0",  3U, 0x090F8000ULL, 0x8000ULL, 306U, false },
        { "OK1",  4U, 0x09268000ULL, 0x8000ULL, 272U, false },
    };
    s_mmio_map_fail_on_base_active = 1;
    s_mmio_map_fail_base = 0x09088000ULL;
    s_mmio_map_fail_rc = -EFAULT;
    assert_eq(0, sky1_xhci_prepare_table(&boot, mixed, 5U));
    assert_eq(2U, sky1_xhci_prepared_count());
}

/* ---- Test 3: Presence check, AC64 DMA window clamp, non-coherent ops, GIC SPI ---- */

static void test_sky1_attach_mmio_presence_dma_and_irq(void)
{
    static uint8_t mmio[AARCH64_SKY1_XHCI_MMIO_LEN];
    uint32_t count = 0U;
    const struct sky1_xhci_desc *tbl = sky1_xhci_default_table(&count);

    /* Invalid arguments */
    assert_eq(-EINVAL, sky1_xhci_attach_mmio(AARCH64_SKY1_MAX_XHCI, &tbl[0], mmio));
    assert_eq(-EINVAL, sky1_xhci_attach_mmio(0U, NULL, mmio));
    assert_eq(-EINVAL, sky1_xhci_attach_mmio(0U, &tbl[0], NULL));

    /* Powered-off (0x00000000) and floating-bus (0xFFFFFFFF) skip cleanly */
    init_fake_mmio(mmio, sizeof(mmio), 0x00000000U);
    assert_eq(-ENODEV, sky1_xhci_attach_mmio(0U, &tbl[0], mmio));
    assert_eq(0U, s_mock_parse_calls);

    init_fake_mmio(mmio, sizeof(mmio), 0xFFFFFFFFU);
    assert_eq(-ENODEV, sky1_xhci_attach_mmio(0U, &tbl[0], mmio));
    assert_eq(0U, s_mock_parse_calls);

    /* Valid controller with 16 GiB RAM [0x80000000, 0x480000000) and AC64 == 0:
     * must clamp DMA window to 4 GiB, bind non-coherent ops, and wire GIC SPI. */
    init_fake_mmio(mmio, sizeof(mmio), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x480000000ULL);
    s_mock_ac64 = false;
    assert_eq(0, sky1_xhci_attach_mmio(0U, &tbl[0], mmio));
    assert_eq(1U, s_published_count);
    struct xhci_controller *c0 = s_published[0];
    assert_true(c0 != NULL);
    assert_true(c0->dma_ops == aarch64_xhci_noncoherent_dma_ops());
    const struct aarch64_xhci_dma_window *w0 =
        (const struct aarch64_xhci_dma_window *)c0->dma_ctx;
    assert_eq(0x80000000ULL, w0->min_pa);
    assert_eq(0x100000000ULL, w0->limit_pa);
    assert_eq(XHCI_IRQ_MODE_PLATFORM, c0->irq_mode);
    assert_eq(294U, c0->irq_vector);
    assert_eq(1U, s_irq_register_calls);
    assert_eq(1U, s_mock_irq_enable_calls);

    /* Trigger registered GIC SPI handler -> dispatches to xhci_irq_handle */
    struct mock_gsi_slot *slot0 = find_gsi_slot(294U);
    assert_true(slot0 != NULL);
    slot0->handler(294U, slot0->ctx, NULL);
    assert_eq(1U, s_mock_irq_handle_calls);
    kfree(c0);

    /* AC64 == 1 allows full >4 GiB RAM window */
    reset_mocks();
    init_fake_mmio(mmio, sizeof(mmio), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x480000000ULL);
    s_mock_ac64 = true;
    assert_eq(0, sky1_xhci_attach_mmio(1U, &tbl[1], mmio));
    struct xhci_controller *c1 = s_published[0];
    const struct aarch64_xhci_dma_window *w1 =
        (const struct aarch64_xhci_dma_window *)c1->dma_ctx;
    assert_eq(0x80000000ULL, w1->min_pa);
    assert_eq(0x480000000ULL, w1->limit_pa);
    assert_eq(XHCI_IRQ_MODE_PLATFORM, c1->irq_mode);
    assert_eq(300U, c1->irq_vector);
    kfree(c1);

    /* GIC SPI registration failure -> graceful fallback to poll mode */
    reset_mocks();
    init_fake_mmio(mmio, sizeof(mmio), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x100000000ULL);
    s_irq_register_rc = -ENOSPC;
    assert_eq(0, sky1_xhci_attach_mmio(2U, &tbl[2], mmio));
    assert_eq(XHCI_IRQ_MODE_POLL, s_published[0]->irq_mode);
    assert_eq(0U, s_published[0]->irq_vector);
    kfree(s_published[0]);

    /* xhci_irq_enable failure -> unregisters GSI and falls back to poll mode */
    reset_mocks();
    init_fake_mmio(mmio, sizeof(mmio), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x100000000ULL);
    s_mock_irq_enable_rc = -EIO;
    assert_eq(0, sky1_xhci_attach_mmio(3U, &tbl[3], mmio));
    assert_eq(XHCI_IRQ_MODE_POLL, s_published[0]->irq_mode);
    assert_eq(0U, s_published[0]->irq_vector);
    assert_eq(1U, s_irq_unregister_calls);
    assert_true(find_gsi_slot(tbl[3].gsiv) == NULL);
    kfree(s_published[0]);
}

/* ---- Test 4: UDM multi-controller binding, isolation, DEVICE_UNSAFE & teardown ---- */

static void test_sky1_udm_multi_controller_isolation_and_teardown(void)
{
    static uint8_t mmio_ok0[AARCH64_SKY1_XHCI_MMIO_LEN];
    static uint8_t mmio_off[AARCH64_SKY1_XHCI_MMIO_LEN];
    static uint8_t mmio_ok2[AARCH64_SKY1_XHCI_MMIO_LEN];
    uint32_t count = 0U;
    const struct sky1_xhci_desc *tbl = sky1_xhci_default_table(&count);

    /* 0 prepared slots -> returns 0 cleanly */
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    assert_eq(0, sky1_xhci__test_init());
    assert_eq(0U, s_published_count);

    /* 3 prepared slots: slot 0 ok, slot 1 powered-off (-ENODEV), slot 2 ok */
    reset_mocks();
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    init_fake_mmio(mmio_ok0, sizeof(mmio_ok0), 0x01100020U);
    init_fake_mmio(mmio_off, sizeof(mmio_off), 0x00000000U);
    init_fake_mmio(mmio_ok2, sizeof(mmio_ok2), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x480000000ULL);
    sky1_xhci__test_set_prepared_slot(0U, &tbl[0], mmio_ok0);
    sky1_xhci__test_set_prepared_slot(1U, &tbl[1], mmio_off);
    sky1_xhci__test_set_prepared_slot(2U, &tbl[6], mmio_ok2);

    assert_eq(0, sky1_xhci__test_init());
    assert_eq(2U, s_published_count);
    assert_true(find_gsi_slot(tbl[0].gsiv) != NULL);
    assert_true(find_gsi_slot(tbl[6].gsiv) != NULL);

    /* Shutdown tears down both active controllers cleanly */
    device_shutdown_all();
    assert_eq(2U, s_mock_irq_disable_calls);
    assert_eq(2U, s_irq_unregister_calls);
    assert_eq(2U, s_mock_unpublish_calls);
    assert_true(find_gsi_slot(tbl[0].gsiv) == NULL);
    assert_true(find_gsi_slot(tbl[6].gsiv) == NULL);

    /* DEVICE_UNSAFE (firmware controller still running on slot 0) aborts init immediately */
    reset_mocks();
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    init_fake_mmio(mmio_ok0, sizeof(mmio_ok0), 0x01100020U);
    *(uint32_t *)(mmio_ok0 + 0x20U + XHCI_OP_USBCMD) = XHCI_CMD_RS;
    *(uint32_t *)(mmio_ok0 + 0x20U + XHCI_OP_USBSTS) = 0U;
    init_fake_mmio(mmio_ok2, sizeof(mmio_ok2), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x100000000ULL);
    sky1_xhci__test_set_prepared_slot(0U, &tbl[0], mmio_ok0);
    sky1_xhci__test_set_prepared_slot(1U, &tbl[1], mmio_ok2);
    assert_eq(DEVICE_UNSAFE, sky1_xhci__test_init());
    assert_eq(0U, s_published_count);
    assert_eq(1U, s_mock_parse_calls); /* slot 1 must not be probed */

    /* -ENOSPC stops probing further slots and returns 0 */
    reset_mocks();
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    init_fake_mmio(mmio_ok0, sizeof(mmio_ok0), 0x01100020U);
    init_fake_mmio(mmio_ok2, sizeof(mmio_ok2), 0x01100020U);
    sky1_xhci__test_set_dma_window(0x80000000ULL, 0x100000000ULL);
    sky1_xhci__test_set_prepared_slot(0U, &tbl[0], mmio_ok0);
    sky1_xhci__test_set_prepared_slot(1U, &tbl[1], mmio_ok2);
    s_fail_publish_on_slot = 0;
    s_fail_publish_rc_override = -ENOSPC;
    assert_eq(0, sky1_xhci__test_init());
    assert_eq(1U, s_mock_parse_calls); /* stopped after -ENOSPC */
}

/* ---- Test 5: Subsystem ordering (device-boot -> sky1-xhci -> usb-host -> usb-msc) ---- */

static char s_order_log[4][24];
static uint32_t s_order_len = 0U;

static int stub_device_boot(void)
{
    strcpy(s_order_log[s_order_len++], "device-boot");
    return 0;
}
static int stub_usb_host(void)
{
    strcpy(s_order_log[s_order_len++], "usb-host");
    return 0;
}
static int stub_usb_msc(void)
{
    strcpy(s_order_log[s_order_len++], "usb-msc");
    return 0;
}

static void test_sky1_subsys_orders_before_usb_host_and_msc(void)
{
    static const char *const host_reqs[] = { "sky1-xhci" };
    static const char *const msc_reqs[]  = { "usb-host" };

    s_order_len = 0U;
    memset(s_order_log, 0, sizeof(s_order_log));
    subsys_test_reset();

    assert_eq(0, register_subsys("device-boot", stub_device_boot,
                                 SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, sky1_xhci__test_register());
    assert_eq(0, register_subsys_deps("usb-host", stub_usb_host,
                                      SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                      host_reqs, 1));
    assert_eq(0, register_subsys_deps("usb-msc", stub_usb_msc,
                                      SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                      msc_reqs, 1));

    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("device-boot"));
    assert_eq(0, subsys_result("sky1-xhci"));
    assert_eq(0, subsys_result("usb-host"));
    assert_eq(0, subsys_result("usb-msc"));
    assert_eq(3U, s_order_len);
    assert_eq(0, strcmp("device-boot", s_order_log[0]));
    assert_eq(0, strcmp("usb-host", s_order_log[1]));
    assert_eq(0, strcmp("usb-msc", s_order_log[2]));
}

HOST_CASE(sky1_xhci, test_sky1_default_table_matches_dsdt,
          reset_mocks, test_sky1_default_table_matches_dsdt, NULL);
HOST_CASE(sky1_xhci, test_sky1_prepare_table_and_validation,
          reset_mocks, test_sky1_prepare_table_and_validation, NULL);
HOST_CASE(sky1_xhci, test_sky1_attach_mmio_presence_dma_and_irq,
          reset_mocks, test_sky1_attach_mmio_presence_dma_and_irq, NULL);
HOST_CASE(sky1_xhci, test_sky1_udm_multi_controller_isolation_and_teardown,
          reset_mocks, test_sky1_udm_multi_controller_isolation_and_teardown, NULL);
HOST_CASE(sky1_xhci, test_sky1_subsys_orders_before_usb_host_and_msc,
          reset_mocks, test_sky1_subsys_orders_before_usb_host_and_msc, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
