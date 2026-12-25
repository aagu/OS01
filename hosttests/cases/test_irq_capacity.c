/* @os01-test
 * id: test_irq_capacity
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: irq-capacity
 * scenarios: [intr.intr.irq_capacity]
 */
#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <setjmp.h>
#include <intr/interrupt.h>
#include <arch/x86_64/apic.h>
#include <arch/irq.h>
#include <arch/x86_64/irq_route.h>
#include <arch/pci_msi.h>
#include <bus/pci/pci.h>
extern void x86_msi_reset_for_test(void);
extern void x86_msi_set_apic_override_for_test(int ready, uint8_t bsp_id);
#include <subsys/subsys.h>
#include <arch/x86_64/gate.h>

uint64_t *kernel_map = NULL;
void x86_vmm_map_2m(uint64_t *pgdir, uintptr_t physical_address, uintptr_t virtual_address, uint64_t flags)
{
    (void)pgdir; (void)physical_address; (void)virtual_address; (void)flags;
}
void lapic_configure_nmi(void) {}
void x86_irq_entry(pt_regs_t *regs, uint64_t hwirq) { (void)regs; (void)hwirq; }
void x86_intr_restore_only(void) {}
struct gate_struct IDT_Table[256];

/* Track host memory allocations to verify bounded descriptors and leak-free rollbacks */
static size_t g_kmalloc_live_bytes = 0;
static int g_kmalloc_fail_countdown = -1;

void *kmalloc(size_t size)
{
    if (g_kmalloc_fail_countdown == 0) {
        return NULL;
    }
    if (g_kmalloc_fail_countdown > 0) {
        g_kmalloc_fail_countdown--;
    }
    size_t *p = malloc(size + sizeof(size_t));
    if (!p) return NULL;
    *p = size;
    g_kmalloc_live_bytes += size;
    return (void *)(p + 1);
}

void kfree(void *ptr)
{
    if (!ptr) return;
    size_t *p = ((size_t *)ptr) - 1;
    g_kmalloc_live_bytes -= *p;
    free(p);
}

/* Tracking controller hooks */
static int g_ctrl_install_calls = 0;
static int g_ctrl_uninstall_calls = 0;
static int g_ctrl_enable_calls = 0;
static int g_ctrl_disable_calls = 0;
static uint64_t g_last_vector = 0;
static uint64_t g_mock_install_ret = 0;
static int g_pin_accessed[256];

static void track_pin(uint64_t vector)
{
    uint32_t gsi = UINT32_MAX;
    if (x86_irq_route_lookup(vector, &gsi)) {
        if (gsi < 256) g_pin_accessed[gsi]++;
    } else if (vector >= 0x20 && vector < 0x20 + 256) {
        g_pin_accessed[vector - 0x20]++;
    }
}

static uint64_t mock_install(uint64_t irq, void *arg) {
    g_ctrl_install_calls++;
    g_last_vector = irq;
    track_pin(irq);
    return g_mock_install_ret;
}
static void mock_uninstall(uint64_t irq) {
    g_ctrl_uninstall_calls++;
    g_last_vector = irq;
    track_pin(irq);
}
static void mock_enable(uint64_t irq) {
    g_ctrl_enable_calls++;
    g_last_vector = irq;
    track_pin(irq);
}
static void mock_disable(uint64_t irq) {
    g_ctrl_disable_calls++;
    g_last_vector = irq;
    track_pin(irq);
}
static void mock_ack(uint64_t irq) {
    g_last_vector = irq;
}

static hw_int_controller_t s_mock_controller = {
    .install = mock_install,
    .uninstall = mock_uninstall,
    .enable = mock_enable,
    .disable = mock_disable,
    .ack = mock_ack,
};

static bool g_select_controller_avail = true;
hw_int_controller_t *arch_irq_select_controller(uint32_t gsi)
{
    (void)gsi;
    if (!g_select_controller_avail) return NULL;
    return &s_mock_controller;
}

static int g_route_prep_fail = 0;
int arch_irq_route_prepare(uint32_t gsi, uint64_t *vector)
{
    if (g_route_prep_fail)
        return -EINVAL;
    int rc = x86_irq_route_prepare(gsi, vector);
    if (rc != -ENOSYS)
        return rc;
    if (vector)
        *vector = 0x20 + gsi;
    return 0;
}

uint64_t arch_irq_gsi_to_vector(uint32_t gsi)
{
    const struct x86_irq_route *r = x86_irq_route_find_by_gsi(gsi);
    if (r && r->allocated)
        return r->vector;
    return 0x20 + gsi;
}

uint32_t arch_irq_vector_to_gsi(uint64_t vector)
{
    uint32_t gsi = UINT32_MAX;
    if (x86_irq_route_lookup(vector, &gsi))
        return gsi;
    return (uint32_t)(vector - 0x20);
}

static uint8_t s_mock_iso_source = 0;
static uint32_t s_mock_iso_gsi = 0;
static bool s_mock_iso_active = false;

uint32_t arch_irq_isa_to_gsi(uint8_t source)
{
    if (s_mock_iso_active && source == s_mock_iso_source)
        return s_mock_iso_gsi;
    return (uint32_t)source;
}

void arch_irq_install(void) {}
void softirq_init(void) {}

apic_info_t apic_info;
uint64_t arch_boot_rsdp = 0;
uint8_t irq_trigger_for_gsi(uint32_t gsi) { (void)gsi; return ISO_TRIGGER_EDGE; }

int g_log_level = 0;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

int acpi_parse(uint64_t rsdp) { (void)rsdp; return 1; }
int ioapic_init(void) { return 1; }
void arch_outb(uint16_t port, uint8_t val) { (void)port; (void)val; }

static void dummy_handler(uint64_t nr, uint64_t parameter, pt_regs_t *regs)
{
    (void)nr;
    (void)parameter;
    (void)regs;
}

static void reset_test_state(void)
{
    g_kmalloc_fail_countdown = -1;
    g_ctrl_install_calls = 0;
    g_ctrl_uninstall_calls = 0;
    g_ctrl_enable_calls = 0;
    g_ctrl_disable_calls = 0;
    g_last_vector = 0;
    g_mock_install_ret = 0;
    g_select_controller_avail = true;
    g_route_prep_fail = 0;
    s_mock_iso_active = false;
    memset(g_pin_accessed, 0, sizeof(g_pin_accessed));
    x86_irq_routes_reset();
    x86_fixed_msix_reset();
}

