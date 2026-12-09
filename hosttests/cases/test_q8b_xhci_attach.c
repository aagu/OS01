/* @os01-test
 * id: test_q8b_xhci_attach
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: nightly
 * link: q8b-xhci-attach
 * scenarios: [driver.aarch64.q8b_xhci_attach]
 */
#include "test_framework.h"
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/mmu.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <device/boot.h>
#include <device/device.h>
#include <driver/usb_msc.h>
#include <driver/xhci.h>
#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <subsys/subsys.h>
#include <device/device.h>
#include <bus/platform/platform.h>

/* Implemented in q8b_xhci.c / xhci_msc.c under OS01_HOST_TEST */
int q8b_xhci__test_register(void);
int xhci_msc__test_register(bool use_aarch64_deps);
void q8b_xhci__test_set_prepared(const struct q8b_usb_profile *profile);
void q8b_xhci__test_reset_state(void);

#define MOCK_MMIO_SPAN 0x10000U
#define MOCK_SMMU_SPAN 0x10000U

static uint8_t s_mmio_buf[MOCK_MMIO_SPAN] __attribute__((aligned(4096)));
static uint8_t s_smmu_buf[MOCK_SMMU_SPAN] __attribute__((aligned(4096)));

static uint64_t s_clock_ns = 0;
static uint32_t s_active_dma_allocs = 0;
static bool s_reset_timeout = false;
static bool s_reset_silent = false;
static bool s_stop_timeout = false;
static bool s_run_fail = false;
static bool s_publish_enospc = false;
static bool s_probe_poison = false;
static bool s_bot_poison_inject = false;
static int s_msc_probe_calls = 0;
static int s_fatal_calls = 0;
static bool s_fatal_armed = false;
static jmp_buf s_fatal_jmp;

/* Ring-programming pre-write failure injection (single-case scope) */
static int s_program_fail_rc = 0;
/* Shared frontend read spy (OS01_XHCI_PLATFORM_READ_SPY) */
static uint32_t s_q8b_xhci_reads = 0;
/* Counters for attach rollback assertions */
static uint32_t s_q8b_parse_calls = 0;
static uint32_t s_q8b_program_calls = 0;
static uint32_t s_q8b_run_calls = 0;
static uint32_t s_q8b_publish_calls = 0;
static uint32_t s_q8b_ports_calls = 0;
static uint32_t s_q8b_kfree_calls = 0;
static bool s_free_dma_halt_confirmed = false;

uint32_t xhci_test_platform_read32(volatile const void *addr)
{
    s_q8b_xhci_reads++;
    return *(volatile const uint32_t *)addr;
}

static struct xhci_controller *s_published_ctrls[4];
static uint8_t s_published_count = 0;

/* Trace for ordering test */
static const char *s_trace[16];
static int s_trace_count = 0;
static void trace_push(const char *name)
{
    if (s_trace_count < 16)
        s_trace[s_trace_count++] = name;
}

/* Mocked kernel/subsys primitives */
int g_log_level = 3;
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

uint32_t num_cpus = 1U;
/* Allocation size tracking so kfree can poison freed memory: a
 * use-after-free read (e.g. reading loc_desc in a fatal diagnostic after
 * kfree) then becomes an observable garbage string. */
#define KFREE_TRACK_MAX 64
struct kfree_track_entry {
    void *p;
    size_t n;
};
static struct kfree_track_entry s_kfree_track[KFREE_TRACK_MAX];
static int s_kfree_track_n = 0;

static void kfree_track_add(void *p, size_t n)
{
    if (p && s_kfree_track_n < KFREE_TRACK_MAX) {
        struct kfree_track_entry e = { p, n };
        s_kfree_track[s_kfree_track_n++] = e;
    }
}

