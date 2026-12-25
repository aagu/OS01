/* @os01-test
 * id: test_xhci_ext_suite
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: nightly
 * link: xhci-ext-suite
 * scenarios: [drivers.usb.aarch64.rp1, drivers.irq.aarch64.rp1_topology, driver.aarch64.q8b_xhci_attach, drivers.xhci.dma, drivers.xhci.hid_desc, drivers.xhci.hid_service, drivers.xhci.intr_in]
 */
/*
 * Aggregated extended-xHCI suite combining seven same-cflag sources into
 * one binary (TEST-2 consolidation):
 *
 *   - test_aarch64_rp1_xhci (7 cases): RP1 DWC3 DTB parse, WoR RC
 *     resource decode with config-selector restore, UDM platform binding
 *     for prepared controllers, short-aperture rejection before any MMIO
 *     read, publish-failure rollback incl. stop-timeout DEVICE_UNSAFE.
 *   - test_q8b_xhci_attach (7 cases): Q8B takeover halt contract, DMA
 *     lifetime across publish-ENOSPC / stop-timeout / port-probe poison,
 *     separate DWC3 window fallback, program-rings pre-fail rollback,
 *     BOT poison stopping storage, aarch64 vs x86_64 MSC ordering, UDM
 *     platform binding and error isolation.
 *   - test_xhci_dma (6 cases): non-identity bus translation, DMA bounds
 *     and MMIO span checks, cache-sync ordering trace, aarch64 PCI probe
 *     safety, MSC boot-route slot marking, Q8B DMA window ranges.
 *   - test_xhci_hid_desc (3 cases): HID config-descriptor scanning,
 *     MSC/HID collisions, interrupt endpoint context payloads.
 *   - test_xhci_hid_service (4 cases): HID bind fail-closed, hub monitor
 *     precedes payload, transport loss & teardown, UDM group rollback
 *     and busy-PM unplug.
 *   - test_xhci_intr_in (2 cases): asynchronous interrupt-IN
 *     interleavings / stale events / ring wraps, ownership + bad-length
 *     + retire + DMA/AC64 teardown evidence.
 *   - test_aarch64_rp1_topology (4 cases): RP1 DTB IRQ topology and
 *     edges, endpoint and prepare boundaries, RP1 ethernet DTB parsing,
 *     BAR1-DMA / BAR0-width decode.
 *
 * The seven sources shared one build config (XHCI_HOST_CFLAGS) but, for
 * the RP1/Q8B device-attach groups, defined conflicting non-static mocks
 * for the same production seams while the DMA/HID groups exercise the
 * REAL kernel/driver/xhci.c (xhci_production.o).  The suite therefore
 * keeps:
 *
 *   xg_mode         TOPO (rp1_topology) / RP1 (rp1_xhci) / Q8B
 *                   (q8b_xhci_attach) / DMA (xhci_dma) / HIDDESC
 *                   (xhci_hid_desc) / HIDSVC (xhci_hid_service) /
 *                   INTRIN (xhci_intr_in); every group's setup selects
 *                   its mode and zeroes its own counters and injection
 *                   arms (shuffle safety).
 *
 * One shared implementation per cross-file seam, dispatching on xg_mode
 * where per-group semantics differ verbatim: kmalloc/kzalloc/kfree
 * (RP1 malloc / DMA malloc-or-1 / others calloc+track, kfree poison
 * tracking only in Q8B mode), alloc/free_4k_page and the in-range /
 * alloc_pages variants (Q8B counting vs DMA range-checking vs HIDSVC
 * fail-injection vs INTRIN forced-high address), arch_clocksource_read_ns
 * (Q8B +1ms, HIDSVC/INTRIN +1us steps, DMA/RP1/TOPO the weak xhci.c
 * zero-clock they originally linked), device_fail_unsafe (RP1 count /
 * Q8B reason capture + armed longjmp / others no-op),
 * xhci_controller_count/get (Q8B published table vs HIDSVC active
 * table vs the weak xhci.c fallback elsewhere), mock_xhci_write32
 * (DMA USBCMD/USBSTS simulator, HIDSVC PORTSC/doorbell + EP0
 * auto-complete, INTRIN event-injecting doorbell, others plain store),
 * aarch64_boot_mmio_ctx_init/map (TOPO recording + fault injection vs
 * Q8B plain success), and the log stubs (identical in TOPO and Q8B).
 *
 * Truly conflicting seams are carried as per-device-flavor copies: the
 * rp1_xhci/q8b_xhci/xhci_platform/xhci_msc production sources are
 * compiled twice more (drivers.mk) with -D renames (rp1x_ / q8bx_
 * prefixes), so the RP1 and Q8B mock flavors coexist with the REAL
 * xhci.c the DMA/HID groups link under the plain names.  rp1's
 * boot-mmio stubs keep their different (void pointer) signature as
 * rp1x_aarch64_boot_mmio_ glue; the Q8B MSC BOT poison and transfer
 * mocks bind through q8bx_ names so the plain usb_msc_probe /
 * xhci_bulk_transfer / others stay with xhci_production.o exactly as
 * the DMA and HID groups originally resolved them.
 *
 * Assertion semantics preserved verbatim: grep of the assert_ macro mix
 * over the seven sources vs the suite is identical (33 test functions
 * -> 33 cases).  File-level statics carry no renames except where two
 * files collided (q8b order trace vs DMA trace arrays, the two mock_hw
 * fixtures, the two fake-RC fixtures, the two clock bases), prefixed
 * hs_/ii_/q8b_/rp1x_.
 */
#define HOSTTEST_SUITE_ID xhci_ext_suite
#include <test_framework.h>
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/rp1_xhci.h>
#include <arch/aarch64/rp1_eth.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_xhci.h>
#include <arch/aarch64/xhci_dma.h>
#include <arch/mmu.h>
#include <core/bootinfo.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/devres.h>
#include <device/class.h>
#include <device/pm.h>
#include <bus/platform/platform.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <bus/usb/usb.h>
#include <driver/xhci.h>
#include <driver/xhci_dma.h>
#include <driver/xhci_hub.h>
#include <driver/xhci_hid.h>
#include <driver/usb_msc.h>
#include <driver/input_route.h>
#include <driver/usb_hid_report.h>
#include <arch/pci.h>
#include <memory/pmm.h>
#include <subsys/subsys.h>
#include <errno.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t arch_clocksource_read_ns(void);

/* ══ Shared mock layer: mode switch + per-group state ═════════ */

enum xg_mode {
    XG_MODE_TOPO = 0,
    XG_MODE_RP1,
    XG_MODE_Q8B,
    XG_MODE_DMA,
    XG_MODE_HIDDESC,
    XG_MODE_HIDSVC,
    XG_MODE_INTRIN,
};
static enum xg_mode xg_mode;

/* ── RP1 group state (test_aarch64_rp1_xhci) ──────────────────── */
static struct xhci_controller *s_rp1_pub_ctrls[4];
static uint32_t s_rp1_pub_count = 0;
static uint32_t s_rp1_xhci_reads = 0;
static uint32_t s_rp1_parse_calls = 0;
static uint32_t s_rp1_alloc_calls = 0;
static uint32_t s_rp1_stop_calls = 0;
static uint32_t s_rp1_free_dma_calls = 0;
static uint32_t s_rp1_kfree_calls = 0;
static uint32_t s_rp1_ports_calls = 0;
static uint32_t s_rp1_publish_calls = 0;
static uint32_t s_rp1_fatal_calls = 0;
static bool s_rp1_stop_timeout = false;
static bool s_rp1_publish_enospc = false;
static struct xhci_controller *s_rp1_last_ctrl = NULL;

static void rp1_reset_mock_counters(void)
{
    s_rp1_xhci_reads = 0;
    s_rp1_parse_calls = 0;
    s_rp1_alloc_calls = 0;
    s_rp1_stop_calls = 0;
    s_rp1_free_dma_calls = 0;
    s_rp1_kfree_calls = 0;
    s_rp1_ports_calls = 0;
    s_rp1_publish_calls = 0;
    s_rp1_fatal_calls = 0;
    s_rp1_stop_timeout = false;
    s_rp1_publish_enospc = false;
    s_rp1_last_ctrl = NULL;
}

/* ── Q8B group state (test_q8b_xhci_attach) ───────────────────── */
#define Q8B_MOCK_MMIO_SPAN 0x10000U
#define Q8B_MOCK_SMMU_SPAN 0x10000U
static uint8_t s_mmio_buf[Q8B_MOCK_MMIO_SPAN] __attribute__((aligned(4096)));
static uint8_t s_smmu_buf[Q8B_MOCK_SMMU_SPAN] __attribute__((aligned(4096)));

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
/* Shared frontend read spy (OS01_XHCI_PLATFORM_READ_SPY, q8b flavor) */
static uint32_t s_q8b_xhci_reads = 0;
/* Counters for attach rollback assertions */
static uint32_t s_q8b_parse_calls = 0;
static uint32_t s_q8b_program_calls = 0;
static uint32_t s_q8b_run_calls = 0;
static uint32_t s_q8b_publish_calls = 0;
static uint32_t s_q8b_ports_calls = 0;
static uint32_t s_q8b_kfree_calls = 0;
static bool s_free_dma_halt_confirmed = false;

static struct xhci_controller *s_published_ctrls[4];
static uint8_t s_published_count = 0;

/* Trace for ordering test */
static const char *q8b_order_trace[16];
static int q8b_order_trace_count = 0;
static void q8b_trace_push(const char *name)
{
    if (q8b_order_trace_count < 16)
        q8b_order_trace[q8b_order_trace_count++] = name;
}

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

static char s_fatal_reason[96];

/* ── DMA group state (test_xhci_dma) ──────────────────────────── */
#define XG_DMA_MOCK_MMIO_SIZE (64 * 1024)
static uint8_t s_mock_mmio[XG_DMA_MOCK_MMIO_SIZE];

/* Trace events */
enum trace_op {
    TRACE_NONE = 0,
    TRACE_CLEAN,
    TRACE_PREPARE_IN,
    TRACE_INVALIDATE_IN,
    TRACE_DOORBELL,
};

struct trace_entry {
    enum trace_op op;
    uintptr_t cpu;
    size_t size;
    uint32_t val;
};

#define MAX_TRACE 256
static struct trace_entry s_trace[MAX_TRACE];
static size_t s_trace_len = 0;

static void trace_push(enum trace_op op, uintptr_t cpu, size_t size, uint32_t val)
{
    if (s_trace_len < MAX_TRACE) {
        s_trace[s_trace_len++] = (struct trace_entry){
            .op = op, .cpu = cpu, .size = size, .val = val
        };
    }
}

static bool s_inject_hcrst_hang = false;
static bool s_inject_hch_hang = false;
static bool s_inject_run_hang = false;

/* Mock allocator with non-identity bus offset */
#define MOCK_PHYS_BASE 0x100000ULL
#define MOCK_BUS_OFFSET 0x2000000ULL /* phys=0x100000 -> bus=0x2100000 */
#define MAX_DMA_ALLOCS 32

struct mock_alloc_rec {
    void *cpu;
    uint64_t phys;
    uint64_t bus;
    size_t size;
    bool active;
};

static struct mock_alloc_rec s_allocs[MAX_DMA_ALLOCS];
static uint64_t s_next_phys = MOCK_PHYS_BASE;
static uint64_t s_forced_bus = 0;
static size_t s_active_allocs = 0;
static uint64_t s_last_freed_phys = 0;

static int mock_dma_alloc(void *ctx, size_t bytes, size_t align, struct xhci_dma_buf *out)
{
    (void)ctx;
    if (align < 4096) align = 4096;
    size_t alloc_sz = (bytes + 4095U) & ~4095ULL;
    void *cpu = calloc(1, alloc_sz);
    if (!cpu) return -ENOMEM;

    s_next_phys = (s_next_phys + (uint64_t)align - 1ULL) & ~((uint64_t)align - 1ULL);
    uint64_t phys = s_next_phys;
    s_next_phys += alloc_sz;
    uint64_t bus = s_forced_bus ? s_forced_bus : (phys + MOCK_BUS_OFFSET);

    for (size_t i = 0; i < MAX_DMA_ALLOCS; i++) {
        if (!s_allocs[i].active) {
            s_allocs[i] = (struct mock_alloc_rec){
                .cpu = cpu, .phys = phys, .bus = bus, .size = bytes, .active = true
            };
            s_active_allocs++;
            break;
        }
    }

    out->cpu = cpu;
    out->phys = phys;
    out->bus = bus;
    out->size = bytes;
    out->cookie = cpu;
    return 0;
}

static void mock_dma_free(void *ctx, struct xhci_dma_buf *buf)
{
    (void)ctx;
    if (!buf || !buf->cpu) return;
    s_last_freed_phys = buf->phys;
    for (size_t i = 0; i < MAX_DMA_ALLOCS; i++) {
        if (s_allocs[i].active && s_allocs[i].cpu == buf->cpu) {
            assert_eq(s_allocs[i].phys, buf->phys);
            s_allocs[i].active = false;
            s_active_allocs--;
            break;
        }
    }
    free(buf->cpu);
}

static void mock_dma_sync(void *ctx, void *cpu, size_t size, enum xhci_dma_sync_op op)
{
    (void)ctx;
    enum trace_op top = TRACE_NONE;
    if (op == XHCI_DMA_TO_DEVICE) top = TRACE_CLEAN;
    else if (op == XHCI_DMA_PREPARE_FROM_DEVICE) top = TRACE_PREPARE_IN;
    else if (op == XHCI_DMA_COMPLETE_FROM_DEVICE) top = TRACE_INVALIDATE_IN;
    trace_push(top, (uintptr_t)cpu, size, 0);
}

static const struct xhci_dma_ops s_mock_dma_ops = {
    .alloc = mock_dma_alloc,
    .free = mock_dma_free,
    .sync = mock_dma_sync,
};

/* Mock PCI backend */
static uint32_t s_mock_cmd_sts = 0xFFFF0000U; /* Non-zero W1C Status bits */
static uint32_t s_cmd_writes[32];
static size_t s_cmd_write_count = 0;

static int mock_pci_read32(uint16_t d, uint8_t b, uint8_t s, uint8_t f, uint16_t off,
                           uint32_t *val, enum pci_error_scope *scope)
{
    (void)d; (void)b; (void)s; (void)f; (void)scope;
    if (off == 0x04) *val = s_mock_cmd_sts;
    else *val = 0;
    return 0;
}

static int mock_pci_write32(uint16_t d, uint8_t b, uint8_t s, uint8_t f, uint16_t off,
                            uint32_t val, enum pci_error_scope *scope)
{
    (void)d; (void)b; (void)s; (void)f; (void)scope;
    if (off == 0x04) {
        if (s_cmd_write_count < 32) s_cmd_writes[s_cmd_write_count++] = val;
        assert_eq(0U, val >> 16); /* High 16 Status W1C bits must be zero */
        s_mock_cmd_sts = (s_mock_cmd_sts & 0xFFFF0000U) | (val & 0xFFFFU);
    }
    return 0;
}

static int mock_pci_map_mmio(uint16_t domain, uint64_t cpu_phys, uint64_t length, void **out_virt)
{
    (void)domain; (void)cpu_phys;
    if (length > XG_DMA_MOCK_MMIO_SIZE) return -ENOENT;
    *out_virt = s_mock_mmio;
    return 0;
}

static const struct pci_backend s_mock_backend = {
    .read32 = mock_pci_read32,
    .write32 = mock_pci_write32,
    .map_mmio = mock_pci_map_mmio,
};

static bool s_inject_bot_runaway = false;
static struct xhci_controller *s_bot_ctrl = NULL;

static uint32_t s_usb_msc_probe_boot_ids[16];
static size_t s_usb_msc_probe_count = 0;

/* ── HID service group state (test_xhci_hid_service) ──────────── */
static struct xhci_controller *s_active_ctrls[4];
static uint8_t s_active_ctrl_count = 0;

static uint32_t s_kbd_deliveries = 0;
static input_ps2_frame_t s_last_kbd_frames[32];
static uint32_t s_last_kbd_count = 0;
static uint32_t s_kbd_release_deliveries = 0;

static uint32_t s_mouse_deliveries = 0;
static mouse_event_t s_last_mouse_ev;
static uint32_t s_mouse_release_deliveries = 0;

static uint64_t hs_now_ns = 10000000ULL;
static bool s_fail_next_alloc = false;
static int s_kthread_creates = 0;

struct recorded_setup {
    uint8_t slot;
    uint8_t type;
    uint8_t request;
    uint16_t value;
    uint16_t index;
    uint16_t length;
};

static struct recorded_setup s_setups[32];
static uint32_t s_setup_count = 0;
static uint8_t s_stall_slot = 0;
static uint16_t s_stall_iface = 0xFFFFU;
static uint32_t s_hub_ep0_writes = 0;
static uint8_t s_hub_slot_id = 0;
static uint32_t s_db_writes[33][32];
static bool s_auto_complete_ep0 = true;

struct hs_mock_hw {
    struct pci_device pdev;
    struct xhci_controller ctrl;
    struct xhci_slot slots[6];
    struct xhci_ep_ring *ep_rings_storage[6][16];
    struct xhci_ep_ring rings[6][16];
    uint8_t *cmd_ring;
    uint8_t *event_ring;
    uint8_t *ep0_rings[6];
    uint8_t *dma_bufs[6];
    uint8_t *dev_ctxs[6];
    uint8_t *in_ctxs[6];
    uint8_t *intr_rings[6][16];
    uint32_t db_regs[64];
    uint8_t rt_regs[128];
    uint8_t op_regs[0x500];
    uint32_t evt_write_idx;
    uint8_t evt_write_cycle;
};

static struct hs_mock_hw *s_hw_list[4];
static uint8_t s_hw_count = 0;

/* ── Interrupt-IN group state (test_xhci_intr_in) ─────────────── */
static uint64_t ii_now_ns = 1000000ULL;
static uint32_t s_db_total_writes = 0;
static uint32_t s_db_slot_dci_writes[33][32];
static uint64_t s_tracked_phys = 0;
static uint32_t s_tracked_free_count = 0;
static bool s_force_high_alloc = false;

enum mock_db_mode {
    MOCK_DB_NONE = 0,
    MOCK_DB_CMD_WITH_HID_FIRST,
    MOCK_DB_EP0_WITH_HID_FIRST,
    MOCK_DB_BULK_WITH_HID_FIRST,
    MOCK_DB_STOP_EP0_WITH_HID_FIRST,
    MOCK_DB_RECOVER_BULK_WITH_HID_FIRST,
    MOCK_DB_DISABLE_SLOT_FAIL,
    MOCK_DB_DISABLE_SLOT_OK,
};

static struct {
    enum mock_db_mode mode;
    struct xhci_controller *ctrl;
    uint32_t evt_write_idx;
    uint8_t evt_write_cycle;
    uint64_t hid_trb_phys;
    uint8_t hid_slot;
    uint8_t hid_dci;
    uint32_t hid_residual;
    uint32_t hid_cc;
    uint8_t hid_payload[8];
    uint8_t bulk_dci;
    uint64_t bulk_trb_phys;
    uint32_t cmd_seq;
} s_mock;

/* ── RP1 topology group state (test_aarch64_rp1_topology) ─────── */
static struct aarch64_rp1_irq_desc g_stub_irq_desc;

struct mapped_span {
    uint64_t base;
    uint64_t size;
};
static struct mapped_span g_mapped[16];
static unsigned g_mapped_count;
static int g_mmio_init_rc;
static uint64_t g_reject_ram_pa;
static uint64_t g_reject_ram_size;

struct fake_hw {
    uint32_t rc[0x10000 / 4];
    uint32_t ep_cfg[256 / 4];
    uint32_t mip[0x1000 / 4];
    uint32_t apb[0x1000 / 4];
    uint32_t msix_table[64 * 4];
    uint32_t msix_pba[4];
    uint32_t cur_sel;
    unsigned sel_writes;
    unsigned dma_reg_reads;
    unsigned table_pba_accesses;
    bool inject_sel_dirty;
};

static struct fake_hw g_hw;
static uint64_t g_test_rc_pa;
static uint64_t g_test_mip_pa;
static uint64_t g_test_bar0_pa;
static uint64_t g_test_bar1_pa;

static _Alignas(8) uint8_t s_rp1_topo_ext[128];

/* ── Shared logger / boot stubs (identical in TOPO and Q8B) ───── */
int g_log_level = 3;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

uint32_t num_cpus = 1U;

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

/* ══ Minimal FDT v17 builder (shared by RP1 xHCI + topology) ══ */
#define FDT_BEGIN_NODE 1U
#define FDT_END_NODE   2U
#define FDT_PROP       3U
#define FDT_END        9U

struct fdt_buf {
    uint8_t struct_buf[8192];
    uint32_t struct_len;
    char str_buf[1024];
    uint32_t str_len;
    uint8_t blob[16384];
    uint32_t blob_len;
};

static void fdt_be32_put(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void fdt_init(struct fdt_buf *f) { memset(f, 0, sizeof(*f)); }

static void fdt_u32(struct fdt_buf *f, uint32_t v)
{
    fdt_be32_put(f->struct_buf + f->struct_len, v);
    f->struct_len += 4U;
}

static uint32_t fdt_add_str(struct fdt_buf *f, const char *s)
{
    uint32_t off = 0U;
    while (off < f->str_len) {
        if (strcmp(f->str_buf + off, s) == 0)
            return off;
        off += (uint32_t)strlen(f->str_buf + off) + 1U;
    }
    uint32_t len = (uint32_t)strlen(s) + 1U;
    memcpy(f->str_buf + f->str_len, s, len);
    uint32_t ret = f->str_len;
    f->str_len += len;
    return ret;
}

static void fdt_begin(struct fdt_buf *f, const char *name)
{
    fdt_u32(f, FDT_BEGIN_NODE);
    uint32_t len = (uint32_t)strlen(name) + 1U;
    memcpy(f->struct_buf + f->struct_len, name, len);
    f->struct_len += len;
    while (f->struct_len & 3U)
        f->struct_buf[f->struct_len++] = 0U;
}

static void fdt_end(struct fdt_buf *f) { fdt_u32(f, FDT_END_NODE); }

static void fdt_prop(struct fdt_buf *f, const char *name, const void *val, uint32_t len)
{
    uint32_t soff = fdt_add_str(f, name);
    fdt_u32(f, FDT_PROP);
    fdt_u32(f, len);
    fdt_u32(f, soff);
    if (len > 0U)
        memcpy(f->struct_buf + f->struct_len, val, len);
    f->struct_len += len;
    while (f->struct_len & 3U)
        f->struct_buf[f->struct_len++] = 0U;
}

static void fdt_prop_u32(struct fdt_buf *f, const char *name, uint32_t v)
{
    uint8_t b[4];
    fdt_be32_put(b, v);
    fdt_prop(f, name, b, 4U);
}

static void fdt_prop_u64(struct fdt_buf *f, const char *name, uint64_t v)
{
    uint8_t b[8];
    fdt_be32_put(b, (uint32_t)(v >> 32));
    fdt_be32_put(b + 4, (uint32_t)v);
    fdt_prop(f, name, b, 8U);
}

static void fdt_prop_u32s(struct fdt_buf *f, const char *name, const uint32_t *vals, size_t n)
{
    uint8_t b[64];
    for (size_t i = 0; i < n; i++)
        fdt_be32_put(b + i * 4U, vals[i]);
    fdt_prop(f, name, b, (uint32_t)(n * 4U));
}

static uint32_t fdt_finish(struct fdt_buf *f)
{
    fdt_u32(f, FDT_END);
    uint32_t hdr_sz = 40U;
    uint32_t rsv_off = hdr_sz;
    uint32_t struct_off = rsv_off + 16U;
    uint32_t str_off = struct_off + f->struct_len;
    uint32_t total = str_off + f->str_len;

    memset(f->blob, 0, total);
    fdt_be32_put(f->blob + 0, 0xd00dfeedU);
    fdt_be32_put(f->blob + 4, total);
    fdt_be32_put(f->blob + 8, struct_off);
    fdt_be32_put(f->blob + 12, str_off);
    fdt_be32_put(f->blob + 16, rsv_off);
    fdt_be32_put(f->blob + 20, 17U);
    fdt_be32_put(f->blob + 24, 16U);
    fdt_be32_put(f->blob + 28, 0U);
    fdt_be32_put(f->blob + 32, f->str_len);
    fdt_be32_put(f->blob + 36, f->struct_len);
    memcpy(f->blob + struct_off, f->struct_buf, f->struct_len);
    memcpy(f->blob + str_off, f->str_buf, f->str_len);
    f->blob_len = total;
    return total;
}

/* ══ Per-device-flavor seams (rp1x_ / q8bx_ renames) ═════════ */

/* Read spy shared with kernel/driver/xhci_platform.c (OS01_XHCI_PLATFORM_READ_SPY),
 * compiled per flavor via -Dxhci_test_platform_read32={rp1x,q8bx}_test_platform_read32 */
uint32_t rp1x_test_platform_read32(volatile const void *addr);
uint32_t rp1x_test_platform_read32(volatile const void *addr)
{
    s_rp1_xhci_reads++;
    return *(volatile const uint32_t *)addr;
}

uint32_t q8bx_test_platform_read32(volatile const void *addr);
uint32_t q8bx_test_platform_read32(volatile const void *addr)
{
    s_q8b_xhci_reads++;
    return *(volatile const uint32_t *)addr;
}

/* ── RP1 xHCI flavor (test_aarch64_rp1_xhci) ──────────────────── */
void rp1x_aarch64_boot_mmio_ctx_init(void *ctx, const void *boot);
void rp1x_aarch64_boot_mmio_ctx_init(void *ctx, const void *boot) { (void)ctx; (void)boot; }
int rp1x_aarch64_boot_mmio_map(void *ctx, uint64_t pa, uint64_t sz, uint64_t flags);
int rp1x_aarch64_boot_mmio_map(void *ctx, uint64_t pa, uint64_t sz, uint64_t flags)
{ (void)ctx; (void)pa; (void)sz; (void)flags; return -ENODEV; }

const struct aarch64_rp1_xhci_desc *aarch64_rp1_xhci_desc_get(void) { return NULL; }
/* aarch64_rp1_xhci_dma_ops / _ctx / _set_window keep their REAL
 * kernel/arch/aarch64/driver/xhci_dma.c definitions (linked via
 * aarch64_xhci_dma_production.o): the original rp1-xhci group stubbed them
 * only because that binary lacked the object; the rp1 cases never
 * dereference the ops table (xhci_alloc_dma/free_dma are the rp1x counting
 * mocks), so binding the real symbols changes no asserted behavior. */

int rp1x_xhci_parse_capabilities(struct xhci_controller *ctrl);
int rp1x_xhci_parse_capabilities(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->mmio_virt) return -EINVAL;
    s_rp1_parse_calls++;
    s_rp1_last_ctrl = ctrl;
    ctrl->op_regs = ctrl->mmio_virt + 0x20U;
    ctrl->max_slots = 8;
    ctrl->max_ports = 2;
    return 0;
}
int rp1x_xhci_reset(struct xhci_controller *ctrl) { (void)ctrl; return 0; }
int rp1x_xhci_stop(struct xhci_controller *ctrl)
{
    if (!ctrl) return 0;
    if (s_rp1_stop_timeout) {
        ctrl->halted_confirmed = false;
        return -ETIMEDOUT;
    }
    ctrl->halted_confirmed = true;
    s_rp1_stop_calls++;
    return 0;
}
int rp1x_xhci_alloc_dma(struct xhci_controller *ctrl) { (void)ctrl; s_rp1_alloc_calls++; return 0; }
void rp1x_xhci_free_dma(struct xhci_controller *ctrl) { (void)ctrl; s_rp1_free_dma_calls++; }
int rp1x_xhci_program_rings(struct xhci_controller *ctrl) { (void)ctrl; return 0; }
int rp1x_xhci_run(struct xhci_controller *ctrl) { if (ctrl) ctrl->running = true; return 0; }
void rp1x_xhci_probe_ports(struct xhci_controller *ctrl) { (void)ctrl; s_rp1_ports_calls++; }
int rp1x_xhci_publish_controller(struct xhci_controller *ctrl)
{
    s_rp1_publish_calls++;
    if (s_rp1_publish_enospc)
        return -ENOSPC;
    if (s_rp1_pub_count < 4)
        s_rp1_pub_ctrls[s_rp1_pub_count++] = ctrl;
    return 0;
}
void rp1x_xhci_unpublish_controller(struct xhci_controller *ctrl)
{
    (void)ctrl;
}