/* 1. Sparse ranges are bounded in memory and queryable */
TEST_FUNC(sparse_ranges_are_bounded)
{
    reset_test_state();

    struct irq_gsi_range ranges[] = {
        { .base = 0, .count = 24 },
        { .base = 32, .count = 24 },
        { .base = 0xffff0000, .count = 4 }
    };

    size_t live_before = g_kmalloc_live_bytes;
    int rc = irq_registry_init_ranges(ranges, 3);
    assert_eq(0, rc);

    /* 40 is in [32, 56) -> must be valid */
    irq_desc_t *d40 = irq_desc_for_gsi(40);
    assert_not_null(d40);

    /* 0xffff0001 is in [0xffff0000, 0xffff0004) -> must be valid */
    irq_desc_t *d_high = irq_desc_for_gsi(0xffff0001);
    assert_not_null(d_high);

    /* 24 is NOT in [0, 24) nor [32, 56) -> NULL */
    assert_null(irq_desc_for_gsi(24));

    /* 31 is NOT in any range -> NULL */
    assert_null(irq_desc_for_gsi(31));

    /* Total desc count across ranges = 24 + 24 + 4 = 52.
     * Check that descriptor allocation bytes is bounded to ~52 descriptors,
     * not sparse gigabytes. */
    size_t allocated_delta = g_kmalloc_live_bytes - live_before;
    size_t min_expected = 52 * sizeof(irq_desc_t);
    assert_true(allocated_delta >= min_expected);
    /* Definitely nowhere near megabytes/gigabytes */
    assert_true(allocated_delta < min_expected + 4096);
}

/* 2. Range validation rejections: overlap, endpoint overflow, count=0 */
TEST_FUNC(range_validation_rejections)
{
    reset_test_state();

    /* Establish a baseline valid range [0, 16) */
    struct irq_gsi_range base_range = { .base = 0, .count = 16 };
    assert_eq(0, irq_registry_init_ranges(&base_range, 1));
    assert_not_null(irq_desc_for_gsi(10));
    assert_null(irq_desc_for_gsi(20));

    /* Overlapping ranges: {0, 24} and {16, 24} overlap at 16..23 */
    struct irq_gsi_range overlap[] = {
        { .base = 0, .count = 24 },
        { .base = 16, .count = 24 }
    };
    assert_eq(-EINVAL, irq_registry_init_ranges(overlap, 2));
    /* Old registry [0, 16) must be preserved */
    assert_not_null(irq_desc_for_gsi(10));
    assert_null(irq_desc_for_gsi(20));

    /* Endpoint overflow: UINT32_MAX + 1 */
    struct irq_gsi_range overflow[] = {
        { .base = 0xfffffffe, .count = 4 } /* 0xfffffffe + 4 exceeds UINT32_MAX + 1 */
    };
    assert_eq(-EINVAL, irq_registry_init_ranges(overflow, 1));
    assert_not_null(irq_desc_for_gsi(10));

    /* Range count == 0 */
    assert_eq(-EINVAL, irq_registry_init_ranges(overflow, 0));
    assert_eq(-EINVAL, irq_registry_init_ranges(NULL, 1));

    /* Individual count == 0 */
    struct irq_gsi_range zero_count[] = {
        { .base = 100, .count = 0 }
    };
    assert_eq(-EINVAL, irq_registry_init_ranges(zero_count, 1));
    assert_not_null(irq_desc_for_gsi(10));
}

/* 3. Kmalloc failure during init: rollback without leak, old registry preserved */
TEST_FUNC(kmalloc_failure_preserves_old_registry)
{
    reset_test_state();

    /* Establish baseline valid range [0, 16) */
    struct irq_gsi_range base_range = { .base = 0, .count = 16 };
    assert_eq(0, irq_registry_init_ranges(&base_range, 1));

    size_t live_before = g_kmalloc_live_bytes;
    int enable_before = g_ctrl_enable_calls;

    /* New multi-range allocation attempt */
    struct irq_gsi_range new_ranges[] = {
        { .base = 100, .count = 10 },
        { .base = 200, .count = 10 }
    };

    /* Fail on 1st kmalloc (the bucket array) */
    g_kmalloc_fail_countdown = 0;
    int rc = irq_registry_init_ranges(new_ranges, 2);
    assert_eq(-ENOMEM, rc);
    assert_eq(live_before, g_kmalloc_live_bytes);
    assert_eq(enable_before, g_ctrl_enable_calls);
    /* Old registry intact */
    assert_not_null(irq_desc_for_gsi(5));
    assert_null(irq_desc_for_gsi(105));

    /* Fail on 2nd kmalloc (first range descriptor array) */
    g_kmalloc_fail_countdown = 1;
    rc = irq_registry_init_ranges(new_ranges, 2);
    assert_eq(-ENOMEM, rc);
    assert_eq(live_before, g_kmalloc_live_bytes);
    assert_eq(enable_before, g_ctrl_enable_calls);
    assert_not_null(irq_desc_for_gsi(5));
    assert_null(irq_desc_for_gsi(105));

    /* Fail on 3rd kmalloc (second range descriptor array) */
    g_kmalloc_fail_countdown = 2;
    rc = irq_registry_init_ranges(new_ranges, 2);
    assert_eq(-ENOMEM, rc);
    assert_eq(live_before, g_kmalloc_live_bytes);
    assert_eq(enable_before, g_ctrl_enable_calls);
    assert_not_null(irq_desc_for_gsi(5));
    assert_null(irq_desc_for_gsi(205));

    g_kmalloc_fail_countdown = -1;
}

/* 4. PIC static early storage */
TEST_FUNC(pic_static_early_storage)
{
    reset_test_state();

    /* Free any dynamic ranges by unregistering / resetting to NULL */
    /* irq_registry_init_pic uses static 16 entries */
    irq_registry_init_pic();

    for (uint32_t i = 0; i < 16; i++) {
        irq_desc_t *desc = irq_desc_for_gsi(i);
        assert_not_null(desc);
    }

    /* GSI >= 16 must return NULL in PIC mode */
    assert_null(irq_desc_for_gsi(16));
    assert_null(irq_desc_for_gsi(24));
    assert_null(irq_desc_for_gsi(100));
}