void *kmalloc(size_t size)
{
    void *p = calloc(1, size);
    kfree_track_add(p, size);
    return p;
}
void *kzalloc(size_t size)
{
    void *p = calloc(1, size);
    kfree_track_add(p, size);
    return p;
}
size_t kfree(void *ptr)
{
    s_q8b_kfree_calls++;
    if (ptr) {
        for (int i = 0; i < s_kfree_track_n; i++) {
            if (s_kfree_track[i].p == ptr) {
                memset(ptr, 0xA5, s_kfree_track[i].n);
                s_kfree_track[i] = s_kfree_track[s_kfree_track_n - 1];
                s_kfree_track_n--;
                break;
            }
        }
    }
    free(ptr);
    return 0;
}
uint64_t arch_clocksource_read_ns(void) { s_clock_ns += 1000000ULL; return s_clock_ns; }

int aarch64_boot_mmio_ctx_init(const struct boot_context *boot,
                               struct aarch64_boot_mmio_ctx *out)
{
    (void)boot; (void)out;
    return 0;
}

int aarch64_boot_mmio_map(const struct aarch64_boot_mmio_ctx *ctx,
                          uint64_t base, uint64_t size)
{
    (void)ctx; (void)base; (void)size;
    return 0;
}

__attribute__((noreturn))
void boot_failure_stop(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    (void)stage; (void)component; (void)rc; (void)phase; (void)cpu;
    abort();
}

void boot_failure_warn(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    (void)stage; (void)component; (void)rc; (void)phase; (void)cpu;
}

static char s_fatal_reason[96];

void device_fail_unsafe(struct device *dev, const char *reason)
{
    (void)dev;
    snprintf(s_fatal_reason, sizeof(s_fatal_reason), "%s", reason ? reason : "");
    s_fatal_calls++;
    if (s_fatal_armed)
        longjmp(s_fatal_jmp, 1);
}

void mock_xhci_write32(volatile void *addr, uint32_t val)
{
    *(volatile uint32_t *)addr = val;
}

uint64_t alloc_4k_page(void)
{
    void *p = aligned_alloc(4096U, 4096U);
    if (!p) return 0;
    memset(p, 0, 4096U);
    s_active_dma_allocs++;
    return (uint64_t)(uintptr_t)p;
}

void free_4k_page(uint64_t phys)
{
    free((void *)(uintptr_t)phys);
    if (s_active_dma_allocs > 0U)
        s_active_dma_allocs--;
}

uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa)
{
    (void)min_pa; (void)limit_pa;
    return alloc_4k_page();
}

struct Page *alloc_pages_in_range(int zone, int order, uint64_t flags,
                                  uint64_t min_pa, uint64_t limit_pa)
{
    (void)zone; (void)flags; (void)min_pa; (void)limit_pa;
    size_t sz = (size_t)4096U << (unsigned)order;
    void *mem = aligned_alloc(sz, sz);
    if (!mem) return NULL;
    struct Page *pg = calloc(1, sizeof(*pg));
    if (!pg) { free(mem); return NULL; }
    pg->phy_address = (uint64_t)(uintptr_t)mem;
    s_active_dma_allocs++;
    return pg;
}

void free_pages(struct Page *page, int order)
{
    (void)order;
    if (!page) return;
    free((void *)(uintptr_t)page->phy_address);
    free(page);
    if (s_active_dma_allocs > 0U)
        s_active_dma_allocs--;
}

/* Mocked xHCI core operations */
int xhci_parse_capabilities(struct xhci_controller *ctrl)
{
    s_q8b_parse_calls++;
    ctrl->cap_length = 0x20U;
    ctrl->max_slots = 8U;
    ctrl->max_ports = 2U;
    ctrl->op_regs = ctrl->mmio_virt + 0x20U;
    ctrl->rt_regs = ctrl->mmio_virt + 0x1000U;
    ctrl->db_regs = ctrl->mmio_virt + 0x2000U;
    return 0;
}

int xhci_stop(struct xhci_controller *ctrl)
{
    if (s_stop_timeout) {
        ctrl->halted_confirmed = false;
        return -ETIMEDOUT;
    }
    ctrl->halted_confirmed = true;
    ctrl->running = false;
    return 0;
}

int xhci_reset(struct xhci_controller *ctrl)
{
    if (s_reset_timeout) {
        ctrl->halted_confirmed = false;
        return -ETIMEDOUT;
    }
    if (s_reset_silent)
        return 0; /* success without halt evidence */
    ctrl->halted_confirmed = true;
    return 0;
}