/* ── Q8B xHCI flavor (test_q8b_xhci_attach) ───────────────────── */
int q8bx_xhci_parse_capabilities(struct xhci_controller *ctrl);
int q8bx_xhci_parse_capabilities(struct xhci_controller *ctrl)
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

int q8bx_xhci_stop(struct xhci_controller *ctrl)
{
    if (s_stop_timeout) {
        ctrl->halted_confirmed = false;
        return -ETIMEDOUT;
    }
    ctrl->halted_confirmed = true;
    ctrl->running = false;
    return 0;
}

int q8bx_xhci_reset(struct xhci_controller *ctrl)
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

int q8bx_xhci_alloc_dma(struct xhci_controller *ctrl)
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

void q8bx_xhci_free_dma(struct xhci_controller *ctrl)
{
    s_free_dma_halt_confirmed = ctrl ? ctrl->halted_confirmed : false;
    if (ctrl->dma_ops && ctrl->dma_ops->free && ctrl->dcbaa_dma.phys != 0ULL) {
        ctrl->dma_ops->free(ctrl->dma_ctx, &ctrl->dcbaa_dma);
        memset(&ctrl->dcbaa_dma, 0, sizeof(ctrl->dcbaa_dma));
    }
}

int q8bx_xhci_program_rings(struct xhci_controller *ctrl)
{
    (void)ctrl;
    s_q8b_program_calls++;
    if (s_program_fail_rc != 0)
        return s_program_fail_rc;
    return 0;
}

int q8bx_xhci_run(struct xhci_controller *ctrl)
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

int q8bx_xhci_publish_controller(struct xhci_controller *ctrl)
{
    s_q8b_publish_calls++;
    if (s_publish_enospc || s_published_count >= 4U)
        return -ENOSPC;
    s_published_ctrls[s_published_count++] = ctrl;
    return 0;
}
void q8bx_xhci_unpublish_controller(struct xhci_controller *ctrl)
{
    (void)ctrl;
}

void q8bx_xhci_probe_ports(struct xhci_controller *ctrl)
{
    s_q8b_ports_calls++;
    if (s_probe_poison) {
        ctrl->poisoned = true;
        ctrl->dma_retained = true;
    }
}

bool q8bx_xhci_slot_transport_usable(const struct xhci_controller *ctrl, uint8_t slot_id)
{
    (void)ctrl; (void)slot_id;
    return ctrl && !ctrl->poisoned && !ctrl->halted_confirmed;
}

uint8_t q8bx_xhci_speed_class(const struct xhci_controller *ctrl, uint32_t port, uint8_t speed)
{
    (void)ctrl; (void)port;
    return speed;
}

int q8bx_xhci_control_no_data(struct xhci_controller *c, uint8_t slot, uint8_t type,
                              uint8_t req, uint16_t val, uint16_t idx)
{
    (void)c; (void)slot; (void)type; (void)req; (void)val; (void)idx;
    return 0;
}

int q8bx_xhci_bulk_transfer(struct xhci_controller *c, uint8_t slot, uint8_t dci,
                            void *buf, size_t len, size_t *actual)
{
    (void)c; (void)slot; (void)dci; (void)buf; (void)len; (void)actual;
    return 0;
}

int q8bx_xhci_clear_halt(struct xhci_controller *c, uint8_t slot, uint8_t ep_addr)
{
    (void)c; (void)slot; (void)ep_addr;
    return 0;
}

int q8bx_xhci_recover_bulk_timeout(struct xhci_controller *c, uint8_t slot, uint8_t dci)
{
    (void)c; (void)slot; (void)dci;
    return 0;
}

int q8bx_usb_msc_probe(const struct usb_msc_transport *transport, uint8_t iface,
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

/* ── DMA group plain seams (test_xhci_dma) ────────────────────── */
int usb_msc_probe(const struct usb_msc_transport *transport, uint8_t iface_num,
                  uint8_t bulk_in_ep, uint8_t bulk_out_ep,
                  const char *disk_name, block_device_t **out_bdev)
{
    (void)iface_num; (void)bulk_in_ep; (void)bulk_out_ep;
    (void)disk_name; (void)out_bdev;
    if (s_usb_msc_probe_count < 16)
        s_usb_msc_probe_boot_ids[s_usb_msc_probe_count++] =
            transport ? transport->boot_source_id : 0u;
    if (s_inject_bot_runaway && s_bot_ctrl) {
        s_bot_ctrl->poisoned = true;
        s_bot_ctrl->dma_retained = true;
        return -ETIMEDOUT;
    }
    return 0;
}

const struct pci_backend *arch_pci_backend(void) { return &s_mock_backend; }
bool aarch64_pcie_xhci_bar0_ready(const struct pci_device *pdev) { (void)pdev; return true; }

/* ── HID service group seams (test_xhci_hid_service) ──────────── */
static void assert_no_io_lock_held(void)
{
    for (uint8_t i = 0; i < s_active_ctrl_count; i++) {
        if (s_active_ctrls[i]) {
            assert_eq(0, s_active_ctrls[i]->io_lock.owner);
        }
    }
}

void input_route_keyboard_usb_frames(const input_ps2_frame_t *frames, size_t count)
{
    assert_no_io_lock_held();
    s_kbd_deliveries++;
    s_last_kbd_count = (uint32_t)(count < 32 ? count : 32);
    if (frames && s_last_kbd_count > 0) {
        memcpy(s_last_kbd_frames, frames, s_last_kbd_count * sizeof(input_ps2_frame_t));
        bool all_break = true;
        for (size_t i = 0; i < count; i++) {
            if (frames[i].is_make != 0) {
                all_break = false;
                break;
            }
        }
        if (all_break) {
            s_kbd_release_deliveries++;
        }
    }
}

void input_route_mouse_usb_event(const mouse_event_t *event)
{
    assert_no_io_lock_held();
    s_mouse_deliveries++;
    if (event) {
        s_last_mouse_ev = *event;
        if (event->dx == 0 && event->dy == 0 && event->wheel == 0 && event->buttons == 0) {
            s_mouse_release_deliveries++;
        }
    }
}

int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, uint32_t cpu)
{
    (void)fn;
    (void)arg;
    (void)cpu;
    s_kthread_creates++;
    return 42;
}

static void hs_hw_push_event(struct hs_mock_hw *hw, uint64_t param, uint32_t status, uint32_t ctl_no_cycle)
{
    uint32_t idx = hw->evt_write_idx;
    struct xhci_trb *ev = &((struct xhci_trb *)hw->ctrl.event_ring_dma.cpu)[idx];
    ev->parameter = param;
    ev->status = status;
    uint32_t *ctrl_ptr = (uint32_t *)((uint8_t *)ev + offsetof(struct xhci_trb, control));
    __atomic_store_n(ctrl_ptr,
                     (ctl_no_cycle & ~XHCI_TRB_CYCLE_BIT) |
                     (hw->evt_write_cycle ? XHCI_TRB_CYCLE_BIT : 0U),
                     __ATOMIC_RELEASE);
    idx = (idx + 1U) % XHCI_TRB_RING_SIZE;
    if (idx == 0) hw->evt_write_cycle ^= 1U;
    hw->evt_write_idx = idx;
}

static void hs_hw_push_intr_event(struct hs_mock_hw *hw, uint8_t slot, uint8_t dci,
                                  const uint8_t *data, uint16_t len, uint32_t cc)
{
    struct xhci_slot *s = hw->ctrl.slots[slot];
    struct xhci_ep_ring *r = s->ep_rings[dci];
    if (data && len > 0 && r->intr_buf_dma.cpu) {
        memcpy(r->intr_buf_dma.cpu, data, len);
    }
    uint32_t residual = (r->max_packet_size >= len) ? (r->max_packet_size - len) : 0U;
    uint32_t st = ((cc & 0xFFU) << 24) | (residual & 0xFFFFFFU);
    uint32_t ctl = ((uint32_t)slot << 24) | ((uint32_t)dci << 16) |
                   (XHCI_TRB_TYPE_TRANSFER_EVT << 10);
    hs_hw_push_event(hw, r->intr_pending_trb_bus, st, ctl);
}

/* ── Interrupt-IN group seams (test_xhci_intr_in) ─────────────── */
static void ii_mock_push_event(uint64_t param, uint32_t status, uint32_t control_no_cycle)
{
    uint32_t idx = s_mock.evt_write_idx;
    struct xhci_trb *ev = &((struct xhci_trb *)s_mock.ctrl->event_ring_dma.cpu)[idx];
    ev->parameter = param;
    ev->status = status;
    uint32_t *ctrl_ptr = (uint32_t *)((uint8_t *)ev + offsetof(struct xhci_trb, control));
    __atomic_store_n(ctrl_ptr,
                     (control_no_cycle & ~XHCI_TRB_CYCLE_BIT) |
                     (s_mock.evt_write_cycle ? XHCI_TRB_CYCLE_BIT : 0U),
                     __ATOMIC_RELEASE);

    idx = (idx + 1U) % XHCI_TRB_RING_SIZE;
    if (idx == 0) {
        s_mock.evt_write_cycle ^= 1U;
    }
    s_mock.evt_write_idx = idx;
}

static void ii_mock_push_hid_event(void)
{
    struct xhci_slot *s = s_mock.ctrl->slots[s_mock.hid_slot];
    struct xhci_ep_ring *r = s->ep_rings[s_mock.hid_dci];
    if (r && r->intr_buf_dma.cpu) {
        memcpy(r->intr_buf_dma.cpu, s_mock.hid_payload, sizeof(s_mock.hid_payload));
    }
    uint32_t st = ((s_mock.hid_cc & 0xFFU) << 24) | (s_mock.hid_residual & 0xFFFFFFU);
    uint32_t ctl = ((uint32_t)s_mock.hid_slot << 24) |
                   ((uint32_t)s_mock.hid_dci << 16) |
                   (XHCI_TRB_TYPE_TRANSFER_EVT << 10);
    ii_mock_push_event(s_mock.hid_trb_phys, st, ctl);
}

/* ── RP1 topology group seams (test_aarch64_rp1_topology) ─────── */
const struct aarch64_rp1_irq_desc *aarch64_rp1_irq_desc_get(void)
{
    return &g_stub_irq_desc;
}

void *aarch64_rp1_test_pa_to_va(uint64_t pa)
{
    if (pa >= g_test_rc_pa && pa < g_test_rc_pa + 0x10000ULL)
        return (uint8_t *)g_hw.rc + (pa - g_test_rc_pa);
    if (pa >= g_test_mip_pa && pa < g_test_mip_pa + 0x1000ULL)
        return (uint8_t *)g_hw.mip + (pa - g_test_mip_pa);
    if (pa >= g_test_bar1_pa + 0x108000ULL && pa < g_test_bar1_pa + 0x109000ULL)
        return (uint8_t *)g_hw.apb + (pa - (g_test_bar1_pa + 0x108000ULL));
    if (pa >= g_test_bar0_pa && pa < g_test_bar0_pa + 0x2000ULL) {
        g_hw.table_pba_accesses++;
        return (uint8_t *)g_hw.msix_table + (pa - g_test_bar0_pa);
    }
    if (pa >= g_test_bar0_pa + 0x2000ULL && pa < g_test_bar0_pa + 0x4000ULL) {
        g_hw.table_pba_accesses++;
        return (uint8_t *)g_hw.msix_pba + (pa - (g_test_bar0_pa + 0x2000ULL));
    }
    return NULL;
}

/* ══ Shared mock layer: dispatchers (verbatim per-mode bodies) ══ */