/* 5. Active handler refuses registry reset */
TEST_FUNC(active_handler_refuses_reset)
{
    reset_test_state();

    struct irq_gsi_range base_range = { .base = 0, .count = 16 };
    assert_eq(0, irq_registry_init_ranges(&base_range, 1));

    /* Register an active handler on GSI 5 */
    int reg_ok = register_irq(5, NULL, dummy_handler, 0x1234, 0, "test5");
    assert_eq(1, reg_ok);
    assert_eq(1, g_ctrl_install_calls);
    assert_eq(1, g_ctrl_enable_calls);

    /* Try to reset ranges while GSI 5 has an active handler -> must be refused (-EBUSY) */
    struct irq_gsi_range new_range = { .base = 0, .count = 32 };
    assert_eq(-EBUSY, irq_registry_init_ranges(&new_range, 1));

    /* Old handler still active */
    irq_desc_t *desc = irq_desc_for_gsi(5);
    assert_not_null(desc);
    assert_eq((uintptr_t)dummy_handler, (uintptr_t)desc->handler);

    /* Unregister GSI 5 */
    uint32_t unreg_ok = unregister_irq(5);
    assert_eq(1, unreg_ok);
    assert_eq(1, g_ctrl_disable_calls);
    assert_eq(1, g_ctrl_uninstall_calls);
    assert_null(desc->handler);

    /* Now reset should succeed */
    assert_eq(0, irq_registry_init_ranges(&new_range, 1));
    assert_not_null(irq_desc_for_gsi(30));
}

/* 6. Register / unregister / mask / unmask validation */
TEST_FUNC(registration_validation_and_lifecycle)
{
    reset_test_state();

    struct irq_gsi_range base_range = { .base = 0, .count = 16 };
    assert_eq(0, irq_registry_init_ranges(&base_range, 1));

    /* Invalid handler */
    assert_eq(0, register_irq(2, NULL, NULL, 0, 0, "bad_handler"));

    /* Invalid name */
    assert_eq(0, register_irq(2, NULL, dummy_handler, 0, 0, NULL));
    assert_eq(0, register_irq(2, NULL, dummy_handler, 0, 0, ""));
    assert_eq(0, register_irq(2, NULL, dummy_handler, 0, 0, "name_too_long_exceeding_31_chars_strictly_forbidden"));

    /* Out of range GSI */
    assert_eq(0, register_irq(20, NULL, dummy_handler, 0, 0, "out_of_range"));

    /* arch_irq_route_prepare failure */
    g_route_prep_fail = 1;
    assert_eq(0, register_irq(2, NULL, dummy_handler, 0, 0, "prep_fail"));
    g_route_prep_fail = 0;

    /* Successful registration */
    assert_eq(1, register_irq(2, NULL, dummy_handler, 0x5678, IRQF_TRIGGER_EDGE, "valid_irq"));
    assert_eq(1, g_ctrl_install_calls);
    assert_eq(1, g_ctrl_enable_calls);
    assert_eq(0x22, g_last_vector);

    /* Double registration must fail */
    assert_eq(0, register_irq(2, NULL, dummy_handler, 0, 0, "duplicate"));

    /* Mask and unmask */
    int dis_before = g_ctrl_disable_calls;
    int en_before = g_ctrl_enable_calls;
    irq_mask(2);
    assert_eq(dis_before + 1, g_ctrl_disable_calls);
    irq_unmask(2);
    assert_eq(en_before + 1, g_ctrl_enable_calls);

    /* Unregister */
    assert_eq(1, unregister_irq(2));
    assert_eq(dis_before + 2, g_ctrl_disable_calls);
    assert_eq(1, g_ctrl_uninstall_calls);

    /* Unregistering already unassigned GSI returns 0 */
    assert_eq(0, unregister_irq(2));
}

/* 7. Controller install failure rolls back descriptor reservation */
TEST_FUNC(controller_install_failure_rolls_back)
{
    reset_test_state();

    struct irq_gsi_range base_range = { .base = 0, .count = 16 };
    assert_eq(0, irq_registry_init_ranges(&base_range, 1));

    /* Simulate controller install failure */
    g_mock_install_ret = 1;

    int rc = register_irq(5, NULL, dummy_handler, 0x1234, IRQF_TRIGGER_EDGE, "fail_irq");
    assert_eq(0, rc);
    assert_eq(1, g_ctrl_install_calls);
    assert_eq(0, g_ctrl_enable_calls);

    /* Verify descriptor reservation has been rolled back cleanly */
    irq_desc_t *p = irq_desc_for_gsi(5);
    assert_not_null(p);
    assert_null(p->handler);
    assert_null(p->controller);
    assert_eq('\0', p->irq_name[0]);
    assert_eq(0, p->parameter);
    assert_eq(0, p->flags);

    /* Subsequent registration on same GSI succeeds when install returns 0 */
    g_mock_install_ret = 0;
    rc = register_irq(5, NULL, dummy_handler, 0x5678, IRQF_TRIGGER_LEVEL, "succeed_irq");
    assert_eq(1, rc);
    assert_eq(2, g_ctrl_install_calls);
    assert_eq(1, g_ctrl_enable_calls);
    assert_not_null(p->handler);
    assert_not_null(p->controller);
    assert_eq(0, strcmp(p->irq_name, "succeed_irq"));

    /* Clean up */
    assert_eq(1, unregister_irq(5));
}