int xhci_alloc_dma(struct xhci_controller *ctrl)
{
    struct xhci_dma_buf b;
    memset(&b, 0, sizeof(b));
    if (ctrl->dma_ops && ctrl->dma_ops->alloc) {
        int rc = ctrl->dma_ops->alloc(ctrl->dma_ctx, 4096U, 4096U, &b);
        if (rc != 0)
            return rc;
        ctrl->dcbaa_dma = b;
    }
    return 0;
}

void xhci_free_dma(struct xhci_controller *ctrl)
{
    s_free_dma_halt_confirmed = ctrl ? ctrl->halted_confirmed : false;
    if (ctrl->dma_ops && ctrl->dma_ops->free && ctrl->dcbaa_dma.phys != 0ULL) {
        ctrl->dma_ops->free(ctrl->dma_ctx, &ctrl->dcbaa_dma);
        memset(&ctrl->dcbaa_dma, 0, sizeof(ctrl->dcbaa_dma));
    }
}

int xhci_program_rings(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_q8b_program_calls++;
    if (s_program_fail_rc != 0)
        return s_program_fail_rc;
    return 0;
}

int xhci_run(struct xhci_controller *ctrl)
{
    s_q8b_run_calls++;
    if (s_run_fail) {
        ctrl->halted_confirmed = !s_stop_timeout;
        ctrl->dma_retained = s_stop_timeout;
        return -EIO;
    }
    ctrl->halted_confirmed = false;
    ctrl->running = true;
    return 0;
}

int xhci_publish_controller(struct xhci_controller *ctrl)
{
    s_q8b_publish_calls++;
    if (s_publish_enospc || s_published_count >= 4U)
        return -ENOSPC;
    s_published_ctrls[s_published_count++] = ctrl;
    return 0;
}
void xhci_unpublish_controller(struct xhci_controller *ctrl)
{
    (void)ctrl;
}


void xhci_probe_ports(struct xhci_controller *ctrl)
{
    s_q8b_ports_calls++;
    if (s_probe_poison) {
        ctrl->poisoned = true;
        ctrl->dma_retained = true;
    }
}

uint8_t xhci_controller_count(void) { return s_published_count; }
struct xhci_controller *xhci_controller_get(uint8_t index)
{
    return (index < s_published_count) ? s_published_ctrls[index] : NULL;
}

bool xhci_slot_transport_usable(const struct xhci_controller *ctrl, uint8_t slot_id)
{
    (void)ctrl; (void)slot_id;
    return ctrl && !ctrl->poisoned && !ctrl->halted_confirmed;
}

uint8_t xhci_speed_class(const struct xhci_controller *ctrl, uint32_t port, uint8_t speed)
{
    (void)ctrl; (void)port;
    return speed;
}

int xhci_control_no_data(struct xhci_controller *c, uint8_t slot, uint8_t type,
                         uint8_t req, uint16_t val, uint16_t idx)
{
    (void)c; (void)slot; (void)type; (void)req; (void)val; (void)idx;
    return 0;
}

int xhci_bulk_transfer(struct xhci_controller *c, uint8_t slot, uint8_t dci,
                       void *buf, size_t len, size_t *actual)
{
    (void)c; (void)slot; (void)dci; (void)buf; (void)len; (void)actual;
    return 0;
}

int xhci_clear_halt(struct xhci_controller *c, uint8_t slot, uint8_t ep_addr)
{
    (void)c; (void)slot; (void)ep_addr;
    return 0;
}

int xhci_recover_bulk_timeout(struct xhci_controller *c, uint8_t slot, uint8_t dci)
{
    (void)c; (void)slot; (void)dci;
    return 0;
}

int usb_msc_probe(const struct usb_msc_transport *transport, uint8_t iface,
                  uint8_t in_ep, uint8_t out_ep, const char *name, block_device_t **out)
{
    (void)transport; (void)iface; (void)in_ep; (void)out_ep; (void)name; (void)out;
    s_msc_probe_calls++;
    if (s_bot_poison_inject && s_published_count > 0U) {
        s_published_ctrls[0]->poisoned = true;
        s_published_ctrls[0]->dma_retained = true;
        return -ETIMEDOUT;
    }
    return 0;
}

