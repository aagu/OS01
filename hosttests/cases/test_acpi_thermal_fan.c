/* @os01-test
 * id: test_acpi_thermal_fan
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: acpi-thermal-fan
 * scenarios: [drivers.acpi.thermal_fan]
 */

/*
 * Host unit test for OPI6P-M4 uACPI ThermalZone._TMP backend and ACPI Fan
 * driver (PNP0C0B v4 _FIF/_FPS/_FSL/_FST and v1 _ON/_OFF fallback):
 *   - Pure dK -> mC conversion & bounds checks
 *   - Synthetic DSDT with 3 ThermalZones (multi-zone max aggregation + fault
 *     isolation after ACPI_THERMAL_MAX_ZONE_ERRORS consecutive failures)
 *   - Pure ACPI Fan duty-to-control mapping (fine-grain stepping & _FPS table)
 *   - Synthetic DSDT with ACPI v4 Fan (_FIF/_FPS/_FSL/_FST), initial _FST read,
 *     IRQ-safe workqueue coalescing via acpi_wq_run_one(), and synchronous
 *     failsafe flush on acpi_fan_shutdown()
 *   - Synthetic DSDT with ACPI v1 Fan (_ON/_OFF fallback)
 */

#include "test_framework.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <acpi/acpi_fan.h>
#include <acpi/acpi_iova.h>
#include <acpi/acpi_thermal.h>
#include <acpi/acpi_wq.h>
#include <arch/thermal.h>
#include <driver/fan.h>
#include <fs/devfs.h>
#include <time/timer.h>
#include <uacpi/acpi.h>
#include <uacpi/kernel_api.h>
#include <uacpi/namespace.h>
#include <uacpi/status.h>
#include <uacpi/tables.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

/* ── Host stubs for clocksource, timer, devfs, log, arch_thermal ── */
uint64_t volatile jiffies = 1000;
static uint64_t s_now_ns = 10000000000ULL;
static int s_arch_thermal_ready_calls = 0;
static struct fan_device *s_registered_fan_dev = NULL;

uint64_t arch_clocksource_read_ns(void)
{
    return s_now_ns;
}

void init_timer(struct timer *timer, void (*func)(void *data), void *data,
                uint64_t expire_jiffies)
{
    memset(timer, 0, sizeof(*timer));
    timer->func = func;
    timer->data = data;
    timer->expire_jiffies = expire_jiffies;
}

void add_timer(struct timer *timer)
{
    timer->active = 1;
}

void timer_rearm_if_idle(timer_t *timer, uint64_t delay_ticks)
{
    timer->expire_jiffies = jiffies + delay_ticks;
    timer->active = 1;
}

void del_timer(struct timer *timer)
{
    timer->active = 0;
}

int devfs_register_chrdev(const char *name, void *private_data,
                          const struct devfs_ops *ops)
{
    (void)name;
    (void)ops;
    s_registered_fan_dev = (struct fan_device *)private_data;
    return 0;
}

void *devfs_get_private(struct vfs_node *node)
{
    (void)node;
    return s_registered_fan_dev;
}

int devfs_register_publisher(const char *name, int (*publish_fn)(void))
{
    (void)name;
    if (publish_fn)
        return publish_fn();
    return 0;
}

int g_log_level = 6;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

int arch_thermal_on_acpi_ready(void)
{
    s_arch_thermal_ready_calls++;
    return 0;
}

/* ── Lightweight host mock for ACPI_WQ_NOTIFY ── */
static acpi_work_item_t *s_wq_pending_item = NULL;
static uint32_t s_wq_schedule_calls = 0U;
static uint32_t s_wq_double_enqueue = 0U;

void acpi_wq_schedule(acpi_wq_channel_t ch, acpi_work_item_t *item,
                      acpi_work_fn_t fn, void *ctx)
{
    (void)ch;
    if (!item || !fn)
        return;
    if (item->queued) {
        s_wq_double_enqueue++;
        return;
    }
    item->fn = fn;
    item->ctx = ctx;
    item->queued = true;
    s_wq_pending_item = item;
    s_wq_schedule_calls++;
}

bool acpi_wq_run_one(acpi_wq_channel_t ch)
{
    (void)ch;
    acpi_work_item_t *item = s_wq_pending_item;
    if (!item)
        return false;
    s_wq_pending_item = NULL;
    item->queued = false;
    item->fn(item->ctx);
    return true;
}