void *kmalloc(size_t size)
{
    if (xg_mode == XG_MODE_RP1)
        return malloc(size);
    if (xg_mode == XG_MODE_DMA)
        return malloc(size ? size : 1);
    /* Q8B / HIDDESC / HIDSVC / INTRIN (TOPO never reaches it) */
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
    if (xg_mode == XG_MODE_RP1) {
        s_rp1_kfree_calls++;
        free(ptr);
        return 0;
    }
    if (xg_mode == XG_MODE_Q8B) {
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
    /* DMA / HIDDESC / HIDSVC / INTRIN */
    free(ptr);
    return 1;
}

uint64_t alloc_4k_page(void)
{
    if (xg_mode == XG_MODE_Q8B) {
        void *p = aligned_alloc(4096U, 4096U);
        if (!p) return 0;
        memset(p, 0, 4096U);
        s_active_dma_allocs++;
        return (uint64_t)(uintptr_t)p;
    }
    if (xg_mode == XG_MODE_HIDSVC) {
        if (s_fail_next_alloc) {
            s_fail_next_alloc = false;
            return 0;
        }
        void *p = aligned_alloc(4096, 4096);
        if (p) memset(p, 0, 4096);
        return (uint64_t)(uintptr_t)p;
    }
    if (xg_mode == XG_MODE_INTRIN) {
        if (s_force_high_alloc) {
            return 0x100001000ULL;
        }
        void *p = aligned_alloc(4096, 4096);
        if (p) memset(p, 0, 4096);
        return (uint64_t)(uintptr_t)p;
    }
    /* DMA / HIDDESC (RP1 / TOPO never reach it) */
    {
        void *p = aligned_alloc(4096, 4096);
        if (p) memset(p, 0, 4096);
        return (uint64_t)(uintptr_t)p;
    }
}

void free_4k_page(uint64_t phys)
{
    if (xg_mode == XG_MODE_Q8B) {
        free((void *)(uintptr_t)phys);
        if (s_active_dma_allocs > 0U)
            s_active_dma_allocs--;
        return;
    }
    if (xg_mode == XG_MODE_HIDSVC) {
        if (!phys) return;
        free((void *)(uintptr_t)phys);
        return;
    }
    if (xg_mode == XG_MODE_INTRIN) {
        if (!phys) return;
        if (s_tracked_phys && phys == s_tracked_phys) {
            s_tracked_free_count++;
        }
        if (phys == 0x100001000ULL) return;
        free((void *)(uintptr_t)phys);
        return;
    }
    /* DMA / HIDDESC (RP1 / TOPO never reach it) */
    free((void *)(uintptr_t)phys);
}

uint64_t alloc_4k_page_in_range(uint64_t min_pa, uint64_t limit_pa)
{
    if (xg_mode == XG_MODE_Q8B) {
        (void)min_pa; (void)limit_pa;
        return alloc_4k_page();
    }
    /* DMA / HIDDESC (others never reach it) */
    {
        uint64_t pa = alloc_4k_page();
        if (!pa)
            return 0;
        if (pa < min_pa || pa >= limit_pa || pa + 4096ULL > limit_pa) {
            free_4k_page(pa);
            return 0;
        }
        return pa;
    }
}

struct Page *alloc_pages_in_range(int zone, int order, uint64_t flags,
                                  uint64_t min_pa, uint64_t limit_pa)
{
    if (xg_mode == XG_MODE_Q8B) {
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
    /* DMA / HIDDESC (others never reach it) */
    {
        (void)zone; (void)flags;
        size_t sz = (size_t)4096U << (unsigned)order;
        void *mem = aligned_alloc(sz, sz);
        if (!mem)
            return NULL;
        uint64_t pa = (uint64_t)(uintptr_t)mem;
        if (pa < min_pa || pa >= limit_pa || pa + sz > limit_pa) {
            free(mem);
            return NULL;
        }
        struct Page *pg = calloc(1, sizeof(*pg));
        if (!pg) {
            free(mem);
            return NULL;
        }
        pg->phy_address = pa;
        s_active_allocs++;
        return pg;
    }
}

void free_pages(struct Page *page, int order)
{
    if (xg_mode == XG_MODE_Q8B) {
        (void)order;
        if (!page) return;
        free((void *)(uintptr_t)page->phy_address);
        free(page);
        if (s_active_dma_allocs > 0U)
            s_active_dma_allocs--;
        return;
    }
    /* DMA / HIDDESC (others never reach it) */
    {
        (void)order;
        if (!page)
            return;
        free((void *)(uintptr_t)page->phy_address);
        free(page);
        if (s_active_allocs > 0U)
            s_active_allocs--;
    }
}

uint64_t arch_clocksource_read_ns(void)
{
    if (xg_mode == XG_MODE_Q8B) {
        s_clock_ns += 1000000ULL;
        return s_clock_ns;
    }
    if (xg_mode == XG_MODE_HIDSVC) {
        hs_now_ns += 1000ULL;
        return hs_now_ns;
    }
    if (xg_mode == XG_MODE_INTRIN) {
        ii_now_ns += 1000ULL;
        return ii_now_ns;
    }
    /* DMA / RP1 / TOPO / HIDDESC: the weak kernel/driver/xhci.c zero-clock
     * these groups originally linked. */
    return 0;
}

void device_fail_unsafe(struct device *dev, const char *reason)
{
    if (xg_mode == XG_MODE_RP1) {
        (void)dev; (void)reason;
        s_rp1_fatal_calls++;
        return;
    }
    if (xg_mode == XG_MODE_Q8B) {
        (void)dev;
        snprintf(s_fatal_reason, sizeof(s_fatal_reason), "%s", reason ? reason : "");
        s_fatal_calls++;
        if (s_fatal_armed)
            longjmp(s_fatal_jmp, 1);
        return;
    }
    /* DMA / HIDDESC / HIDSVC / INTRIN / TOPO */
    (void)dev; (void)reason;
}

uint8_t xhci_controller_count(void)
{
    if (xg_mode == XG_MODE_Q8B)
        return s_published_count;
    if (xg_mode == XG_MODE_HIDSVC)
        return s_active_ctrl_count;
    /* DMA / HIDDESC / INTRIN / RP1 / TOPO: the weak kernel/driver/xhci.c
     * fallback these groups originally resolved.  No case in those modes
     * observes the value. */
    return 0;
}

struct xhci_controller *xhci_controller_get(uint8_t index)
{
    if (xg_mode == XG_MODE_Q8B)
        return (index < s_published_count) ? s_published_ctrls[index] : NULL;
    if (xg_mode == XG_MODE_HIDSVC) {
        if (index >= s_active_ctrl_count) return NULL;
        return s_active_ctrls[index];
    }
    return NULL;
}

void mock_xhci_write32(volatile void *addr, uint32_t val)
{
    if (xg_mode == XG_MODE_DMA) {
        *(volatile uint32_t *)addr = val;
        uintptr_t offset = (uintptr_t)addr - (uintptr_t)s_mock_mmio;

        if (offset >= 0x400 && offset < 0x500) {
            trace_push(TRACE_DOORBELL, (uintptr_t)addr, 4, val);
        }

        if (offset == 0x20 + XHCI_OP_USBCMD) {
            volatile uint32_t *sts = (volatile uint32_t *)(s_mock_mmio + 0x20 + XHCI_OP_USBSTS);
            if ((val & XHCI_CMD_HCRST) && !s_inject_hcrst_hang) {
                *(volatile uint32_t *)addr &= ~XHCI_CMD_HCRST;
                *sts &= ~XHCI_STS_CNR;
                *sts |= XHCI_STS_HCH;
            }
            if (!(val & XHCI_CMD_RS)) {
                if (!s_inject_hch_hang)
                    *sts |= XHCI_STS_HCH;
            } else if (!s_inject_run_hang) {
                *sts &= ~XHCI_STS_HCH;
            }
        }
        return;
    }
    if (xg_mode == XG_MODE_HIDSVC) {
        for (uint8_t h = 0; h < s_hw_count; h++) {
            struct hs_mock_hw *hw = s_hw_list[h];
            struct xhci_controller *c = &hw->ctrl;
            uintptr_t a = (uintptr_t)addr;
            if (c->op_regs) {
                uintptr_t pbase = (uintptr_t)(c->op_regs + 0x400);
                if (a >= pbase && a < pbase + 8 * 0x10 && ((a - pbase) % 0x10) == 0) {
                    uint32_t cur = *(volatile uint32_t *)addr;
                    /* RW1C bits: writing 1 clears, writing 0 preserves */
                    cur &= ~(val & XHCI_PORTSC_RW1C_MASK);
                    if (val & XHCI_PORTSC_PR) {
                        /* Simulate reset completion: PR self-clears, PRC & PED set */
                        cur &= ~XHCI_PORTSC_PR;
                        cur |= XHCI_PORTSC_PRC | XHCI_PORTSC_PED;
                    }
                    *(volatile uint32_t *)addr = cur;
                    return;
                }
            }
        }

        *(volatile uint32_t *)addr = val;

        for (uint8_t h = 0; h < s_hw_count; h++) {
            struct hs_mock_hw *hw = s_hw_list[h];
            struct xhci_controller *c = &hw->ctrl;
            if (!c->db_regs) continue;
            uintptr_t a = (uintptr_t)addr;
            uintptr_t db_base = (uintptr_t)c->db_regs;
            if (a < db_base || a >= db_base + 33 * 4) continue;

            uint32_t slot = (uint32_t)((a - db_base) / 4);
            uint32_t dci = val & 0xFFU;
            if (slot < 33 && dci < 32) {
                s_db_writes[slot][dci]++;
            }

            if (slot >= 1 && slot <= 5 && dci == 1 && s_auto_complete_ep0) {
                if (slot == s_hub_slot_id) {
                    s_hub_ep0_writes++;
                }
                struct xhci_slot *s = c->slots[slot];
                if (s && s->ep0_ring_dma.cpu) {
                    uint32_t status_idx = (s->ep0_ring_enqueue == 0) ? (XHCI_TRB_RING_SIZE - 2) : (s->ep0_ring_enqueue - 1);
                    uint32_t setup_idx = (status_idx == 0) ? (XHCI_TRB_RING_SIZE - 2) : (status_idx - 1);
                    struct xhci_trb *setup_trb = &((struct xhci_trb *)s->ep0_ring_dma.cpu)[setup_idx];
                    uint64_t p = setup_trb->parameter;
                    uint8_t rtype = (uint8_t)(p & 0xFFU);
                    uint8_t req = (uint8_t)((p >> 8) & 0xFFU);
                    uint16_t wval = (uint16_t)((p >> 16) & 0xFFFFU);
                    uint16_t widx = (uint16_t)((p >> 32) & 0xFFFFU);
                    uint16_t wlen = (uint16_t)((p >> 48) & 0xFFFFU);

                    if (s_setup_count < 32) {
                        s_setups[s_setup_count++] = (struct recorded_setup){
                            .slot = (uint8_t)slot,
                            .type = rtype,
                            .request = req,
                            .value = wval,
                            .index = widx,
                            .length = wlen
                        };
                    }

                    uint32_t cc = XHCI_COMP_SUCCESS;
                    if (slot == s_stall_slot && widx == s_stall_iface) {
                        cc = XHCI_COMP_STALL;
                    }
                    uint64_t status_phys = s->ep0_ring_dma.bus + (uint64_t)status_idx * sizeof(struct xhci_trb);
                    hs_hw_push_event(hw, status_phys, (cc << 24),
                                     (slot << 24) | (1U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
                }
            }
            break;
        }
        return;
    }
    if (xg_mode == XG_MODE_INTRIN) {
        *(volatile uint32_t *)addr = val;

        struct xhci_controller *c = s_mock.ctrl;
        if (!c || !c->db_regs) return;

        uintptr_t a = (uintptr_t)addr;
        uintptr_t db_base = (uintptr_t)c->db_regs;
        if (a < db_base || a >= db_base + 33 * 4) return;

        uint32_t slot = (uint32_t)((a - db_base) / 4);
        uint32_t dci = val & 0xFFU;
        s_db_total_writes++;
        if (slot < 33 && dci < 32) {
            s_db_slot_dci_writes[slot][dci]++;
        }

        if (slot == 0) {
            /* Command doorbell */
            uint32_t cmd_idx = (c->cmd_ring_enqueue == 0) ? (XHCI_TRB_RING_SIZE - 2) : (c->cmd_ring_enqueue - 1);
            uint64_t cmd_phys = c->cmd_ring_dma.bus + (uint64_t)cmd_idx * sizeof(struct xhci_trb);
            uint32_t cmd_type = (((struct xhci_trb *)c->cmd_ring_dma.cpu)[cmd_idx].control >> 10) & 0x3FU;

            if (s_mock.mode == MOCK_DB_CMD_WITH_HID_FIRST) {
                ii_mock_push_hid_event();
                ii_mock_push_event(cmd_phys, (XHCI_COMP_SUCCESS << 24),
                                   (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10));
                s_mock.mode = MOCK_DB_NONE;
            } else if (s_mock.mode == MOCK_DB_STOP_EP0_WITH_HID_FIRST &&
                       cmd_type == XHCI_TRB_TYPE_STOP_EP) {
                ii_mock_push_hid_event();
                ii_mock_push_event(0, (XHCI_COMP_STOPPED << 24),
                                   (3U << 24) | (1U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
                ii_mock_push_event(cmd_phys, (XHCI_COMP_SUCCESS << 24),
                                   (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10));
                s_mock.mode = MOCK_DB_NONE;
            } else if (s_mock.mode == MOCK_DB_RECOVER_BULK_WITH_HID_FIRST) {
                s_mock.cmd_seq++;
                if (cmd_type == XHCI_TRB_TYPE_STOP_EP) {
                    ii_mock_push_hid_event();
                    ii_mock_push_event(s_mock.bulk_trb_phys, (XHCI_COMP_STOPPED << 24),
                                       (1U << 24) | ((uint32_t)s_mock.bulk_dci << 16) |
                                       (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
                    ii_mock_push_event(cmd_phys, (XHCI_COMP_SUCCESS << 24),
                                       (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10));
                } else if (cmd_type == XHCI_TRB_TYPE_SET_TR_DEQ) {
                    ii_mock_push_event(cmd_phys, (XHCI_COMP_SUCCESS << 24),
                                       (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10));
                    s_mock.mode = MOCK_DB_NONE;
                }
            } else if (cmd_type == XHCI_TRB_TYPE_DISABLE_SLOT) {
                if (s_mock.mode == MOCK_DB_DISABLE_SLOT_FAIL) {
                    ii_mock_push_event(cmd_phys, (XHCI_COMP_SLOT_NOT_ENABLED << 24),
                                       (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10));
                } else if (s_mock.mode == MOCK_DB_DISABLE_SLOT_OK) {
                    ii_mock_push_event(cmd_phys, (XHCI_COMP_SUCCESS << 24),
                                       (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10));
                }
            }
        } else if (slot == 1 && dci == 1) {
            /* EP0 doorbell */
            if (s_mock.mode == MOCK_DB_EP0_WITH_HID_FIRST) {
                struct xhci_slot *s = c->slots[1];
                uint32_t status_idx = (s->ep0_ring_enqueue == 0) ? (XHCI_TRB_RING_SIZE - 2) : (s->ep0_ring_enqueue - 1);
                uint64_t status_phys = s->ep0_ring_dma.bus + (uint64_t)status_idx * sizeof(struct xhci_trb);
                ii_mock_push_hid_event();
                ii_mock_push_event(status_phys, (XHCI_COMP_SUCCESS << 24),
                                   (1U << 24) | (1U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
                s_mock.mode = MOCK_DB_NONE;
            }
        } else if (slot == 1 && dci == s_mock.bulk_dci) {
            /* Bulk doorbell */
            if (s_mock.mode == MOCK_DB_BULK_WITH_HID_FIRST) {
                struct xhci_slot *s = c->slots[1];
                struct xhci_ep_ring *br = s->ep_rings[dci];
                uint32_t trb_idx = (br->enqueue == 0) ? (XHCI_TRB_RING_SIZE - 2) : (br->enqueue - 1);
                uint64_t trb_phys = br->ring_dma.bus + (uint64_t)trb_idx * sizeof(struct xhci_trb);
                ii_mock_push_hid_event();
                ii_mock_push_event(trb_phys, (XHCI_COMP_SUCCESS << 24),
                                   (1U << 24) | ((uint32_t)dci << 16) |
                                   (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
                s_mock.mode = MOCK_DB_NONE;
            }
        }
        return;
    }
    /* Q8B / HIDDESC / RP1 / TOPO: plain store */
    *(volatile uint32_t *)addr = val;
}

/* Boot MMIO: TOPO records spans and injects faults; Q8B plain success.
 * The RP1 flavor keeps its different (void*) signature as
 * rp1x_aarch64_boot_mmio_* (bound via -D renames on rp1_xhci.c). */
int aarch64_boot_mmio_ctx_init(const struct boot_context *boot,
                               struct aarch64_boot_mmio_ctx *out)
{
    if (xg_mode == XG_MODE_TOPO) {
        (void)boot;
        g_mapped_count = 0;
        if (g_mmio_init_rc != 0)
            return g_mmio_init_rc;
        memset(out, 0, sizeof(*out));
        return 0;
    }
    /* Q8B (others never reach it) */
    (void)boot; (void)out;
    return 0;
}

int aarch64_boot_mmio_map(const struct aarch64_boot_mmio_ctx *ctx,
                          uint64_t base, uint64_t size)
{
    if (xg_mode == XG_MODE_TOPO) {
        (void)ctx;
        if (g_reject_ram_size != 0 &&
            base < g_reject_ram_pa + g_reject_ram_size &&
            base + size > g_reject_ram_pa)
            return -EFAULT;
        if (g_mapped_count < 16u) {
            g_mapped[g_mapped_count].base = base;
            g_mapped[g_mapped_count].size = size;
            g_mapped_count++;
        }
        return 0;
    }
    /* Q8B (others never reach it) */
    (void)ctx; (void)base; (void)size;
    return 0;
}


/* ══ Section 1: RP1 xHCI (hosttests/cases/test_aarch64_rp1_xhci.c) ══ */
/* Board attach entry: no header declaration, declared here for direct calls */
int rp1_xhci_attach_mmio(uint32_t index, volatile uint8_t *mmio,
                         uint64_t cpu_pa, uint64_t span);

static void build_valid_rpi5_dtb_ex(struct fdt_buf *f, bool include_disabled, bool bad_pci_cell, bool dup_range, bool wrong_rc,
                                    uint32_t intr_variant);

static void build_valid_rpi5_dtb(struct fdt_buf *f, bool include_disabled, bool bad_pci_cell, bool dup_range, bool wrong_rc)
{
    build_valid_rpi5_dtb_ex(f, include_disabled, bad_pci_cell, dup_range, wrong_rc, 0U);
}

/* intr_variant: 0 = no interrupts; 1 = valid <src 1> wired to RP1 phandle;
 * 2 = flags 4 (level-high, rejected); 3 = GIC-style 3-cell (rejected);
 * 4 = interrupt-parent points outside RP1 (rejected). */
static void build_valid_rpi5_dtb_ex(struct fdt_buf *f, bool include_disabled, bool bad_pci_cell, bool dup_range, bool wrong_rc,
                                    uint32_t intr_variant)
{
    fdt_init(f);
    fdt_begin(f, "");
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 2U);
    fdt_prop(f, "compatible", "raspberrypi,5-model-b\0brcm,bcm2712", 35U);

    fdt_begin(f, "axi");
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 1U);
    const uint32_t axi_ranges[] = { 0x00U, 0x00U, 0x10U, 0x00U, 0x04000000U };
    fdt_prop_u32s(f, "ranges", axi_ranges, 5U);

    fdt_begin(f, "pcie@120000");
    fdt_prop(f, "compatible", wrong_rc ? "pci-host-ecam-generic" : "brcm,bcm2712-pcie",
             wrong_rc ? 22U : 18U);
    fdt_prop(f, "status", "okay", 5U);
    fdt_prop_u32(f, "#address-cells", 3U);
    fdt_prop_u32(f, "#size-cells", 2U);
    const uint32_t rc_reg[] = { 0x00U, 0x00120000U, 0x00009310U };
    fdt_prop_u32s(f, "reg", rc_reg, 3U);

    fdt_begin(f, "rp1@0,0");
    if (intr_variant != 0U)
        fdt_prop_u32(f, "phandle", 0x1234U);
    if (intr_variant == 6U)
        fdt_prop_u32(f, "interrupt-parent", 0x1234U);
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 2U);
    /* child: (0x00, 0x00000000) <- parent PCI: (0x02000000, 0x1f, 0x00000000), size (0x0, 0x00400000) */
    const uint32_t rp1_ranges[] = {
        0x00U, 0x00000000U,
        bad_pci_cell ? 0x01000000U : 0x02000000U, 0x1fU, 0x00000000U,
        0x00U, 0x00400000U,
    };
    fdt_prop_u32s(f, "ranges", rp1_ranges, 7U);

    fdt_begin(f, "usb@200000");
    fdt_prop(f, "compatible", "snps,dwc3", 10U);
    fdt_prop(f, "status", "okay", 5U);
    fdt_prop(f, "dr_mode", "host", 5U);
    const uint32_t u0_reg[] = { 0x00U, 0x00200000U, 0x00U, 0x00100000U };
    fdt_prop_u32s(f, "reg", u0_reg, 4U);
    if (intr_variant != 0U) {
        /* variant 6 inherits interrupt-parent from the rp1 node */
        if (intr_variant != 6U)
            fdt_prop_u32(f, "interrupt-parent",
                         (intr_variant == 4U) ? 0x9999U : 0x1234U);
        if (intr_variant == 3U) {
            const uint32_t gic3[] = { 0x00U, 31U, 1U };
            fdt_prop_u32s(f, "interrupts", gic3, 3U);
        } else if (intr_variant == 5U) {
            const uint32_t oob[] = { 99U, 1U };
            fdt_prop_u32s(f, "interrupts", oob, 2U);
        } else {
            const uint32_t u0_irq[] = { 31U, (intr_variant == 2U) ? 4U : 1U };
            fdt_prop_u32s(f, "interrupts", u0_irq, 2U);
        }
    }
    fdt_end(f);

    fdt_begin(f, "usb@300000");
    fdt_prop(f, "compatible", "snps,dwc3", 10U);
    fdt_prop(f, "status", "okay", 5U);
    fdt_prop(f, "dr_mode", "host", 5U);
    const uint32_t u1_reg[] = { 0x00U, dup_range ? 0x00200000U : 0x00300000U, 0x00U, 0x00100000U };
    fdt_prop_u32s(f, "reg", u1_reg, 4U);
    if (intr_variant != 0U && intr_variant != 3U) {
        fdt_prop_u32(f, "interrupt-parent",
                     (intr_variant == 4U) ? 0x9999U : 0x1234U);
        const uint32_t u1_irq[] = { 36U, (intr_variant == 2U) ? 4U : 1U };
        fdt_prop_u32s(f, "interrupts", u1_irq, 2U);
    }
    fdt_end(f);

    if (include_disabled) {
        fdt_begin(f, "usb@400000");
        fdt_prop(f, "compatible", "snps,dwc3", 10U);
        fdt_prop(f, "status", "disabled", 9U);
        fdt_prop(f, "dr_mode", "host", 5U);
        const uint32_t u2_reg[] = { 0x00U, 0x00400000U, 0x00U, 0x00100000U };
        fdt_prop_u32s(f, "reg", u2_reg, 4U);
        fdt_end(f);
    }

    fdt_end(f); /* rp1 */
    fdt_end(f); /* pcie */
    fdt_end(f); /* axi */
    fdt_end(f); /* root */
    fdt_finish(f);
}

/* ── Fake BCM2712 RC MMIO for WoR resource decoding ──────────────────── */
struct fake_rc {
    uint32_t status;         /* 0x4068 */
    uint32_t bus_num;        /* 0x0018 */
    uint32_t mem_base_lim;   /* 0x0020 */
    uint32_t out_pci_lo;     /* 0x400c */
    uint32_t out_pci_hi;     /* 0x4010 */
    uint32_t out_cpu_bl;     /* 0x4070 */
    uint32_t out_cpu_bhi;    /* 0x4080 */
    uint32_t out_cpu_lhi;    /* 0x4084 */
    uint32_t bar2_lo;        /* 0x4034 */
    uint32_t bar2_hi;        /* 0x4038 */
    uint32_t ubus_remap_lo;  /* 0x40ac */
    uint32_t ubus_remap_hi;  /* 0x40b0 */
    uint32_t ep_id;          /* 0x8000 */
    uint32_t ep_cmd;         /* 0x8004 */
    uint32_t ep_bar1_lo;     /* 0x8014 */
    uint32_t ep_bar1_hi;     /* 0x8018 */
    uint32_t selector;
    uint32_t selector_calls;
    uint32_t restore_calls;
};

static uint32_t rp1x_fake_rc_read32(void *ctx, uint32_t off)
{
    struct fake_rc *rc = (struct fake_rc *)ctx;
    switch (off) {
    case 0x0018U: return rc->bus_num;
    case 0x0020U: return rc->mem_base_lim;
    case 0x400cU: return rc->out_pci_lo;
    case 0x4010U: return rc->out_pci_hi;
    case 0x4034U: return rc->bar2_lo;
    case 0x4038U: return rc->bar2_hi;
    case 0x4068U: return rc->status;
    case 0x4070U: return rc->out_cpu_bl;
    case 0x4080U: return rc->out_cpu_bhi;
    case 0x4084U: return rc->out_cpu_lhi;
    case 0x40acU: return rc->ubus_remap_lo;
    case 0x40b0U: return rc->ubus_remap_hi;
    case 0x8000U: return rc->ep_id;
    case 0x8004U: return rc->ep_cmd;
    case 0x8014U: return rc->ep_bar1_lo;
    case 0x8018U: return rc->ep_bar1_hi;
    default: return 0U;
    }
}

static uint32_t rp1x_fake_cfg_save_select(void *ctx, uint32_t bdf)
{
    struct fake_rc *rc = (struct fake_rc *)ctx;
    uint32_t prev = rc->selector;
    rc->selector = bdf;
    rc->selector_calls++;
    return prev;
}

static void rp1x_fake_cfg_restore(void *ctx, uint32_t saved)
{
    struct fake_rc *rc = (struct fake_rc *)ctx;
    rc->selector = saved;
    rc->restore_calls++;
}

static void init_valid_wor_rc(struct fake_rc *rc)
{
    memset(rc, 0, sizeof(*rc));
    rc->status = 0x30U; /* PHYLINKUP | DL_ACTIVE */
    rc->bus_num = 0x00010100U; /* primary=0, secondary=1, sub=1 */
    /* Bridge mem window: PCI 0x00000000 .. 0x0fffffff */
    rc->mem_base_lim = 0x0ff00000U;
    /* Outbound win0: PCI 0x00000000 -> CPU [0xb0000000, 0xc0000000) */
    rc->out_pci_lo = 0x00000000U;
    rc->out_pci_hi = 0x00000000U;
    rc->out_cpu_bl = 0xbff0b000U;
    rc->out_cpu_bhi = 0x00000000U;
    rc->out_cpu_lhi = 0x00000000U;
    /* Inbound BAR2: identity [0, 4 GiB) (size_enc = 0x11 -> 1<<(17+15) = 4 GiB) */
    rc->bar2_lo = 0x00000011U;
    rc->bar2_hi = 0x00000000U;
    rc->ubus_remap_lo = 0x00000001U; /* ACCESS_EN=1, base=0 */
    rc->ubus_remap_hi = 0x00000000U;
    /* RP1 endpoint: VID=0x1de4, DID=0x0001, MEM+BME, BAR1=0x00000000 (32-bit) */
    rc->ep_id = 0x00011de4U;
    rc->ep_cmd = 0x0006U;
    rc->ep_bar1_lo = 0x04000000U; /* PCI 0x04000000 -> CPU 0xb4000000 */
    rc->selector = 0xDEADBEEFU;
}


static void test_dtb_parse_valid_and_disabled(void)
{
    struct fdt_buf f;
    build_valid_rpi5_dtb(&f, true, false, false, false);
    struct aarch64_rp1_xhci_desc desc;
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_eq(2U, desc.controller_count);
    assert_eq(0x1000120000ULL, desc.rc_reg_base);
    assert_eq(0x9310ULL, desc.rc_reg_size);
    assert_eq(0x200000ULL, desc.controllers[0].rp1_offset);
    assert_eq(0x100000ULL, desc.controllers[0].size);
    assert_eq(0x300000ULL, desc.controllers[1].rp1_offset);
    assert_eq(0x100000ULL, desc.controllers[1].size);
    /* no interrupts property anywhere: supply stays false (poll fallback) */
    assert_false(desc.controllers[0].has_irq);
    assert_false(desc.controllers[1].has_irq);
}

static void test_dtb_parse_xhci_irq_supply(void)
{
    struct fdt_buf f;
    struct aarch64_rp1_xhci_desc desc;

    /* variant 1: valid 2-cell <src 1> with interrupt-parent == RP1 */
    build_valid_rpi5_dtb_ex(&f, false, false, false, false, 1U);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_eq(2U, desc.controller_count);
    assert_true(desc.controllers[0].has_irq);
    assert_eq(31U, desc.controllers[0].irq_source);
    assert_true(desc.controllers[1].has_irq);
    assert_eq(36U, desc.controllers[1].irq_source);

    /* variant 2: flags 4 (level-high) rejected, parse still succeeds */
    build_valid_rpi5_dtb_ex(&f, false, false, false, false, 2U);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_false(desc.controllers[0].has_irq);
    assert_false(desc.controllers[1].has_irq);

    /* variant 3: GIC-style 3-cell specifier rejected */
    build_valid_rpi5_dtb_ex(&f, false, false, false, false, 3U);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_false(desc.controllers[0].has_irq);

    /* variant 4: interrupt-parent outside RP1 rejected */
    build_valid_rpi5_dtb_ex(&f, false, false, false, false, 4U);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_false(desc.controllers[0].has_irq);
    assert_false(desc.controllers[1].has_irq);

    /* variant 5: src beyond the RP1 IRQ domain (>= AARCH64_RP1_NUM_IRQS) */
    build_valid_rpi5_dtb_ex(&f, false, false, false, false, 5U);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_false(desc.controllers[0].has_irq);

    /* variant 6: interrupt-parent declared on the rp1 node, inherited by
     * the DWC3 children per the devicetree spec */
    build_valid_rpi5_dtb_ex(&f, false, false, false, false, 6U);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_true(desc.valid);
    assert_true(desc.controllers[0].has_irq);
    assert_eq(31U, desc.controllers[0].irq_source);
    assert_true(desc.controllers[1].has_irq);
    assert_eq(36U, desc.controllers[1].irq_source);
}

static void test_dtb_parse_rejects_bad_pci_cell_dup_and_wrong_rc(void)
{
    struct fdt_buf f;
    struct aarch64_rp1_xhci_desc desc;

    build_valid_rpi5_dtb(&f, false, true, false, false);
    assert_eq(-EINVAL, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_false(desc.valid);

    build_valid_rpi5_dtb(&f, false, false, true, false);
    assert_eq(-EINVAL, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_false(desc.valid);

    build_valid_rpi5_dtb(&f, false, false, false, true);
    assert_eq(-ENODEV, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));
    assert_false(desc.valid);
}

static void test_rp1_pcie_resources_wor_decode_and_exclusions(void)
{
    struct fdt_buf f;
    build_valid_rpi5_dtb(&f, false, false, false, false);
    struct aarch64_rp1_xhci_desc desc;
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));

    struct fake_rc rc;
    init_valid_wor_rc(&rc);
    struct aarch64_rp1_pcie_io io = {
        .ctx = &rc,
        .rc_read32 = rp1x_fake_rc_read32,
        .cfg_save_select = rp1x_fake_cfg_save_select,
        .cfg_restore = rp1x_fake_cfg_restore,
    };
    struct aarch64_rp1_pcie_resources res;
    assert_eq(0, aarch64_rp1_pcie_resources(&desc, &io, &res));
    assert_true(res.valid);
    assert_eq(0xb4000000ULL, res.bar1_cpu_base);
    assert_eq(0ULL, res.dma_min_pa);
    assert_eq(0xb0000000ULL, res.dma_limit_pa);
    assert_eq(1U, rc.selector_calls);
    assert_eq(1U, rc.restore_calls);
    assert_eq(0xDEADBEEFU, rc.selector);
}

static void test_rp1_pcie_resources_link_down_and_selector_restore_on_fail(void)
{
    struct fdt_buf f;
    build_valid_rpi5_dtb(&f, false, false, false, false);
    struct aarch64_rp1_xhci_desc desc;
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &desc));

    struct fake_rc rc;
    init_valid_wor_rc(&rc);
    rc.status = 0x0U; /* link down */
    struct aarch64_rp1_pcie_io io = {
        .ctx = &rc,
        .rc_read32 = rp1x_fake_rc_read32,
        .cfg_save_select = rp1x_fake_cfg_save_select,
        .cfg_restore = rp1x_fake_cfg_restore,
    };
    struct aarch64_rp1_pcie_resources res;
    assert_true(aarch64_rp1_pcie_resources(&desc, &io, &res) != 0);
    assert_eq(0U, rc.selector_calls);
    assert_eq(0U, rc.restore_calls);

    /* Link up, bad BAR1 / disabled BME -> must restore selector */
    init_valid_wor_rc(&rc);
    rc.ep_cmd = 0x0002U; /* BME off */
    assert_true(aarch64_rp1_pcie_resources(&desc, &io, &res) != 0);
    assert_eq(1U, rc.selector_calls);
    assert_eq(1U, rc.restore_calls);
    assert_eq(0xDEADBEEFU, rc.selector);
}


static void test_rp1_udm_no_prepared_and_two_controllers(void)
{
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    rp1_xhci__test_reset();
    memset(s_rp1_pub_ctrls, 0, sizeof(s_rp1_pub_ctrls));
    s_rp1_pub_count = 0;

    /* 1. No prepared controllers -> 0 platform devices, 0 published */
    assert_eq(0, rp1_xhci__test_init());
    assert_eq(0u, s_rp1_pub_count);
    assert_true(device_find_by_name("rp1-xhci-0") == NULL);

    /* 2. Two prepared controllers -> 2 platform devices, each probed once.
     *    Declared span covers the full backing (DWC3 globals included). */
    static uint8_t fake_mmio[2][0x10000] __attribute__((aligned(4096)));
    memset(fake_mmio, 0, sizeof(fake_mmio));
    for (int i = 0; i < 2; i++) {
        *(volatile uint32_t *)(fake_mmio[i] + 0xC120U) = 0x55330000U;
        *(volatile uint32_t *)(fake_mmio[i] + 0x20U + XHCI_OP_USBSTS) = XHCI_STS_HCH;
        rp1_xhci__test_set_prepared_slot((uint32_t)i, (uint64_t)(uintptr_t)fake_mmio[i],
                                         sizeof(fake_mmio[i]));
    }

    assert_eq(0, rp1_xhci__test_init());
    assert_eq(2u, s_rp1_pub_count);
    struct device *d0 = device_find_by_name("rp1-xhci-0");
    struct device *d1 = device_find_by_name("rp1-xhci-1");
    assert_true(d0 != NULL && d1 != NULL);
    assert_eq(DEV_BOUND, d0->state);
    assert_eq(DEV_BOUND, d1->state);
    assert_true(s_rp1_pub_ctrls[0]->udm_parent == d0);
    assert_true(s_rp1_pub_ctrls[1]->udm_parent == d1);
    device_put(d0);
    device_put(d1);
}

/* Fixture helper: valid host-mode DWC3 globals + halted xHCI op regs in backing */
static void rp1_init_host_backing(uint8_t (*backing)[0x10000], int n)
{
    memset(backing, 0, (size_t)n * 0x10000U);
    for (int i = 0; i < n; i++) {
        *(volatile uint32_t *)(backing[i] + 0xC120U) = 0x55330000U;
        *(volatile uint32_t *)(backing[i] + 0x20U + XHCI_OP_USBSTS) = XHCI_STS_HCH;
    }
}

static void test_rp1_attach_rejects_short_declared_span(void)
{
    /* Declared aperture (0x8000) shorter than the DWC3 globals window inside
     * the same readable backing: must be rejected before any MMIO read. */
    static uint8_t backing[0x10000] __attribute__((aligned(4096)));
    rp1_init_host_backing((uint8_t (*)[0x10000])backing, 1);
    rp1_reset_mock_counters();

    assert_eq(-EINVAL, rp1_xhci_attach_mmio(0, backing, 0x200000ULL, 0x8000U));
    assert_eq(0U, s_rp1_parse_calls);
    assert_eq(0U, s_rp1_alloc_calls);
    assert_eq(0U, s_rp1_publish_calls);
    assert_eq(0U, s_rp1_xhci_reads);
    assert_eq(0U, s_rp1_fatal_calls);
}

static void test_rp1_publish_failure_rollback(void)
{
    static uint8_t backing[0x10000] __attribute__((aligned(4096)));
    const uint64_t pa = 0x200000ULL;

    /* 1. publish -ENOSPC, stop confirms halt -> errno propagated, all released */
    rp1_init_host_backing((uint8_t (*)[0x10000])backing, 1);
    rp1_reset_mock_counters();
    s_rp1_publish_enospc = true;
    assert_eq(-ENOSPC, rp1_xhci_attach_mmio(0, backing, pa, sizeof(backing)));
    assert_eq(1U, s_rp1_stop_calls);
    assert_eq(1U, s_rp1_free_dma_calls);
    assert_eq(1U, s_rp1_kfree_calls);
    assert_eq(0U, s_rp1_ports_calls);
    assert_eq(0U, s_rp1_fatal_calls);
    assert_eq(1U, s_rp1_publish_calls);

    /* 2. publish -ENOSPC + stop timeout -> DEVICE_UNSAFE, retained & poisoned */
    rp1_init_host_backing((uint8_t (*)[0x10000])backing, 1);
    rp1_reset_mock_counters();
    s_rp1_publish_enospc = true;
    s_rp1_stop_timeout = true;
    assert_eq(DEVICE_UNSAFE, rp1_xhci_attach_mmio(0, backing, pa, sizeof(backing)));
    assert_eq(1U, s_rp1_fatal_calls);
    assert_eq(0U, s_rp1_free_dma_calls);
    assert_eq(0U, s_rp1_kfree_calls);
    assert_eq(0U, s_rp1_ports_calls);
    assert_true(s_rp1_last_ctrl != NULL);
    assert_true(s_rp1_last_ctrl->poisoned);
    assert_true(s_rp1_last_ctrl->dma_retained);
    /* fixture releases the retained heap object it kept for inspection */
    kfree(s_rp1_last_ctrl);
    s_rp1_last_ctrl = NULL;
    s_rp1_publish_enospc = false;
    s_rp1_stop_timeout = false;

    /* 3. two prepared slots via init: first publish failure stops enumeration */
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    rp1_xhci__test_reset();
    memset(s_rp1_pub_ctrls, 0, sizeof(s_rp1_pub_ctrls));
    s_rp1_pub_count = 0;
    static uint8_t slots[2][0x10000] __attribute__((aligned(4096)));
    rp1_init_host_backing(slots, 2);
    for (int i = 0; i < 2; i++)
        rp1_xhci__test_set_prepared_slot((uint32_t)i, (uint64_t)(uintptr_t)slots[i],
                                         sizeof(slots[i]));
    rp1_reset_mock_counters();
    s_rp1_publish_enospc = true;
    assert_eq(0, rp1_xhci__test_init());
    assert_eq(1U, s_rp1_publish_calls);
    assert_eq(0U, s_rp1_ports_calls);
    assert_eq(0U, s_rp1_fatal_calls);
    assert_true(device_find_by_name("rp1-xhci-1") == NULL); /* no register, no probe */
    struct device *d0 = device_find_by_name("rp1-xhci-0");
    assert_true(d0 != NULL);
    assert_eq(DEV_FAILED, d0->state);
    device_put(d0);
    s_rp1_publish_enospc = false;

    /* 4. two prepared slots, stop timeout -> DEVICE_UNSAFE stops init, no probe */
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, platform_bus_init());
    rp1_xhci__test_reset();
    memset(s_rp1_pub_ctrls, 0, sizeof(s_rp1_pub_ctrls));
    s_rp1_pub_count = 0;
    rp1_init_host_backing(slots, 2);
    for (int i = 0; i < 2; i++)
        rp1_xhci__test_set_prepared_slot((uint32_t)i, (uint64_t)(uintptr_t)slots[i],
                                         sizeof(slots[i]));
    rp1_reset_mock_counters();
    s_rp1_publish_enospc = true;
    s_rp1_stop_timeout = true;
    assert_eq(DEVICE_UNSAFE, rp1_xhci__test_init());
    assert_eq(0U, s_rp1_ports_calls);
    assert_eq(1U, s_rp1_fatal_calls);
    assert_true(device_find_by_name("rp1-xhci-1") == NULL);
    assert_true(s_rp1_last_ctrl != NULL);
    assert_true(s_rp1_last_ctrl->poisoned);
    assert_true(s_rp1_last_ctrl->dma_retained);
    struct device *d0q = device_find_by_name("rp1-xhci-0");
    assert_true(d0q != NULL);
    assert_true(d0q->quarantined);
    assert_eq(2U, devres_quarantined_count(d0q));
    devres_reclaim_quarantined_for_test(d0q);
    device_put(d0q);
    s_rp1_last_ctrl = NULL;
    s_rp1_publish_enospc = false;
    s_rp1_stop_timeout = false;
}

/* ══ Section 2: Q8B xHCI attach (hosttests/cases/test_q8b_xhci_attach.c) ══ */
/* Implemented in q8b_xhci.c / xhci_msc.c under OS01_HOST_TEST; the MSC
 * registration hook is the q8bx-flavor compile of xhci_msc.c (drivers.mk) */
int q8b_xhci__test_register(void);
int q8bx_xhci_msc__test_register(bool use_aarch64_deps);
void q8b_xhci__test_set_prepared(const struct q8b_usb_profile *profile);
void q8b_xhci__test_reset_state(void);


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
    p.xhci_mmio_size = Q8B_MOCK_MMIO_SPAN;
    p.dwc3_mmio_base = p.xhci_mmio_base;
    p.dwc3_mmio_size = 0x1000U;
    p.smmu_base = (uint64_t)(uintptr_t)s_smmu_buf - ARCH_PAGE_OFFSET;
    p.smmu_size = Q8B_MOCK_SMMU_SPAN;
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
    q8b_order_trace_count = 0;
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
static int fixture_device_boot(void) { q8b_trace_push("device-boot"); return 0; }
static int fixture_rp1_xhci(void) { q8b_trace_push("rp1-xhci"); return 0; }
static int fixture_virtio_blk(void) { q8b_trace_push("virtio-blk"); return 0; }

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
    assert_eq(0, q8bx_xhci_msc__test_register(true));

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
    assert_eq(0, q8bx_xhci_msc__test_register(true));
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
    assert_eq(0, subsys_result("device-boot"));
    assert_eq(0, subsys_result("rp1-xhci"));
    assert_eq(0, subsys_result("virtio-blk"));
    assert_eq(0, subsys_result("q8b-xhci"));
    assert_eq(0, subsys_result("usb-host"));
    assert_eq(0, subsys_result("usb-msc"));
    assert_eq(3, q8b_order_trace_count);

    /* 2. x86_64 table: single dependency on device-boot -> usb-host -> usb-msc */
    reset_test_state();
    subsys_test_reset();
    assert_eq(0, register_subsys("device-boot", fixture_device_boot, SUBSYS_PHASE_STORAGE, 0));
    assert_eq(0, register_subsys_deps("usb-host", fixture_ok_init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, dep_boot, 1));
    assert_eq(0, q8bx_xhci_msc__test_register(false));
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

/* ══ Section 3: xHCI DMA (hosttests/cases/test_xhci_dma.c) ══ */

static void init_mmio(void)
{
    memset(s_mock_mmio, 0, XG_DMA_MOCK_MMIO_SIZE);
    s_inject_hcrst_hang = false;
    s_inject_hch_hang = false;
    s_inject_run_hang = false;
    s_trace_len = 0;
    s_next_phys = MOCK_PHYS_BASE;
    s_forced_bus = 0;
    s_active_allocs = 0;
    s_last_freed_phys = 0;
    memset(s_allocs, 0, sizeof(s_allocs));
    s_mock_cmd_sts = 0xFFFF0000U;
    s_cmd_write_count = 0;

    s_mock_mmio[XHCI_CAP_CAPLENGTH] = 0x20;
    *(uint16_t *)(s_mock_mmio + XHCI_CAP_HCIVERSION) = 0x0100;
    *(uint32_t *)(s_mock_mmio + XHCI_CAP_HCSPARAMS1) = 4 | (1 << 8) | (2 << 24);
    *(uint32_t *)(s_mock_mmio + XHCI_CAP_HCCPARAMS1) = 1U;
    *(uint32_t *)(s_mock_mmio + XHCI_CAP_DBOFF) = 0x400;
    *(uint32_t *)(s_mock_mmio + XHCI_CAP_RTSOFF) = 0x600;
    *(uint32_t *)(s_mock_mmio + 0x20 + XHCI_OP_PAGESIZE) = 1U;
    *(uint32_t *)(s_mock_mmio + 0x20 + XHCI_OP_USBSTS) = XHCI_STS_HCH;
}

static void test_non_identity_bus_and_free_phys(void)
{
    init_mmio();
    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.mmio_virt = s_mock_mmio;
    ctrl.mmio_len = 0x4000;
    ctrl.dma_ops = &s_mock_dma_ops;

    assert_eq(0, xhci_parse_capabilities(&ctrl));
    assert_eq(0, xhci_alloc_dma(&ctrl));
    assert_eq(0, xhci_program_rings(&ctrl));

    /* phys=0x100000 -> bus=0x2100000 */
    assert_eq(MOCK_PHYS_BASE, ctrl.dcbaa_dma.phys);
    assert_eq(MOCK_PHYS_BASE + MOCK_BUS_OFFSET, ctrl.dcbaa_dma.bus);

    uint64_t dcbaap = *(volatile uint64_t *)(ctrl.op_regs + XHCI_OP_DCBAAP);
    uint64_t crcr = *(volatile uint64_t *)(ctrl.op_regs + XHCI_OP_CRCR);
    uint64_t erstba = *(volatile uint64_t *)(ctrl.rt_regs + 0x20 + XHCI_INTR_ERSTBA);
    assert_eq(ctrl.dcbaa_dma.bus, dcbaap);
    assert_eq(ctrl.cmd_ring_dma.bus | 1ULL, crcr);
    assert_eq(ctrl.erst_dma.bus, erstba);
    assert_eq(ctrl.event_ring_dma.bus, ((struct xhci_erst_entry *)ctrl.erst_dma.cpu)[0].ring_segment_base_address);
    assert_eq(ctrl.cmd_ring_dma.bus, ((struct xhci_trb *)ctrl.cmd_ring_dma.cpu)[255].parameter);

    ctrl.halted_confirmed = true;
    xhci_free_dma(&ctrl);
    assert_eq(0U, s_active_allocs);
    assert_true(s_last_freed_phys >= MOCK_PHYS_BASE && s_last_freed_phys < MOCK_PHYS_BASE + 0x10000ULL);
}

static void test_dma_bounds_and_mmio_spans(void)
{
    init_mmio();
    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.mmio_virt = s_mock_mmio;
    ctrl.mmio_len = 0x4000;
    ctrl.dma_ops = &s_mock_dma_ops;
    assert_eq(0, xhci_parse_capabilities(&ctrl));

    /* AC64=0 rejects bus >= 4 GiB */
    ctrl.ac64 = false;
    s_forced_bus = 0x100000000ULL;
    struct xhci_dma_buf buf;
    assert_true(xhci_dma_alloc(&ctrl, 4096, 4096, 0, &buf) < 0);
    assert_eq(0U, s_active_allocs);

    /* Crossing 64 KiB boundary rejected */
    ctrl.ac64 = true;
    s_forced_bus = 0x20FF000ULL;
    assert_true(xhci_dma_alloc(&ctrl, 0x10000, 4096, 0x10000, &buf) < 0);
    assert_eq(0U, s_active_allocs);

    /* Tail overflow rejected */
    s_forced_bus = 0xFFFFFFFFFFFFF000ULL;
    assert_true(xhci_dma_alloc(&ctrl, 0x2000, 4096, 0, &buf) < 0);
    assert_eq(0U, s_active_allocs);

    /* Illegal doorbell span rejected */
    s_forced_bus = 0;
    *(uint32_t *)(s_mock_mmio + XHCI_CAP_DBOFF) = 0x3FF8; /* 2 slots + slot 0 = 12 bytes > 0x4000 */
    assert_true(xhci_parse_capabilities(&ctrl) < 0);
}

static void test_aarch64_pci_probe_safety(void)
{
    init_mmio();
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.vendor = 0x1b36;
    pdev.device = 0x000d;
    pdev.class_code = 0x0c0330U;
    pdev.bars[0].valid = true;
    pdev.bars[0].kind = PCI_BAR_MMIO64;
    pdev.bars[0].address = 0x8000000000ULL;

    /* Running controller before reset -> DEVICE_UNSAFE, BME off */
    *(uint32_t *)(s_mock_mmio + 0x20 + XHCI_OP_USBCMD) = XHCI_CMD_RS;
    *(uint32_t *)(s_mock_mmio + 0x20 + XHCI_OP_USBSTS) = 0;
    s_inject_hch_hang = true;
    assert_eq(DEVICE_UNSAFE, xhci_probe(&pdev, &xhci_pci_driver.id_table[0]));
    assert_eq(0U, s_mock_cmd_sts & 0x04U);
    assert_true(s_cmd_write_count > 0);

    /* Start timeout with HCH=1 (controller never started) -> -ETIMEDOUT, BME off */
    init_mmio();
    s_inject_run_hang = true;
    assert_eq(-ETIMEDOUT, xhci_probe(&pdev, &xhci_pci_driver.id_table[0]));
    assert_eq(0U, s_mock_cmd_sts & 0x04U);

    /* Healthy start, then runaway during BOT probe */
    init_mmio();
    assert_eq(0, xhci_probe(&pdev, &xhci_pci_driver.id_table[0]));
    assert_true((s_mock_cmd_sts & 0x04U) != 0);
    struct xhci_controller *ctrl = (struct xhci_controller *)pdev.driver_data;
    assert_true(ctrl != NULL);
    struct xhci_slot *slot = calloc(1, sizeof(*slot));
    slot->ctrl = ctrl;
    slot->slot_id = 1;
    slot->active = true;
    slot->configured = true;
    slot->msc_iface.active = true;
    slot->msc_iface.in_addr = 0x81;
    slot->msc_iface.out_addr = 0x02;
    slot->msc_iface.in_dci = 3;
    slot->msc_iface.out_dci = 4;
    ctrl->slots[1] = slot;
    s_inject_bot_runaway = true;
    s_bot_ctrl = ctrl;
    uint8_t next_disk = 0;
    xhci_msc_probe_controller(ctrl, &next_disk);
    assert_true(ctrl->poisoned && ctrl->dma_retained);
    assert_eq(0U, next_disk);
    s_inject_bot_runaway = false;
    s_bot_ctrl = NULL;
    xhci_remove(&pdev);
}

static void test_trace_sync_ordering(void)
{
    init_mmio();
    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.mmio_virt = s_mock_mmio;
    ctrl.mmio_len = 0x4000;
    ctrl.dma_ops = &s_mock_dma_ops;
    assert_eq(0, xhci_parse_capabilities(&ctrl));
    assert_eq(0, xhci_alloc_dma(&ctrl));
    assert_eq(0, xhci_program_rings(&ctrl));
    assert_eq(0, xhci_run(&ctrl));

    /* Setup slot 1 with bulk IN (DCI 3) and bulk OUT (DCI 2) */
    struct xhci_slot *slot = calloc(1, sizeof(*slot));
    assert_true(slot != NULL);
    slot->ctrl = &ctrl;
    slot->slot_id = 1;
    slot->active = true;
    slot->configured = true;
    slot->max_dci = 3;
    slot->ep_rings = calloc(4, sizeof(struct xhci_ep_ring *));
    assert_eq(0, xhci_dma_alloc(&ctrl, 4096U, 4096U, 0, &slot->dev_ctx_dma));
    slot->ep_rings[2] = calloc(1, sizeof(struct xhci_ep_ring));
    slot->ep_rings[2]->active = true;
    slot->ep_rings[2]->ep_type = XHCI_EP_TYPE_BULK_OUT;
    slot->ep_rings[2]->cycle = 1;
    assert_eq(0, xhci_dma_alloc(&ctrl, 4096U, 4096U, 65536U, &slot->ep_rings[2]->ring_dma));

    slot->ep_rings[3] = calloc(1, sizeof(struct xhci_ep_ring));
    slot->ep_rings[3]->active = true;
    slot->ep_rings[3]->ep_type = XHCI_EP_TYPE_BULK_IN;
    slot->ep_rings[3]->cycle = 1;
    assert_eq(0, xhci_dma_alloc(&ctrl, 4096U, 4096U, 65536U, &slot->ep_rings[3]->ring_dma));

    ctrl.slots[1] = slot;

    /* Pre-populate event ring with completion for OUT and short IN */
    uint8_t out_buf[512];
    memset(out_buf, 0xA5, sizeof(out_buf));
    struct xhci_trb *ev_ring = (struct xhci_trb *)ctrl.event_ring_dma.cpu;
    ev_ring[0].parameter = slot->ep_rings[2]->ring_dma.bus;
    ev_ring[0].status = (XHCI_COMP_SUCCESS << 24);
    ev_ring[0].control = (XHCI_TRB_TYPE_TRANSFER_EVT << 10) | (1U << 24) | (2U << 16) | 1U;

    s_trace_len = 0;
    size_t actual = 0;
    assert_eq(0, xhci_bulk_transfer(&ctrl, 1, 2, out_buf, sizeof(out_buf), &actual));
    assert_eq(512U, actual);

    /* Verify clean payload -> clean TRB -> clean CYCLE -> doorbell */
    bool saw_payload = false, saw_cycle = false, saw_db = false;
    for (size_t i = 0; i < s_trace_len; i++) {
        if (s_trace[i].op == TRACE_CLEAN && s_trace[i].cpu == (uintptr_t)slot->bulk_staging_dma.cpu) {
            assert_true(!saw_cycle && !saw_db);
            saw_payload = true;
        } else if (s_trace[i].op == TRACE_CLEAN && s_trace[i].size == sizeof(uint32_t)) {
            assert_true(saw_payload && !saw_db);
            saw_cycle = true;
        } else if (s_trace[i].op == TRACE_DOORBELL) {
            assert_true(saw_payload && saw_cycle);
            saw_db = true;
        }
    }
    assert_true(saw_payload && saw_cycle && saw_db);

    /* Short IN transfer: prepare IN -> doorbell -> invalidate event -> invalidate IN */
    uint8_t in_buf[512];
    memset(in_buf, 0, sizeof(in_buf));
    memset(slot->bulk_staging_dma.cpu, 0x5A, 256);
    ev_ring[1].parameter = slot->ep_rings[3]->ring_dma.bus;
    ev_ring[1].status = (XHCI_COMP_SHORT_TX << 24) | 256U; /* 256 bytes residual -> 256 xferred */
    ev_ring[1].control = (XHCI_TRB_TYPE_TRANSFER_EVT << 10) | (1U << 24) | (3U << 16) | 1U;

    s_trace_len = 0;
    actual = 0;
    assert_eq(0, xhci_bulk_transfer(&ctrl, 1, 3, in_buf, sizeof(in_buf), &actual));
    assert_eq(256U, actual);
    assert_eq(0x5AU, in_buf[0]);

    bool saw_prep = false, saw_in_db = false, saw_inv_ev = false, saw_inv_in = false;
    for (size_t i = 0; i < s_trace_len; i++) {
        if (s_trace[i].op == TRACE_PREPARE_IN && s_trace[i].cpu == (uintptr_t)slot->bulk_staging_dma.cpu) {
            assert_true(!saw_in_db);
            saw_prep = true;
        } else if (s_trace[i].op == TRACE_DOORBELL) {
            assert_true(saw_prep);
            saw_in_db = true;
        } else if (s_trace[i].op == TRACE_INVALIDATE_IN && s_trace[i].size == sizeof(struct xhci_trb)) {
            assert_true(saw_in_db);
            saw_inv_ev = true;
        } else if (s_trace[i].op == TRACE_INVALIDATE_IN && s_trace[i].cpu == (uintptr_t)slot->bulk_staging_dma.cpu) {
            assert_true(saw_inv_ev);
            saw_inv_in = true;
        }
    }
    assert_true(saw_prep && saw_in_db && saw_inv_ev && saw_inv_in);

    assert_eq(0, xhci_stop(&ctrl));
    xhci_free_slot(&ctrl, 1);
    xhci_free_dma(&ctrl);
    assert_eq(0U, s_active_allocs);
}

static void test_xhci_msc_boot_route_marks_matching_slot_only(void)
{
    struct xhci_controller ctrl;
    struct xhci_slot s1, s2, s3, s4, s5;
    uint8_t next_disk = 0;

    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.running = true;
    ctrl.boot_route.profile_id = 100u;
    ctrl.boot_route.root_port = 2u;
    ctrl.boot_route.depth = 1u;
    ctrl.boot_route.route = 0x3u;
    /* Custom PSI speed ID 7 mapped to High-Speed on USB2 */
    ctrl.psi_speed_class[0][7] = XHCI_PORT_SPEED_HIGH;
    ctrl.port_proto[2] = 0x02u;

    /* Slot 1: exact match (using custom PSI speed_id=7 -> HS) */
    memset(&s1, 0, sizeof(s1));
    s1.ctrl = &ctrl;
    s1.slot_id = 1u;
    s1.active = true;
    s1.configured = true;
    s1.addr_completed = true;
    s1.speed = 7u;
    s1.loc.root_port = 2u;
    s1.loc.depth = 1u;
    s1.loc.route = 0x3u;
    s1.loc.speed_id = 7u;
    s1.loc.speed_class = XHCI_PORT_SPEED_HIGH;
    s1.msc_iface.active = true;
    s1.msc_iface.in_addr = 0x81u;
    s1.msc_iface.out_addr = 0x02u;
    s1.msc_iface.in_dci = 3u;
    s1.msc_iface.out_dci = 4u;
    ctrl.slots[1] = &s1;

    /* Slot 2: wrong root_port */
    s2 = s1; s2.slot_id = 2u; s2.loc.root_port = 1u;
    ctrl.slots[2] = &s2;

    /* Slot 3: wrong depth */
    s3 = s1; s3.slot_id = 3u; s3.loc.depth = 0u;
    ctrl.slots[3] = &s3;

    /* Slot 4: wrong route */
    s4 = s1; s4.slot_id = 4u; s4.loc.route = 0x4u;
    ctrl.slots[4] = &s4;

    /* Slot 5: non-High-Speed (Full-Speed) */
    s5 = s1; s5.slot_id = 5u; s5.speed = 1u;
    s5.loc.speed_id = 1u; s5.loc.speed_class = XHCI_PORT_SPEED_FULL;
    ctrl.slots[5] = &s5;

    s_usb_msc_probe_count = 0;
    xhci_msc_probe_controller(&ctrl, &next_disk);
    assert_eq(5u, next_disk);
    assert_eq(100u, s_usb_msc_probe_boot_ids[0]);
    assert_eq(0u, s_usb_msc_probe_boot_ids[1]);
    assert_eq(0u, s_usb_msc_probe_boot_ids[2]);
    assert_eq(0u, s_usb_msc_probe_boot_ids[3]);
    assert_eq(0u, s_usb_msc_probe_boot_ids[4]);
}

static void test_q8b_dma_backing_ranges(void)
{
    const struct xhci_dma_ops *ops = aarch64_xhci_noncoherent_dma_ops();
    struct aarch64_xhci_dma_window win_a = {
        .min_pa = 0ULL,
        .limit_pa = UINT64_MAX,
    };
    struct aarch64_xhci_dma_window win_b = {
        .min_pa = UINT64_C(0x0000000000000000),
        .limit_pa = UINT64_MAX,
    };
    struct aarch64_xhci_dma_window win_4g = {
        .min_pa = UINT64_C(0x0000000000000000),
        .limit_pa = UINT64_C(0x100000000),
    };
    struct aarch64_xhci_dma_window win_tight = {
        .min_pa = UINT64_C(0xfffff00000000000),
        .limit_pa = UINT64_C(0xfffff00000001000),
    };
    struct xhci_dma_buf buf4k, buf64k;
    uint32_t before_allocs;

    assert_not_null(ops);

    before_allocs = s_active_allocs;
    memset(&buf4k, 0, sizeof(buf4k));
    assert_eq(0, ops->alloc(&win_a, 4096U, 4096U, &buf4k));
    assert_eq(buf4k.phys, buf4k.bus);
    assert_true(buf4k.bus >= win_a.min_pa && buf4k.bus + 4096U <= win_a.limit_pa);

    memset(&buf64k, 0, sizeof(buf64k));
    assert_eq(0, ops->alloc(&win_b, 65536U, 65536U, &buf64k));
    assert_eq(buf64k.phys, buf64k.bus);
    assert_true(buf64k.bus >= win_b.min_pa && buf64k.bus + 65536U <= win_b.limit_pa);

    ops->sync(&win_a, buf4k.cpu, 4096U, XHCI_DMA_TO_DEVICE);
    ops->sync(&win_b, buf64k.cpu, 65536U, XHCI_DMA_PREPARE_FROM_DEVICE);
    ops->sync(&win_b, buf64k.cpu, 65536U, XHCI_DMA_COMPLETE_FROM_DEVICE);

    ops->free(&win_a, &buf4k);
    ops->free(&win_b, &buf64k);
    assert_eq(before_allocs, s_active_allocs);

    /* Out-of-aperture allocation (both tight window and 4 GiB cap on high host VA) fails cleanly */
    memset(&buf4k, 0, sizeof(buf4k));
    assert_true(ops->alloc(&win_tight, 4096U, 4096U, &buf4k) != 0);
    assert_true(ops->alloc(&win_4g, 65536U, 65536U, &buf64k) != 0);
    assert_eq(before_allocs, s_active_allocs);
}

/* ══ Section 4: xHCI HID descriptor scanner (hosttests/cases/test_xhci_hid_desc.c) ══ */

static void setup_mock_ctrl_and_slot(struct xhci_controller *ctrl,
                                     struct xhci_slot *slot,
                                     struct xhci_trb *cmd_ring,
                                     struct xhci_trb *event_ring,
                                     uint32_t *db_regs,
                                     uint8_t *in_ctx,
                                     uint8_t *dev_ctx,
                                     uint8_t speed_class)
{
    memset(ctrl, 0, sizeof(*ctrl));
    memset(slot, 0, sizeof(*slot));
    memset(cmd_ring, 0, 4096);
    memset(event_ring, 0, 4096);
    memset(db_regs, 0, 64);
    memset(in_ctx, 0, 4096);
    memset(dev_ctx, 0, 4096);

    ctrl->cmd_ring_dma.cpu = cmd_ring;
    ctrl->cmd_ring_dma.bus = (uint64_t)(uintptr_t)cmd_ring;
    ctrl->cmd_ring_cycle = 1;
    ctrl->event_ring_dma.cpu = event_ring;
    ctrl->event_ring_dma.bus = (uint64_t)(uintptr_t)event_ring;
    ctrl->event_ring_cycle = 1;
    ctrl->db_regs = (volatile uint8_t *)db_regs;
    ctrl->rt_regs = (volatile uint8_t *)db_regs; /* unused in configure_endpoints */
    ctrl->ac64 = true;
    ctrl->ac64_valid = true;
    ctrl->running = true;

    slot->ctrl = ctrl;
    slot->slot_id = 1;
    slot->port_num = 1;
    slot->speed = speed_class;
    slot->loc.root_port = 1;
    slot->loc.speed_id = speed_class;
    slot->loc.speed_class = speed_class;
    slot->active = true;
    slot->addr_completed = true;
    slot->input_ctx_dma.cpu = in_ctx;
    slot->input_ctx_dma.bus = (uint64_t)(uintptr_t)in_ctx;
    slot->dev_ctx_dma.cpu = dev_ctx;
    slot->dev_ctx_dma.bus = (uint64_t)(uintptr_t)dev_ctx;
    ctrl->slots[1] = slot;
}

static void prepare_cmd_success_event(struct xhci_trb *cmd_ring,
                                      struct xhci_trb *event_ring,
                                      uint32_t cmd_idx,
                                      uint32_t evt_idx)
{
    event_ring[evt_idx].parameter = (uint64_t)(uintptr_t)&cmd_ring[cmd_idx];
    event_ring[evt_idx].status = (XHCI_COMP_SUCCESS << 24);
    event_ring[evt_idx].control = (1U << 24) | (XHCI_TRB_TYPE_CMD_CMPL_EVT << 10) | 1U;
}

static void test_hid_scan_config(void)
{
    struct xhci_hid_candidate out[XHCI_HID_KINDS];
    uint32_t skip = 0;
    int rc;

    /* 1. Non-Boot iface 0 (0x81->DCI 3), Kbd iface 3 alt 0 (0x82->DCI 5),
     *    Kbd iface 3 alt 1 (0x84->DCI 9), Mouse iface 8 alt 0 (0x83->DCI 7). */
    const uint8_t mixed_cfg[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 91, 0, 3, 1, 0, 0xA0, 50,
        /* iface 0: non-Boot HID */
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, 0, 0, 0,
        9, USB_DESC_TYPE_HID, 0x11, 0x01, 0, 1, 0x22, 32, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
        /* iface 3 alt 0: Boot Keyboard */
        9, USB_DESC_TYPE_INTERFACE, 3, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        9, USB_DESC_TYPE_HID, 0x11, 0x01, 0, 1, 0x22, 64, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x82, 3, 8, 0, 10,
        /* iface 3 alt 1: inactive alternate setting */
        9, USB_DESC_TYPE_INTERFACE, 3, 1, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x84, 3, 8, 0, 10,
        /* iface 8 alt 0: Boot Mouse */
        9, USB_DESC_TYPE_INTERFACE, 8, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_MOUSE, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x83, 3, 4, 0, 8,
    };
    rc = xhci_hid_scan_config(mixed_cfg, sizeof(mixed_cfg), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_eq(0, rc);
    assert_true(out[XHCI_HID_KEYBOARD].valid);
    assert_eq(3, out[XHCI_HID_KEYBOARD].iface);
    assert_eq(5, out[XHCI_HID_KEYBOARD].dci);
    assert_eq(0x82, out[XHCI_HID_KEYBOARD].ep_addr);
    assert_eq(8, out[XHCI_HID_KEYBOARD].mps);
    assert_eq(10, out[XHCI_HID_KEYBOARD].interval);

    assert_true(out[XHCI_HID_MOUSE].valid);
    assert_eq(8, out[XHCI_HID_MOUSE].iface);
    assert_eq(7, out[XHCI_HID_MOUSE].dci);
    assert_eq(0x83, out[XHCI_HID_MOUSE].ep_addr);
    assert_eq(4, out[XHCI_HID_MOUSE].mps);
    assert_eq(8, out[XHCI_HID_MOUSE].interval);

    assert_true((skip & (1U << 3)) != 0);
    assert_true((skip & (1U << 9)) != 0);
    assert_true((skip & (1U << 5)) == 0);
    assert_true((skip & (1U << 7)) == 0);

    /* 2. Out-of-order interfaces: select lowest valid interface number per kind */
    const uint8_t ooo_cfg[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 73, 0, 4, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 5, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 2, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x82, 3, 8, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 7, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_MOUSE, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x83, 3, 4, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 4, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_MOUSE, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x84, 3, 3, 0, 10,
    };
    rc = xhci_hid_scan_config(ooo_cfg, sizeof(ooo_cfg), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_eq(0, rc);
    assert_true(out[XHCI_HID_KEYBOARD].valid);
    assert_eq(2, out[XHCI_HID_KEYBOARD].iface);
    assert_eq(5, out[XHCI_HID_KEYBOARD].dci);
    assert_true(out[XHCI_HID_MOUSE].valid);
    assert_eq(4, out[XHCI_HID_MOUSE].iface);
    assert_eq(9, out[XHCI_HID_MOUSE].dci);
    assert_true((skip & (1U << 3)) != 0);
    assert_true((skip & (1U << 7)) != 0);

    /* 3. Low-numbered undersized (Kbd MPS=7, Mouse MPS=2) rejected -> high-numbered selected */
    const uint8_t size_first_cfg[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 73, 0, 4, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 7, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 1, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_MOUSE, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x82, 3, 2, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 2, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x83, 3, 8, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 3, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_MOUSE, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x84, 3, 3, 0, 10,
    };
    rc = xhci_hid_scan_config(size_first_cfg, sizeof(size_first_cfg), XHCI_PORT_SPEED_LOW, out, &skip);
    assert_eq(0, rc);
    assert_true(out[XHCI_HID_KEYBOARD].valid);
    assert_eq(2, out[XHCI_HID_KEYBOARD].iface);
    assert_eq(7, out[XHCI_HID_KEYBOARD].dci);
    assert_true(out[XHCI_HID_MOUSE].valid);
    assert_eq(3, out[XHCI_HID_MOUSE].iface);
    assert_eq(9, out[XHCI_HID_MOUSE].dci);

    /* 4. Invalid HID control configs: ep0, reserved addr bits, dup DCI, ep count, type, MPS, interval */
    const uint8_t ep0_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x80, 3, 8, 0, 10,
    };
    rc = xhci_hid_scan_config(ep0_hid, sizeof(ep0_hid), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_eq(0, rc);
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    const uint8_t rsvd_addr_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x91, 3, 8, 0, 10,
    };
    rc = xhci_hid_scan_config(rsvd_addr_hid, sizeof(rsvd_addr_hid), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_eq(0, rc);
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    const uint8_t dup_dci_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 41, 0, 2, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
        9, USB_DESC_TYPE_INTERFACE, 1, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_MOUSE, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 4, 0, 10,
    };
    rc = xhci_hid_scan_config(dup_dci_hid, sizeof(dup_dci_hid), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_true(rc == -EINVAL || (!out[XHCI_HID_KEYBOARD].valid && !out[XHCI_HID_MOUSE].valid));

    const uint8_t bad_ep_cnt_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 32, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 2, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
        7, USB_DESC_TYPE_ENDPOINT, 0x02, 3, 8, 0, 10,
    };
    rc = xhci_hid_scan_config(bad_ep_cnt_hid, sizeof(bad_ep_cnt_hid), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_eq(0, rc);
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    const uint8_t bulk_type_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 2, 8, 0, 10,
    };
    rc = xhci_hid_scan_config(bulk_type_hid, sizeof(bulk_type_hid), XHCI_PORT_SPEED_FULL, out, &skip);
    assert_eq(0, rc);
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    /* LS MPS=9 (>8), HS tx_per_uframe!=0 (0x0808), LS bInterval=9 (<10), HS bInterval=17 (>16) */
    const uint8_t bad_ls_mps[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 9, 0, 10,
    };
    assert_eq(0, xhci_hid_scan_config(bad_ls_mps, sizeof(bad_ls_mps), XHCI_PORT_SPEED_LOW, out, &skip));
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    const uint8_t bad_mps_bits[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 0x08, 0x08, 4,
    };
    assert_eq(0, xhci_hid_scan_config(bad_mps_bits, sizeof(bad_mps_bits), XHCI_PORT_SPEED_HIGH, out, &skip));
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    /* LS bInterval < 10 (real-world quirk) is accepted and clamped to 10 */
    const uint8_t quirk_ls_intv[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 9,
    };
    assert_eq(0, xhci_hid_scan_config(quirk_ls_intv, sizeof(quirk_ls_intv), XHCI_PORT_SPEED_LOW, out, &skip));
    assert_true(out[XHCI_HID_KEYBOARD].valid);
    assert_eq(10, out[XHCI_HID_KEYBOARD].interval);

    const uint8_t bad_hs_intv[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 17,
    };
    assert_eq(0, xhci_hid_scan_config(bad_hs_intv, sizeof(bad_hs_intv), XHCI_PORT_SPEED_HIGH, out, &skip));
    assert_false(out[XHCI_HID_KEYBOARD].valid);

    /* Out-of-bounds / corrupt wTotalLength / orphan endpoint -> -EINVAL */
    const uint8_t bad_total_len[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 99, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
    };
    assert_eq(-EINVAL, xhci_hid_scan_config(bad_total_len, sizeof(bad_total_len), XHCI_PORT_SPEED_FULL, out, &skip));

    const uint8_t orphan_ep[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 16, 0, 1, 1, 0, 0xA0, 50,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
    };
    assert_eq(-EINVAL, xhci_hid_scan_config(orphan_ep, sizeof(orphan_ep), XHCI_PORT_SPEED_FULL, out, &skip));

    /* 5. Configure Endpoint: higher invalid HID DCI (DCI 9) excluded from Add Flags,
     *    Context Entries == highest active DCI (3); all filtered -> Context Entries == 1 */
    struct xhci_controller ctrl;
    struct xhci_slot slot;
    uint8_t cmd_ring[4096] __attribute__((aligned(64)));
    uint8_t event_ring[4096] __attribute__((aligned(64)));
    uint32_t db_regs[16];
    uint8_t in_ctx[4096] __attribute__((aligned(64)));
    uint8_t dev_ctx[4096] __attribute__((aligned(64)));

    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_FULL);

    const uint8_t higher_invalid_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 41, 0, 2, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10, /* DCI 3 */
        9, USB_DESC_TYPE_INTERFACE, 1, 0, 1, USB_CLASS_HID, 0, 0, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x84, 3, 8, 0, 10, /* non-Boot DCI 9 */
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, higher_invalid_hid, sizeof(higher_invalid_hid)));
    assert_eq(3, slot.max_dci);
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(in_ctx, 0);
    uint32_t *slot_ctx = (uint32_t *)xhci_input_slot_ctx(in_ctx, 0);
    assert_eq((1U << 0) | (1U << 3), ctrl_ctx[1]);
    assert_true((ctrl_ctx[1] & (1U << 9)) == 0);
    assert_eq(3U, (slot_ctx[0] >> 27) & 0x1FU);
    xhci_free_endpoint_rings(&slot);

    /* All non-EP0 filtered -> Context Entries == 1 */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_FULL);
    const uint8_t all_filtered[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, 0, 0, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x83, 3, 8, 0, 10,
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, all_filtered, sizeof(all_filtered)));
    assert_eq(0, slot.max_dci);
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(in_ctx, 0);
    slot_ctx = (uint32_t *)xhci_input_slot_ctx(in_ctx, 0);
    assert_eq(1U << 0, ctrl_ctx[1]);
    assert_eq(1U, (slot_ctx[0] >> 27) & 0x1FU);
    xhci_free_endpoint_rings(&slot);
}

static void test_mixed_msc_invalid_hid(void)
{
    struct xhci_controller ctrl;
    struct xhci_slot slot;
    uint8_t cmd_ring[4096] __attribute__((aligned(64)));
    uint8_t event_ring[4096] __attribute__((aligned(64)));
    uint32_t db_regs[16];
    uint8_t in_ctx[4096] __attribute__((aligned(64)));
    uint8_t dev_ctx[4096] __attribute__((aligned(64)));

    /* 1. Illegal interrupt MPS HID + legal MSC BOT in same cfg -> only bulk rings */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_HIGH);
    const uint8_t msc_bad_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 48, 0, 2, 1, 0, 0x80, 50,
        /* iface 0: HID with illegal high-bandwidth MPS (0x1840) */
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x83, 3, 0x40, 0x18, 4,
        /* iface 1: MSC BOT */
        9, USB_DESC_TYPE_INTERFACE, 1, 0, 2, 0x08, 0x06, 0x50, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 2, 0x00, 0x02, 0, /* DCI 3 */
        7, USB_DESC_TYPE_ENDPOINT, 0x02, 2, 0x00, 0x02, 0, /* DCI 4 */
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, msc_bad_hid, sizeof(msc_bad_hid)));
    assert_false(slot.hid_candidates[XHCI_HID_KEYBOARD].valid);
    assert_false(slot.hid_candidates[XHCI_HID_MOUSE].valid);
    assert_true(slot.msc_candidate.active);
    assert_eq(1, slot.msc_candidate.interface_num);
    assert_eq(3, slot.msc_candidate.in_dci);
    assert_eq(4, slot.msc_candidate.out_dci);
    assert_eq(4, slot.max_dci);
    assert_true(slot.ep_rings[7] == NULL);
    assert_true(slot.ep_rings[3] != NULL);
    assert_true(slot.ep_rings[4] != NULL);

    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(in_ctx, 0);
    assert_eq((1U << 0) | (1U << 3) | (1U << 4), ctrl_ctx[1]);
    xhci_free_endpoint_rings(&slot);

    /* 2. HID + Bulk DCI collision (bad HID iface 0 DCI 3 vs Bulk iface 1 DCI 3):
     *    Bulk always owns DCI 3, never preempted by bad HID. */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_HIGH);
    const uint8_t collision_cfg[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 48, 0, 2, 1, 0, 0x80, 50,
        /* iface 0: Boot HID on 0x81 (DCI 3) - filtered because MSC BOT present */
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 4,
        /* iface 1: MSC BOT on 0x81 (DCI 3) and 0x02 (DCI 4) */
        9, USB_DESC_TYPE_INTERFACE, 1, 0, 2, 0x08, 0x06, 0x50, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 2, 0x00, 0x02, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x02, 2, 0x00, 0x02, 0,
    };
    uint32_t skip = 0;
    struct xhci_hid_candidate out[XHCI_HID_KINDS];
    assert_eq(0, xhci_hid_scan_config(collision_cfg, sizeof(collision_cfg), XHCI_PORT_SPEED_HIGH, out, &skip));
    assert_false(out[XHCI_HID_KEYBOARD].valid);
    assert_true((skip & (1U << 3)) == 0); /* Never mark non-HID occupied DCI */

    assert_eq(0, xhci_setup_endpoint_rings(&slot, collision_cfg, sizeof(collision_cfg)));
    assert_true(slot.msc_candidate.active);
    assert_true(slot.ep_rings[3] != NULL);
    assert_eq(XHCI_EP_TYPE_BULK_IN, slot.ep_rings[3]->ep_type);
    assert_eq(512, slot.ep_rings[3]->max_packet_size);
    xhci_free_endpoint_rings(&slot);
}