static void setup_valid_mmio_and_smmu(void)
{
    memset(s_mmio_buf, 0, sizeof(s_mmio_buf));
    memset(s_smmu_buf, 0, sizeof(s_smmu_buf));
    *(volatile uint32_t *)(s_mmio_buf + 0xC120U) = 0x55333000U; /* DWC3_GSNPSID */
    *(volatile uint32_t *)(s_mmio_buf + 0xC140U) = 0x0U;        /* DWC3_MODE_HOST */
    *(volatile uint32_t *)(s_mmio_buf + 0x24U) = 0x1U;          /* USBSTS_HCH = 1 */

    *(volatile uint32_t *)(s_smmu_buf + Q8B_SMMU_SCR0) = Q8B_SMMU_SCR0_USFCFG;
    *(volatile uint32_t *)(s_smmu_buf + Q8B_SMMU_IDR0) = 2U;
    *(volatile uint32_t *)(s_smmu_buf + Q8B_SMMU_SMR_BASE) = Q8B_SMMU_SMR_VALID | 0x800U;
    *(volatile uint32_t *)(s_smmu_buf + Q8B_SMMU_S2CR_BASE) =
        (Q8B_SMMU_S2CR_TYPE_BYPASS << Q8B_SMMU_S2CR_TYPE_SHIFT);
}

static struct q8b_usb_profile make_host_profile(void)
{
    struct q8b_usb_profile p;
    memset(&p, 0, sizeof(p));
    p.profile_id = 100U;
    p.root_port = 1U;
    p.depth = 0U;
    p.route = 0U;
    p.xhci_mmio_base = (uint64_t)(uintptr_t)s_mmio_buf - ARCH_PAGE_OFFSET;
    p.xhci_mmio_size = MOCK_MMIO_SPAN;
    p.dwc3_mmio_base = p.xhci_mmio_base;
    p.dwc3_mmio_size = 0x1000U;
    p.smmu_base = (uint64_t)(uintptr_t)s_smmu_buf - ARCH_PAGE_OFFSET;
    p.smmu_size = MOCK_SMMU_SPAN;
    p.smmu_sid = 0x800U;
    p.smmu_max_readable_smrg = 2U;
    p.dma_min_pa = 0ULL;
    p.dma_limit_pa = UINT64_MAX;
    p.ac64_allowed = true;
    return p;
}

static void reset_test_state(void)
{
    s_reset_timeout = false;
    s_reset_silent = false;
    s_stop_timeout = false;
    s_run_fail = false;
    s_publish_enospc = false;
    s_probe_poison = false;
    s_bot_poison_inject = false;
    s_msc_probe_calls = 0;
    s_fatal_calls = 0;
    s_fatal_armed = false;
    s_program_fail_rc = 0;
    s_q8b_xhci_reads = 0;
    s_q8b_parse_calls = 0;
    s_q8b_program_calls = 0;
    s_q8b_run_calls = 0;
    s_q8b_publish_calls = 0;
    s_q8b_ports_calls = 0;
    s_q8b_kfree_calls = 0;
    s_free_dma_halt_confirmed = false;
    s_published_count = 0;
    s_active_dma_allocs = 0;
    s_trace_count = 0;
    memset(s_published_ctrls, 0, sizeof(s_published_ctrls));
    q8b_xhci__test_reset_state();
}