static void host_wq_reset(void)
{
    s_wq_pending_item = NULL;
    s_wq_schedule_calls = 0U;
    s_wq_double_enqueue = 0U;
}

/* ── Synthetic ACPI table & AML builder ── */
static uint8_t s_mem[32768];
static uint64_t s_rsdp_phys;

static void fix_checksum(uint8_t *buf, size_t len, size_t csum_off)
{
    uint8_t sum = 0;
    buf[csum_off] = 0;
    for (size_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + buf[i]);
    buf[csum_off] = (uint8_t)(0u - sum);
}

static void write_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static void write_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof(v)); }

typedef struct {
    uint8_t data[2048];
    size_t  len;
} aml_buf_t;

static void aml_put(aml_buf_t *b, uint8_t v) { b->data[b->len++] = v; }
static void aml_put_bytes(aml_buf_t *b, const void *src, size_t n)
{
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void aml_put_int(aml_buf_t *b, uint32_t v)
{
    if (v == 0U) {
        aml_put(b, 0x00);
    } else if (v == 1U) {
        aml_put(b, 0x01);
    } else if (v <= 0xFFU) {
        aml_put(b, 0x0A);
        aml_put(b, (uint8_t)v);
    } else if (v <= 0xFFFFU) {
        aml_put(b, 0x0B);
        aml_put(b, (uint8_t)(v & 0xFFU));
        aml_put(b, (uint8_t)((v >> 8) & 0xFFU));
    } else {
        aml_put(b, 0x0C);
        aml_put(b, (uint8_t)(v & 0xFFU));
        aml_put(b, (uint8_t)((v >> 8) & 0xFFU));
        aml_put(b, (uint8_t)((v >> 16) & 0xFFU));
        aml_put(b, (uint8_t)((v >> 24) & 0xFFU));
    }
}

static void aml_put_string(aml_buf_t *b, const char *s)
{
    aml_put(b, 0x0D);
    aml_put_bytes(b, s, strlen(s) + 1U);
}

static void aml_emit_pkg(aml_buf_t *dst, uint8_t op, bool ext_op, const aml_buf_t *body)
{
    if (ext_op)
        aml_put(dst, 0x5B);
    aml_put(dst, op);

    size_t total1 = body->len + 1U;
    if (total1 < 64U) {
        aml_put(dst, (uint8_t)total1);
    } else {
        size_t total2 = body->len + 2U;
        aml_put(dst, (uint8_t)(0x40U | (total2 & 0x0FU)));
        aml_put(dst, (uint8_t)((total2 >> 4) & 0xFFU));
    }
    aml_put_bytes(dst, body->data, body->len);
}

static void aml_emit_name_int(aml_buf_t *dst, const char name[4], uint32_t val)
{
    aml_put(dst, 0x08);
    aml_put_bytes(dst, name, 4U);
    aml_put_int(dst, val);
}

static void aml_emit_name_str(aml_buf_t *dst, const char name[4], const char *val)
{
    aml_put(dst, 0x08);
    aml_put_bytes(dst, name, 4U);
    aml_put_string(dst, val);
}

static void aml_emit_thermal_zone(aml_buf_t *dst, const char name[4], uint32_t tmp_dk)
{
    aml_buf_t body = { .len = 0 };
    aml_put_bytes(&body, name, 4U);
    aml_emit_name_int(&body, "_TMP", tmp_dk);
    aml_emit_pkg(dst, 0x85, true, &body); /* ThermalZoneOp */
}

static void aml_emit_fps_entry(aml_buf_t *dst, uint32_t ctrl)
{
    aml_buf_t sub = { .len = 0 };
    aml_put(&sub, 5); /* 5 elements: Control, TripPoint, Speed, Noise, Power */
    aml_put_int(&sub, ctrl);
    aml_put_int(&sub, 0xFFFFFFFFU);
    aml_put_int(&sub, ctrl * 30U);
    aml_put_int(&sub, 200U);
    aml_put_int(&sub, 1000U);
    aml_emit_pkg(dst, 0x12, false, &sub);
}

static void build_acpi_tables_from_aml(const aml_buf_t *aml)
{
    memset(s_mem, 0, sizeof(s_mem));
    uint64_t base_pa = (uint64_t)(uintptr_t)s_mem;
    const size_t rsdp_off = 0;
    const size_t xsdt_off = 64;
    const size_t fadt_off = 256;
    const size_t dsdt_off = 640;
    s_rsdp_phys = base_pa + rsdp_off;

    uint8_t *dsdt = s_mem + dsdt_off;
    uint32_t dsdt_len = (uint32_t)(36U + aml->len);
    memcpy(dsdt + 0, "DSDT", 4);
    write_u32(dsdt + 4, dsdt_len);
    dsdt[8] = 2u;
    memcpy(dsdt + 10, "OS01  ", 6);
    memcpy(dsdt + 16, "TESTDSDT", 8);
    memcpy(dsdt + 36, aml->data, aml->len);
    fix_checksum(dsdt, dsdt_len, 9u);

    uint8_t *fadt = s_mem + fadt_off;
    memcpy(fadt + 0, "FACP", 4);
    write_u32(fadt + 4, 276u);
    fadt[8] = 6u;
    memcpy(fadt + 10, "OS01  ", 6);
    memcpy(fadt + 16, "TESTFADT", 8);
    write_u32(fadt + 112, (1u << 20)); /* HW_REDUCED_ACPI */
    write_u64(fadt + 140, base_pa + dsdt_off);
    fix_checksum(fadt, 276u, 9u);

    uint8_t *xsdt = s_mem + xsdt_off;
    memcpy(xsdt + 0, "XSDT", 4);
    write_u32(xsdt + 4, 44u);
    xsdt[8] = 1u;
    memcpy(xsdt + 10, "OS01  ", 6);
    memcpy(xsdt + 16, "TESTXSDT", 8);
    write_u64(xsdt + 36, base_pa + fadt_off);
    fix_checksum(xsdt, 44u, 9u);

    uint8_t *rsdp = s_mem + rsdp_off;
    memcpy(rsdp + 0, "RSD PTR ", 8);
    memcpy(rsdp + 9, "OS01  ", 6);
    rsdp[15] = 2u;
    write_u32(rsdp + 20, 36u);
    write_u64(rsdp + 24, base_pa + xsdt_off);
    fix_checksum(rsdp, 20u, 8u);
    fix_checksum(rsdp, 36u, 32u);
}

static bool init_uacpi_with_aml(const aml_buf_t *aml)
{
    build_acpi_tables_from_aml(aml);
    if (uacpi_initialize(0) != UACPI_STATUS_OK)
        return false;
    if (uacpi_namespace_load() != UACPI_STATUS_OK)
        return false;
    if (uacpi_namespace_initialize() != UACPI_STATUS_OK)
        return false;
    return true;
}

static void teardown_uacpi(void)
{
    acpi_fan_reset_for_test();
    acpi_thermal_reset_for_test();
    host_wq_reset();
    s_registered_fan_dev = NULL;
    uacpi_state_reset();
}

/* ── Self-contained host OSL for full-mode uACPI 7.0.0 ── */
uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out_rsdp_address)
{
    if (!out_rsdp_address)
        return UACPI_STATUS_INVALID_ARGUMENT;
    *out_rsdp_address = (uacpi_phys_addr)s_rsdp_phys;
    return UACPI_STATUS_OK;
}