/* 8. x86 GSI/vector routing, bounds and exhaustion */
TEST_FUNC(x86_irq_routes_allocation_and_vector_bounds)
{
    reset_test_state();

    struct irq_gsi_range ranges[] = {
        { .base = 0, .count = 24 },
        { .base = 32, .count = 24 }
    };

    int rc = irq_registry_init_ranges(ranges, 2);
    assert_eq(0, rc);

    rc = x86_irq_routes_init(ranges, 2);
    assert_eq(0, rc);

    /* GSI 40 is in [32, 56) -> gets extended pool vector starting at 0x42 */
    uint64_t vec40 = 0;
    assert_eq(0, x86_irq_route_prepare(40, &vec40));
    assert_eq(0x42, vec40);

    /* GSI 24 is NOT in [0, 24) nor [32, 56) -> rejected */
    uint64_t vec24 = 0;
    assert_true(x86_irq_route_prepare(24, &vec24) != 0);

    /* GSI 16 is in low range [0, 24) -> retains historical vector 0x30 (0x20 + 16) */
    uint64_t vec16 = 0;
    assert_eq(0, x86_irq_route_prepare(16, &vec16));
    assert_eq(0x30, vec16);

    /* Route lookup */
    uint32_t gsi = 0;
    assert_true(x86_irq_route_lookup(0x42, &gsi));
    assert_eq(40, gsi);

    assert_true(x86_irq_route_lookup(0x30, &gsi));
    assert_eq(16, gsi);

    /* Unmapped vector */
    assert_false(x86_irq_route_lookup(0x24, &gsi));

    /* Isolated/reserved vectors: 0x38 (timer), 0x39 (fixed MSI-X), 0x40/0x41 (IPI), 0x80 (syscall), 0xff (spurious) */
    assert_false(x86_irq_route_lookup(0x38, &gsi));
    assert_false(x86_irq_route_lookup(0x39, &gsi));
    assert_false(x86_irq_route_lookup(0x40, &gsi));
    assert_false(x86_irq_route_lookup(0x41, &gsi));
    assert_false(x86_irq_route_lookup(0x80, &gsi));
    assert_false(x86_irq_route_lookup(0xff, &gsi));

    /* Fixture covering 24: range [0, 32) */
    struct irq_gsi_range cov24_range = { .base = 0, .count = 32 };
    assert_eq(0, irq_registry_init_ranges(&cov24_range, 1));
    assert_eq(0, x86_irq_routes_init(&cov24_range, 1));
    /* 24 is >= 24, so it enters the extended pool at 0x42 */
    vec24 = 0;
    assert_eq(0, x86_irq_route_prepare(24, &vec24));
    assert_eq(0x42, vec24);

    /* Extended pool exhaustion: exactly 62 extended vectors (0x42..0x7f) */
    struct irq_gsi_range exhaust_range = { .base = 24, .count = 63 };
    assert_eq(0, irq_registry_init_ranges(&exhaust_range, 1));
    assert_eq(0, x86_irq_routes_init(&exhaust_range, 1));

    for (uint32_t g = 24; g < 24 + 62; g++) {
        uint64_t v = 0;
        assert_eq(0, x86_irq_route_prepare(g, &v));
        assert_eq((uint64_t)(0x42 + (g - 24)), v);
    }

    /* 63rd extended allocation must fail and mapping remains unchanged */
    uint64_t v63 = 0;
    assert_true(x86_irq_route_prepare(24 + 62, &v63) != 0);

    /* Verify existing mappings are intact */
    for (uint32_t g = 24; g < 24 + 62; g++) {
        gsi = 0;
        assert_true(x86_irq_route_lookup(0x42 + (g - 24), &gsi));
        assert_eq(g, gsi);
    }
}

/* 9. ISO single conversion and pin tracking */
TEST_FUNC(iso_single_conversion_and_pin_tracking)
{
    reset_test_state();

    /* Range covering GSI 0..23 */
    struct irq_gsi_range range = { .base = 0, .count = 24 };
    assert_eq(0, irq_registry_init_ranges(&range, 1));
    assert_eq(0, x86_irq_routes_init(&range, 1));

    /* Simulate MADT ISO: source 0 -> GSI 2 */
    s_mock_iso_source = 0;
    s_mock_iso_gsi = 2;
    s_mock_iso_active = true;

    /* ISA driver calls arch_irq_isa_to_gsi ONCE */
    uint32_t actual_gsi = arch_irq_isa_to_gsi(0);
    assert_eq(2, actual_gsi);

    /* Register using actual GSI 2 */
    assert_eq(1, register_irq(actual_gsi, NULL, dummy_handler, 0x1234, IRQF_TRIGGER_EDGE, "iso_pit"));
    assert_eq(1, g_ctrl_install_calls);
    assert_eq(1, g_ctrl_enable_calls);

    /* Mask and unmask using actual GSI 2 */
    irq_mask(actual_gsi);
    assert_eq(1, g_ctrl_disable_calls);

    irq_unmask(actual_gsi);
    assert_eq(2, g_ctrl_enable_calls);

    /* Unregister using actual GSI 2 */
    assert_eq(1, unregister_irq(actual_gsi));
    assert_eq(2, g_ctrl_disable_calls);
    assert_eq(1, g_ctrl_uninstall_calls);

    /* Verify pin operations: pin 2 was accessed multiple times, pin 0 was NEVER accessed */
    assert_true(g_pin_accessed[2] > 0);
    assert_eq(0, g_pin_accessed[0]);
}

/* 10. APIC failure stops dependent subsys phases */
static jmp_buf s_panic_jb;
static bool s_panic_expected = false;
static int s_panic_calls = 0;

void kpanic(const char *fmt, ...)
{
    (void)fmt;
    s_panic_calls++;
    if (s_panic_expected) {
        longjmp(s_panic_jb, 1);
    }
    abort();
}

__attribute__((noreturn))
void boot_failure_stop(const char *stage, const char *component, int64_t rc, int phase, int cpu)
{
    (void)stage; (void)component; (void)rc; (void)phase; (void)cpu;
    kpanic("boot failure: %s %s\n", stage ? stage : "", component ? component : "");
}

void boot_failure_warn(const char *stage, const char *component, int64_t rc, int phase, int cpu)
{
    (void)stage; (void)component; (void)rc; (void)phase; (void)cpu;
}

static int s_phase4_calls = 0;
static int s_phase5_calls = 0;
static int s_phase6_calls = 0;

static int mock_phase4_init(void) { s_phase4_calls++; return 0; }
static int mock_phase5_init(void) { s_phase5_calls++; return 0; }
static int mock_phase6_init(void) { s_phase6_calls++; return 0; }

/* Declarations for real _apic_init_wrapper and mockable test controls */
extern int _apic_init_wrapper(void);
extern void subsys_test_reset(void);
extern int g_test_inject_apic_fail;