static void test_interrupt_context_payload(void)
{
    struct xhci_controller ctrl;
    struct xhci_slot slot;
    uint8_t cmd_ring[4096] __attribute__((aligned(64)));
    uint8_t event_ring[4096] __attribute__((aligned(64)));
    uint32_t db_regs[16];
    uint8_t in_ctx[4096] __attribute__((aligned(64)));
    uint8_t dev_ctx[4096] __attribute__((aligned(64)));

    /* 1. LS MPS 8, bInterval=10 -> Interval=6 / ESIT=8 */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_LOW);
    const uint8_t ls_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 8, 0, 10,
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, ls_hid, sizeof(ls_hid)));
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    uint32_t *ep_ctx = (uint32_t *)xhci_input_ep_ctx(in_ctx, 0, 3);
    assert_eq(6U, (ep_ctx[0] >> 16) & 0xFFU);
    assert_eq(8U, (ep_ctx[4] >> 16) & 0xFFFFU);
    xhci_free_endpoint_rings(&slot);

    /* 2. FS MPS 64, bInterval=8 -> Interval=6 / ESIT=64 */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_FULL);
    const uint8_t fs_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 64, 0, 8,
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, fs_hid, sizeof(fs_hid)));
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    ep_ctx = (uint32_t *)xhci_input_ep_ctx(in_ctx, 0, 3);
    assert_eq(6U, (ep_ctx[0] >> 16) & 0xFFU);
    assert_eq(64U, (ep_ctx[4] >> 16) & 0xFFFFU);
    xhci_free_endpoint_rings(&slot);

    /* 3. HS MPS 64, bInterval=4 -> Interval=3 / ESIT=64 */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_HIGH);
    const uint8_t hs_hid[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xA0, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HID, USB_HID_SUBCLASS_BOOT, USB_HID_PROTO_KEYBOARD, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 3, 64, 0, 4,
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, hs_hid, sizeof(hs_hid)));
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    ep_ctx = (uint32_t *)xhci_input_ep_ctx(in_ctx, 0, 3);
    assert_eq(3U, (ep_ctx[0] >> 16) & 0xFFU);
    assert_eq(64U, (ep_ctx[4] >> 16) & 0xFFFFU);
    xhci_free_endpoint_rings(&slot);

    /* 4. Bulk Max ESIT=0 preserved */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_HIGH);
    const uint8_t bulk_cfg[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 32, 0, 1, 1, 0, 0x80, 50,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 2, 0x08, 0x06, 0x50, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x81, 2, 0x00, 0x02, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x02, 2, 0x00, 0x02, 0,
    };
    assert_eq(0, xhci_setup_endpoint_rings(&slot, bulk_cfg, sizeof(bulk_cfg)));
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 1));
    ep_ctx = (uint32_t *)xhci_input_ep_ctx(in_ctx, 0, 3);
    assert_eq(0U, (ep_ctx[4] >> 16) & 0xFFFFU);
    xhci_free_endpoint_rings(&slot);

    /* 5. Hub status DCI taken from verified alt 0 Intr IN (0x82 -> DCI 5, not guessed 0x81),
     *    and HS Hub + LS/FS child location TT slot/port preserved. */
    setup_mock_ctrl_and_slot(&ctrl, &slot, (struct xhci_trb *)cmd_ring,
                             (struct xhci_trb *)event_ring, db_regs,
                             in_ctx, dev_ctx, XHCI_PORT_SPEED_HIGH);
    slot.is_hub = true;
    slot.slot_id = 2;
    ctrl.slots[2] = &slot;
    const uint8_t hub_ep2_cfg[] = {
        9, USB_DESC_TYPE_CONFIGURATION, 25, 0, 1, 1, 0, 0xE0, 0,
        9, USB_DESC_TYPE_INTERFACE, 0, 0, 1, USB_CLASS_HUB, 0, 0, 0,
        7, USB_DESC_TYPE_ENDPOINT, 0x82, 3, 0x40, 0x08, 12,
    };
    uint8_t hub_dci = 0;
    assert_eq(0, xhci_hub_validate_config_dci(&slot, hub_ep2_cfg, sizeof(hub_ep2_cfg), &hub_dci));
    assert_eq(5, hub_dci);
    assert_eq(0, xhci_setup_endpoint_rings(&slot, hub_ep2_cfg, sizeof(hub_ep2_cfg)));
    prepare_cmd_success_event((struct xhci_trb *)cmd_ring, (struct xhci_trb *)event_ring, 0, 0);
    assert_eq(0, xhci_configure_endpoints(&ctrl, 2));
    ep_ctx = (uint32_t *)xhci_input_ep_ctx(in_ctx, 0, 5);
    assert_eq(128U, (ep_ctx[4] >> 16) & 0xFFFFU);

    struct xhci_location child_loc;
    assert_eq(0, xhci_child_location(&ctrl, 2, 3, XHCI_PORT_SPEED_LOW, &child_loc));
    assert_eq(XHCI_PORT_SPEED_LOW, child_loc.speed_class);
    assert_eq(2, child_loc.tt_hub_slot);
    assert_eq(3, child_loc.tt_port);
    xhci_free_endpoint_rings(&slot);
}