void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    uint64_t base = 0;
    size_t off = 0, pages = 0;
    if (!acpi_iova_align_range((uint64_t)addr, (size_t)len, &base, &off, &pages))
        return UACPI_MAP_FAILED;
    return (void *)(uintptr_t)addr;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len) { (void)addr; (void)len; }
void uacpi_kernel_log(uacpi_log_level level, const uacpi_char *msg) { (void)level; (void)msg; }

void *uacpi_kernel_alloc(uacpi_size size) { return malloc(size ? size : 1); }
void *uacpi_kernel_alloc_zeroed(uacpi_size size) { return calloc(1, size ? size : 1); }
void  uacpi_kernel_free(void *mem) { free(mem); }

uacpi_u64 uacpi_kernel_get_nanoseconds_since_boot(void) { return s_now_ns; }
void uacpi_kernel_stall(uacpi_u8 usec) { (void)usec; }
void uacpi_kernel_sleep(uacpi_u64 msec) { (void)msec; }

uacpi_handle uacpi_kernel_create_semaphore(uacpi_u32 initial_units)
{
    uint64_t *c = malloc(sizeof(uint64_t));
    if (c)
        *c = initial_units;
    return c;
}
void uacpi_kernel_free_semaphore(uacpi_handle h) { free(h); }
uacpi_status uacpi_kernel_wait_for_semaphore(uacpi_handle h, uacpi_u16 to)
{
    (void)to;
    uint64_t *c = (uint64_t *)h;
    if (!c || *c == 0)
        return UACPI_STATUS_TIMEOUT;
    (*c)--;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_signal_semaphore(uacpi_handle h)
{
    if (h)
        (*(uint64_t *)h)++;
}

uacpi_cpu_flags uacpi_kernel_disable_interrupts(void) { return 0; }
void uacpi_kernel_restore_interrupts(uacpi_cpu_flags f) { (void)f; }

uacpi_handle uacpi_kernel_create_spinlock(void) { return malloc(sizeof(int)); }
void uacpi_kernel_free_spinlock(uacpi_handle h) { free(h); }
uacpi_cpu_flags uacpi_kernel_lock_spinlock(uacpi_handle h) { (void)h; return 0; }
void uacpi_kernel_unlock_spinlock(uacpi_handle h, uacpi_cpu_flags f) { (void)h; (void)f; }

uacpi_thread_id uacpi_kernel_get_thread_id(void) { return (uacpi_thread_id)(uintptr_t)1; }

uacpi_status uacpi_kernel_pci_device_open(uacpi_pci_address a, uacpi_handle *out)
{
    (void)a;
    *out = (uacpi_handle)(uintptr_t)1;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_pci_device_close(uacpi_handle h) { (void)h; }
uacpi_status uacpi_kernel_pci_read8(uacpi_handle h, uacpi_size o, uacpi_u8 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_pci_read16(uacpi_handle h, uacpi_size o, uacpi_u16 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_pci_read32(uacpi_handle h, uacpi_size o, uacpi_u32 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_pci_write8(uacpi_handle h, uacpi_size o, uacpi_u8 v) { (void)h; (void)o; (void)v; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_pci_write16(uacpi_handle h, uacpi_size o, uacpi_u16 v) { (void)h; (void)o; (void)v; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_pci_write32(uacpi_handle h, uacpi_size o, uacpi_u32 v) { (void)h; (void)o; (void)v; return UACPI_STATUS_OK; }

uacpi_status uacpi_kernel_io_map(uacpi_io_addr base, uacpi_size len, uacpi_handle *out)
{
    (void)len;
    *out = (uacpi_handle)(uintptr_t)base;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_io_unmap(uacpi_handle h) { (void)h; }
uacpi_status uacpi_kernel_io_read8(uacpi_handle h, uacpi_size o, uacpi_u8 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_read16(uacpi_handle h, uacpi_size o, uacpi_u16 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_read32(uacpi_handle h, uacpi_size o, uacpi_u32 *v) { (void)h; (void)o; *v = 0; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write8(uacpi_handle h, uacpi_size o, uacpi_u8 v) { (void)h; (void)o; (void)v; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write16(uacpi_handle h, uacpi_size o, uacpi_u16 v) { (void)h; (void)o; (void)v; return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write32(uacpi_handle h, uacpi_size o, uacpi_u32 v) { (void)h; (void)o; (void)v; return UACPI_STATUS_OK; }

uacpi_status uacpi_kernel_install_interrupt_handler(
    uacpi_u32 irq, uacpi_interrupt_handler h, uacpi_handle ctx, uacpi_handle *out)
{
    (void)irq; (void)h; (void)ctx;
    *out = (uacpi_handle)(uintptr_t)1;
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_uninstall_interrupt_handler(uacpi_interrupt_handler h, uacpi_handle ctx)
{
    (void)h; (void)ctx;
    return UACPI_STATUS_OK;
}

uacpi_handle uacpi_kernel_create_work_item(void) { return malloc(sizeof(int)); }
void uacpi_kernel_free_work_item(uacpi_handle h) { free(h); }
void uacpi_kernel_schedule_work(uacpi_work_type t, uacpi_handle w, uacpi_work_handler h, uacpi_handle ctx)
{
    (void)t; (void)w;
    if (h)
        h(ctx);
}
uacpi_status uacpi_kernel_wait_for_work_completion(void) { return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_handle_firmware_request(uacpi_firmware_request *req) { (void)req; return UACPI_STATUS_OK; }

/* ── Test Cases ── */

static void test_dk_to_mc_conversion(void)
{
    int32_t mc = 0;

    assert_eq(acpi_thermal_dk_to_mc(2732ULL, NULL), -EINVAL);
    assert_eq(acpi_thermal_dk_to_mc(0ULL, &mc), -ERANGE);
    assert_eq(acpi_thermal_dk_to_mc(2231ULL, &mc), -ERANGE);
    assert_eq(acpi_thermal_dk_to_mc(4233ULL, &mc), -ERANGE);
    assert_eq(acpi_thermal_dk_to_mc(0xFFFFFFFFULL, &mc), -ERANGE);

    assert_eq(acpi_thermal_dk_to_mc(2232ULL, &mc), 0);
    assert_eq(mc, -50000);

    assert_eq(acpi_thermal_dk_to_mc(2732ULL, &mc), 0);
    assert_eq(mc, 0);

    assert_eq(acpi_thermal_dk_to_mc(3202ULL, &mc), 0);
    assert_eq(mc, 47000);

    assert_eq(acpi_thermal_dk_to_mc(4232ULL, &mc), 0);
    assert_eq(mc, 150000);

    assert_eq(acpi_thermal_read_max_mc(NULL), -EINVAL);
}

static void test_acpi_thermal_multi_zone_and_fault_isolation(void)
{
    aml_buf_t aml = { .len = 0 };
    /* 3 ThermalZones: TZB0=45.0 C (3182 dK), TZB1=62.0 C (3352 dK), TZBD=0 (invalid) */
    aml_emit_thermal_zone(&aml, "TZB0", 3182U);
    aml_emit_thermal_zone(&aml, "TZB1", 3352U);
    aml_emit_thermal_zone(&aml, "TZBD", 0U);

    s_arch_thermal_ready_calls = 0;
    assert_true(init_uacpi_with_aml(&aml));

    assert_eq(acpi_thermal_probe(), 0);
    assert_true(acpi_thermal_available());
    assert_eq(acpi_thermal_zone_count(), 3U);
    assert_eq(s_arch_thermal_ready_calls, 1);

    /* Read 6 times: TZBD will hit 5 consecutive errors and isolate, while
     * healthy zones keep returning max = 62000 mC. */
    for (int i = 0; i < 6; ++i) {
        int32_t max_mc = 0;
        assert_eq(acpi_thermal_read_max_mc(&max_mc), 0);
        assert_eq(max_mc, 62000);
    }

    teardown_uacpi();
}

static void test_fan_duty_mapping(void)
{
    const uint32_t fps[] = { 0U, 25U, 50U, 75U, 100U };

    /* Fine-grain stepping */
    assert_eq(acpi_fan_map_duty_to_control(37U, true, 0U, fps, 5U), 37U);
    assert_eq(acpi_fan_map_duty_to_control(37U, true, 1U, fps, 5U), 37U);
    assert_eq(acpi_fan_map_duty_to_control(0U,  true, 5U, fps, 5U), 0U);
    assert_eq(acpi_fan_map_duty_to_control(37U, true, 5U, fps, 5U), 40U);
    assert_eq(acpi_fan_map_duty_to_control(98U, true, 5U, fps, 5U), 100U);
    assert_eq(acpi_fan_map_duty_to_control(150U, true, 5U, fps, 5U), 100U);

    /* Discrete _FPS lookup */
    assert_eq(acpi_fan_map_duty_to_control(0U,  false, 0U, fps, 5U), 0U);
    assert_eq(acpi_fan_map_duty_to_control(1U,  false, 0U, fps, 5U), 25U);
    assert_eq(acpi_fan_map_duty_to_control(25U, false, 0U, fps, 5U), 25U);
    assert_eq(acpi_fan_map_duty_to_control(40U, false, 0U, fps, 5U), 50U);
    assert_eq(acpi_fan_map_duty_to_control(76U, false, 0U, fps, 5U), 100U);

    /* Fallback without _FPS or fine-grain */
    assert_eq(acpi_fan_map_duty_to_control(63U, false, 0U, NULL, 0U), 63U);
    assert_eq(acpi_fan_map_duty_to_control(120U, false, 0U, NULL, 0U), 100U);
}

static void test_acpi_fan_v4_fsl_and_coalescing(void)
{
    /*
     * Device (FAN0) {
     *   Name (_HID, "PNP0C0B")
     *   Name (FLVL, 40)
     *   Name (_FIF, Package(4) { 0, 0, 5, 0 }) // fine_grain=0, step=5
     *   Name (_FPS, Package(5) { 0, {0,...}, {30,...}, {60,...}, {100,...} })
     *   Name (_FST, Package(3) { 0, 40, 1200 })
     *   Method (_FSL, 1) { Store (Arg0, FLVL) }
     * }
     */
    aml_buf_t dev = { .len = 0 };
    aml_put_bytes(&dev, "FAN0", 4U);
    aml_emit_name_str(&dev, "_HID", "PNP0C0B");
    aml_emit_name_int(&dev, "FLVL", 40U);

    /* _FIF */
    aml_buf_t fif = { .len = 0 };
    aml_put(&fif, 4);
    aml_put_int(&fif, 0U); /* Revision */
    aml_put_int(&fif, 0U); /* FineGrainControl = 0 (use _FPS) */
    aml_put_int(&fif, 5U); /* StepSize */
    aml_put_int(&fif, 0U); /* LowSpeedNotification */
    aml_put(&dev, 0x08);
    aml_put_bytes(&dev, "_FIF", 4U);
    aml_emit_pkg(&dev, 0x12, false, &fif);

    /* _FPS */
    aml_buf_t fps = { .len = 0 };
    aml_put(&fps, 5);
    aml_put_int(&fps, 0U); /* Revision */
    aml_emit_fps_entry(&fps, 0U);
    aml_emit_fps_entry(&fps, 30U);
    aml_emit_fps_entry(&fps, 60U);
    aml_emit_fps_entry(&fps, 100U);
    aml_put(&dev, 0x08);
    aml_put_bytes(&dev, "_FPS", 4U);
    aml_emit_pkg(&dev, 0x12, false, &fps);

    /* _FST */
    aml_buf_t fst = { .len = 0 };
    aml_put(&fst, 3);
    aml_put_int(&fst, 0U);    /* Revision */
    aml_put_int(&fst, 40U);   /* Control = 40 */
    aml_put_int(&fst, 1200U); /* Speed */
    aml_put(&dev, 0x08);
    aml_put_bytes(&dev, "_FST", 4U);
    aml_emit_pkg(&dev, 0x12, false, &fst);

    /* Method (_FSL, 1) { Store (Arg0, FLVL) } */
    aml_buf_t fsl = { .len = 0 };
    aml_put_bytes(&fsl, "_FSL", 4U);
    aml_put(&fsl, 0x01); /* 1 arg */
    aml_put(&fsl, 0x70); /* StoreOp */
    aml_put(&fsl, 0x68); /* Arg0Op */
    aml_put_bytes(&fsl, "FLVL", 4U);
    aml_emit_pkg(&dev, 0x14, false, &fsl);

    aml_buf_t aml = { .len = 0 };
    aml_emit_pkg(&aml, 0x82, true, &dev); /* DeviceOp */

    host_wq_reset();
    assert_true(init_uacpi_with_aml(&aml));
    assert_eq(acpi_fan_probe(), 0);
    fan_devfs_register_all();
    assert_true(acpi_fan_available());
    assert_eq(acpi_fan_mode(), ACPI_FAN_MODE_FSL);
    assert_true(s_registered_fan_dev != NULL);

    /* Initial _FST control value (40%) is reflected in /dev/fan0 status. */
    char status_buf[256];
    int r = fan_test_devfs_read(s_registered_fan_dev, 0, sizeof(status_buf) - 1U, status_buf);
    assert_true(r > 0);
    status_buf[r] = '\0';
    assert_true(strstr(status_buf, "Driver:\tacpi-fan") != NULL);
    assert_true(strstr(status_buf, "DutyPct:\t40") != NULL);

    /* Rapid writes before worker drains must coalesce into 1 queued work item
     * with zero double-enqueue, converging to final duty 55 -> _FPS 60. */
    const char *w1 = "duty 20\n";
    const char *w2 = "duty 55\n";
    assert_eq(fan_test_devfs_write(s_registered_fan_dev, w1, strlen(w1)), (int)strlen(w1));
    assert_eq(fan_test_devfs_write(s_registered_fan_dev, w2, strlen(w2)), (int)strlen(w2));
    assert_eq(s_wq_schedule_calls, 1U);
    assert_eq(s_wq_double_enqueue, 0U);

    assert_true(acpi_wq_run_one(ACPI_WQ_NOTIFY));
    assert_false(acpi_wq_run_one(ACPI_WQ_NOTIFY));

    uacpi_u64 flvl = 0;
    assert_eq(uacpi_eval_simple_integer(UACPI_NULL, "\\FAN0.FLVL", &flvl), UACPI_STATUS_OK);
    assert_eq(flvl, 60ULL);

    /* Shutdown must set failsafe 100% and drain synchronously. */
    acpi_fan_shutdown();
    assert_eq(uacpi_eval_simple_integer(UACPI_NULL, "\\FAN0.FLVL", &flvl), UACPI_STATUS_OK);
    assert_eq(flvl, 100ULL);
    assert_eq(s_wq_double_enqueue, 0U);

    teardown_uacpi();
}

static void test_acpi_fan_v1_onoff_fallback(void)
{
    /*
     * Device (FAN1) {
     *   Name (_HID, "PNP0C0B")
     *   Name (FSTA, 0)
     *   Method (_ON, 0)  { Store (One, FSTA) }
     *   Method (_OFF, 0) { Store (Zero, FSTA) }
     * }
     */
    aml_buf_t dev = { .len = 0 };
    aml_put_bytes(&dev, "FAN1", 4U);
    aml_emit_name_str(&dev, "_HID", "PNP0C0B");
    aml_emit_name_int(&dev, "FSTA", 0U);

    aml_buf_t on_m = { .len = 0 };
    aml_put_bytes(&on_m, "_ON_", 4U);
    aml_put(&on_m, 0x00);
    aml_put(&on_m, 0x70); /* StoreOp */
    aml_put(&on_m, 0x01); /* OneOp */
    aml_put_bytes(&on_m, "FSTA", 4U);
    aml_emit_pkg(&dev, 0x14, false, &on_m);

    aml_buf_t off_m = { .len = 0 };
    aml_put_bytes(&off_m, "_OFF", 4U);
    aml_put(&off_m, 0x00);
    aml_put(&off_m, 0x70); /* StoreOp */
    aml_put(&off_m, 0x00); /* ZeroOp */
    aml_put_bytes(&off_m, "FSTA", 4U);
    aml_emit_pkg(&dev, 0x14, false, &off_m);

    aml_buf_t aml = { .len = 0 };
    aml_emit_pkg(&aml, 0x82, true, &dev);

    host_wq_reset();
    assert_true(init_uacpi_with_aml(&aml));
    assert_eq(acpi_fan_probe(), 0);
    fan_devfs_register_all();
    assert_true(acpi_fan_available());
    assert_eq(acpi_fan_mode(), ACPI_FAN_MODE_ONOFF);

    const char *w_on = "duty 50\n";
    assert_eq(fan_test_devfs_write(s_registered_fan_dev, w_on, strlen(w_on)), (int)strlen(w_on));
    assert_true(acpi_wq_run_one(ACPI_WQ_NOTIFY));
    uacpi_u64 fsta = 0;
    assert_eq(uacpi_eval_simple_integer(UACPI_NULL, "\\FAN1.FSTA", &fsta), UACPI_STATUS_OK);
    assert_eq(fsta, 1ULL);

    const char *w_off = "duty 0\n";
    assert_eq(fan_test_devfs_write(s_registered_fan_dev, w_off, strlen(w_off)), (int)strlen(w_off));
    assert_true(acpi_wq_run_one(ACPI_WQ_NOTIFY));
    assert_eq(uacpi_eval_simple_integer(UACPI_NULL, "\\FAN1.FSTA", &fsta), UACPI_STATUS_OK);
    assert_eq(fsta, 0ULL);

    teardown_uacpi();
}

HOST_CASE(acpi_thermal_fan, test_dk_to_mc_conversion, NULL, test_dk_to_mc_conversion, NULL);
HOST_CASE(acpi_thermal_fan, test_acpi_thermal_multi_zone_and_fault_isolation, NULL, test_acpi_thermal_multi_zone_and_fault_isolation, NULL);
HOST_CASE(acpi_thermal_fan, test_fan_duty_mapping, NULL, test_fan_duty_mapping, NULL);
HOST_CASE(acpi_thermal_fan, test_acpi_fan_v4_fsl_and_coalescing, NULL, test_acpi_fan_v4_fsl_and_coalescing, NULL);
HOST_CASE(acpi_thermal_fan, test_acpi_fan_v1_onoff_fallback, NULL, test_acpi_fan_v1_onoff_fallback, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