TEST_FUNC(apic_failure_stops_dependent_phases)
{
    reset_test_state();

    /* Test 1: Inject IOAPIC OOM (value 1) -> panic, phases 4/5/6 never run */
    subsys_test_reset();
    s_phase4_calls = s_phase5_calls = s_phase6_calls = s_panic_calls = 0;
    register_subsys("apic", _apic_init_wrapper, SUBSYS_PHASE_3, 0);
    register_subsys("p4", mock_phase4_init, SUBSYS_PHASE_4, 0);
    register_subsys("p5", mock_phase5_init, SUBSYS_PHASE_5, 0);
    register_subsys("p6", mock_phase6_init, SUBSYS_PHASE_6, 0);

    g_test_inject_apic_fail = -ENOMEM; /* OOM */
    s_panic_expected = true;
    if (setjmp(s_panic_jb) == 0) {
        subsys_init_all();
        assert_true(false); /* Should not be reached */
    }
    assert_eq(1, s_panic_calls);
    assert_eq(0, s_phase4_calls);
    assert_eq(0, s_phase5_calls);
    assert_eq(0, s_phase6_calls);

    /* Test 2: Inject Illegal topology (value -EINVAL) -> panic, phases 4/5/6 never run */
    subsys_test_reset();
    s_phase4_calls = s_phase5_calls = s_phase6_calls = s_panic_calls = 0;
    register_subsys("apic", _apic_init_wrapper, SUBSYS_PHASE_3, 0);
    register_subsys("p4", mock_phase4_init, SUBSYS_PHASE_4, 0);
    register_subsys("p5", mock_phase5_init, SUBSYS_PHASE_5, 0);
    register_subsys("p6", mock_phase6_init, SUBSYS_PHASE_6, 0);

    g_test_inject_apic_fail = -EINVAL; /* Illegal topology */
    if (setjmp(s_panic_jb) == 0) {
        subsys_init_all();
        assert_true(false);
    }
    assert_eq(1, s_panic_calls);
    assert_eq(0, s_phase4_calls);
    assert_eq(0, s_phase5_calls);
    assert_eq(0, s_phase6_calls);

    /* Test 3: Inject > 4 controllers (-E2BIG) -> panic, phases 4/5/6 never run */
    subsys_test_reset();
    s_phase4_calls = s_phase5_calls = s_phase6_calls = s_panic_calls = 0;
    register_subsys("apic", _apic_init_wrapper, SUBSYS_PHASE_3, 0);
    register_subsys("p4", mock_phase4_init, SUBSYS_PHASE_4, 0);
    register_subsys("p5", mock_phase5_init, SUBSYS_PHASE_5, 0);
    register_subsys("p6", mock_phase6_init, SUBSYS_PHASE_6, 0);

    g_test_inject_apic_fail = -E2BIG; /* > 4 controllers */
    if (setjmp(s_panic_jb) == 0) {
        subsys_init_all();
        assert_true(false);
    }
    assert_eq(1, s_panic_calls);
    assert_eq(0, s_phase4_calls);
    assert_eq(0, s_phase5_calls);
    assert_eq(0, s_phase6_calls);

    /* Test 4: Legitimate no-IOAPIC (returns 0) -> PIC boots, phases 4/5/6 DO execute */
    subsys_test_reset();
    s_phase4_calls = s_phase5_calls = s_phase6_calls = s_panic_calls = 0;
    register_subsys("apic", _apic_init_wrapper, SUBSYS_PHASE_3, 0);
    register_subsys("p4", mock_phase4_init, SUBSYS_PHASE_4, 0);
    register_subsys("p5", mock_phase5_init, SUBSYS_PHASE_5, 0);
    register_subsys("p6", mock_phase6_init, SUBSYS_PHASE_6, 0);

    g_test_inject_apic_fail = 0; /* Legitimate no-IOAPIC / PIC fallback */
    s_panic_expected = false;
    subsys_init_all();
    assert_eq(0, s_panic_calls);
    assert_eq(1, s_phase4_calls);
    assert_eq(1, s_phase5_calls);
    assert_eq(1, s_phase6_calls);
}

extern uint32_t g_lapic_eoi_count;

void x86_handle_device_irq(pt_regs_t *regs, uint64_t hwirq)
{
    if (hwirq == 0x39) {
        x86_fixed_msix_dispatch(regs, hwirq);
        return;
    }
    uint32_t gsi = arch_irq_vector_to_gsi(hwirq);
    if (gsi == UINT32_MAX) return;
    irq_desc_t *irq = irq_desc_for_gsi(gsi);
    if (!irq) return;
    irq_desc_dispatch(irq, hwirq, regs);
    if (irq->controller != NULL && irq->controller->ack != NULL) {
        irq->controller->ack(hwirq);
    } else {
        lapic_eoi();
    }
}

static int s_gsi16_handler_calls = 0;
static void mock_gsi16_handler(uint64_t vector, uint64_t param, pt_regs_t *regs)
{
    (void)vector; (void)param; (void)regs;
    s_gsi16_handler_calls++;
}

static int s_msix_handler_calls = 0;
static uint64_t s_msix_seen_vector = 0;
static uint64_t s_msix_seen_param = 0;
static void mock_msix_handler(uint64_t vector, uint64_t param, pt_regs_t *regs)
{
    (void)regs;
    s_msix_handler_calls++;
    s_msix_seen_vector = vector;
    s_msix_seen_param = param;
}

/* 11. MSI-X vector 0x39 and real GSI16/0x30 coexist independently */
TEST_FUNC(message_and_gsi16_are_independent)
{
    reset_test_state();

    struct irq_gsi_range ranges[] = {
        { .base = 0, .count = 24 }
    };
    assert_eq(0, irq_registry_init_ranges(ranges, 1));
    assert_eq(0, x86_irq_routes_init(ranges, 1));

    /* Register real GSI 16 (0x30) */
    s_gsi16_handler_calls = 0;
    int rc = register_irq(16, &s_mock_controller, mock_gsi16_handler, 0x1616,
                          IRQF_TRIGGER_LEVEL, "test_gsi16");
    assert_eq(1, rc);

    /* Register fixed MSI-X on vector 0x39 with owner &dummy_dev1 */
    int dummy_dev1 = 1;
    s_msix_handler_calls = 0;
    s_msix_seen_vector = 0;
    s_msix_seen_param = 0;
    rc = x86_fixed_msix_register(&dummy_dev1, mock_msix_handler, 0xCAFE);
    assert_eq(0, rc);

    static uint32_t mock_lapic[1024];
    memset(mock_lapic, 0, sizeof(mock_lapic));
    apic_info.lapic_base = (uint64_t)(uintptr_t)mock_lapic;
    g_lapic_eoi_count = 0;
    g_ctrl_install_calls = g_ctrl_uninstall_calls = 0;
    g_ctrl_enable_calls = g_ctrl_disable_calls = 0;
    g_last_vector = 0;

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));

    /* 1. Trigger GSI 16 (vector 0x30) */
    x86_handle_device_irq(&regs, 0x30);
    assert_eq(1, s_gsi16_handler_calls);
    assert_eq(0, s_msix_handler_calls);
    assert_eq(0x30, g_last_vector); /* controller ack operated */

    /* 2. Trigger fixed MSI-X (vector 0x39) */
    g_last_vector = 0;
    g_lapic_eoi_count = 0;
    int prev_install = g_ctrl_install_calls;
    int prev_uninstall = g_ctrl_uninstall_calls;
    int prev_enable = g_ctrl_enable_calls;
    int prev_disable = g_ctrl_disable_calls;

    x86_handle_device_irq(&regs, 0x39);
    assert_eq(1, s_gsi16_handler_calls); /* GSI 16 not called again */
    assert_eq(1, s_msix_handler_calls);
    assert_eq(0x39, s_msix_seen_vector);
    assert_eq(0xCAFE, s_msix_seen_param);
    assert_eq(0, g_last_vector); /* IOAPIC ack NOT touched */
    assert_eq(prev_install, g_ctrl_install_calls);
    assert_eq(prev_uninstall, g_ctrl_uninstall_calls);
    assert_eq(prev_enable, g_ctrl_enable_calls);
    assert_eq(prev_disable, g_ctrl_disable_calls);
    assert_eq(1, g_lapic_eoi_count); /* exactly 1 LAPIC EOI */

    /* Unregister fixed MSI-X, GSI16 remains unaffected */
    assert_eq(0, x86_fixed_msix_unregister(&dummy_dev1));
    irq_desc_t *desc16 = irq_desc_for_gsi(16);
    assert_true(desc16 != NULL);
    assert_true(desc16->handler == mock_gsi16_handler);

    unregister_irq(16);
}