/* ══ Section 5: xHCI HID runtime service (hosttests/cases/test_xhci_hid_service.c) ══ */
/* Test-only hooks in xhci_hid.c */
int xhci_hid__test_init(void);
void xhci_hid__test_reset(void);


static void hs_reset_test_globals(void)
{
    s_active_ctrl_count = 0;
    s_hw_count = 0;
    s_kbd_deliveries = 0;
    s_last_kbd_count = 0;
    s_kbd_release_deliveries = 0;
    s_mouse_deliveries = 0;
    memset(&s_last_mouse_ev, 0, sizeof(s_last_mouse_ev));
    s_mouse_release_deliveries = 0;
    s_setup_count = 0;
    s_stall_slot = 0;
    s_stall_iface = 0xFFFFU;
    s_hub_ep0_writes = 0;
    s_hub_slot_id = 0;
    memset(s_db_writes, 0, sizeof(s_db_writes));
    s_fail_next_alloc = false;
    s_kthread_creates = 0;
    s_auto_complete_ep0 = true;
    xhci_hid__test_reset();
}

static void hs_init_mock_hw(struct hs_mock_hw *hw, uint8_t bus, uint8_t dev, uint8_t fn)
{
    memset(hw, 0, sizeof(*hw));
    hw->pdev.bus = bus;
    hw->pdev.slot = dev;
    hw->pdev.fn = fn;
    hw->pdev.driver_data = &hw->ctrl;

    hw->cmd_ring = aligned_alloc(4096, 4096);
    hw->event_ring = aligned_alloc(4096, 4096);
    memset(hw->cmd_ring, 0, 4096);
    memset(hw->event_ring, 0, 4096);

    struct xhci_controller *c = &hw->ctrl;
    c->pdev = &hw->pdev;
    c->cmd_ring_dma.cpu = (struct xhci_trb *)hw->cmd_ring;
    c->cmd_ring_dma.bus = (uint64_t)(uintptr_t)hw->cmd_ring;
    c->cmd_ring_cycle = 1;
    c->event_ring_dma.cpu = (struct xhci_trb *)hw->event_ring;
    c->event_ring_dma.bus = (uint64_t)(uintptr_t)hw->event_ring;
    c->event_ring_cycle = 1;
    c->db_regs = (volatile uint8_t *)hw->db_regs;
    c->rt_regs = (volatile uint8_t *)hw->rt_regs;
    c->op_regs = (volatile uint8_t *)hw->op_regs;
    c->max_ports = 8;
    c->max_slots = 8;
    c->ac64 = true;
    c->ac64_valid = true;
    c->running = true;
    c->io_lock_init = true;
    mutex_init(&c->io_lock);

    for (uint32_t p = 1; p <= 8; p++) {
        volatile uint32_t *portsc = (volatile uint32_t *)(hw->op_regs + 0x400 + (p - 1) * 0x10);
        *portsc = XHCI_PORTSC_PP | XHCI_PORTSC_CCS | XHCI_PORTSC_PED;
    }
    *(volatile uint32_t *)(hw->op_regs + XHCI_OP_USBSTS) = XHCI_STS_HCH;

    hw->evt_write_cycle = 1;

    s_hw_list[s_hw_count++] = hw;
    s_active_ctrls[s_active_ctrl_count++] = c;
}

static struct xhci_slot *hs_setup_mock_slot(struct hs_mock_hw *hw, uint8_t slot_id, uint8_t root_port)
{
    struct xhci_slot *s = &hw->slots[slot_id];
    memset(s, 0, sizeof(*s));
    hw->ep0_rings[slot_id] = aligned_alloc(4096, 4096);
    hw->dma_bufs[slot_id] = aligned_alloc(4096, 4096);
    hw->dev_ctxs[slot_id] = aligned_alloc(4096, 4096);
    hw->in_ctxs[slot_id] = aligned_alloc(4096, 4096);
    memset(hw->ep0_rings[slot_id], 0, 4096);
    memset(hw->dma_bufs[slot_id], 0, 4096);
    memset(hw->dev_ctxs[slot_id], 0, 4096);
    memset(hw->in_ctxs[slot_id], 0, 4096);

    s->ctrl = &hw->ctrl;
    s->slot_id = slot_id;
    s->port_num = root_port;
    s->loc.root_port = root_port;
    s->active = true;
    s->configured = true;
    s->ctx_published = true;
    s->max_packet_size = 8;
    s->ep0_ring_dma.cpu = (struct xhci_trb *)hw->ep0_rings[slot_id];
    s->ep0_ring_dma.bus = (uint64_t)(uintptr_t)hw->ep0_rings[slot_id];
    s->ep0_ring_cycle = 1;
    s->data_dma.cpu = hw->dma_bufs[slot_id];
    s->data_dma.bus = (uint64_t)(uintptr_t)hw->dma_bufs[slot_id];
    s->dev_ctx_dma.cpu = hw->dev_ctxs[slot_id];
    s->dev_ctx_dma.bus = (uint64_t)(uintptr_t)hw->dev_ctxs[slot_id];
    s->input_ctx_dma.cpu = hw->in_ctxs[slot_id];
    s->input_ctx_dma.bus = (uint64_t)(uintptr_t)hw->in_ctxs[slot_id];
    s->ep_rings = hw->ep_rings_storage[slot_id];
    s->max_dci = 15;
    hw->ctrl.slots[slot_id] = s;
    return s;
}

static void hs_setup_intr_ep(struct hs_mock_hw *hw, uint8_t slot_id, uint8_t dci, uint16_t mps)
{
    struct xhci_slot *s = hw->ctrl.slots[slot_id];
    struct xhci_ep_ring *r = &hw->rings[slot_id][dci];
    memset(r, 0, sizeof(*r));
    hw->intr_rings[slot_id][dci] = aligned_alloc(4096, 4096);
    memset(hw->intr_rings[slot_id][dci], 0, 4096);
    r->ring_dma.cpu = (struct xhci_trb *)hw->intr_rings[slot_id][dci];
    r->ring_dma.bus = (uint64_t)(uintptr_t)hw->intr_rings[slot_id][dci];
    r->cycle = 1;
    r->dci = dci;
    r->ep_type = XHCI_EP_TYPE_INTR_IN;
    r->max_packet_size = mps;
    r->active = true;
    s->ep_rings[dci] = r;
}

static void hs_free_mock_hw(struct hs_mock_hw *hw)
{
    free(hw->cmd_ring);
    free(hw->event_ring);
    for (int s = 1; s < 6; s++) {
        free(hw->ep0_rings[s]);
        free(hw->dma_bufs[s]);
        free(hw->dev_ctxs[s]);
        free(hw->in_ctxs[s]);
        for (int d = 0; d < 16; d++) {
            free(hw->intr_rings[s][d]);
            if (hw->rings[s][d].intr_buf_dma.bus) {
                free_4k_page(hw->rings[s][d].intr_buf_dma.bus);
                hw->rings[s][d].intr_buf_dma.bus = 0;
            }
        }
    }
}


static void test_bind_and_fail_closed(void)
{
    hs_reset_test_globals();
    struct hs_mock_hw hw;
    hs_init_mock_hw(&hw, 0, 0x14, 0);

    /* Case 1: Empty controller -> no kthread created, mouse not bound */
    assert_eq(0, xhci_hid__test_init());
    assert_false(xhci_hid_mouse_bound());
    assert_eq(0, arch_usb_hid_start_worker());
    assert_eq(0, s_kthread_creates);
    hs_free_mock_hw(&hw);

    /* Case 2: Slot 1 composite (iface=3 kbd ACKs, iface=8 mouse STALLs) -> slot 1 isolated,
     * neither published; Slot 2 (mouse) still binds! */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);

    struct xhci_slot *s1 = hs_setup_mock_slot(&hw, 1, 1);
    s1->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 3, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    s1->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 8, .dci = 5, .ep_addr = 0x82, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 1, 3, 8);
    hs_setup_intr_ep(&hw, 1, 5, 4);
    s_stall_slot = 1;
    s_stall_iface = 8;

    /* Slot 2: mouse on iface 1, dci 3 */
    struct xhci_slot *s2 = hs_setup_mock_slot(&hw, 2, 2);
    s2->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 1, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 2, 3, 4);

    /* Slot 3: unconfigured */
    struct xhci_slot *s3 = hs_setup_mock_slot(&hw, 3, 3);
    s3->configured = false;
    s3->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 3, 3, 8);

    /* Slot 4: MSC mixed */
    struct xhci_slot *s4 = hs_setup_mock_slot(&hw, 4, 4);
    s4->msc_iface.active = true;
    s4->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 4, 3, 8);

    /* Slot 5: depth > 1 */
    struct xhci_slot *s5 = hs_setup_mock_slot(&hw, 5, 5);
    s5->loc.depth = 2;
    s5->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 5, 3, 8);

    assert_eq(0, xhci_hid__test_init());

    bool saw_s1_iface3 = false;
    for (uint32_t i = 0; i < s_setup_count; i++) {
        assert_true(s_setups[i].request != 0x0AU);
        if (s_setups[i].slot == 1 && s_setups[i].index == 3) {
            assert_eq(0x21U, s_setups[i].type);
            assert_eq(0x0BU, s_setups[i].request);
            assert_eq(0U, s_setups[i].value);
            assert_eq(0U, s_setups[i].length);
            saw_s1_iface3 = true;
        }
        assert_true(s_setups[i].slot != 3);
        assert_true(s_setups[i].slot != 4);
        assert_true(s_setups[i].slot != 5);
    }
    assert_true(saw_s1_iface3);

    assert_false(hw.rings[1][3].intr_bound);
    assert_false(hw.rings[1][5].intr_bound);
    assert_false(xhci_slot_transport_usable(&hw.ctrl, 1));
    assert_true(hw.slots[1].dma_retained);
    assert_true(hw.rings[2][3].intr_bound);
    assert_true(xhci_hid_mouse_bound());

    /* Boot stage must NOT submit any permanent HID TD */
    assert_eq(0U, s_db_writes[1][3]);
    assert_eq(0U, s_db_writes[2][3]);

    /* Runtime worker starts and submits Slot 2 DCI 3 */
    assert_eq(0, arch_usb_hid_start_worker());
    assert_eq(1, s_kthread_creates);
    xhci_hid_service_once(20000000ULL);
    assert_eq(0U, s_db_writes[1][3]);
    assert_eq(1U, s_db_writes[2][3]);
    hs_free_mock_hw(&hw);

    /* Allocation failure */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    s1 = hs_setup_mock_slot(&hw, 1, 1);
    s1->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 1, 3, 4);
    s_fail_next_alloc = true;
    assert_eq(0, xhci_hid__test_init());
    assert_false(xhci_hid_mouse_bound());
    hs_free_mock_hw(&hw);

    /* Mismatched ring */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    s1 = hs_setup_mock_slot(&hw, 1, 1);
    s1->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
    };
    assert_eq(0, xhci_hid__test_init());
    assert_false(xhci_hid_mouse_bound());
    hs_free_mock_hw(&hw);

    /* Hub monitor MPS < ceil((nports+1)/8) -> fail-closed */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    struct xhci_slot *hub = hs_setup_mock_slot(&hw, 1, 1);
    hub->is_hub = true;
    hub->hub_ss = false;
    hub->hub_nports = 8; /* min_bytes = 2 */
    hub->hub_status_dci = 3;
    hs_setup_intr_ep(&hw, 1, 3, 1); /* MPS 1 < 2 */
    struct xhci_slot *dev = hs_setup_mock_slot(&hw, 2, 1);
    dev->loc.depth = 1;
    dev->loc.parent_slot = 1;
    dev->loc.parent_port = 1;
    dev->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 2, 3, 4);
    assert_eq(0, xhci_hid__test_init());
    assert_false(xhci_hid_mouse_bound());
    hs_free_mock_hw(&hw);
}