static void q8b_takeover_halt_required(void)
{
    struct q8b_usb_profile prof = make_host_profile();

    /* 1. Bad DWC3 core ID */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    *(volatile uint32_t *)(s_mmio_buf + 0xC120U) = 0x12340000U;
    assert_eq(-ENODEV, q8b_xhci_attach(&prof));
    assert_eq(0U, s_active_dma_allocs);
    assert_eq(0U, s_published_count);

    /* 2. Non-host mode */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    *(volatile uint32_t *)(s_mmio_buf + 0xC140U) = 0x1U;
    *(volatile uint32_t *)(s_mmio_buf + 0xC110U) = (2U << 12); /* Device mode */
    assert_eq(-ENODEV, q8b_xhci_attach(&prof));
    assert_eq(0U, s_active_dma_allocs);

    /* 3. Firmware still running (USBCMD.RS=1) -> bounded stop & device_fail_unsafe.
     * The diagnostic must carry the board location captured BEFORE the
     * controller object is released (kfree poisons freed memory). */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    *(volatile uint32_t *)(s_mmio_buf + 0x20U) = 0x1U; /* USBCMD_RS */
    s_fatal_reason[0] = '\0';
    assert_eq(DEVICE_UNSAFE, q8b_xhci_attach(&prof));
    assert_eq(1, s_fatal_calls);
    assert_eq(0U, s_active_dma_allocs);
    assert_eq(0U, s_published_count);
    assert_str_eq("q8b-usb0: firmware controller still running", s_fatal_reason);

    /* 4. Reset timeout -> device_fail_unsafe */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    s_reset_timeout = true;
    assert_eq(DEVICE_UNSAFE, q8b_xhci_attach(&prof));
    assert_eq(1, s_fatal_calls);
    assert_eq(0U, s_active_dma_allocs);
}

static void q8b_unpublished_host_dma_lifetime(void)
{
    struct q8b_usb_profile prof = make_host_profile();

    /* 1. Publish ENOSPC + halt succeeds -> DMA freed */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    s_publish_enospc = true;
    assert_eq(-ENOSPC, q8b_xhci_attach(&prof));
    assert_eq(0U, s_active_dma_allocs);
    assert_eq(0, s_fatal_calls);

    /* 2. Publish ENOSPC + halt timeout -> DMA retained & device_fail_unsafe */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    s_publish_enospc = true;
    s_stop_timeout = true;
    assert_eq(DEVICE_UNSAFE, q8b_xhci_attach(&prof));
    assert_eq(1, s_fatal_calls);
    assert_eq(1U, s_active_dma_allocs);

    /* 3. Port probe poison -> device_fail_unsafe & DMA retained */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    s_probe_poison = true;
    assert_eq(DEVICE_UNSAFE, q8b_xhci_attach(&prof));
    assert_eq(1, s_fatal_calls);
    assert_eq(1U, s_active_dma_allocs);
}

static int fixture_ok_init(void) { return 0; }
static int fixture_device_boot(void) { trace_push("device-boot"); return 0; }
static int fixture_rp1_xhci(void) { trace_push("rp1-xhci"); return 0; }
static int fixture_virtio_blk(void) { trace_push("virtio-blk"); return 0; }