/* 12. Unregistering fixed MSI-X suppresses late delivery and retains reservation */
TEST_FUNC(message_slot_late_delivery)
{
    reset_test_state();

    struct irq_gsi_range ranges[] = {
        { .base = 0, .count = 24 }
    };
    assert_eq(0, irq_registry_init_ranges(ranges, 1));
    assert_eq(0, x86_irq_routes_init(ranges, 1));

    static uint32_t mock_lapic[1024];
    memset(mock_lapic, 0, sizeof(mock_lapic));
    apic_info.lapic_base = (uint64_t)(uintptr_t)mock_lapic;
    g_lapic_eoi_count = 0;

    int dummy_dev1 = 1;
    int dummy_dev2 = 2;

    s_msix_handler_calls = 0;
    s_msix_seen_param = 0;

    /* Register owner 1 */
    assert_eq(0, x86_fixed_msix_register(&dummy_dev1, mock_msix_handler, 0x1111));

    /* Owner 2 attempts to register while registered -> rejected */
    assert_true(x86_fixed_msix_register(&dummy_dev2, mock_msix_handler, 0x2222) != 0);

    /* Unregister owner 1 */
    assert_eq(0, x86_fixed_msix_unregister(&dummy_dev1));

    /* Owner 2 attempts to register after unregister -> still rejected! Slot reserved for owner 1 */
    assert_true(x86_fixed_msix_register(&dummy_dev2, mock_msix_handler, 0x2222) != 0);

    /* Late delivery: message arrives on vector 0x39 after unregister */
    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    g_lapic_eoi_count = 0;
    s_msix_handler_calls = 0;
    s_msix_seen_param = 0;

    x86_handle_device_irq(&regs, 0x39);
    assert_eq(0, s_msix_handler_calls); /* old handler NOT called */
    assert_eq(0, s_msix_seen_param);   /* old param NOT called */
    assert_eq(1, g_lapic_eoi_count);   /* safe LAPIC EOI performed */

    /* Same owner (owner 1) can re-register */
    assert_eq(0, x86_fixed_msix_register(&dummy_dev1, mock_msix_handler, 0x3333));
    g_lapic_eoi_count = 0;
    s_msix_handler_calls = 0;
    x86_handle_device_irq(&regs, 0x39);
    assert_eq(1, s_msix_handler_calls);
    assert_eq(0x3333, s_msix_seen_param);
    assert_eq(1, g_lapic_eoi_count);

    x86_fixed_msix_unregister(&dummy_dev1);
}


static int s_x86_msi_cb_calls = 0;
static uint32_t s_x86_msi_cb_irq = 0;
static void *s_x86_msi_cb_ctx = NULL;

static void mock_x86_msi_cb(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)regs;
    s_x86_msi_cb_calls++;
    s_x86_msi_cb_irq = irq_id;
    s_x86_msi_cb_ctx = ctx;
}