static void test_monitor_precedes_payload(void)
{
    hs_reset_test_globals();
    struct hs_mock_hw hw;
    hs_init_mock_hw(&hw, 0, 0x14, 0);

    s_hub_slot_id = 1;
    struct xhci_slot *hub = hs_setup_mock_slot(&hw, 1, 1);
    hub->is_hub = true;
    hub->hub_ss = false;
    hub->hub_nports = 4;
    hub->hub_status_dci = 3;
    hs_setup_intr_ep(&hw, 1, 3, 2);

    struct xhci_slot *dev2 = hs_setup_mock_slot(&hw, 2, 1);
    dev2->loc.depth = 1;
    dev2->loc.parent_slot = 1;
    dev2->loc.parent_port = 2;
    dev2->loc.route = 2;
    dev2->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    dev2->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 1, .dci = 5, .ep_addr = 0x82, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 2, 3, 8);
    hs_setup_intr_ep(&hw, 2, 5, 4);

    assert_eq(0, xhci_hid__test_init());
    assert_true(xhci_hid_mouse_bound());
    s_hub_ep0_writes = 0;

    uint64_t t0 = 100000000ULL;
    xhci_hid_service_once(t0);
    assert_eq(1U, s_db_writes[1][3]);
    assert_eq(1U, s_db_writes[2][3]);
    assert_eq(1U, s_db_writes[2][5]);

    uint8_t kbd_press[8] = { 0, 0, 0x04, 0, 0, 0, 0, 0 };
    uint8_t mouse_press[4] = { 0x01, 2, 3, 0 };
    hs_hw_push_intr_event(&hw, 2, 3, kbd_press, 8, XHCI_COMP_SUCCESS);
    hs_hw_push_intr_event(&hw, 2, 5, mouse_press, 4, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(t0 + 10000000ULL);
    assert_eq(1U, s_kbd_deliveries);
    assert_eq(1U, s_mouse_deliveries);

    /* Irrelevant port bit (port 4 = 0x10): no release, no Hub EP0, 100ms throttle */
    uint8_t irrel_bitmap[1] = { 0x10 };
    hs_hw_push_intr_event(&hw, 1, 3, irrel_bitmap, 1, XHCI_COMP_SHORT_TX);
    uint64_t t_irrel = t0 + 20000000ULL;
    xhci_hid_service_once(t_irrel);
    assert_eq(0U, s_hub_ep0_writes);
    assert_eq(0U, s_kbd_release_deliveries);
    assert_eq(0U, s_mouse_release_deliveries);
    assert_eq(1U, s_db_writes[1][3]);

    xhci_hid_service_once(t_irrel + 50000000ULL);
    assert_eq(1U, s_db_writes[1][3]);

    xhci_hid_service_once(t_irrel + 100000000ULL);
    assert_eq(2U, s_db_writes[1][3]);

    /* 64-event saturation: 1 HID event + 63 dummy events BEFORE Hub change (port 2 = 1<<2) */
    uint8_t kbd_b[8] = { 0, 0, 0x05, 0, 0, 0, 0, 0 };
    hs_hw_push_intr_event(&hw, 2, 3, kbd_b, 8, XHCI_COMP_SUCCESS);
    for (int i = 0; i < 63; i++) {
        hs_hw_push_event(&hw, 0, (XHCI_COMP_SUCCESS << 24),
                      (1U << 24) | (XHCI_TRB_TYPE_PORT_STATUS_EVT << 10));
    }
    uint8_t port2_chg[1] = { (uint8_t)(1U << 2) };
    hs_hw_push_intr_event(&hw, 1, 3, port2_chg, 1, XHCI_COMP_SHORT_TX);

    uint32_t kbd_before_sat = s_kbd_deliveries;
    xhci_hid_service_once(t_irrel + 110000000ULL);
    assert_eq(kbd_before_sat, s_kbd_deliveries);

    xhci_hid_service_once(t_irrel + 120000000ULL);
    assert_eq(1U, s_kbd_release_deliveries);
    assert_eq(1U, s_mouse_release_deliveries);
    assert_eq(kbd_before_sat + 1U, s_kbd_deliveries);
    assert_eq(0U, s_hub_ep0_writes);

    hs_free_mock_hw(&hw);
}

static void test_transport_loss_and_teardown(void)
{
    hs_reset_test_globals();
    struct hs_mock_hw hw;
    hs_init_mock_hw(&hw, 0, 0x14, 0);

    struct xhci_slot *s1 = hs_setup_mock_slot(&hw, 1, 1);
    s1->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 1, 3, 8);

    assert_eq(0, xhci_hid__test_init());

    xhci_hid_service_once(10000000ULL);
    uint8_t kbd_press[8] = { 0, 0, 0x04, 0, 0, 0, 0, 0 };
    hs_hw_push_intr_event(&hw, 1, 3, kbd_press, 8, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(20000000ULL);
    assert_eq(1U, s_kbd_deliveries);

    /* Busy controller (io_lock held): service_once skips */
    hw.ctrl.io_lock.owner = 1;
    uint32_t db_before = s_db_writes[1][3];
    xhci_hid_service_once(30000000ULL);
    assert_eq(db_before, s_db_writes[1][3]);
    hw.ctrl.io_lock.owner = 0;

    /* Root port CSC set while HID completion is also pending: retire & no payload */
    uint8_t kbd_c[8] = { 0, 0, 0x06, 0, 0, 0, 0, 0 };
    hs_hw_push_intr_event(&hw, 1, 3, kbd_c, 8, XHCI_COMP_SUCCESS);
    volatile uint32_t *portsc1 = (volatile uint32_t *)(hw.op_regs + 0x400);
    *portsc1 |= XHCI_PORTSC_CSC;

    xhci_hid_service_once(40000000ULL);
    assert_eq(1U, s_kbd_release_deliveries);
    assert_eq(2U, s_kbd_deliveries);

    xhci_hid_service_once(50000000ULL);
    xhci_hid_detach_controller(&hw.ctrl);
    assert_eq(1U, s_kbd_release_deliveries);
    hs_free_mock_hw(&hw);

    /* Controller detach during held mouse button -> single release, no UAF */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    s1 = hs_setup_mock_slot(&hw, 1, 1);
    s1->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 1, 3, 4);
    assert_eq(0, xhci_hid__test_init());
    xhci_hid_service_once(10000000ULL);
    uint8_t mouse_press[4] = { 0x01, 0, 0, 0 };
    hs_hw_push_intr_event(&hw, 1, 3, mouse_press, 4, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(20000000ULL);
    assert_eq(1U, s_mouse_deliveries);

    xhci_hid_detach_controller(&hw.ctrl);
    assert_eq(1U, s_mouse_release_deliveries);
    hs_free_mock_hw(&hw);
    s_active_ctrl_count = 0;
    s_hw_count = 0;
    xhci_hid_service_once(30000000ULL);
    assert_eq(1U, s_mouse_release_deliveries);

    /* Hub monitor bit0 fail-closed scoped to Hub only; root port device survives */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    s_hub_slot_id = 1;
    struct xhci_slot *hub = hs_setup_mock_slot(&hw, 1, 1);
    hub->is_hub = true;
    hub->hub_ss = false;
    hub->hub_nports = 8; /* min_bytes = ceil(9/8) = 2 */
    hub->hub_status_dci = 3;
    hs_setup_intr_ep(&hw, 1, 3, 2);

    struct xhci_slot *hub_kbd = hs_setup_mock_slot(&hw, 2, 1);
    hub_kbd->loc.depth = 1;
    hub_kbd->loc.parent_slot = 1;
    hub_kbd->loc.parent_port = 1;
    hub_kbd->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 2, 3, 8);

    struct xhci_slot *root_mouse = hs_setup_mock_slot(&hw, 3, 2);
    root_mouse->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 3, 3, 4);

    assert_eq(0, xhci_hid__test_init());
    xhci_hid_service_once(10000000ULL);
    hs_hw_push_intr_event(&hw, 2, 3, kbd_press, 8, XHCI_COMP_SUCCESS);
    hs_hw_push_intr_event(&hw, 3, 3, mouse_press, 4, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(20000000ULL);
    assert_eq(1U, s_kbd_deliveries);
    assert_eq(1U, s_mouse_deliveries);

    /* 1-byte short bitmap for 8-port Hub (min_bytes=2) -> fail-closed for hub_kbd, NOT root_mouse */
    uint8_t short_bitmap[1] = { 0x00 };
    hs_hw_push_intr_event(&hw, 1, 3, short_bitmap, 1, XHCI_COMP_SHORT_TX);
    xhci_hid_service_once(30000000ULL);
    assert_eq(1U, s_kbd_release_deliveries);
    assert_eq(0U, s_mouse_release_deliveries);

    /* Root mouse still works after Hub fail-closed */
    uint8_t mouse_move[4] = { 0x01, 5, 0, 0 };
    hs_hw_push_intr_event(&hw, 3, 3, mouse_move, 4, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(40000000ULL);
    assert_eq(2U, s_mouse_deliveries);
    assert_eq(5, s_last_mouse_ev.dx);
    hs_free_mock_hw(&hw);

    /* Root port initial CSC cleared before reset without writing PED */
    hs_reset_test_globals();
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    volatile uint32_t *portsc = (volatile uint32_t *)(hw.op_regs + 0x400);
    *portsc = XHCI_PORTSC_PP | XHCI_PORTSC_CCS | XHCI_PORTSC_PED | XHCI_PORTSC_CSC | XHCI_PORTSC_PRC | (3U << 10);
    uint8_t spd = 0;
    assert_eq(0, xhci_port_reset(&hw.ctrl, 1, &spd));
    assert_true((*portsc & XHCI_PORTSC_PED) != 0);
    hs_free_mock_hw(&hw);
}

static void test_udm_group_rollback_parent_and_busy_pm(void)
{
    /* 1. Two interfaces on same slot, 2nd fails SET_PROTOCOL -> full rollback */
    device_core_reset_for_test();
    device_classes_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, usb_bus_init());
    hs_reset_test_globals();

    struct hs_mock_hw hw;
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    struct device parent_dev;
    device_init(&parent_dev, "pci:0000:00:14.0", NULL);
    assert_eq(0, device_register(&parent_dev));
    hw.ctrl.udm_parent = &parent_dev;

    struct xhci_slot *s = hs_setup_mock_slot(&hw, 1, 1);
    s->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    s->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
        .valid = true, .iface = 1, .dci = 5, .ep_addr = 0x82, .interval = 10, .mps = 4
    };
    hs_setup_intr_ep(&hw, 1, 3, 8);
    hs_setup_intr_ep(&hw, 1, 5, 4);

    s_stall_slot = 1;
    s_stall_iface = 1; /* 2nd interface fails */
    assert_eq(0, xhci_hid__test_init());
    assert_false(xhci_hid_has_bound_devices());
    assert_eq(1u, device_count()); /* only parent_dev; both HID UDM devices rolled back */
    assert_true(s->ep_rings[3]->intr_retired);
    assert_false(s->ep_rings[3]->intr_bound);
    assert_false(s->ep_rings[5]->intr_bound);
    hs_free_mock_hw(&hw);
    device_unregister(&parent_dev);

    /* 2. Parent present & absent + busy PM retry on last HID retire */
    device_core_reset_for_test();
    device_classes_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, usb_bus_init());
    hs_reset_test_globals();

    hs_init_mock_hw(&hw, 0, 0x14, 0);
    device_init(&parent_dev, "pci:0000:00:14.0", NULL);
    assert_eq(0, device_register(&parent_dev));
    hw.ctrl.udm_parent = &parent_dev;

    struct xhci_slot *sk = hs_setup_mock_slot(&hw, 1, 1);
    sk->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 1, 3, 8);
    assert_eq(0, xhci_hid__test_init());
    assert_true(xhci_hid_has_bound_devices());

    /* Locate bound USB keyboard UDM device */
    struct device *ukbd = device_find_by_name("xhci-hid-kbd");
    assert_true(ukbd != NULL);
    assert_true(ukbd->parent == &parent_dev);
    assert_true(ukbd->dev_class == device_class_get(DEVICE_CLASS_INPUT));
    assert_true(device_class_get_node(ukbd) == NULL);

    /* Hold a key then trigger root port disconnect while PM is busy (DEV_PM_SUSPENDED) */
    xhci_hid_service_once(5000000ULL);
    uint8_t kbd_press[8] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    hs_hw_push_intr_event(&hw, 1, 3, kbd_press, 8, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(10000000ULL);
    assert_eq(1U, s_kbd_deliveries);

    ukbd->pm_state = DEV_PM_SUSPENDED;
    *(volatile uint32_t *)(hw.op_regs + 0x400) = XHCI_PORTSC_PP; /* disconnect port 1 */
    xhci_hid_service_once(20000000ULL);
    /* Ring retired, synthetic release emitted once, UDM unplug deferred (-EBUSY) */
    assert_eq(1U, s_kbd_release_deliveries);
    assert_false(xhci_hid_has_bound_devices());
    assert_true(ukbd->registered);
    assert_true(xhci_hid_has_pending_unplug());

    /* Second round while PM still busy: no duplicate release, still pending */
    xhci_hid_service_once(30000000ULL);
    assert_eq(1U, s_kbd_release_deliveries);
    assert_true(ukbd->registered);

    /* Release PM gate: consumed in next round even with 0 active HIDs */
    ukbd->pm_state = DEV_PM_ACTIVE;
    xhci_hid_service_once(40000000ULL);
    assert_false(ukbd->registered);
    assert_false(xhci_hid_has_pending_unplug());

    device_put(ukbd);
    hs_free_mock_hw(&hw);
    device_unregister(&parent_dev);
}


static void test_hid_dynamic_reconnect_and_multilevel_hub(void)
{
    /* Part A: 3 cycles of direct HID kbd+mouse detach (anti-sticking release) & dynamic rebind */
    device_core_reset_for_test();
    device_classes_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, usb_bus_init());
    hs_reset_test_globals();

    struct hs_mock_hw hw;
    hs_init_mock_hw(&hw, 0, 0x14, 0);
    struct device parent_dev;
    device_init(&parent_dev, "pci:0000:00:14.0", NULL);
    assert_eq(0, device_register(&parent_dev));
    hw.ctrl.udm_parent = &parent_dev;

    uint64_t t = 10000000ULL;
    for (uint32_t cycle = 1; cycle <= 3; cycle++) {
        uint8_t kbd_sid = (uint8_t)cycle;
        uint8_t mouse_sid = (uint8_t)(cycle + 3);
        /* Keep within hw.slots[1..5] by alternating slots 1/2 and 3/4 */
        kbd_sid = (cycle & 1U) ? 1U : 2U;
        mouse_sid = (cycle & 1U) ? 3U : 4U;

        struct xhci_slot *sk = hs_setup_mock_slot(&hw, kbd_sid, 1);
        sk->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
            .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
        };
        hs_setup_intr_ep(&hw, kbd_sid, 3, 8);

        struct xhci_slot *sm = hs_setup_mock_slot(&hw, mouse_sid, 2);
        sm->hid_candidates[XHCI_HID_MOUSE] = (struct xhci_hid_candidate){
            .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 4
        };
        hs_setup_intr_ep(&hw, mouse_sid, 3, 4);

        assert_eq(0, xhci_hid_attach_slot(&hw.ctrl, kbd_sid));
        assert_eq(0, xhci_hid_attach_slot(&hw.ctrl, mouse_sid));
        assert_true(xhci_hid_keyboard_bound());
        assert_true(xhci_hid_mouse_bound());

        t += 10000000ULL;
        xhci_hid_service_once(t);

        /* Press key 'a' (0x04) and mouse left button (0x01) */
        uint8_t kbd_press[8] = { 0, 0, 0x04, 0, 0, 0, 0, 0 };
        uint8_t mouse_press[4] = { 0x01, 4, -2, 0 };
        hs_hw_push_intr_event(&hw, kbd_sid, 3, kbd_press, 8, XHCI_COMP_SUCCESS);
        hs_hw_push_intr_event(&hw, mouse_sid, 3, mouse_press, 4, XHCI_COMP_SUCCESS);
        t += 10000000ULL;
        xhci_hid_service_once(t);
        assert_eq(2U * cycle - 1U, s_mouse_deliveries);

        /* Detach both slots -> synthetic release emitted & s_kind_bound cleared */
        xhci_hid_detach_slot(&hw.ctrl, kbd_sid, "test-cycle-detach");
        xhci_hid_detach_slot(&hw.ctrl, mouse_sid, "test-cycle-detach");
        assert_eq(cycle, s_kbd_release_deliveries);
        assert_eq(cycle, s_mouse_release_deliveries);
        assert_false(xhci_hid_keyboard_bound());
        assert_false(xhci_hid_mouse_bound());
    }

    hs_free_mock_hw(&hw);
    device_unregister(&parent_dev);

    /* Part B: Depth-2 nested Hub (Root -> Hub1 -> Hub2 -> Keyboard) monitor & rebind */
    device_core_reset_for_test();
    device_classes_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, usb_bus_init());
    hs_reset_test_globals();

    hs_init_mock_hw(&hw, 0, 0x14, 0);
    device_init(&parent_dev, "pci:0000:00:14.0", NULL);
    assert_eq(0, device_register(&parent_dev));
    hw.ctrl.udm_parent = &parent_dev;

    struct xhci_slot *hub1 = hs_setup_mock_slot(&hw, 1, 1);
    hub1->is_hub = true;
    hub1->hub_nports = 4;
    hub1->hub_status_dci = 3;
    hs_setup_intr_ep(&hw, 1, 3, 2);

    struct xhci_slot *hub2 = hs_setup_mock_slot(&hw, 2, 1);
    hub2->is_hub = true;
    hub2->hub_nports = 4;
    hub2->hub_status_dci = 3;
    hub2->loc.depth = 1;
    hub2->loc.parent_slot = 1;
    hub2->loc.parent_port = 2;
    hub2->loc.route = 0x2U;
    hs_setup_intr_ep(&hw, 2, 3, 2);

    struct xhci_slot *kbd = hs_setup_mock_slot(&hw, 3, 1);
    kbd->loc.depth = 2;
    kbd->loc.parent_slot = 2;
    kbd->loc.parent_port = 1;
    kbd->loc.route = 0x12U;
    kbd->hid_candidates[XHCI_HID_KEYBOARD] = (struct xhci_hid_candidate){
        .valid = true, .iface = 0, .dci = 3, .ep_addr = 0x81, .interval = 10, .mps = 8
    };
    hs_setup_intr_ep(&hw, 3, 3, 8);

    assert_eq(0, xhci_hid_attach_slot(&hw.ctrl, 3));
    assert_true(xhci_hid_keyboard_bound());

    xhci_hid_service_once(10000000ULL);
    /* Both ancestor Hub monitors (slot 1 & slot 2) and leaf keyboard (slot 3) armed */
    assert_eq(1U, s_db_writes[1][3]);
    assert_eq(1U, s_db_writes[2][3]);
    assert_eq(1U, s_db_writes[3][3]);

    uint8_t kbd_press[8] = { 0, 0, 0x05, 0, 0, 0, 0, 0 };
    hs_hw_push_intr_event(&hw, 3, 3, kbd_press, 8, XHCI_COMP_SUCCESS);
    xhci_hid_service_once(20000000ULL);
    assert_eq(1U, s_kbd_deliveries);

    /* Hub1 reports port 2 change (Hub2 unplugged) -> depth-2 keyboard retires & releases key */
    uint8_t hub1_p2_chg[1] = { (uint8_t)(1U << 2) };
    hs_hw_push_intr_event(&hw, 1, 3, hub1_p2_chg, 1, XHCI_COMP_SHORT_TX);
    xhci_hid_service_once(30000000ULL);
    assert_eq(1U, s_kbd_release_deliveries);

    /* Drain pending unplug -> unbound, then rebind at depth 2 succeeds */
    xhci_hid_detach_slot(&hw.ctrl, 3, "hub1-cascade");
    assert_false(xhci_hid_keyboard_bound());

    /* Re-attach at depth 2 */
    hs_setup_intr_ep(&hw, 1, 3, 2);
    hs_setup_intr_ep(&hw, 2, 3, 2);
    hs_setup_intr_ep(&hw, 3, 3, 8);
    assert_eq(0, xhci_hid_attach_slot(&hw.ctrl, 3));
    assert_true(xhci_hid_keyboard_bound());

    hs_free_mock_hw(&hw);
    device_unregister(&parent_dev);
}

/* ══ Section 6: xHCI asynchronous interrupt IN (hosttests/cases/test_xhci_intr_in.c) ══ */

/* ── Test Fixture Helpers ──────────────────────────────────────── */

struct ii_mock_hw {
    struct xhci_controller ctrl;
    struct xhci_slot slot;
    struct xhci_slot hub_slot;
    uint8_t *cmd_ring;
    uint8_t *event_ring;
    uint8_t *ep0_ring;
    uint8_t *dma_buf;
    uint8_t *dev_ctx;
    uint8_t *in_ctx;
    uint8_t *intr_ring;
    uint8_t *bulk_ring;
    uint32_t db_regs[64];
    uint8_t rt_regs[128];
    uint8_t op_regs[128];
};

static void ii_setup_mock_hw(struct ii_mock_hw *hw)
{
    memset(hw, 0, sizeof(*hw));
    memset(&s_mock, 0, sizeof(s_mock));
    s_db_total_writes = 0;
    memset(s_db_slot_dci_writes, 0, sizeof(s_db_slot_dci_writes));
    s_tracked_phys = 0;
    s_tracked_free_count = 0;
    s_force_high_alloc = false;

    hw->cmd_ring = aligned_alloc(4096, 4096);
    hw->event_ring = aligned_alloc(4096, 4096);
    hw->ep0_ring = aligned_alloc(4096, 4096);
    hw->dma_buf = aligned_alloc(4096, 4096);
    hw->dev_ctx = aligned_alloc(4096, 4096);
    hw->in_ctx = aligned_alloc(4096, 4096);
    hw->intr_ring = aligned_alloc(4096, 4096);
    hw->bulk_ring = aligned_alloc(4096, 4096);
    memset(hw->cmd_ring, 0, 4096);
    memset(hw->event_ring, 0, 4096);
    memset(hw->ep0_ring, 0, 4096);
    memset(hw->dma_buf, 0, 4096);
    memset(hw->dev_ctx, 0, 4096);
    memset(hw->in_ctx, 0, 4096);
    memset(hw->intr_ring, 0, 4096);
    memset(hw->bulk_ring, 0, 4096);

    struct xhci_controller *c = &hw->ctrl;
    c->cmd_ring_dma.cpu = (struct xhci_trb *)hw->cmd_ring;
    c->cmd_ring_dma.bus = (uint64_t)(uintptr_t)hw->cmd_ring;
    c->cmd_ring_cycle = 1;
    c->event_ring_dma.cpu = (struct xhci_trb *)hw->event_ring;
    c->event_ring_dma.bus = (uint64_t)(uintptr_t)hw->event_ring;
    c->event_ring_cycle = 1;
    c->db_regs = (volatile uint8_t *)hw->db_regs;
    c->rt_regs = (volatile uint8_t *)hw->rt_regs;
    c->op_regs = (volatile uint8_t *)hw->op_regs;
    c->ac64 = true;
    c->ac64_valid = true;
    c->running = true;

    struct xhci_slot *s = &hw->slot;
    s->ctrl = c;
    s->slot_id = 1;
    s->active = true;
    s->configured = true;
    s->ctx_published = true;
    s->max_packet_size = 8;
    s->ep0_ring_dma.cpu = (struct xhci_trb *)hw->ep0_ring;
    s->ep0_ring_dma.bus = (uint64_t)(uintptr_t)hw->ep0_ring;
    s->ep0_ring_cycle = 1;
    s->data_dma.cpu = hw->dma_buf;
    s->data_dma.bus = (uint64_t)(uintptr_t)hw->dma_buf;
    s->dev_ctx_dma.cpu = hw->dev_ctx;
    s->dev_ctx_dma.bus = (uint64_t)(uintptr_t)hw->dev_ctx;
    s->input_ctx_dma.cpu = hw->in_ctx;
    s->input_ctx_dma.bus = (uint64_t)(uintptr_t)hw->in_ctx;
    s->max_dci = 5;
    s->ep_rings = calloc(6, sizeof(struct xhci_ep_ring *));

    struct xhci_ep_ring *intr_r = calloc(1, sizeof(*intr_r));
    intr_r->ring_dma.cpu = (struct xhci_trb *)hw->intr_ring;
    intr_r->ring_dma.bus = (uint64_t)(uintptr_t)hw->intr_ring;
    intr_r->cycle = 1;
    intr_r->dci = 5; /* EP2 IN (0x82) */
    intr_r->ep_type = XHCI_EP_TYPE_INTR_IN;
    intr_r->max_packet_size = 8;
    intr_r->active = true;
    s->ep_rings[5] = intr_r;

    struct xhci_ep_ring *bulk_r = calloc(1, sizeof(*bulk_r));
    bulk_r->ring_dma.cpu = (struct xhci_trb *)hw->bulk_ring;
    bulk_r->ring_dma.bus = (uint64_t)(uintptr_t)hw->bulk_ring;
    bulk_r->cycle = 1;
    bulk_r->dci = 3; /* EP1 IN (0x81) */
    bulk_r->ep_type = XHCI_EP_TYPE_BULK_IN;
    bulk_r->max_packet_size = 512;
    bulk_r->active = true;
    s->ep_rings[3] = bulk_r;

    c->slots[1] = s;

    s_mock.ctrl = c;
    s_mock.evt_write_idx = 0;
    s_mock.evt_write_cycle = 1;
    s_mock.hid_slot = 1;
    s_mock.hid_dci = 5;
    s_mock.bulk_dci = 3;
    s_mock.hid_cc = XHCI_COMP_SHORT_TX;
    s_mock.hid_residual = 5; /* MPS=8 -> actual=3 */
    s_mock.hid_payload[0] = 0x01;
    s_mock.hid_payload[1] = 0xAA;
    s_mock.hid_payload[2] = 0x55;
}