static void q8b_bot_poison_stops_storage(void)
{
    struct q8b_usb_profile prof = make_host_profile();
    struct xhci_slot slot1, slot2;
    bool fs_reached = false;

    reset_test_state();
    setup_valid_mmio_and_smmu();
    subsys_test_reset();

    /* Attach Q8B controller with two slots */
    assert_eq(0, q8b_xhci_attach(&prof));
    assert_eq(1U, s_published_count);
    assert_eq(1U, s_active_dma_allocs);

    memset(&slot1, 0, sizeof(slot1));
    slot1.ctrl = s_published_ctrls[0];
    slot1.slot_id = 1U;
    slot1.active = true;
    slot1.configured = true;
    slot1.msc_iface.active = true;
    slot1.msc_iface.in_addr = 0x81U;
    slot1.msc_iface.out_addr = 0x02U;
    slot2 = slot1;
    slot2.slot_id = 2U;
    s_published_ctrls[0]->slots[1] = &slot1;
    s_published_ctrls[0]->slots[2] = &slot2;

    static const char *const dep_boot[] = { "device-boot" };
    static const char *const deps_usb_aarch64[] = {
        "device-boot", "rp1-xhci", "virtio-blk", "q8b-xhci"
    };
    assert_eq(0, register_subsys("device-boot", fixture_ok_init, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, register_subsys_deps("rp1-xhci", fixture_ok_init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, dep_boot, 1));
    assert_eq(0, register_subsys("virtio-blk", fixture_ok_init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL));
    assert_eq(0, q8b_xhci__test_register());
    assert_eq(0, register_subsys_deps("usb-host", fixture_ok_init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, deps_usb_aarch64, 4));
    assert_eq(0, xhci_msc__test_register(true));

    s_bot_poison_inject = true;
    s_stop_timeout = true;
    s_fatal_armed = true;
    if (setjmp(s_fatal_jmp) == 0) {
        subsys_init_phase(SUBSYS_PHASE_STORAGE);
        fs_reached = true;
    }
    s_fatal_armed = false;

    assert_false(fs_reached);
    assert_eq(1, s_fatal_calls);
    assert_eq(1, s_msc_probe_calls); /* second slot never probed */
    assert_eq(1U, s_active_dma_allocs); /* unconfirmed halt -> DMA retained */
}

static void q8b_xhci_orders_msc(void)
{
    static const char *const dep_boot[] = { "device-boot" };
    static const char *const deps_usb_aarch64[] = {
        "device-boot", "rp1-xhci", "virtio-blk", "q8b-xhci"
    };

    /* 1. AArch64 table: device-boot, rp1-xhci, virtio-blk, q8b-xhci all precede usb-host -> usb-msc */
    reset_test_state();
    subsys_test_reset();
    q8b_xhci__test_set_prepared(NULL); /* no Q8B device -> empty success */
    assert_eq(0, register_subsys("device-boot", fixture_device_boot, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, register_subsys_deps("rp1-xhci", fixture_rp1_xhci, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, dep_boot, 1));
    assert_eq(0, register_subsys("virtio-blk", fixture_virtio_blk, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL));
    assert_eq(0, q8b_xhci__test_register());
    assert_eq(0, register_subsys_deps("usb-host", fixture_ok_init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, deps_usb_aarch64, 4));
    assert_eq(0, xhci_msc__test_register(true));
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("device-boot"));
    assert_eq(0, subsys_result("rp1-xhci"));
    assert_eq(0, subsys_result("virtio-blk"));
    assert_eq(0, subsys_result("q8b-xhci"));
    assert_eq(0, subsys_result("usb-host"));
    assert_eq(0, subsys_result("usb-msc"));
    assert_eq(3, s_trace_count);

    /* 2. x86_64 table: single dependency on device-boot -> usb-host -> usb-msc */
    reset_test_state();
    subsys_test_reset();
    assert_eq(0, register_subsys("device-boot", fixture_device_boot, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, register_subsys_deps("usb-host", fixture_ok_init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, dep_boot, 1));
    assert_eq(0, xhci_msc__test_register(false));
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("device-boot"));
    assert_eq(0, subsys_result("usb-msc"));
}

static void q8b_udm_platform_binding_and_error_isolation(void)
{
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    reset_test_state();
    subsys_test_reset();

    /* 1. No profile -> no platform device created */
    q8b_xhci__test_set_prepared(NULL);
    assert_eq(0, register_subsys("device-boot", fixture_ok_init, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, q8b_xhci__test_register());
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("q8b-xhci"));
    assert_true(device_find_by_name("q8b-xhci-0") == NULL);

    /* 2. Prepared profile -> platform device registered, bound, and udm_parent set */
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    reset_test_state();
    subsys_test_reset();
    setup_valid_mmio_and_smmu();
    struct q8b_usb_profile prof = make_host_profile();
    q8b_xhci__test_set_prepared(&prof);
    assert_eq(0, register_subsys("device-boot", fixture_ok_init, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, q8b_xhci__test_register());
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("q8b-xhci"));
    struct device *qd = device_find_by_name("q8b-xhci-0");
    assert_true(qd != NULL);
    assert_eq(DEV_BOUND, qd->state);
    assert_eq(1u, s_published_count);
    assert_true(s_published_ctrls[0]->udm_parent == qd);
    device_put(qd);

    /* 3. Normal attach error records failure on UDM device but keeps optional subsys continuable */
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    reset_test_state();
    subsys_test_reset();
    setup_valid_mmio_and_smmu();
    s_run_fail = true;
    q8b_xhci__test_set_prepared(&prof);
    assert_eq(0, register_subsys("device-boot", fixture_ok_init, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, q8b_xhci__test_register());
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("q8b-xhci"));
    qd = device_find_by_name("q8b-xhci-0");
    assert_true(qd != NULL);
    assert_eq(DEV_FAILED, qd->state);
    assert_true(qd->last_error < 0);
    device_put(qd);
}

/* Separate DWC3 window fixture: ID 0x33310000 @+0x20, HW0=1 @+0x40,
 * GCTL.PRTCAP=host @+0x10 (HW0 peripheral -> GCTL host fallback accepted). */
static uint8_t s_dwc3_buf[0x1000] __attribute__((aligned(4096)));

static void q8b_dwc3_separate_window_fallback_and_short_span(void)
{
    struct q8b_usb_profile prof = make_host_profile();
    prof.dwc3_mmio_base = (uint64_t)(uintptr_t)s_dwc3_buf - ARCH_PAGE_OFFSET;

    /* 1. Separate window, HW0 peripheral + GCTL.PRTCAP=host -> accepted */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    memset(s_dwc3_buf, 0, sizeof(s_dwc3_buf));
    *(volatile uint32_t *)(s_dwc3_buf + 0x20U) = 0x33310000U;
    *(volatile uint32_t *)(s_dwc3_buf + 0x40U) = 0x1U;
    *(volatile uint32_t *)(s_dwc3_buf + 0x10U) = (1U << 12);
    prof.dwc3_mmio_size = sizeof(s_dwc3_buf);
    assert_eq(0, q8b_xhci_attach(&prof));
    assert_eq(1U, s_published_count);
    assert_eq(1U, s_active_dma_allocs);

    /* 2. Same backing with declared span 0x43 -> -EINVAL before any MMIO read */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    memset(s_dwc3_buf, 0, sizeof(s_dwc3_buf));
    *(volatile uint32_t *)(s_dwc3_buf + 0x20U) = 0x33310000U;
    *(volatile uint32_t *)(s_dwc3_buf + 0x40U) = 0x1U;
    *(volatile uint32_t *)(s_dwc3_buf + 0x10U) = (1U << 12);
    prof.dwc3_mmio_size = 0x43ULL;
    assert_eq(-EINVAL, q8b_xhci_attach(&prof));
    assert_eq(0U, s_q8b_parse_calls);
    assert_eq(0U, s_active_dma_allocs);
    assert_eq(0U, s_published_count);
    assert_eq(0U, s_q8b_xhci_reads);
    assert_eq(0, s_fatal_calls);
}

static void q8b_program_ring_prefail_rollback(void)
{
    struct q8b_usb_profile prof = make_host_profile();

    /* reset succeeds without halt evidence, DMA allocates, program fails
     * before its first register write -> rollback releases everything */
    reset_test_state();
    setup_valid_mmio_and_smmu();
    s_reset_silent = true;
    s_program_fail_rc = -EINVAL;
    assert_eq(-EINVAL, q8b_xhci_attach(&prof));
    assert_true(s_free_dma_halt_confirmed);
    assert_eq(0U, s_active_dma_allocs);
    assert_eq(1U, s_q8b_kfree_calls);
    assert_eq(0U, s_q8b_run_calls);
    assert_eq(0U, s_q8b_publish_calls);
    assert_eq(0U, s_q8b_ports_calls);
    assert_eq(0, s_fatal_calls);
    assert_eq(1U, s_q8b_parse_calls);
}

TEST_LIST_BEGIN
    TEST_ENTRY(q8b_takeover_halt_required),
    TEST_ENTRY(q8b_unpublished_host_dma_lifetime),
    TEST_ENTRY(q8b_dwc3_separate_window_fallback_and_short_span),
    TEST_ENTRY(q8b_program_ring_prefail_rollback),
    TEST_ENTRY(q8b_bot_poison_stops_storage),
    TEST_ENTRY(q8b_xhci_orders_msc),
    TEST_ENTRY(q8b_udm_platform_binding_and_error_isolation),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("Q8B xHCI Attach & Storage Ordering");
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