/* 13. x86_64 LAPIC MSI domain: pow2 alignment, shared ext vector pool, EOI safety */
TEST_FUNC(x86_msi_domain_and_eoi_contract)
{
    reset_test_state();
    x86_msi_reset_for_test();

    struct irq_gsi_range ranges[1] = { { .base = 0, .count = 48 } };
    assert_eq(0, irq_registry_init_ranges(ranges, 1));
    assert_eq(0, x86_irq_routes_init(ranges, 1));

    static uint32_t mock_lapic[1024];
    memset(mock_lapic, 0, sizeof(mock_lapic));
    mock_lapic[0x020 / 4] = (3U << 24); /* BSP LAPIC ID = 3 */
    apic_info.lapic_base = (uint64_t)(uintptr_t)mock_lapic;

    /* Before APIC ready: supported() must be false */
    struct pci_device pdev_check;
    memset(&pdev_check, 0, sizeof(pdev_check));
    x86_msi_set_apic_override_for_test(0, 0);
    assert_false(arch_pci_msi_domain(&pdev_check)->supported(&pdev_check));

    x86_msi_set_apic_override_for_test(1, 3);

    /* Reserve one high GSI from shared pool -> gets 0x42 */
    uint64_t gsi_vec = 0;
    assert_eq(0, x86_irq_route_prepare(24, &gsi_vec));
    assert_eq(0x42, gsi_vec);

    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    const struct pci_msi_domain_ops *dom = arch_pci_msi_domain(&pdev);
    assert_not_null(dom);
    assert_true(dom->supported(&pdev));

    /* Allocate 4 contiguous pow2 vectors -> must align to 0x44 (multiple of 4), not 0x43 */
    struct pci_msi_vector vecs[4];
    memset(vecs, 0, sizeof(vecs));
    assert_eq(0, dom->alloc_vectors(&pdev, 4, true, vecs));
    assert_eq(0x44U, vecs[0].arch_irq);
    assert_eq(0x47U, vecs[3].arch_irq);
    assert_eq(0xFEE03000ULL, vecs[0].msg.address);
    assert_eq(0x44U, vecs[0].msg.data);

    /* Next high GSI must NOT collide with 0x44..0x47 -> gets 0x43, then 0x48 */
    uint64_t gsi_vec2 = 0, gsi_vec3 = 0;
    assert_eq(0, x86_irq_route_prepare(25, &gsi_vec2));
    assert_eq(0x43, gsi_vec2);
    assert_eq(0, x86_irq_route_prepare(26, &gsi_vec3));
    assert_eq(0x48, gsi_vec3);

    /* Bind handler on vecs[1] (0x45) and dispatch */
    int cookie = 42;
    assert_eq(0, dom->bind_handler(&pdev, &vecs[1], mock_x86_msi_cb, &cookie, "x86-msi"));
    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    g_lapic_eoi_count = 0;
    s_x86_msi_cb_calls = 0;
    assert_true(x86_msi_dispatch(&regs, 0x45));
    assert_eq(1, s_x86_msi_cb_calls);
    assert_eq(0x45U, s_x86_msi_cb_irq);
    assert_eq((uintptr_t)&cookie, (uintptr_t)s_x86_msi_cb_ctx);
    assert_eq(1, g_lapic_eoi_count);

    /* Unbind handler: slot remains allocated -> late edge MSI still returns true + EOI! */
    assert_eq(0, dom->unbind_handler(&pdev, &vecs[1]));
    g_lapic_eoi_count = 0;
    s_x86_msi_cb_calls = 0;
    assert_true(x86_msi_dispatch(&regs, 0x45));
    assert_eq(0, s_x86_msi_cb_calls);
    assert_eq(1, g_lapic_eoi_count);

    /* Non-allocated vector (0x48 belongs to GSI) returns false without EOI */
    g_lapic_eoi_count = 0;
    assert_false(x86_msi_dispatch(&regs, 0x48));
    assert_eq(0, g_lapic_eoi_count);

    /* Free vectors -> dispatch returns false and vectors can be reallocated */
    dom->free_vectors(&pdev, vecs, 4);
    assert_false(x86_msi_dispatch(&regs, 0x45));
    struct pci_msi_vector single;
    memset(&single, 0, sizeof(single));
    assert_eq(0, dom->alloc_vectors(&pdev, 1, false, &single));
    assert_eq(0x44U, single.arch_irq);
    dom->free_vectors(&pdev, &single, 1);
}


static int s_shared_a_calls = 0;
static int s_shared_b_calls = 0;
static int s_shared_c_calls = 0;
static uint64_t s_shared_a_param = 0;
static uint64_t s_shared_b_param = 0;
static uint64_t s_shared_c_param = 0;
static int s_shared_order_idx = 0;
static int s_shared_order[8];

static void shared_handler_a(uint64_t nr, uint64_t param, pt_regs_t *regs)
{
    (void)nr;
    (void)regs;
    s_shared_a_calls++;
    s_shared_a_param = param;
    if (s_shared_order_idx < 8)
        s_shared_order[s_shared_order_idx++] = 1;
}

static void shared_handler_b(uint64_t nr, uint64_t param, pt_regs_t *regs)
{
    (void)nr;
    (void)regs;
    s_shared_b_calls++;
    s_shared_b_param = param;
    if (s_shared_order_idx < 8)
        s_shared_order[s_shared_order_idx++] = 2;
}

static void shared_handler_c(uint64_t nr, uint64_t param, pt_regs_t *regs)
{
    (void)nr;
    (void)regs;
    s_shared_c_calls++;
    s_shared_c_param = param;
    if (s_shared_order_idx < 8)
        s_shared_order[s_shared_order_idx++] = 3;
}

/* 14. MAX_GSI=64 capacity and high-GSI registration */
TEST_FUNC(max_gsi_64_capacity_and_high_gsi_registration)
{
    reset_test_state();
    assert_eq(64, MAX_GSI);
    assert_eq(64, NR_IQRS);

    struct irq_gsi_range ranges[1] = { { .base = 0, .count = MAX_GSI } };
    assert_eq(0, irq_registry_init_ranges(ranges, 1));
    assert_eq(0, x86_irq_routes_init(ranges, 1));

    irq_action_t *h63 = NULL;
    assert_eq(1, register_irq_action(63, NULL, shared_handler_a, 0x6300,
                                     IRQF_TRIGGER_LEVEL | IRQF_SHARED,
                                     "gsi63-dev", &h63));
    assert_not_null(h63);
    irq_desc_t *desc63 = irq_desc_for_gsi(63);
    assert_not_null(desc63);
    assert_true(desc63->handler == shared_handler_a);

    uint64_t vec63 = arch_irq_gsi_to_vector(63);
    assert_true(vec63 >= 0x42 && vec63 <= 0x7f);

    s_shared_a_calls = 0;
    s_shared_a_param = 0;
    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    x86_handle_device_irq(&regs, vec63);
    assert_eq(1, s_shared_a_calls);
    assert_eq(0x6300ULL, s_shared_a_param);

    assert_eq(0, unregister_irq_action(63, h63));
    assert_true(desc63->handler == NULL);
    assert_true(desc63->actions == NULL);
}