static void ii_teardown_mock_hw(struct ii_mock_hw *hw)
{
    if (hw->ctrl.slots[1]) {
        struct xhci_slot *s = hw->ctrl.slots[1];
        if (s->ep_rings) {
            for (int d = 2; d <= s->max_dci; d++) {
                if (s->ep_rings[d]) {
                    if (s->ep_rings[d]->ring_dma.bus) {
                        free((void *)(uintptr_t)s->ep_rings[d]->ring_dma.bus);
                    }
                    free(s->ep_rings[d]);
                }
            }
            free(s->ep_rings);
        }
        if (s->bulk_staging_dma.cookie) free(s->bulk_staging_dma.cookie);
    }
    free(hw->cmd_ring);
    free(hw->event_ring);
    free(hw->ep0_ring);
    free(hw->dma_buf);
    free(hw->dev_ctx);
    free(hw->in_ctx);
    s_mock.ctrl = NULL;
}


/* ── Test 1: Interleavings, Stale Events & Ring Wraps ──────────── */

static void test_async_interrupt_interleavings(void)
{
    struct ii_mock_hw hw;
    ii_setup_mock_hw(&hw);
    struct xhci_controller *c = &hw.ctrl;
    struct xhci_slot *s = &hw.slot;
    struct xhci_ep_ring *intr_r = s->ep_rings[5];

    /* 1. Prepare must NOT ring doorbell */
    assert_eq(0, xhci_intr_in_prepare_locked(c, 1, 5));
    assert_eq(0U, s_db_total_writes);

    /* 2. Submit HID TD & interleave before Command Completion */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    assert_eq(1U, s_db_slot_dci_writes[1][5]);
    s_mock.hid_trb_phys = intr_r->ring_dma.bus;
    s_mock.mode = MOCK_DB_CMD_WITH_HID_FIRST;

    struct xhci_trb cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.control = (XHCI_TRB_TYPE_ENABLE_SLOT << 10) | c->cmd_ring_cycle;
    struct xhci_cmd_result cres;
    assert_eq(0, xhci_submit_cmd_until_locked(c, &cmd, 0, &cres));
    assert_eq(XHCI_CMD_COMPLETED, cres.state);

    uint8_t buf[8];
    struct xhci_intr_in_result res;
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));
    assert_eq(XHCI_COMP_SHORT_TX, res.cc);
    assert_eq(3, res.actual);
    assert_false(res.bad_length);
    assert_eq(0x01, buf[0]);
    assert_eq(0xAA, buf[1]);
    assert_eq(0x55, buf[2]);
    /* Second take must return 0 (consumed) */
    assert_eq(0, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* 3. Interleave before EP0 Status */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    s_mock.hid_trb_phys = intr_r->ring_dma.bus + 1 * sizeof(struct xhci_trb);
    s_mock.mode = MOCK_DB_EP0_WITH_HID_FIRST;
    assert_eq(0, xhci_control_no_data(c, 1, 0x21, 0x0B, 0, 0));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));
    assert_eq(3, res.actual);

    /* 4. Interleave before Bulk Transfer */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    s_mock.hid_trb_phys = intr_r->ring_dma.bus + 2 * sizeof(struct xhci_trb);
    s_mock.mode = MOCK_DB_BULK_WITH_HID_FIRST;
    uint8_t bulk_buf[64];
    size_t bulk_actual = 0;
    assert_eq(0, xhci_bulk_transfer(c, 1, 3, bulk_buf, sizeof(bulk_buf), &bulk_actual));
    assert_eq(sizeof(bulk_buf), bulk_actual);
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* 5. Interleave before xhci_recover_bulk_timeout */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    s_mock.hid_trb_phys = intr_r->ring_dma.bus + 3 * sizeof(struct xhci_trb);
    s->pending_bulk_dci = 3;
    s->pending_bulk_trb_bus = s->ep_rings[3]->ring_dma.bus;
    s_mock.bulk_trb_phys = s->pending_bulk_trb_bus;
    s_mock.mode = MOCK_DB_RECOVER_BULK_WITH_HID_FIRST;
    assert_eq(0, xhci_recover_bulk_timeout(c, 1, 3));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* 6. Interleave before xhci_stop_ep_and_wait_locked (via split EP0 timeout settle on slot 3) */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    s_mock.hid_trb_phys = intr_r->ring_dma.bus + 4 * sizeof(struct xhci_trb);
    hw.hub_slot.ctrl = c;
    hw.hub_slot.slot_id = 2;
    hw.hub_slot.active = true;
    hw.hub_slot.tt_state = XHCI_TT_READY;
    c->slots[2] = &hw.hub_slot;
    struct xhci_slot split_slot = hw.slot;
    split_slot.slot_id = 3;
    split_slot.ep_rings = NULL;
    split_slot.max_dci = 0;
    split_slot.loc.tt_hub_slot = 2;
    split_slot.loc.tt_port = 1;
    c->slots[3] = &split_slot;
    s_mock.mode = MOCK_DB_STOP_EP0_WITH_HID_FIRST;
    /* Deadline expires after 1st clocksource tick -> split EP0 settle -> stop_ep_and_wait */
    uint64_t tight_deadline = ii_now_ns + 1500ULL;
    (void)xhci_control_no_data_until(c, 3, &(struct xhci_setup){0x21, 0x0B, 0, 0, 0}, tight_deadline);
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));
    c->slots[3] = NULL;
    c->slots[2] = NULL;

    /* 7. Stale/invalid events: ED=1, wrong ptr, wrong slot/dci, duplicate */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    uint64_t expected_trb = intr_r->ring_dma.bus + 5 * sizeof(struct xhci_trb);
    /* ED=1 */
    ii_mock_push_event(expected_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10) | (1U << 2));
    /* Wrong pointer */
    ii_mock_push_event(expected_trb + 16U, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    /* Wrong slot */
    ii_mock_push_event(expected_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (2U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    /* Wrong DCI */
    ii_mock_push_event(expected_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (4U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(4U, xhci_intr_in_pump_locked(c, 16));
    assert_eq(0, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* Real completion + duplicate completion */
    ii_mock_push_event(expected_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    ii_mock_push_event(expected_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(2U, xhci_intr_in_pump_locked(c, 16));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));
    assert_eq(0, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* 8. Event ring wrap 255 -> 0 & ERDP check */
    c->event_ring_dequeue = 255;
    c->event_ring_cycle = 1;
    s_mock.evt_write_idx = 255;
    s_mock.evt_write_cycle = 1;
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    expected_trb = intr_r->ring_dma.bus + 6 * sizeof(struct xhci_trb);
    ii_mock_push_event(expected_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));
    assert_eq(0U, c->event_ring_dequeue);
    assert_eq(0U, c->event_ring_cycle);
    uint64_t erdp_written = *(volatile uint64_t *)(c->rt_regs + 0x20 + XHCI_INTR_ERDP);
    assert_true(erdp_written == (c->event_ring_dma.bus | XHCI_ERDP_EHB));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* 9. Transfer ring wrap 254 -> Link(255) -> 0 */
    intr_r->enqueue = 254;
    intr_r->cycle = 1;
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    assert_eq(255U, intr_r->enqueue);
    ii_mock_push_event(intr_r->ring_dma.bus + 254U * sizeof(struct xhci_trb),
                    (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* Now enqueue == 255: submit must wrap via Link TRB to index 0 with toggled cycle */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    assert_eq(1U, intr_r->enqueue);
    assert_eq(0U, intr_r->cycle);
    assert_eq(0U, (((struct xhci_trb *)intr_r->ring_dma.cpu)[0].control & XHCI_TRB_CYCLE_BIT));
    ii_mock_push_event(intr_r->ring_dma.bus,
                    (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res));

    /* 10. Late event after retire_locked is discarded */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    uint64_t late_trb = intr_r->ring_dma.bus + 1U * sizeof(struct xhci_trb);
    xhci_intr_in_retire_locked(c, 1, 5);
    ii_mock_push_event(late_trb, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));
    assert_true(xhci_intr_in_take_locked(c, 1, 5, buf, sizeof(buf), &res) < 0);

    ii_teardown_mock_hw(&hw);
}

/* ── Test 2: Ownership, Bad Length, Retire, DMA & AC64 ─────────── */

static void test_interrupt_ownership(void)
{
    struct ii_mock_hw hw;
    ii_setup_mock_hw(&hw);
    struct xhci_controller *c = &hw.ctrl;
    struct xhci_slot *s = &hw.slot;
    struct xhci_ep_ring *intr_r = s->ep_rings[5];

    /* 1. Prepare & submit */
    assert_eq(0, xhci_intr_in_prepare_locked(c, 1, 5));
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    uint32_t db_before = s_db_slot_dci_writes[1][5];

    /* 2. Pump with no events keeps TD pending and does not ring doorbell */
    assert_eq(0U, xhci_intr_in_pump_locked(c, 64));
    assert_eq(0U, xhci_intr_in_pump_locked(c, 64));
    assert_eq(db_before, s_db_slot_dci_writes[1][5]);
    /* Cannot submit while pending */
    assert_true(xhci_intr_in_submit_locked(c, 1, 5) < 0);
    assert_eq(db_before, s_db_slot_dci_writes[1][5]);

    /* 3. Normal receive MPS=8, residual=5 -> actual=3; small cap does not consume */
    uint8_t *dma_buf = (uint8_t *)intr_r->intr_buf_dma.cpu;
    dma_buf[0] = 0x11;
    dma_buf[1] = 0x22;
    dma_buf[2] = 0x33;
    ii_mock_push_event(intr_r->ring_dma.bus, (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));

    /* Cannot submit before take */
    assert_true(xhci_intr_in_submit_locked(c, 1, 5) < 0);
    assert_eq(db_before, s_db_slot_dci_writes[1][5]);

    uint8_t out_buf[8] = {0};
    struct xhci_intr_in_result res;
    /* Cap=2 < actual=3 -> negative and NOT consumed */
    assert_true(xhci_intr_in_take_locked(c, 1, 5, out_buf, 2, &res) < 0);
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, out_buf, sizeof(out_buf), &res));
    assert_eq(XHCI_COMP_SHORT_TX, res.cc);
    assert_eq(3, res.actual);
    assert_false(res.bad_length);
    assert_eq(0x11, out_buf[0]);
    assert_eq(0x22, out_buf[1]);
    assert_eq(0x33, out_buf[2]);

    /* 4. residual=9 (> MPS=8) -> bad_length=true, actual=0, no copy */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    ii_mock_push_event(intr_r->ring_dma.bus + sizeof(struct xhci_trb),
                    (XHCI_COMP_SHORT_TX << 24) | 9U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));
    assert_eq(1, xhci_intr_in_take_locked(c, 1, 5, NULL, 0, &res));
    assert_true(res.bad_length);
    assert_eq(0, res.actual);

    /* 5. Retire skips cached result and forbids submit */
    assert_eq(0, xhci_intr_in_submit_locked(c, 1, 5));
    ii_mock_push_event(intr_r->ring_dma.bus + 2U * sizeof(struct xhci_trb),
                    (XHCI_COMP_SHORT_TX << 24) | 5U,
                    (1U << 24) | (5U << 16) | (XHCI_TRB_TYPE_TRANSFER_EVT << 10));
    assert_eq(1U, xhci_intr_in_pump_locked(c, 8));
    xhci_intr_in_retire_locked(c, 1, 5);
    assert_true(xhci_intr_in_submit_locked(c, 1, 5) < 0);
    assert_true(xhci_intr_in_take_locked(c, 1, 5, out_buf, sizeof(out_buf), &res) < 0);

    /* 6. Hardware-evidenced DMA teardown:
     *    Disable Slot not confirmed -> DMA page retained.
     *    Disable Slot confirmed -> DMA page freed exactly once. */
    uint64_t intr_dma = intr_r->intr_buf_dma.bus;
    assert_true(intr_dma != 0ULL);
    s_tracked_phys = intr_dma;
    s_tracked_free_count = 0;

    /* Allocate a heap-backed slot for xhci_free_slot */
    struct xhci_slot *dyn_slot = calloc(1, sizeof(*dyn_slot));
    *dyn_slot = hw.slot;
    dyn_slot->ep0_ring_dma.bus = 0;
    dyn_slot->data_dma.bus = 0;
    dyn_slot->dev_ctx_dma.bus = 0;
    dyn_slot->input_ctx_dma.bus = 0;
    c->slots[1] = dyn_slot;

    s_mock.mode = MOCK_DB_DISABLE_SLOT_FAIL;
    xhci_free_slot(c, 1);
    assert_eq(0U, s_tracked_free_count);
    assert_true(dyn_slot->dma_retained);

    /* Reset poison/retained flags to test confirmed Disable Slot */
    dyn_slot->poisoned = false;
    dyn_slot->dma_retained = false;
    c->poisoned = false;
    s_mock.mode = MOCK_DB_DISABLE_SLOT_OK;
    xhci_free_slot(c, 1);
    assert_eq(1U, s_tracked_free_count);
    assert_null(c->slots[1]);

    /* Cleanup remaining stack-allocated hw rings */
    free(hw.cmd_ring);
    free(hw.event_ring);
    free(hw.ep0_ring);
    free(hw.dma_buf);
    free(hw.dev_ctx);
    free(hw.in_ctx);

    /* 7. Non-AC64 >32-bit address: prepare/submit fail and NEVER ring doorbell */
    ii_setup_mock_hw(&hw);
    c = &hw.ctrl;
    c->ac64 = false;
    c->ac64_valid = true;
    s_force_high_alloc = true;
    assert_eq(-EIO, xhci_intr_in_prepare_locked(c, 1, 5));
    s_force_high_alloc = false;

    /* Even if intr_buf_dma.bus was >32-bit before ac64 became false, submit must not ring db */
    c->ac64 = true;
    assert_eq(0, xhci_intr_in_prepare_locked(c, 1, 5));
    c->ac64 = false;
    hw.slot.ep_rings[5]->intr_buf_dma.bus = 0x100001000ULL;
    uint32_t db_before_ac64 = s_db_total_writes;
    assert_eq(-EIO, xhci_intr_in_submit_locked(c, 1, 5));
    assert_eq(db_before_ac64, s_db_total_writes);

    free_4k_page((uint64_t)(uintptr_t)hw.slot.ep_rings[5]->intr_buf_dma.cpu);
    ii_teardown_mock_hw(&hw);
}

/* ══ Section 7: RP1 topology & MMIO (hosttests/cases/test_aarch64_rp1_topology.c) ══ */

#define PH_GIC 1U
#define PH_MIP 2U
#define PH_RP1 3U

struct dtb_opts {
    bool reorder_props;
    bool wrong_mip_gic_phandle;
    bool inherit_uart_parent;
    bool ambiguous_rc;
    bool offset_oob;
    bool disabled_uart;
    bool include_xhci;
    bool bad_mip_status;
};

static void build_rpi5_irq_dtb(struct fdt_buf *f, const struct dtb_opts *o)
{
    fdt_init(f);
    fdt_begin(f, "");
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 2U);
    fdt_prop(f, "compatible", "raspberrypi,5-model-b\0brcm,bcm2712", 35U);
    fdt_prop_u32(f, "interrupt-parent", PH_GIC);

    /* GICv2 at 0x10_7fff9000 */
    fdt_begin(f, "soc");
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 2U);
    fdt_begin(f, "interrupt-controller@107fff9000");
    fdt_prop(f, "compatible", "arm,gic-400", 12U);
    fdt_prop_u32(f, "phandle", PH_GIC);
    const uint32_t gic_reg[] = {
        0x10U, 0x7fff9000U, 0x0U, 0x2000U,
        0x10U, 0x7fffa000U, 0x0U, 0x2000U,
    };
    fdt_prop_u32s(f, "reg", gic_reg, 8U);
    fdt_end(f);
    fdt_end(f);

    /* AXI bus: 0x00000000 -> 0x10_00000000 */
    fdt_begin(f, "axi");
    const uint32_t axi_ranges[] = { 0x00U, 0x00U, 0x10U, 0x00U, 0x04000000U };
    if (o->reorder_props) {
        fdt_prop_u32s(f, "ranges", axi_ranges, 5U);
        fdt_prop_u32(f, "#size-cells", 1U);
        fdt_prop_u32(f, "#address-cells", 2U);
    } else {
        fdt_prop_u32(f, "#address-cells", 2U);
        fdt_prop_u32(f, "#size-cells", 1U);
        fdt_prop_u32s(f, "ranges", axi_ranges, 5U);
    }

    /* MIP @ 0x130000 -> 0x10_00130000 */
    fdt_begin(f, "msi-controller@130000");
    fdt_prop(f, "compatible", "brcm,bcm2712-mip-intc", 22U);
    if (o->bad_mip_status)
        fdt_prop(f, "status", "disabled", 9U);
    else
        fdt_prop(f, "status", "okay", 5U);
    fdt_prop_u32(f, "phandle", PH_MIP);
    if (o->wrong_mip_gic_phandle)
        fdt_prop_u32(f, "interrupt-parent", 999U);
    const uint32_t mip_reg[] = { 0x00U, 0x00130000U, 0x000000c0U };
    fdt_prop_u32s(f, "reg", mip_reg, 3U);
    fdt_prop_u64(f, "brcm,msi-pci-addr", UINT64_C(0xfffffff000));
    fdt_prop_u32(f, "brcm,msi-base-spi", 128U);
    fdt_prop_u32(f, "brcm,msi-num-spis", 64U);
    fdt_prop_u32(f, "brcm,msi-offset", o->offset_oob ? 4U : 0U);
    fdt_end(f);

    if (o->ambiguous_rc) {
        fdt_begin(f, "pcie@110000");
        fdt_prop(f, "compatible", "brcm,bcm2712-pcie", 18U);
        fdt_prop(f, "status", "okay", 5U);
        fdt_prop_u32(f, "#address-cells", 3U);
        fdt_prop_u32(f, "#size-cells", 2U);
        fdt_prop_u32(f, "msi-parent", PH_MIP);
        const uint32_t rc0_reg[] = { 0x00U, 0x00110000U, 0x00009310U };
        fdt_prop_u32s(f, "reg", rc0_reg, 3U);
        fdt_begin(f, "rp1@0,0");
        fdt_prop_u32(f, "#address-cells", 2U);
        fdt_prop_u32(f, "#size-cells", 2U);
        const uint32_t r0[] = { 0x00U, 0x00U, 0x02000000U, 0x1eU, 0x00U, 0x00U, 0x00400000U };
        fdt_prop_u32s(f, "ranges", r0, 7U);
        fdt_end(f);
        fdt_end(f);
    }

    /* RC pcie@120000 -> 0x10_00120000 */
    fdt_begin(f, "pcie@120000");
    fdt_prop(f, "compatible", "brcm,bcm2712-pcie", 18U);
    fdt_prop(f, "status", "okay", 5U);
    fdt_prop_u32(f, "msi-parent", PH_MIP);
    const uint32_t pcie_ranges[] = {
        0x02000000U, 0x00U, 0x00000000U,
        0x1fU, 0x00000000U,
        0x00U, 0xfffffffcU,
    };
    fdt_prop_u32s(f, "ranges", pcie_ranges, 7U);
    const uint32_t rc_reg[] = { 0x00U, 0x00120000U, 0x00009310U };
    if (o->reorder_props) {
        fdt_prop_u32s(f, "reg", rc_reg, 3U);
        fdt_prop_u32(f, "#size-cells", 2U);
        fdt_prop_u32(f, "#address-cells", 3U);
    } else {
        fdt_prop_u32(f, "#address-cells", 3U);
        fdt_prop_u32(f, "#size-cells", 2U);
        fdt_prop_u32s(f, "reg", rc_reg, 3U);
    }

    fdt_begin(f, "rp1@0,0");
    fdt_prop_u32(f, "phandle", PH_RP1);
    if (o->inherit_uart_parent)
        fdt_prop_u32(f, "interrupt-parent", PH_MIP);
    const uint32_t rp1_ranges[] = {
        0xc0U, 0x40000000U,
        0x02000000U, 0x00U, 0x00000000U,
        0x00U, 0x00400000U,
    };
    if (o->reorder_props) {
        fdt_prop_u32s(f, "ranges", rp1_ranges, 7U);
        fdt_prop_u32(f, "#size-cells", 2U);
        fdt_prop_u32(f, "#address-cells", 2U);
    } else {
        fdt_prop_u32(f, "#address-cells", 2U);
        fdt_prop_u32(f, "#size-cells", 2U);
        fdt_prop_u32s(f, "ranges", rp1_ranges, 7U);
    }

    /* RP1 UART0 @ offset 0x30000, source 25, level-high (4), real RPi5 compatible */
    fdt_begin(f, "serial@30000");
    const uint32_t uart_intr[] = { 25U, 4U };
    const uint32_t uart_reg[] = { 0xc0U, 0x40030000U, 0x00U, 0x00000100U };
    if (o->reorder_props) {
        fdt_prop_u32s(f, "interrupts", uart_intr, 2U);
        fdt_prop_u32s(f, "reg", uart_reg, 4U);
        if (!o->inherit_uart_parent)
            fdt_prop_u32(f, "interrupt-parent", PH_RP1);
        fdt_prop(f, "compatible", "arm,pl011-axi\0arm,primecell", 28U);
        fdt_prop(f, "status", o->disabled_uart ? "disabled" : "okay",
                 o->disabled_uart ? 9U : 5U);
    } else {
        fdt_prop(f, "compatible", "arm,pl011", 10U);
        fdt_prop(f, "status", o->disabled_uart ? "disabled" : "okay",
                 o->disabled_uart ? 9U : 5U);
        if (!o->inherit_uart_parent)
            fdt_prop_u32(f, "interrupt-parent", PH_RP1);
        fdt_prop_u32s(f, "reg", uart_reg, 4U);
        fdt_prop_u32s(f, "interrupts", uart_intr, 2U);
    }
    fdt_end(f);

    if (o->include_xhci) {
        fdt_begin(f, "usb@200000");
        fdt_prop(f, "compatible", "snps,dwc3", 10U);
        fdt_prop(f, "status", "okay", 5U);
        fdt_prop(f, "dr_mode", "host", 5U);
        const uint32_t u0_reg[] = { 0xc0U, 0x40200000U, 0x00U, 0x00100000U };
        fdt_prop_u32s(f, "reg", u0_reg, 4U);
        fdt_end(f);
    }

    fdt_end(f); /* rp1 */
    fdt_end(f); /* pcie */
    fdt_end(f); /* axi */
    fdt_end(f); /* root */
    fdt_finish(f);
}


static uint32_t fake_rc_read32(void *ctx, uint32_t off)
{
    struct fake_hw *h = (struct fake_hw *)ctx;
    if (off == 0x4034U || off == 0x4038U || off == 0x40acU || off == 0x40b0U)
        h->dma_reg_reads++;
    if (off >= 0x8000U && off < 0x8100U)
        return h->ep_cfg[(off - 0x8000U) / 4U];
    if (off < sizeof(h->rc))
        return h->rc[off / 4U];
    return 0xffffffffU;
}

static uint32_t fake_cfg_save_select(void *ctx, uint32_t bdf)
{
    struct fake_hw *h = (struct fake_hw *)ctx;
    uint32_t prev = h->cur_sel;
    h->cur_sel = bdf;
    h->sel_writes++;
    return prev;
}

static void fake_cfg_restore(void *ctx, uint32_t saved)
{
    struct fake_hw *h = (struct fake_hw *)ctx;
    h->cur_sel = saved;
    h->sel_writes++;
}

static void init_fake_hw(void)
{
    memset(&g_hw, 0, sizeof(g_hw));
    g_hw.cur_sel = 0x12340000U;
    g_hw.rc[0x4068U / 4U] = 0x30U;          /* link up */
    g_hw.rc[0x0018U / 4U] = 0x00010100U;    /* sec_bus = 1 */
    g_hw.rc[0x0020U / 4U] = 0x01f00000U;    /* bridge [0x00000000..0x01ffffff] */
    g_hw.rc[0x400cU / 4U] = 0x00000000U;    /* out_pci_lo = 0 */
    g_hw.rc[0x4010U / 4U] = 0x00000000U;    /* out_pci_hi = 0 */
    g_hw.rc[0x4070U / 4U] = 0x01f00000U;    /* out_cpu_bl [0..0x01ffffff] */
    g_hw.rc[0x4080U / 4U] = 0x0000001fU;    /* out_cpu_bhi = 0x1f */
    g_hw.rc[0x4084U / 4U] = 0x0000001fU;    /* out_cpu_lhi = 0x1f */
    /* Inbound BAR2 invalid by default? No, valid unless test breaks it */
    g_hw.rc[0x4034U / 4U] = 16U;            /* 2 GiB */
    g_hw.rc[0x40acU / 4U] = 1U;             /* remap enable */

    /* Endpoint 1de4:0001 rev 2, MEM+BME, 32-bit BAR0=0x00100000 at 0x10, 32-bit BAR1=0x00400000 at 0x14 */
    g_hw.ep_cfg[0x00U / 4U] = 0x00011de4U;
    g_hw.ep_cfg[0x04U / 4U] = 0x00100006U;
    g_hw.ep_cfg[0x08U / 4U] = 0x02000002U;
    g_hw.ep_cfg[0x10U / 4U] = 0x00100000U; /* 32-bit BAR0 */
    g_hw.ep_cfg[0x14U / 4U] = 0x00400000U; /* 32-bit BAR1 */
    g_hw.ep_cfg[0x18U / 4U] = 0x00800000U; /* BAR2 (must NOT be read as BAR1!) */
    g_hw.ep_cfg[0x1cU / 4U] = 0x00000000U;
    g_hw.ep_cfg[0x34U / 4U] = 0x50U;
    g_hw.ep_cfg[0x50U / 4U] = (60U << 16) | 0x0011U; /* MSI-X, 61 entries */
    g_hw.ep_cfg[0x54U / 4U] = 0x00000000U;
    g_hw.ep_cfg[0x58U / 4U] = 0x00002000U;
    memcpy(&g_hw.rc[0x8000U / 4U], g_hw.ep_cfg, sizeof(g_hw.ep_cfg));
}


static _Alignas(8) uint8_t s_rp1_topo_ext[128];

static void init_valid_ctx(struct boot_context *ctx)
{
    struct boot_rp1_pci_info rp1 = {0};
    uint32_t ext_sz = 0u;
    boot_context_init(ctx);
    ctx->flags = BOOT_CONTEXT_HAS_MEMORY_MAP;
    rp1.bar0_pci = UINT64_C(0x100000);
    rp1.bar0_cpu = UINT64_C(0x1f00100000);
    rp1.bar0_size = UINT64_C(0x4000);
    rp1.table_offset = 0U;
    rp1.pba_offset = 0x2000U;
    rp1.segment = 0U;
    rp1.entries = 61U;
    rp1.bus = 1U;
    rp1.device = 0U;
    rp1.function = 0U;
    rp1.msix_cap = 0x50U;
    (void)boot_ext_append_raw(s_rp1_topo_ext, sizeof(s_rp1_topo_ext), &ext_sz,
                              BOOT_EXT_A64_RP1_PCI, 1u, 0u, &rp1, sizeof(rp1));
    ctx->ext.phys = (uint64_t)(uintptr_t)s_rp1_topo_ext;
    ctx->ext.size = ext_sz;
    ctx->flags |= BOOT_CONTEXT_HAS_EXT;
}


static void test_dtb_irq_topology_and_edges(void)
{
    static struct fdt_buf f;
    struct aarch64_rp1_irq_desc d1, d2;
    struct aarch64_rp1_xhci_desc xdesc;
    struct dtb_opts opts = { .include_xhci = false };

    /* 1. Valid DTB without xHCI */
    build_rpi5_irq_dtb(&f, &opts);
    assert_eq(0, aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                           UINT64_C(0x107fff9000),
                                           UINT64_C(0x1f00030000), &d1));
    assert_true(d1.valid);
    assert_true(d1.uart_valid);
    assert_eq(25u, d1.uart_source);
    assert_eq(UINT64_C(0x30000), d1.uart_offset);
    assert_eq(UINT64_C(0x1000130000), d1.mip_cpu_pa);
    assert_eq(UINT64_C(0xfffffff000), d1.msi_pci_addr);
    assert_eq(128u, d1.base_spi);
    assert_eq(64u, d1.count);
    assert_eq(0u, d1.offset);

    /* 2. Reordered properties yield identical result */
    opts.reorder_props = true;
    build_rpi5_irq_dtb(&f, &opts);
    assert_eq(0, aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                           UINT64_C(0x107fff9000),
                                           UINT64_C(0x1f00030000), &d2));
    assert_eq(0, memcmp(&d1, &d2, sizeof(d1)));

    /* 3. Disabled UART with exact PA match is valid */
    opts = (struct dtb_opts){ .disabled_uart = true };
    build_rpi5_irq_dtb(&f, &opts);
    assert_eq(0, aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                           UINT64_C(0x107fff9000),
                                           UINT64_C(0x1f00030000), &d2));
    assert_true(d2.valid && d2.uart_valid);

    /* 4. Wrong console_pa -> valid=true, uart_valid=false */
    assert_eq(0, aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                           UINT64_C(0x107fff9000),
                                           UINT64_C(0x1f00040000), &d2));
    assert_true(d2.valid && !d2.uart_valid);

    /* 5. Inherited UART parent (from rp1 -> mip) -> valid=true, uart_valid=false */
    opts = (struct dtb_opts){ .inherit_uart_parent = true };
    build_rpi5_irq_dtb(&f, &opts);
    assert_eq(0, aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                           UINT64_C(0x107fff9000),
                                           UINT64_C(0x1f00030000), &d2));
    assert_true(d2.valid && !d2.uart_valid);

    /* 6. Wrong MIP/GIC phandle -> valid=false */
    opts = (struct dtb_opts){ .wrong_mip_gic_phandle = true };
    build_rpi5_irq_dtb(&f, &opts);
    assert_true(aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                          UINT64_C(0x107fff9000),
                                          UINT64_C(0x1f00030000), &d2) < 0);
    assert_false(d2.valid);

    /* 7. Ambiguous RC -> valid=false */
    opts = (struct dtb_opts){ .ambiguous_rc = true };
    build_rpi5_irq_dtb(&f, &opts);
    assert_true(aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                          UINT64_C(0x107fff9000),
                                          UINT64_C(0x1f00030000), &d2) < 0);
    assert_false(d2.valid);

    /* 8. Offset OOB -> valid=false */
    opts = (struct dtb_opts){ .offset_oob = true };
    build_rpi5_irq_dtb(&f, &opts);
    assert_true(aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                          UINT64_C(0x107fff9000),
                                          UINT64_C(0x1f00030000), &d2) < 0);
    assert_false(d2.valid);

    /* 9. Optional IRQ failure does NOT affect xHCI */
    opts = (struct dtb_opts){ .bad_mip_status = true, .include_xhci = true };
    build_rpi5_irq_dtb(&f, &opts);
    assert_true(aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                          UINT64_C(0x107fff9000),
                                          UINT64_C(0x1f00030000), &d2) < 0);
    assert_eq(0, aarch64_dtb_parse_rp1_xhci(f.blob, f.blob_len, &xdesc));
    assert_true(xdesc.valid && xdesc.controller_count == 1u);
}