/* 15. IRQF_SHARED multi-handler dispatch and exact handle removal */
TEST_FUNC(shared_irq_chain_dispatch_and_exact_unregister)
{
    reset_test_state();

    struct irq_gsi_range ranges[1] = { { .base = 0, .count = MAX_GSI } };
    assert_eq(0, irq_registry_init_ranges(ranges, 1));
    assert_eq(0, x86_irq_routes_init(ranges, 1));

    irq_action_t *hA = NULL, *hB = NULL, *hC = NULL, *hBad = NULL;
    g_ctrl_install_calls = 0;
    g_ctrl_enable_calls = 0;
    g_ctrl_disable_calls = 0;
    g_ctrl_uninstall_calls = 0;

    /* Install first shared handler on GSI 9 (SCI) */
    assert_eq(1, register_irq_action(9, NULL, shared_handler_a, 0xAAA1,
                                     IRQF_SHARED | IRQF_TRIGGER_LEVEL,
                                     "acpi_sci", &hA));
    assert_not_null(hA);
    assert_eq(1, g_ctrl_install_calls);
    assert_eq(1, g_ctrl_enable_calls);

    /* Non-shared registration on occupied shared line must fail */
    assert_eq(0, register_irq_action(9, NULL, shared_handler_b, 0xBBB2,
                                     IRQF_TRIGGER_LEVEL, "nonshared", &hBad));
    assert_true(hBad == NULL);

    /* Mismatched trigger mode (edge on level line) must fail */
    assert_eq(0, register_irq_action(9, NULL, shared_handler_b, 0xBBB2,
                                     IRQF_SHARED | IRQF_TRIGGER_EDGE,
                                     "edge_bad", &hBad));
    assert_true(hBad == NULL);

    /* Install 2nd and 3rd shared handlers; controller install/enable stays at 1 */
    assert_eq(1, register_irq_action(9, NULL, shared_handler_b, 0xBBB2,
                                     IRQF_SHARED | IRQF_TRIGGER_LEVEL,
                                     "pci_int_b", &hB));
    assert_eq(1, register_irq_action(9, NULL, shared_handler_c, 0xCCC3,
                                     IRQF_SHARED | IRQF_TRIGGER_LEVEL,
                                     "pci_int_c", &hC));
    assert_not_null(hB);
    assert_not_null(hC);
    assert_eq(1, g_ctrl_install_calls);
    assert_eq(1, g_ctrl_enable_calls);

    /* Dispatch GSI 9 -> all three handlers fire in registration order */
    s_shared_a_calls = s_shared_b_calls = s_shared_c_calls = 0;
    s_shared_a_param = s_shared_b_param = s_shared_c_param = 0;
    s_shared_order_idx = 0;
    memset(s_shared_order, 0, sizeof(s_shared_order));

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    uint64_t vec9 = arch_irq_gsi_to_vector(9);
    x86_handle_device_irq(&regs, vec9);

    assert_eq(1, s_shared_a_calls);
    assert_eq(1, s_shared_b_calls);
    assert_eq(1, s_shared_c_calls);
    assert_eq(0xAAA1ULL, s_shared_a_param);
    assert_eq(0xBBB2ULL, s_shared_b_param);
    assert_eq(0xCCC3ULL, s_shared_c_param);
    assert_eq(3, s_shared_order_idx);
    assert_eq(1, s_shared_order[0]);
    assert_eq(2, s_shared_order[1]);
    assert_eq(3, s_shared_order[2]);

    /* Remove head (hA): controller stays enabled, B and C continue firing */
    assert_eq(0, unregister_irq_action(9, hA));
    assert_eq(-ENOENT, unregister_irq_action(9, hA));
    assert_eq(0, g_ctrl_disable_calls);
    assert_eq(0, g_ctrl_uninstall_calls);

    irq_desc_t *desc9 = irq_desc_for_gsi(9);
    assert_not_null(desc9);
    assert_true(desc9->handler == shared_handler_b);

    s_shared_a_calls = s_shared_b_calls = s_shared_c_calls = 0;
    x86_handle_device_irq(&regs, vec9);
    assert_eq(0, s_shared_a_calls);
    assert_eq(1, s_shared_b_calls);
    assert_eq(1, s_shared_c_calls);

    /* Remove tail (hC): controller still enabled, B continues firing */
    assert_eq(0, unregister_irq_action(9, hC));
    assert_eq(0, g_ctrl_disable_calls);
    assert_eq(0, g_ctrl_uninstall_calls);

    s_shared_b_calls = s_shared_c_calls = 0;
    x86_handle_device_irq(&regs, vec9);
    assert_eq(1, s_shared_b_calls);
    assert_eq(0, s_shared_c_calls);

    /* Remove last handler (hB): controller now disabled and uninstalled */
    assert_eq(0, unregister_irq_action(9, hB));
    assert_eq(1, g_ctrl_disable_calls);
    assert_eq(1, g_ctrl_uninstall_calls);
    assert_true(desc9->handler == NULL);
    assert_true(desc9->actions == NULL);
    assert_true(desc9->controller == NULL);

    /* Non-shared line refuses shared attachment */
    assert_eq(1, register_irq(10, NULL, shared_handler_a, 0x1010,
                              IRQF_TRIGGER_LEVEL, "exclusive_dev"));
    assert_eq(0, register_irq_action(10, NULL, shared_handler_b, 0x2020,
                                     IRQF_SHARED | IRQF_TRIGGER_LEVEL,
                                     "shared_try", &hBad));
    assert_true(hBad == NULL);
    assert_eq(1, unregister_irq(10));
}

HOST_CASE(irq_capacity, sparse_ranges_are_bounded, NULL, sparse_ranges_are_bounded, NULL);
HOST_CASE(irq_capacity, range_validation_rejections, NULL, range_validation_rejections, NULL);
HOST_CASE(irq_capacity, kmalloc_failure_preserves_old_registry, NULL, kmalloc_failure_preserves_old_registry, NULL);
HOST_CASE(irq_capacity, pic_static_early_storage, NULL, pic_static_early_storage, NULL);
HOST_CASE(irq_capacity, active_handler_refuses_reset, NULL, active_handler_refuses_reset, NULL);
HOST_CASE(irq_capacity, registration_validation_and_lifecycle, NULL, registration_validation_and_lifecycle, NULL);
HOST_CASE(irq_capacity, controller_install_failure_rolls_back, NULL, controller_install_failure_rolls_back, NULL);
HOST_CASE(irq_capacity, x86_irq_routes_allocation_and_vector_bounds, NULL, x86_irq_routes_allocation_and_vector_bounds, NULL);
HOST_CASE(irq_capacity, iso_single_conversion_and_pin_tracking, NULL, iso_single_conversion_and_pin_tracking, NULL);
HOST_CASE(irq_capacity, apic_failure_stops_dependent_phases, NULL, apic_failure_stops_dependent_phases, NULL);
HOST_CASE(irq_capacity, message_and_gsi16_are_independent, NULL, message_and_gsi16_are_independent, NULL);
HOST_CASE(irq_capacity, message_slot_late_delivery, NULL, message_slot_late_delivery, NULL);
HOST_CASE(irq_capacity, x86_msi_domain_and_eoi_contract, NULL, x86_msi_domain_and_eoi_contract, NULL);
HOST_CASE(irq_capacity, max_gsi_64_capacity_and_high_gsi_registration, NULL, max_gsi_64_capacity_and_high_gsi_registration, NULL);
HOST_CASE(irq_capacity, shared_irq_chain_dispatch_and_exact_unregister, NULL, shared_irq_chain_dispatch_and_exact_unregister, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