static void test_endpoint_and_prepare_boundaries(void)
{
    static struct fdt_buf f;
    struct dtb_opts opts = { .include_xhci = false };
    struct aarch64_rp1_endpoint ep;
    struct boot_context ctx;
    struct aarch64_rp1_pcie_io io = {
        .ctx = &g_hw,
        .rc_read32 = fake_rc_read32,
        .cfg_save_select = fake_cfg_save_select,
        .cfg_restore = fake_cfg_restore,
    };

    build_rpi5_irq_dtb(&f, &opts);
    assert_eq(0, aarch64_dtb_parse_rp1_irq(f.blob, f.blob_len,
                                           UINT64_C(0x107fff9000),
                                           UINT64_C(0x1f00030000),
                                           &g_stub_irq_desc));

    init_fake_hw();
    g_hw.rc[0x4034U / 4U] = 0U; /* break xHCI inbound DMA: endpoint must still succeed! */
    assert_eq(0, aarch64_rp1_pcie_endpoint(&g_stub_irq_desc, &io, &ep));
    assert_eq(0u, g_hw.dma_reg_reads);
    assert_eq(0x12340000u, g_hw.cur_sel);
    assert_eq(2u, g_hw.sel_writes);
    assert_eq(1u, ep.bus);
    assert_eq(2u, ep.revision);

    /* Real RPi 5 hardware reports RP1 Revision ID 0x00 */
    g_hw.ep_cfg[0x08U / 4U] = 0x02000000U;
    assert_eq(0, aarch64_rp1_pcie_endpoint(&g_stub_irq_desc, &io, &ep));
    assert_eq(0u, ep.revision);
    g_hw.ep_cfg[0x08U / 4U] = 0x02000002U;
    assert_eq(UINT64_C(0x100000), ep.bar0_pci);
    assert_eq(UINT64_C(0x1f00100000), ep.bar0_cpu);
    assert_eq(UINT64_C(0x400000), ep.bar1_pci);
    assert_eq(UINT64_C(0x1f00400000), ep.bar1_cpu);

    /* Prepare success & bounded MMIO/CFG access */
    g_test_rc_pa = g_stub_irq_desc.rc_reg_base;
    g_test_mip_pa = g_stub_irq_desc.mip_cpu_pa;
    g_test_bar0_pa = UINT64_C(0x1f00100000);
    g_test_bar1_pa = UINT64_C(0x1f00400000);
    g_mmio_init_rc = 0;
    g_reject_ram_size = 0;
    init_valid_ctx(&ctx);

    aarch64_rp1_pcie_prepare(&ctx);
    const struct aarch64_rp1_irq_platform *p = aarch64_rp1_irq_platform_get();
    assert_true(p != NULL);
    assert_true(g_mapped_count >= 4u);

    uint32_t val32 = 0;
    uint16_t val16 = 0;
    assert_eq(0, aarch64_rp1_mmio_read32(p, RP1_MMIO_MIP, 0x20U, &val32));
    assert_true(aarch64_rp1_mmio_write32(p, RP1_MMIO_PBA, 0x0U, 0U) < 0);
    assert_true(aarch64_rp1_mmio_read32(p, RP1_MMIO_MIP, 0x22U, &val32) < 0);
    assert_true(aarch64_rp1_mmio_read32(p, RP1_MMIO_APB, 0x1000U, &val32) < 0);
    assert_eq(0, aarch64_rp1_cfg_read16(p, 0x52U, &val16));
    assert_true(aarch64_rp1_cfg_read16(p, 0x51U, &val16) < 0);
    assert_eq(0, aarch64_rp1_irq_flush(p, 25U));
    assert_true(aarch64_rp1_irq_flush(p, 61U) < 0);

    /* Handoff mismatch must NOT access table/PBA */
    g_hw.table_pba_accesses = 0;
    init_valid_ctx(&ctx);
    ((struct boot_ext_rp1_pci *)(void *)s_rp1_topo_ext)->info.bus = 2u; /* BDF mismatch */
    aarch64_rp1_pcie_prepare(&ctx);
    assert_true(aarch64_rp1_irq_platform_get() == NULL);
    assert_eq(0u, g_hw.table_pba_accesses);

    init_valid_ctx(&ctx);
    ((struct boot_ext_rp1_pci *)(void *)s_rp1_topo_ext)->info.entries = 60u; /* entries mismatch */
    aarch64_rp1_pcie_prepare(&ctx);
    assert_true(aarch64_rp1_irq_platform_get() == NULL);
    assert_eq(0u, g_hw.table_pba_accesses);

    /* RAM overlap rejected */
    init_valid_ctx(&ctx);
    g_reject_ram_pa = UINT64_C(0x1f00100000);
    g_reject_ram_size = UINT64_C(0x200000);
    aarch64_rp1_pcie_prepare(&ctx);
    assert_true(aarch64_rp1_irq_platform_get() == NULL);
}


static uint32_t build_rp1_eth_fdt(struct fdt_buf *f,
                                  const char *root_compat,
                                  const char *eth_compat,
                                  size_t eth_compat_len,
                                  bool eth_disabled,
                                  bool duplicate_eth,
                                  bool bad_intr_parent,
                                  bool use_mdio_child,
                                  bool omit_phy_handle,
                                  bool use_fallback_mac,
                                  const uint8_t *mac_bytes,
                                  const char *phy_mode,
                                  uint32_t eth_off,
                                  uint32_t eth_sz)
{
    fdt_init(f);
    fdt_begin(f, "");
    fdt_prop(f, "compatible", root_compat, (uint32_t)strlen(root_compat) + 1U);
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 1U);

    fdt_begin(f, "axi");
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 2U);
    {
        uint32_t r[] = { 0x10U, 0x00000000U, 0x10U, 0x00000000U, 0U, 0x10000000U };
        fdt_prop_u32s(f, "ranges", r, 6U);
    }

    fdt_begin(f, "pcie@120000");
    fdt_prop(f, "compatible", "brcm,bcm2712-pcie", 18U);
    fdt_prop_u32(f, "#address-cells", 3U);
    fdt_prop_u32(f, "#size-cells", 2U);
    {
        uint32_t reg[] = { 0x10U, 0x00120000U, 0U, 0x9310U };
        fdt_prop_u32s(f, "reg", reg, 4U);
    }

    fdt_begin(f, "rp1");
    fdt_prop_u32(f, "phandle", 0x42U);
    fdt_prop_u32(f, "interrupt-parent", 0x42U);
    fdt_prop_u32(f, "#address-cells", 2U);
    fdt_prop_u32(f, "#size-cells", 2U);
    {
        uint32_t rng[] = {
            0x000000c0U, 0x40000000U,
            0x02000000U, 0x00000000U, 0x00000000U,
            0x00000000U, 0x00400000U
        };
        fdt_prop_u32s(f, "ranges", rng, 7U);
    }

    for (int inst = 0; inst < (duplicate_eth ? 2 : 1); inst++) {
        fdt_begin(f, inst == 0 ? "ethernet@100000" : "ethernet@104000");
        fdt_prop(f, "compatible", eth_compat, (uint32_t)eth_compat_len);
        if (eth_disabled && inst == 0)
            fdt_prop(f, "status", "disabled", 9U);
        else
            fdt_prop(f, "status", "okay", 5U);
        {
            uint32_t reg[] = { 0x000000c0U, 0x40000000U + eth_off + (uint32_t)(inst * 0x4000U),
                               0U, eth_sz };
            fdt_prop_u32s(f, "reg", reg, 4U);
        }
        if (bad_intr_parent)
            fdt_prop_u32(f, "interrupt-parent", 0x99U);
        {
            uint32_t intr[] = { 6U, 4U };
            fdt_prop_u32s(f, "interrupts", intr, 2U);
        }
        if (mac_bytes) {
            if (use_fallback_mac)
                fdt_prop(f, "mac-address", mac_bytes, 6U);
            else
                fdt_prop(f, "local-mac-address", mac_bytes, 6U);
        }
        if (phy_mode)
            fdt_prop(f, "phy-mode", phy_mode, (uint32_t)strlen(phy_mode) + 1U);
        if (!omit_phy_handle)
            fdt_prop_u32(f, "phy-handle", 0x77U);

        fdt_prop_u32(f, "#address-cells", 1U);
        fdt_prop_u32(f, "#size-cells", 0U);
        if (use_mdio_child) {
            fdt_begin(f, "mdio");
            fdt_prop_u32(f, "#address-cells", 1U);
            fdt_prop_u32(f, "#size-cells", 0U);
        }
        fdt_begin(f, "ethernet-phy@1");
        fdt_prop_u32(f, "phandle", 0x77U);
        fdt_prop_u32(f, "reg", 1U);
        fdt_end(f);
        if (use_mdio_child)
            fdt_end(f);

        fdt_end(f);
    }

    fdt_end(f); /* rp1 */
    fdt_end(f); /* pcie */
    fdt_end(f); /* axi */
    fdt_end(f); /* root */
    return fdt_finish(f);
}

static void test_dtb_rp1_eth_parsing(void)
{
    static struct fdt_buf f;
    struct aarch64_rp1_eth_desc desc;
    static const char rpi_compat[] = "raspberrypi,rp1-gem\0cdns,macb";
    static const char legacy_compat[] = "cdns,macb";
    const uint8_t good_mac[6] = { 0xd8, 0x3a, 0xdd, 0x11, 0x22, 0x33 };
    const uint8_t mcast_mac[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0x01 };

    /* 1. Standard RPi5 DTB */
    uint32_t len = build_rp1_eth_fdt(&f, "raspberrypi,5-model-b",
                                     rpi_compat, sizeof(rpi_compat),
                                     false, false, false, false, false, false,
                                     good_mac, "rgmii-id", 0x100000U, 0x4000U);
    assert_eq(0, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));
    assert_true(desc.valid);
    assert_eq(UINT64_C(0x1000120000), desc.rc_reg_base);
    assert_eq(UINT64_C(0x9310), desc.rc_reg_size);
    assert_eq(UINT64_C(0x100000), desc.eth_offset);
    assert_eq(UINT64_C(0x4000), desc.eth_size);
    assert_true(desc.irq_valid);
    assert_eq(6u, desc.irq_source);
    assert_eq(4u, desc.irq_flags);
    assert_true(desc.has_mac);
    assert_eq(0, memcmp(desc.mac, good_mac, 6));
    assert_eq(AARCH64_RP1_PHY_MODE_RGMII_ID, desc.phy_mode);
    assert_true(desc.has_phy_addr);
    assert_eq(1u, desc.phy_addr);

    /* 2. Legacy cdns,macb + mac-address fallback + default phy-mode + mdio child + no phy-handle */
    len = build_rp1_eth_fdt(&f, "raspberrypi,5-model-b",
                            legacy_compat, sizeof(legacy_compat),
                            false, false, false, true, true, true,
                            good_mac, NULL, 0x100000U, 0x4000U);
    assert_eq(0, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));
    assert_true(desc.valid);
    assert_true(desc.has_mac);
    assert_eq(AARCH64_RP1_PHY_MODE_RGMII_ID, desc.phy_mode);
    assert_true(desc.has_phy_addr);
    assert_eq(1u, desc.phy_addr);

    /* 3. Non-RPi5 root -> -ENODEV */
    len = build_rp1_eth_fdt(&f, "linux,dummy-virt",
                            rpi_compat, sizeof(rpi_compat),
                            false, false, false, false, false, false,
                            good_mac, "rgmii-id", 0x100000U, 0x4000U);
    assert_eq(-ENODEV, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));

    /* 4. Disabled -> -ENODEV */
    len = build_rp1_eth_fdt(&f, "raspberrypi,5-model-b",
                            rpi_compat, sizeof(rpi_compat),
                            true, false, false, false, false, false,
                            good_mac, "rgmii-id", 0x100000U, 0x4000U);
    assert_eq(-ENODEV, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));

    /* 5. Duplicate enabled eth -> -EINVAL */
    len = build_rp1_eth_fdt(&f, "raspberrypi,5-model-b",
                            rpi_compat, sizeof(rpi_compat),
                            false, true, false, false, false, false,
                            good_mac, "rgmii-id", 0x100000U, 0x4000U);
    assert_eq(-EINVAL, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));

    /* 6. Wrong interrupt-parent -> irq_valid=false; multicast MAC rejected -> has_mac=false */
    len = build_rp1_eth_fdt(&f, "raspberrypi,5-model-b",
                            rpi_compat, sizeof(rpi_compat),
                            false, false, true, false, false, false,
                            mcast_mac, "rgmii", 0x100000U, 0x4000U);
    assert_eq(0, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));
    assert_true(!desc.irq_valid);
    assert_true(!desc.has_mac);
    assert_eq(AARCH64_RP1_PHY_MODE_RGMII, desc.phy_mode);

    /* 7. Out-of-bounds reg (> 0x400000) -> -EINVAL */
    len = build_rp1_eth_fdt(&f, "raspberrypi,5-model-b",
                            rpi_compat, sizeof(rpi_compat),
                            false, false, false, false, false, false,
                            good_mac, "rgmii-id", 0x3FF000U, 0x4000U);
    assert_eq(-EINVAL, aarch64_dtb_parse_rp1_eth(f.blob, len, &desc));
}

struct mock_bar_rc {
    uint32_t bar0_lo;
    uint32_t bar1_off;
    uint32_t bar1_lo;
    uint32_t bar1_hi;
};

static uint32_t mock_bar_rc_read32(void *ctx, uint32_t off)
{
    const struct mock_bar_rc *m = (const struct mock_bar_rc *)ctx;
    switch (off) {
    case 0x4068U: return 0x30U; /* link up */
    case 0x0018U: return 0x00010100U; /* sec_bus = 1 */
    case 0x0020U: return 0x00F00000U; /* bridge [0x0, 0x00FFFFFF] */
    case 0x400cU: return 0x00000000U; /* out_pci_lo */
    case 0x4010U: return 0x00000000U; /* out_pci_hi */
    case 0x4070U: return 0x00F00000U; /* out_cpu_bl: [0x0, 0x00FFFFFF] */
    case 0x4080U: return 0x1FU;       /* out_cpu_bhi -> 0x1F_0000_0000 */
    case 0x4084U: return 0x1FU;       /* out_cpu_lhi -> 0x1F_00FF_FFFF */
    case 0x4034U: return 21U;         /* BAR2 size_enc=21 -> 64 GiB */
    case 0x4038U: return 0U;
    case 0x40acU: return 0x1U;        /* UBUS remap enabled, base 0 */
    case 0x40b0U: return 0U;
    case 0x8000U: return 0x00011de4U; /* RP1 VID/DID */
    case 0x8004U: return 0x0006U;     /* MEM + BME */
    case 0x8010U: return m->bar0_lo;
    default:
        if (off == 0x8000U + m->bar1_off)
            return m->bar1_lo;
        if (off == 0x8000U + m->bar1_off + 4U)
            return m->bar1_hi;
        return 0U;
    }
}

static uint32_t mock_bar_cfg_save(void *ctx, uint32_t bdf) { (void)ctx; return bdf; }
static void mock_bar_cfg_restore(void *ctx, uint32_t saved) { (void)ctx; (void)saved; }

static void test_pcie_decode_bar1_dma_bar0_widths(void)
{
    struct aarch64_rp1_pcie_resources res;
    struct mock_bar_rc m;
    struct aarch64_rp1_pcie_io io = {
        .ctx = &m,
        .rc_read32 = mock_bar_rc_read32,
        .cfg_save_select = mock_bar_cfg_save,
        .cfg_restore = mock_bar_cfg_restore,
    };

    /* BAR0 32-bit -> BAR1 at 0x14 */
    m = (struct mock_bar_rc){
        .bar0_lo = 0x00100000U, /* 32-bit mem BAR */
        .bar1_off = 0x14U,
        .bar1_lo = 0x00400000U, /* 32-bit mem BAR */
        .bar1_hi = 0U,
    };
    assert_eq(0, aarch64_rp1_pcie_decode_bar1_dma(&io, &res));
    assert_true(res.valid);
    assert_eq(UINT64_C(0x1F00400000), res.bar1_cpu_base);
    assert_eq(AARCH64_RP1_DMA_HARD_LIMIT, res.dma_limit_pa);

    /* BAR0 64-bit -> BAR1 at 0x18 */
    m = (struct mock_bar_rc){
        .bar0_lo = 0x00100004U, /* 64-bit mem BAR (type=2) */
        .bar1_off = 0x18U,
        .bar1_lo = 0x00400004U, /* 64-bit mem BAR */
        .bar1_hi = 0U,
    };
    assert_eq(0, aarch64_rp1_pcie_decode_bar1_dma(&io, &res));
    assert_true(res.valid);
    assert_eq(UINT64_C(0x1F00400000), res.bar1_cpu_base);

    /* Invalid BAR0 type (type=3 reserved) -> -EINVAL */
    m.bar0_lo = 0x00100006U;
    assert_eq(-EINVAL, aarch64_rp1_pcie_decode_bar1_dma(&io, &res));

    /* I/O BAR0 (bit 0 = 1) -> -EINVAL */
    m.bar0_lo = 0x00100001U;
    assert_eq(-EINVAL, aarch64_rp1_pcie_decode_bar1_dma(&io, &res));
}
/* ── Group setups ─────────────────────────────────────────────
 * Each setup selects its group's mock semantics and zeroes the
 * cross-group mutable state it does not re-establish itself at the top
 * of every case body (injection arms, fatal arms, tracking lists),
 * keeping the cases order-independent under --shuffle. */

static void topo_setup(void)
{
    xg_mode = XG_MODE_TOPO;
    g_mapped_count = 0;
    g_mmio_init_rc = 0;
    g_reject_ram_pa = 0;
    g_reject_ram_size = 0;
}

static void rp1x_setup(void)
{
    xg_mode = XG_MODE_RP1;
    rp1_reset_mock_counters();
    memset(s_rp1_pub_ctrls, 0, sizeof(s_rp1_pub_ctrls));
    s_rp1_pub_count = 0;
}

static void q8bx_setup(void)
{
    xg_mode = XG_MODE_Q8B;
    reset_test_state();
    /* kmalloc poison tracking is fed by every calloc-mode kmalloc in this
     * binary; q8b cases must start from an empty tracking list. */
    s_kfree_track_n = 0;
}

static void dma_setup(void)
{
    xg_mode = XG_MODE_DMA;
    init_mmio();
    s_usb_msc_probe_count = 0;
    s_inject_bot_runaway = false;
    s_bot_ctrl = NULL;
}

static void hiddesc_setup(void)
{
    xg_mode = XG_MODE_HIDDESC;
}

static void hidsvc_setup(void)
{
    xg_mode = XG_MODE_HIDSVC;
    hs_reset_test_globals();
}

static void intrin_setup(void)
{
    xg_mode = XG_MODE_INTRIN;
    memset(&s_mock, 0, sizeof(s_mock));
    s_db_total_writes = 0;
    memset(s_db_slot_dci_writes, 0, sizeof(s_db_slot_dci_writes));
    s_tracked_phys = 0;
    s_tracked_free_count = 0;
    s_force_high_alloc = false;
}

/* ── Case registration ────────────────────────────────────────
 * Section order matches the seven merged sources:
 *   rp1x_    = test_aarch64_rp1_xhci
 *   q8b      = test_q8b_xhci_attach
 *   dma      = test_xhci_dma
 *   hiddesc  = test_xhci_hid_desc
 *   hidsvc   = test_xhci_hid_service
 *   intrin   = test_xhci_intr_in
 *   topo     = test_aarch64_rp1_topology */

HOST_CASE(HOSTTEST_SUITE_ID, test_dtb_parse_valid_and_disabled, rp1x_setup, test_dtb_parse_valid_and_disabled, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_dtb_parse_xhci_irq_supply, rp1x_setup, test_dtb_parse_xhci_irq_supply, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_dtb_parse_rejects_bad_pci_cell_dup_and_wrong_rc, rp1x_setup, test_dtb_parse_rejects_bad_pci_cell_dup_and_wrong_rc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rp1_pcie_resources_wor_decode_and_exclusions, rp1x_setup, test_rp1_pcie_resources_wor_decode_and_exclusions, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rp1_pcie_resources_link_down_and_selector_restore_on_fail, rp1x_setup, test_rp1_pcie_resources_link_down_and_selector_restore_on_fail, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rp1_udm_no_prepared_and_two_controllers, rp1x_setup, test_rp1_udm_no_prepared_and_two_controllers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rp1_attach_rejects_short_declared_span, rp1x_setup, test_rp1_attach_rejects_short_declared_span, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_rp1_publish_failure_rollback, rp1x_setup, test_rp1_publish_failure_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_takeover_halt_required, q8bx_setup, q8b_takeover_halt_required, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_unpublished_host_dma_lifetime, q8bx_setup, q8b_unpublished_host_dma_lifetime, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_dwc3_separate_window_fallback_and_short_span, q8bx_setup, q8b_dwc3_separate_window_fallback_and_short_span, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_program_ring_prefail_rollback, q8bx_setup, q8b_program_ring_prefail_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_bot_poison_stops_storage, q8bx_setup, q8b_bot_poison_stops_storage, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_xhci_orders_msc, q8bx_setup, q8b_xhci_orders_msc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, q8b_udm_platform_binding_and_error_isolation, q8bx_setup, q8b_udm_platform_binding_and_error_isolation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_non_identity_bus_and_free_phys, dma_setup, test_non_identity_bus_and_free_phys, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_dma_bounds_and_mmio_spans, dma_setup, test_dma_bounds_and_mmio_spans, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_trace_sync_ordering, dma_setup, test_trace_sync_ordering, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_aarch64_pci_probe_safety, dma_setup, test_aarch64_pci_probe_safety, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_xhci_msc_boot_route_marks_matching_slot_only, dma_setup, test_xhci_msc_boot_route_marks_matching_slot_only, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_q8b_dma_backing_ranges, dma_setup, test_q8b_dma_backing_ranges, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_hid_scan_config, hiddesc_setup, test_hid_scan_config, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_mixed_msc_invalid_hid, hiddesc_setup, test_mixed_msc_invalid_hid, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_interrupt_context_payload, hiddesc_setup, test_interrupt_context_payload, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_bind_and_fail_closed, hidsvc_setup, test_bind_and_fail_closed, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_monitor_precedes_payload, hidsvc_setup, test_monitor_precedes_payload, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_transport_loss_and_teardown, hidsvc_setup, test_transport_loss_and_teardown, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_udm_group_rollback_parent_and_busy_pm, hidsvc_setup, test_udm_group_rollback_parent_and_busy_pm, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_hid_dynamic_reconnect_and_multilevel_hub, hidsvc_setup, test_hid_dynamic_reconnect_and_multilevel_hub, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_async_interrupt_interleavings, intrin_setup, test_async_interrupt_interleavings, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_interrupt_ownership, intrin_setup, test_interrupt_ownership, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_dtb_irq_topology_and_edges, topo_setup, test_dtb_irq_topology_and_edges, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_endpoint_and_prepare_boundaries, topo_setup, test_endpoint_and_prepare_boundaries, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_dtb_rp1_eth_parsing, topo_setup, test_dtb_rp1_eth_parsing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pcie_decode_bar1_dma_bar0_widths, topo_setup, test_pcie_decode_bar1_dma_bar0_widths, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

