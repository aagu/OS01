/* @os01-test
 * id: test_aarch64_ipi_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: aarch64-ipi-suite
 * scenarios: [sched.p2.aarch64_resched_sgi, intr.gic.probe, intr.gic.driver]
 */
/* Aggregated AArch64 IPI broadcast & GIC target probe host suite (13 cases). */
#include <test_framework.h>

#include <stdint.h>
#include <stdbool.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <intr/ipi.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/dtb.h>
#include <lib/cpumask.h>

#ifndef OS01_KERNEL_SRC
#error "OS01_KERNEL_SRC must be defined to the kernel source root"
#endif

#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>

#define M_GICD_SGIR      0xF00
#define M_ITARGETSR0_OFF 0x800

static uint32_t gicd_mock[0x400];
static uint32_t gicc_mock[0x20];
static struct gic_dev dev;
static uint32_t mock_cpu_count = 4;

struct gic_dev *gic_dev_current(void) { return &dev; }
uint32_t dtb_cpu_count(void) { return mock_cpu_count; }
uint64_t dtb_gicd_base(void) { return 0; } /* Behavior assertion: ipi.c must use gic_dev_current()->gicd */

static void set_itargetsr_bytes(const uint8_t *bytes, size_t n)
{
    for (unsigned w = 0; w < 8; w++) {
        gicd_mock[M_ITARGETSR0_OFF / 4 + w] = 0;
    }
    volatile uint8_t *p = (volatile uint8_t *)&gicd_mock[M_ITARGETSR0_OFF / 4];
    for (size_t i = 0; i < n && i < 32; i++) {
        p[i] = bytes[i];
    }
}

static void mock_reset_typer(uint32_t typer)
{
    for (unsigned i = 0; i < 0x400; ++i) gicd_mock[i] = 0;
    for (unsigned i = 0; i < 0x20; ++i) gicc_mock[i] = 0;
    gicd_mock[0x004 / 4] = typer;
    gicd_mock[0x008 / 4] = 0x0200143b; /* IIDR nonzero */
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
}

static void mock_reset(void)
{
    mock_reset_typer(0x007fu); /* 4 CPU interfaces, 1020 intids */
}

extern int host_fork(void) __asm__("fork");
extern int host_waitpid(int pid, int *status, int options) __asm__("waitpid");

static void run_isolated(void (*fn)(void), const char *name)
{
    fflush(stdout);
    int pid = host_fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        __test_stats.total = 0;
        __test_stats.passed = 0;
        __test_stats.failed = 0;
        fn();
        fflush(stdout);
        _exit(__test_stats.failed ? 1 : 0);
    }
    int status = 0;
    assert_eq(pid, host_waitpid(pid, &status, 0));
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("  FAIL isolated fixture: %s (status=%d)\n", name, status);
        assert_true(0);
    } else {
        assert_true(1);
    }
}

/* FATAL hook（weak 覆盖）：armed 时 longjmp 回测试点 */
static jmp_buf fatal_jb;
static int fatal_armed;
void ipi_fatal_itargets(uint32_t cpu_id, uint8_t byte)
{
    (void)cpu_id; (void)byte;
    if (fatal_armed) {
        fatal_armed = 0;
        longjmp(fatal_jb, 1);
    }
    fprintf(stderr, "ipi_fatal_itargets outside armed test\n");
    exit(2);
}

/* M7.3 违规 hook（weak 覆盖）：mask bit 超出表容量 */
static jmp_buf oor_jb;
static int oor_armed;
void ipi_warn_mask_bit_out_of_range(uint64_t mask)
{
    (void)mask;
    if (oor_armed) {
        oor_armed = 0;
        longjmp(oor_jb, 1);
    }
}

/* 生产代码不会走到 unsupported-vector 路径；覆盖 weak 默认的死循环，
 * 避免意外时 hang 住整个测试进程。 */
void ipi_panic_unsupported_vector_orig(uint32_t vector)
{
    (void)vector;
    fprintf(stderr, "ipi_panic_unsupported_vector reached\n");
    exit(2);
}

static void suite_single_core_razwi(void)
{
    TEST_SUITE("single-core RAZ/WI fallback only when TYPER single-interface");
    /* DT single-core + TYPER single-interface (CPUNumber=0) + all-zero -> fallback 1 */
    mock_reset_typer(0x001fu);
    mock_cpu_count = 1;
    assert_eq((uint8_t)0x01, gic_cpu_target_mask(&dev, true));
    gic_target_bit_init(0);
    assert_eq((uint8_t)0x01, gic_target_bit_get(0));
}

static void suite_single_core_multi_iface_ok(void)
{
    TEST_SUITE("DT single-core + multi-interface TYPER: accepts 0x04");
    mock_reset_typer(0x007fu); /* 4 CPU interfaces */
    mock_cpu_count = 1;

    const uint8_t ok_bytes[] = { 0, 0x04, 0x04, 0 };
    set_itargetsr_bytes(ok_bytes, sizeof(ok_bytes));
    assert_eq((uint8_t)0x04, gic_cpu_target_mask(&dev, true));
    gic_target_bit_init(0);
    assert_eq((uint8_t)0x04, gic_target_bit_get(0));
}

static void suite_single_core_multi_iface_zero_fatal(void)
{
    TEST_SUITE("DT single-core + multi-interface TYPER: rejects all-zero");
    mock_reset_typer(0x007fu); /* 4 CPU interfaces */
    mock_cpu_count = 1;

    const uint8_t zero_bytes[] = { 0, 0, 0, 0 };
    set_itargetsr_bytes(zero_bytes, sizeof(zero_bytes));
    assert_eq((uint8_t)0x00, gic_cpu_target_mask(&dev, true));
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(0);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x00, gic_target_bit_get(0));
    }
}

static void suite_multi_core_non_identity(void)
{
    TEST_SUITE("multi-core non-identity {0x04, 0x02} -> SGIR mask 0x06");
    mock_reset();
    mock_cpu_count = 2;

    const uint8_t cpu0_bytes[] = { 0, 0x04, 0x04, 0 };
    set_itargetsr_bytes(cpu0_bytes, sizeof(cpu0_bytes));
    assert_eq((uint8_t)0x04, gic_cpu_target_mask(&dev, false));
    gic_target_bit_init(0);
    assert_eq((uint8_t)0x04, gic_target_bit_get(0));

    const uint8_t cpu1_bytes[] = { 0x02, 0, 0x02, 0 };
    set_itargetsr_bytes(cpu1_bytes, sizeof(cpu1_bytes));
    assert_eq((uint8_t)0x02, gic_cpu_target_mask(&dev, false));
    gic_target_bit_init(1);
    assert_eq((uint8_t)0x02, gic_target_bit_get(1));

    assert_eq((uint8_t)0x00, gic_target_bit_get(2));

    /* logical mask 3 (cpu0 | cpu1) -> SGIR targets 0x04 | 0x02 = 0x06 */
    ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ 3u } });
    assert_eq((uint32_t)(3u | (0x06u << 16)), gicd_mock[M_GICD_SGIR / 4]);
}

static void suite_duplicate_claim_fatal(void)
{
    TEST_SUITE("duplicate physical target bit claim is FATAL and keeps earlier slot");
    mock_reset();
    mock_cpu_count = 2;

    const uint8_t b04[] = { 0, 0x04, 0x04, 0 };
    set_itargetsr_bytes(b04, sizeof(b04));
    gic_target_bit_init(0);
    assert_eq((uint8_t)0x04, gic_target_bit_get(0));

    /* Second logical CPU gets same physical bit 0x04 -> FATAL, slot 0 stays 0x04, slot 1 stays 0 */
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(1);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x04, gic_target_bit_get(0));
        assert_eq((uint8_t)0x00, gic_target_bit_get(1));
    }
}

static void suite_fatal_cases(void)
{
    TEST_SUITE("zero / conflicting / multi-bit / out-of-range ITARGETSR are FATAL");
    mock_cpu_count = 4;

    /* [0,0,0,0] -> 0 and FATAL */
    mock_reset();
    assert_eq((uint8_t)0x00, gic_cpu_target_mask(&dev, false));
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(0);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x00, gic_target_bit_get(0));
    }

    /* [0x04, 0x02] conflicting non-zero bytes -> 0 and FATAL */
    mock_reset();
    const uint8_t conflict[] = { 0x04, 0x02 };
    set_itargetsr_bytes(conflict, sizeof(conflict));
    assert_eq((uint8_t)0x00, gic_cpu_target_mask(&dev, false));
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(0);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x00, gic_target_bit_get(0));
    }

    /* [0x05] multi-bit -> 0 and FATAL */
    mock_reset();
    const uint8_t multibit[] = { 0x05 };
    set_itargetsr_bytes(multibit, sizeof(multibit));
    assert_eq((uint8_t)0x00, gic_cpu_target_mask(&dev, false));
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(0);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x00, gic_target_bit_get(0));
    }

    /* cpu_id out of range: single-core and multi-core both FATAL */
    mock_reset_typer(0x001fu);
    mock_cpu_count = 1;
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(AARCH64_GICV2_MAX_CPUS);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x00, gic_target_bit_get(AARCH64_GICV2_MAX_CPUS));
    }

    mock_reset();
    mock_cpu_count = 4;
    const uint8_t b02[] = { 0x02 };
    set_itargetsr_bytes(b02, sizeof(b02));
    if (setjmp(fatal_jb) == 0) {
        fatal_armed = 1;
        gic_target_bit_init(AARCH64_GICV2_MAX_CPUS + 1);
        fatal_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint8_t)0x00, gic_target_bit_get(AARCH64_GICV2_MAX_CPUS + 1));
    }
}

static void suite_mask_out_of_range_guard(void)
{
    TEST_SUITE("M7.3: out-of-range mask bit triggers violation hook");
    mock_reset();
    mock_cpu_count = 4;
    const uint8_t b01[] = { 0x01 };
    set_itargetsr_bytes(b01, sizeof(b01));
    gic_target_bit_init(0);

    /* in-range mask 正常发送，不触发 hook */
    ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ 0x1 } });
    assert_eq((uint32_t)(3u | (0x01u << 16)), gicd_mock[M_GICD_SGIR / 4]);

    /* bit >= AARCH64_GICV2_MAX_CPUS：hook 触发，SGIR 不写 */
    mock_reset();
    if (setjmp(oor_jb) == 0) {
        oor_armed = 1;
        ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ UINT64_C(1) << 63 } });
        oor_armed = 0;
        assert_true(0);
    } else {
        assert_true(1);
        assert_eq((uint32_t)0, gicd_mock[M_GICD_SGIR / 4]);
    }
}

static int slurp_file(const char *path, char **out_buf)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) { *out_buf = NULL; return -1; }
    size_t cap = 4096, n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { close(fd); *out_buf = NULL; return -1; }
    for (;;) {
        if (n + 1024 > cap) {
            char *nb = (char *)realloc(buf, cap * 2);
            if (!nb) { free(buf); close(fd); *out_buf = NULL; return -1; }
            buf = nb; cap *= 2;
        }
        ssize_t got = read(fd, buf + n, 1024);
        if (got < 0) { free(buf); close(fd); *out_buf = NULL; return -1; }
        n += (size_t)got;
        if (got == 0) break;
    }
    close(fd);
    buf[n] = '\0';
    *out_buf = buf;
    return 0;
}

static void suite_source_scan_no_fixed_base(void)
{
    TEST_SUITE("source scan: ipi.c has no fixed GIC_DIST_BASE assignment");
    char *buf = NULL;
    assert_eq(0, slurp_file(OS01_KERNEL_SRC "/kernel/arch/aarch64/intr/ipi.c",
                            &buf));
    assert_true(buf != NULL);

    bool fixed_base_assign = false;
    /* 逐行等价 grep -E "GIC_DIST_BASE\s*="：固定基址字面赋值 = 禁止 */
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *hit = strstr(line, "GIC_DIST_BASE");
        if (!hit) continue;
        const char *p = hit + strlen("GIC_DIST_BASE");
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '=') fixed_base_assign = true;
    }
    free(buf);
    assert_true(!fixed_base_assign);
}


static jmp_buf panic_jb;
static int panic_armed;
void ipi_panic_unsupported_vector(uint32_t vector)
{
    (void)vector;
    if (panic_armed) {
        panic_armed = 0;
        longjmp(panic_jb, 1);
    }
    fprintf(stderr, "ipi fatal hook outside armed test\n");
    exit(2);
}

static void fn_single_core_razwi(void) { run_isolated(suite_single_core_razwi, "single_core_razwi"); }
static void fn_single_core_multi_iface_ok(void) { run_isolated(suite_single_core_multi_iface_ok, "single_core_multi_iface_ok"); }
static void fn_single_core_multi_iface_zero_fatal(void) { run_isolated(suite_single_core_multi_iface_zero_fatal, "single_core_multi_iface_zero_fatal"); }
static void fn_multi_core_non_identity(void) { run_isolated(suite_multi_core_non_identity, "multi_core_non_identity"); }
static void fn_duplicate_claim_fatal(void) { run_isolated(suite_duplicate_claim_fatal, "duplicate_claim_fatal"); }
static void fn_fatal_cases(void) { run_isolated(suite_fatal_cases, "fatal_cases"); }
static void fn_mask_out_of_range_guard(void) { run_isolated(suite_mask_out_of_range_guard, "mask_out_of_range_guard"); }
static void suite_sgi_mapping(void)
{
    (void)("ipi_broadcast TLB -> SGI 3 (FILTER_LIST)");

    /* Case 2: mask=0b10, inject(1,0x02) → SGIR = 3 | 0x02<<16 | 0<<24 */
    mock_reset();
    gic_target_bit_inject(1, 0x02);
    ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ 0x2 } });
    assert_eq((uint32_t)((3u << 0) | (0x02u << 16) | (0u << 24)),
              gicd_mock[M_GICD_SGIR / 4]);
    assert_eq((uint32_t)0x20003u, gicd_mock[M_GICD_SGIR / 4]);

    /* mask 多位求或：CPU0=0x01 + CPU1=0x02 → targets byte 0x03 */
    mock_reset();
    gic_target_bit_inject(0, 0x01);
    gic_target_bit_inject(1, 0x02);
    ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ 0x3 } });
    assert_eq((uint32_t)(3u | (0x03u << 16)), gicd_mock[M_GICD_SGIR / 4]);
}

static void suite_empty_mask(void)
{
    (void)("ipi_broadcast empty mask writes no SGIR");
    mock_reset();
    ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ 0 } });
    assert_eq((uint32_t)0, gicd_mock[M_GICD_SGIR / 4]);
}

static void suite_resched_vector(void)
{
    (void)("ipi_broadcast RESCHED -> SGI 4 (P2)");
    /* mask=0b10 + inject(1,0x02) → SGIR = (sgi=4) | (0x02 << 16) */
    mock_reset();
    gic_target_bit_inject(1, 0x02);
    ipi_broadcast(IPI_VECTOR_RESCHED, &(cpumask_t){ .bits = &(uint64_t){ 0x2 } });
    assert_eq((uint32_t)((4u << 0) | (0x02u << 16) | (0u << 24)),
              gicd_mock[M_GICD_SGIR / 4]);
    /* TLB mapping unchanged: 0x40 still maps to SGI 3. */
    mock_reset();
    gic_target_bit_inject(1, 0x02);
    ipi_broadcast(IPI_VECTOR_TLB, &(cpumask_t){ .bits = &(uint64_t){ 0x2 } });
    assert_eq((uint32_t)((3u << 0) | (0x02u << 16)), gicd_mock[M_GICD_SGIR / 4]);
}

static void suite_mm_quiesce_vector(void)
{
    (void)("ipi_broadcast MM_QUIESCE (0x42) -> SGI 5");
    mock_reset();
    gic_target_bit_inject(1, 0x02);
    ipi_broadcast(AARCH64_IPI_VECTOR_MM_QUIESCE,
                  &(cpumask_t){ .bits = &(uint64_t){ 0x2 } });
    assert_eq((uint32_t)((5u << 0) | (0x02u << 16) | (0u << 24)),
              gicd_mock[M_GICD_SGIR / 4]);
}

static void suite_unsupported_vector(void)
{
    (void)("ipi_broadcast unsupported vector panics (0x43)");
    mock_reset();
    gic_target_bit_inject(1, 0x02);
    if (setjmp(panic_jb) == 0) {
        panic_armed = 1;
        ipi_broadcast(0x43, &(cpumask_t){ .bits = &(uint64_t){ 0x2 } });   /* 期望 kpanic → longjmp (0x42 已映射) */
        panic_armed = 0;
        assert_true(0);             /* 未 panic = 失败 */
    } else {
        assert_true(1);
        assert_eq((uint32_t)0, gicd_mock[M_GICD_SGIR / 4]);
    }
}


static void fn_sgi_mapping(void) { run_isolated(suite_sgi_mapping, "sgi_mapping"); }
static void fn_empty_mask(void) { run_isolated(suite_empty_mask, "empty_mask"); }
static void fn_resched_vector(void) { run_isolated(suite_resched_vector, "resched_vector"); }
static void fn_mm_quiesce_vector(void) { run_isolated(suite_mm_quiesce_vector, "mm_quiesce_vector"); }
static void fn_unsupported_vector(void) { run_isolated(suite_unsupported_vector, "unsupported_vector"); }

HOST_CASE(aarch64_ipi_suite, single_core_razwi, NULL, fn_single_core_razwi, NULL);
HOST_CASE(aarch64_ipi_suite, single_core_multi_iface_ok, NULL, fn_single_core_multi_iface_ok, NULL);
HOST_CASE(aarch64_ipi_suite, single_core_multi_iface_zero_fatal, NULL, fn_single_core_multi_iface_zero_fatal, NULL);
HOST_CASE(aarch64_ipi_suite, multi_core_non_identity, NULL, fn_multi_core_non_identity, NULL);
HOST_CASE(aarch64_ipi_suite, duplicate_claim_fatal, NULL, fn_duplicate_claim_fatal, NULL);
HOST_CASE(aarch64_ipi_suite, fatal_cases, NULL, fn_fatal_cases, NULL);
HOST_CASE(aarch64_ipi_suite, mask_out_of_range_guard, NULL, fn_mask_out_of_range_guard, NULL);
HOST_CASE(aarch64_ipi_suite, source_scan_no_fixed_base, NULL, suite_source_scan_no_fixed_base, NULL);
HOST_CASE(aarch64_ipi_suite, sgi_mapping, NULL, fn_sgi_mapping, NULL);
HOST_CASE(aarch64_ipi_suite, empty_mask, NULL, fn_empty_mask, NULL);
HOST_CASE(aarch64_ipi_suite, resched_vector, NULL, fn_resched_vector, NULL);
HOST_CASE(aarch64_ipi_suite, mm_quiesce_vector, NULL, fn_mm_quiesce_vector, NULL);
HOST_CASE(aarch64_ipi_suite, unsupported_vector, NULL, fn_unsupported_vector, NULL);


/* =========================================================================
 * Folded from test_aarch64_resched_sgi.c: P2 resched SGI4 & CNTP PPI EOI
 * ========================================================================= */
#define M_GICC_IAR  0x00C
#define M_GICC_EOIR 0x010
#define M_CNTP_PPI  30u

static unsigned resch_eoi_write_count;
static uint32_t resch_eoi_write_values[8];
#define M_GICD_CTLR       0x000
#define M_GICD_TYPER      0x004
#define M_GICD_IIDR       0x008
#define M_GICD_IGROUPR    0x080
#define M_GICD_ISENABLER  0x100
#define M_GICD_ICENABLER  0x180
#define M_GICD_ISPENDR    0x200
#define M_GICD_ICPENDR    0x280
#define M_GICD_IPRIORITYR 0x400
#define M_GICD_ITARGETSR  0x800
#define M_GICC_CTLR       0x000
#define M_GICC_PMR        0x004

#define GIC_DRV_MMIO_LOG_MAX 128
struct gic_drv_mmio_op {
    bool is_write;
    const volatile uint32_t *addr;
    uint32_t value;
};
static struct gic_drv_mmio_op gic_drv_mmio_log[GIC_DRV_MMIO_LOG_MAX];
static unsigned gic_drv_mmio_log_count;
static bool gic_drv_drop_pmr_write;
static uint32_t gic_drv_pmr_read_mask = 0xffu;
static unsigned gic_drv_eoir_write_count;

static void gic_drv_mmio_trace_reset(void)
{
    gic_drv_mmio_log_count = 0;
    gic_drv_drop_pmr_write = false;
    gic_drv_pmr_read_mask = 0xffu;
    gic_drv_eoir_write_count = 0;
}

static void gic_drv_mmio_log_push(bool is_write, volatile uint32_t *address, uint32_t value)
{
    if (gic_drv_mmio_log_count < GIC_DRV_MMIO_LOG_MAX) {
        gic_drv_mmio_log[gic_drv_mmio_log_count].is_write = is_write;
        gic_drv_mmio_log[gic_drv_mmio_log_count].addr = address;
        gic_drv_mmio_log[gic_drv_mmio_log_count].value = value;
        gic_drv_mmio_log_count++;
    }
}

void gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    gic_drv_mmio_log_push(true, address, value);
    if (address == &gicc_mock[M_GICC_EOIR / 4]) {
        if (resch_eoi_write_count < 8) {
            resch_eoi_write_values[resch_eoi_write_count] = value;
        }
        resch_eoi_write_count++;
        gic_drv_eoir_write_count++;
    }
    if (gic_drv_drop_pmr_write && address == &gicc_mock[M_GICC_PMR / 4]) {
        return;
    }
    if (address == &gicc_mock[M_GICC_PMR / 4]) {
        *address = value & gic_drv_pmr_read_mask;
        return;
    }
    *address = value;
}

uint32_t gic_host_mmio_read(volatile uint32_t *address)
{
    uint32_t val = *address;
    gic_drv_mmio_log_push(false, address, val);
    return val;
}

static uint64_t resch_mock_need_slot;
uint64_t *aarch64_resched_need_slot(void) { return &resch_mock_need_slot; }

static int resch_mock_schedule_calls;
void schedule(void) { resch_mock_schedule_calls++; }

static int resch_mock_lock_calls;
void mock_record_lock_op(void *l, int is_lock) { (void)l; (void)is_lock; resch_mock_lock_calls++; }

static int resch_tlb_handler_calls;
static void resch_tlb_spy(uint32_t intid, uint64_t param, struct pt_regs *regs)
{ (void)intid; (void)param; (void)regs; resch_tlb_handler_calls++; }

static int resch_ppi_handler_calls;
static void resch_ppi_spy(uint32_t intid, uint64_t param, struct pt_regs *regs)
{ (void)intid; (void)param; (void)regs; resch_ppi_handler_calls++; }

static uint32_t resch_rd(const uint32_t *m, uint32_t off) { return m[off / 4]; }

static void resch_mock_reset(void)
{
    mock_cpu_count = 4;
    for (unsigned i = 0; i < 0x400; ++i) gicd_mock[i] = 0;
    for (unsigned i = 0; i < 0x20; ++i) gicc_mock[i] = 0;
    gicd_mock[0x004 / 4] = 0x1f;
    gicd_mock[0x008 / 4] = 0x0200143b;
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    gic_unregister_handler(3);
    gic_unregister_handler(4);
    gic_unregister_handler(M_CNTP_PPI);
    assert_eq(0, gic_register_handler(3, resch_tlb_spy, 0, "tlb-spy"));
    resch_eoi_write_count = 0;
    resch_mock_need_slot = 0;
    resch_mock_schedule_calls = 0;
    resch_mock_lock_calls = 0;
    resch_tlb_handler_calls = 0;
    resch_ppi_handler_calls = 0;
}

static void suite_raw_iar_eoi(void)
{
    resch_mock_reset();
    assert_eq(0, gic_register_handler(4, aarch64_resched_sgi_handler, 0, "resched"));
    gicc_mock[M_GICC_IAR / 4] = (1u << 10) | 4u;
    struct pt_regs *regs = NULL;
    gic_dev_dispatch(&dev, regs);
    assert_eq((uint32_t)((1u << 10) | 4u), resch_rd(gicc_mock, M_GICC_EOIR));
    assert_eq(1, resch_eoi_write_count);
    assert_eq((1u << 10) | 4u, resch_eoi_write_values[0]);
    assert_eq(1, (int)resch_mock_need_slot);
    assert_eq(0, resch_mock_schedule_calls);
    assert_eq(0, resch_mock_lock_calls);
}

static void suite_tlb_not_regressed(void)
{
    resch_mock_reset();
    gicc_mock[M_GICC_IAR / 4] = (2u << 10) | 3u;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, resch_eoi_write_count);
    assert_eq((2u << 10) | 3u, resch_eoi_write_values[0]);
    assert_eq(1, resch_tlb_handler_calls);
    assert_eq((uint32_t)((2u << 10) | 3u), resch_rd(gicc_mock, M_GICC_EOIR));
    assert_eq(0, (int)resch_mock_need_slot);
}

static void suite_duplicate_sgi_merges(void)
{
    resch_mock_reset();
    assert_eq(0, gic_register_handler(4, aarch64_resched_sgi_handler, 0, "resched"));
    gicc_mock[M_GICC_IAR / 4] = 4u;
    gic_dev_dispatch(&dev, NULL);
    uint32_t eoi_after_first = resch_rd(gicc_mock, M_GICC_EOIR);
    gicc_mock[M_GICC_IAR / 4] = 4u;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)resch_mock_need_slot);
    assert_eq(0, resch_mock_schedule_calls);
    assert_eq(2, resch_eoi_write_count);
    assert_eq(4, resch_eoi_write_values[0]);
    assert_eq(4, resch_eoi_write_values[1]);
    (void)eoi_after_first;
}

static void suite_spurious_no_eoi(void)
{
    resch_mock_reset();
    gicc_mock[M_GICC_IAR / 4] = 0x3ffu;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(0, resch_eoi_write_count);
    assert_eq((uint32_t)0, resch_rd(gicc_mock, M_GICC_EOIR));
}

static void suite_ppi_eoi_once(void)
{
    resch_mock_reset();
    assert_eq(0, gic_register_handler(M_CNTP_PPI, resch_ppi_spy, 0, "cntp-ppi"));
    gicc_mock[M_GICC_IAR / 4] = (2u << 10) | M_CNTP_PPI;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, resch_eoi_write_count);
    assert_eq((2u << 10) | M_CNTP_PPI, resch_eoi_write_values[0]);
    assert_eq((uint32_t)((2u << 10) | M_CNTP_PPI), resch_rd(gicc_mock, M_GICC_EOIR));
    assert_eq(1, resch_ppi_handler_calls);
    assert_eq(0, (int)resch_mock_need_slot);
    assert_eq(0, resch_mock_schedule_calls);
}

static void suite_ppi_spurious_not_eoied(void)
{
    resch_mock_reset();
    assert_eq(0, gic_register_handler(M_CNTP_PPI, resch_ppi_spy, 0, "cntp-ppi"));
    gicc_mock[M_GICC_IAR / 4] = 0x3ffu;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(0, resch_eoi_write_count);
    assert_eq(0, resch_ppi_handler_calls);
    assert_eq((uint32_t)0, resch_rd(gicc_mock, M_GICC_EOIR));
}

HOST_CASE(aarch64_ipi_suite, resched_raw_iar_eoi, NULL, suite_raw_iar_eoi, NULL);
HOST_CASE(aarch64_ipi_suite, resched_tlb_not_regressed, NULL, suite_tlb_not_regressed, NULL);
HOST_CASE(aarch64_ipi_suite, resched_duplicate_sgi_merges, NULL, suite_duplicate_sgi_merges, NULL);
HOST_CASE(aarch64_ipi_suite, resched_spurious_no_eoi, NULL, suite_spurious_no_eoi, NULL);
HOST_CASE(aarch64_ipi_suite, resched_ppi_eoi_once, NULL, suite_ppi_eoi_once, NULL);
HOST_CASE(aarch64_ipi_suite, resched_ppi_spurious_not_eoied, NULL, suite_ppi_spurious_not_eoied, NULL);


/* =========================================================================
 * Folded from test_gic_probe.c: gic_clobber_probe encoding contract
 * ========================================================================= */
static void gic_probe_mock_reset(uint32_t typer_itlines)
{
    for (unsigned i = 0; i < 0x400; ++i) gicd_mock[i] = 0;
    for (unsigned i = 0; i < 0x20; ++i) gicc_mock[i] = 0;
    gicd_mock[0x004 / 4] = typer_itlines & 0x1fu;
    gicd_mock[0x008 / 4] = 0x0200143b;          /* QEMU virt GICv2 IIDR */
}

static void suite_send_sgi_self_sgi2_encoding(void)
{
    gic_probe_mock_reset(2);
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    gic_send_sgi(&dev, 2, 0, GICD_SGIR_FILTER_SELF);
    uint32_t sgir = gicd_mock[M_GICD_SGIR / 4];
    assert_eq((int)0x02000002, (int)sgir);
    assert_eq(2, (int)(sgir & 0xfu));
    assert_eq(2, (int)((sgir >> 24) & 0x3u));
}

static int gic_probe_slurp_file(const char *path, char **out_buf)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { *out_buf = NULL; return -1; }
    size_t cap = 4096, n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(fp); return -1; }
    for (;;) {
        if (n + 1024 > cap) {
            size_t nc = cap * 2;
            char *nb = (char *)realloc(buf, nc);
            if (!nb) { free(buf); fclose(fp); return -1; }
            buf = nb; cap = nc;
        }
        size_t got = fread(buf + n, 1, 1024, fp);
        n += got;
        if (got < 1024) break;
    }
    fclose(fp);
    buf[n] = '\0';
    *out_buf = buf;
    return 0;
}

static void suite_irq_probe_asm_produces_target(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/kernel/arch/aarch64/intr/irq_probe.c",
             OS01_KERNEL_SRC);
    char *src = NULL;
    int rc = gic_probe_slurp_file(path, &src);
    if (rc != 0 || !src) {
        printf("  [FAIL] irq_probe.c missing — expected file present "
               "(Task 2.2 GREEN must create it)\n");
        __test_stats.failed++; __test_stats.total++;
        return;
    }
    bool has_sgi_imm = strstr(src, "#2") != NULL || strstr(src, "#0x2") != NULL;
    bool has_self_filter = strstr(src, "lsl #24") != NULL
                        || strstr(src, "lsl #16") != NULL;
    bool buggy_literal = strstr(src, "x10, #0x200") != NULL
                       && strstr(src, "#0x0002, lsl #16") != NULL;
    if (buggy_literal) {
        printf("  [FAIL] irq_probe.c asm contains the known-buggy literal\n");
        __test_stats.failed++; __test_stats.total++;
        free(src);
        return;
    }
    if (!has_sgi_imm) {
        printf("  [FAIL] irq_probe.c asm has no immediate matching SGI 2\n");
        __test_stats.failed++; __test_stats.total++;
        free(src);
        return;
    }
    if (!has_self_filter) {
        printf("  [FAIL] irq_probe.c asm has no lsl #24 or lsl #16 shift\n");
        __test_stats.failed++; __test_stats.total++;
        free(src);
        return;
    }
    __test_stats.passed++; __test_stats.total++;
    free(src);
}

HOST_CASE(aarch64_ipi_suite, gic_probe_send_sgi_self_sgi2_encoding, NULL, suite_send_sgi_self_sgi2_encoding, NULL);
HOST_CASE(aarch64_ipi_suite, gic_probe_irq_probe_asm_produces_target, NULL, suite_irq_probe_asm_produces_target, NULL);


/* =========================================================================
 * Folded from test_gic_driver.c: GICv2 driver unit tests
 * ========================================================================= */
static uint32_t gic_drv_trace_storage[8];
int gic_platform_describe(struct gic_platform_desc *out)
{
    memset(out, 0, sizeof(*out));
    out->is_v3 = false;
    out->cntp_ppi = 30u;
    return 0;
}
void *gic_platform_alloc(size_t bytes)
{
    return bytes <= sizeof(gic_drv_trace_storage) ? gic_drv_trace_storage : NULL;
}
void gic_platform_free(void *ptr) { (void)ptr; }
void gic_init_fatal(uint32_t cpu_id)
{
    fprintf(stderr, "gic_init_fatal outside expectation cpu=%u\n", cpu_id);
    exit(2);
}

static unsigned gic_drv_count_mmio_range(bool is_write, const uint32_t *base,
                                         uint32_t off_start, uint32_t off_end)
{
    unsigned count = 0;
    for (unsigned i = 0; i < gic_drv_mmio_log_count; i++) {
        if (gic_drv_mmio_log[i].is_write != is_write) continue;
        if (gic_drv_mmio_log[i].addr >= base + off_start / 4u &&
            gic_drv_mmio_log[i].addr < base + off_end / 4u) {
            count++;
        }
    }
    return count;
}

static int gic_drv_find_write_index(const volatile uint32_t *addr, uint32_t value)
{
    for (unsigned i = 0; i < gic_drv_mmio_log_count; i++) {
        if (gic_drv_mmio_log[i].is_write && gic_drv_mmio_log[i].addr == addr &&
            gic_drv_mmio_log[i].value == value) {
            return (int)i;
        }
    }
    return -1;
}

static void gic_drv_mock_reset_typer(uint32_t typer)
{
    for (unsigned i = 0; i < 0x400; ++i) gicd_mock[i] = 0;
    for (unsigned i = 0; i < 0x20; ++i) gicc_mock[i] = 0;
    gicd_mock[M_GICD_TYPER / 4] = typer;
    gicd_mock[M_GICD_IIDR / 4] = 0x0200143b;
    gic_drv_mmio_trace_reset();
    gic_driver_set_unexpected(NULL);
    gic_driver_set_cpu_index(NULL);
}

static void gic_drv_mock_reset(uint32_t typer_itlines)
{
    gic_drv_mock_reset_typer(typer_itlines & 0x1f);
}
static uint32_t gic_drv_rd(const uint32_t *m, uint32_t off) { return m[off / 4]; }

static uint32_t gic_drv_hit_intid;
static uint64_t gic_drv_hit_param;
static uint32_t gic_drv_hit_calls;
static void gic_drv_probe_handler(uint32_t intid, uint64_t param, struct pt_regs *regs)
{ (void)regs; gic_drv_hit_intid = intid; gic_drv_hit_param = param; ++gic_drv_hit_calls; }

static uint32_t gic_drv_unexpected_hits;
static uint32_t gic_drv_unexpected_last;
static void gic_drv_probe_unexpected(uint32_t intid)
{ ++gic_drv_unexpected_hits; gic_drv_unexpected_last = intid; }

static uint32_t gic_drv_mock_cpu_index;
static uint32_t gic_drv_mock_cpu_index_calls;
static uint32_t gic_drv_probe_cpu_index(void)
{ ++gic_drv_mock_cpu_index_calls; return gic_drv_mock_cpu_index; }

static void gic_drv_suite_prepare_targets(void)
{
    assert_eq(0, gic_prepare_targets(8));
    assert_eq(8u, gic_driver_trace_capacity());
}

static void gic_drv_suite_init(void)
{
    TEST_SUITE("gic_dev_init");
    gic_drv_mock_reset(2);                                   /* ITLinesNumber=2 → 96 intids */
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    assert_eq(96, (int)dev.nr_intids);
    gic_drv_mock_reset(2); gicd_mock[M_GICD_IIDR / 4] = 0;   /* IIDR=0 → 拒绝 */
    assert_true(gic_dev_init(&dev, gicd_mock, gicc_mock) != 0);
    assert_true(gic_dev_init(&dev, 0, gicc_mock) != 0);      /* NULL gicd */
    assert_true(gic_dev_init(&dev, gicd_mock, 0) != 0);      /* NULL gicc */
}

static void gic_drv_suite_classify(void)
{
    TEST_SUITE("gic_irq_type");
    assert_eq(GIC_IRQ_SGI, gic_irq_type(0));
    assert_eq(GIC_IRQ_SGI, gic_irq_type(15));
    assert_eq(GIC_IRQ_PPI, gic_irq_type(16));
    assert_eq(GIC_IRQ_PPI, gic_irq_type(30));        /* CNTP */
    assert_eq(GIC_IRQ_SPI, gic_irq_type(32));
    assert_eq(GIC_IRQ_SPI, gic_irq_type(33));        /* PL011 RX */
    assert_eq(GIC_IRQ_SPI, gic_irq_type(1019));
    assert_eq(GIC_IRQ_INVALID, gic_irq_type(1020));
    assert_eq(GIC_IRQ_INVALID, gic_irq_type(1023));
    assert_eq(GIC_IRQ_INVALID, gic_irq_type(4000));
}

static void gic_drv_suite_enable(void)
{
    TEST_SUITE("enable/disable/priority/targets");
    gic_drv_mock_reset(2); gic_dev_init(&dev, gicd_mock, gicc_mock);
    /* SPI 33: ISENABLER[1] bit1, 优先级字节 33, 目标 byte → cpu0。
     * R2-2: byte 寄存器地址 = BASE + (33/4)*4 = BASE + 32; 33%4=1 → >>8。 */
    assert_eq(0, gic_irq_config(&dev, 33, true, 0x00, 0x01));
    assert_eq((uint32_t)(1u << 1), gic_drv_rd(gicd_mock, M_GICD_ISENABLER + 4));
    assert_eq(0x00u, (gic_drv_rd(gicd_mock, M_GICD_IPRIORITYR + 32) >> 8) & 0xff);
    assert_eq(0x01u, (gic_drv_rd(gicd_mock, M_GICD_ITARGETSR + 32) >> 8) & 0xff);
    assert_eq(0u, gic_drv_rd(gicd_mock, M_GICD_IGROUPR + 4) & (1u << 1));   /* 组0 */
    /* disable 走 ICENABLER */
    assert_eq(0, gic_irq_disable(&dev, 33));
    assert_eq((uint32_t)(1u << 1), gic_drv_rd(gicd_mock, M_GICD_ICENABLER + 4));
    /* 越界拒绝 */
    assert_true(gic_irq_enable(&dev, 96) != 0);      /* == nr_intids */
    assert_true(gic_irq_enable(&dev, 2000) != 0);
}

static void gic_drv_suite_registry(void)
{
    TEST_SUITE("handler registry");
    gic_drv_mock_reset(2); (void)gic_dev_init(&dev, gicd_mock, gicc_mock);
    gic_unregister_handler(35);                       /* 未注册 → 容错 */
    assert_eq(0, gic_register_handler(35, gic_drv_probe_handler, 0x1234, "t35"));
    assert_true(gic_register_handler(35, gic_drv_probe_handler, 0, "dup") != 0);
    assert_true(gic_register_handler(96, gic_drv_probe_handler, 0, "oor") != 0);
    uint64_t param = 0;
    assert_true((uintptr_t)gic_get_handler(35, &param) == (uintptr_t)gic_drv_probe_handler);
    assert_eq(0x1234, (int)param);
    assert_true(gic_get_handler(36, &param) == 0);
    assert_eq(0, gic_unregister_handler(35));
    assert_true(gic_get_handler(35, &param) == 0);
}

static void gic_drv_suite_ack_eoi(void)
{
    TEST_SUITE("IAR/EOIR roundtrip + per-CPU trace");
    (void)gic_prepare_targets(8);
    gic_drv_mock_reset(2); gic_dev_init(&dev, gicd_mock, gicc_mock);
    uint32_t iar = (2u << 10) | 35u;                  /* SGI 风格: CPUID=2 */
    gicc_mock[M_GICC_IAR / 4] = iar;
    assert_eq((int)iar, (int)gic_ack(&dev));          /* 原始值, 含 CPUID */
    assert_eq((int)iar, (int)dev.dbg_last_iar);       /* 单槽 trace（无 hook 时） */
    gic_eoi(&dev, iar);
    assert_eq((int)iar, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));  /* 原样写回 — D7 修复 */
    /* per-CPU trace (R2-6): 注入 cpu-index hook 后, ack 写本 CPU 槽,
     * 单槽字段照写（向后兼容）, 其他核槽不受影响。 */
    gic_driver_set_cpu_index(gic_drv_probe_cpu_index);
    gic_drv_mock_cpu_index = 3; gicc_mock[M_GICC_IAR / 4] = (3u << 10) | 7u;
    assert_eq(0xC07, (int)gic_ack(&dev));
    assert_eq(0xC07, (int)gic_driver_trace_get(3));   /* 本 CPU 槽 */
    assert_eq(0, (int)gic_driver_trace_get(0));       /* 其他槽仍为 0 */
    gic_drv_mock_cpu_index = 0; gicc_mock[M_GICC_IAR / 4] = 99u;
    assert_eq(99, (int)gic_ack(&dev));
    assert_eq(99, (int)gic_driver_trace_get(0));
    assert_eq(0xC07, (int)gic_driver_trace_get(3));   /* 旧槽不被跨"核"覆写 */
    assert_true(gic_drv_mock_cpu_index_calls >= 2);
    gic_driver_set_cpu_index(NULL);                   /* 清除 → 回退单槽路径 */
    gicc_mock[M_GICC_IAR / 4] = 55u;
    assert_eq(55, (int)gic_ack(&dev));
    assert_eq(55, (int)dev.dbg_last_iar);
    gicc_mock[M_GICC_IAR / 4] = 1023;                 /* spurious */
    assert_eq(1023, (int)gic_ack(&dev));
}

static void gic_drv_suite_dispatch(void)
{
    TEST_SUITE("gic_dev_dispatch (NULL regs)");
    gic_drv_mock_reset(2); gic_dev_init(&dev, gicd_mock, gicc_mock);
    gic_drv_hit_calls = 0; gic_drv_unexpected_hits = 0;
    assert_eq(0, gic_register_handler(35, gic_drv_probe_handler, 0x5678, "d35"));
    gicc_mock[M_GICC_IAR / 4] = 35;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)gic_drv_hit_calls);
    assert_eq(35, (int)gic_drv_hit_intid);
    assert_eq(0x5678, (int)gic_drv_hit_param);
    assert_eq(35, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));   /* handler 后 EOI */
    /* spurious: 不写 EOIR、不调 handler、不触发 unexpected */
    gicc_mock[M_GICC_IAR / 4] = 1023; gicc_mock[M_GICC_EOIR / 4] = 0;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)gic_drv_hit_calls);
    assert_eq(0, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));
    assert_eq(0, (int)gic_drv_unexpected_hits);
    /* unexpected: 无 handler → unexpected_cb(intid) + 仍 EOI（防 GIC 锁死,
     * 对齐 time.c:105-115 语义）。R1-3: 回调可注入/可清除 */
    gic_driver_set_unexpected(gic_drv_probe_unexpected);
    gicc_mock[M_GICC_IAR / 4] = 60;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)gic_drv_hit_calls);
    assert_eq(60, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));
    assert_eq(1, (int)gic_drv_unexpected_hits);
    assert_eq(60, (int)gic_drv_unexpected_last);
    gic_driver_set_unexpected(NULL);                  /* 清除后不再触发 */
    gicc_mock[M_GICC_IAR / 4] = 61;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)gic_drv_unexpected_hits);
    assert_eq(61, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));
    /* dispatch-CPUID case (R1-9): CPUID=3 的 SGI 7 走真实 dispatch 路径,
     * handler 只见低 10 位, EOIR mock 必须等于完整 0xC07 */
    assert_eq(0, gic_register_handler(7, gic_drv_probe_handler, 0, "d7"));
    gicc_mock[M_GICC_IAR / 4] = (3u << 10) | 7u;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(7, (int)gic_drv_hit_intid);
    assert_eq(0xC07, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));
    gic_unregister_handler(35);
    gic_unregister_handler(7);
}

static uint8_t mock_v2_target_byte(uint32_t cpu)
{
    if (cpu == 0u) return 0x04u;
    if (cpu == 1u) return 0x08u;
    return 0u;
}

static void gic_drv_suite_sgi(void)
{
    TEST_SUITE("SGIR + set/clear pending");
    gic_drv_mock_reset(2); gic_dev_init(&dev, gicd_mock, gicc_mock);
    gic_send_sgi(&dev, 5, 0x03, GICD_SGIR_FILTER_LIST);
    assert_eq((int)(((0u << 24) | (3u << 16) | 5u)), (int)gic_drv_rd(gicd_mock, M_GICD_SGIR));
    gic_send_sgi(&dev, 0, 0, GICD_SGIR_FILTER_OTHERS);
    assert_eq((int)(1u << 24), (int)gic_drv_rd(gicd_mock, M_GICD_SGIR));
    gic_send_sgi(&dev, 1, 0x01, GICD_SGIR_FILTER_LIST);   /* AP1→BSP 回发编码 */
    assert_eq((int)((1u << 16) | 1u), (int)gic_drv_rd(gicd_mock, M_GICD_SGIR));

    /* gic_send_sgi_mask GICv2: default identity fallback vs banked target hook */
    cpumask_t mask = {0};
    assert_eq(0, cpumask_alloc_n(&mask, 8u));
    cpumask_set(0u, &mask);
    cpumask_set(1u, &mask);
    gic_driver_set_v2_target_byte(NULL);
    gic_send_sgi_mask(&dev, 2u, &mask, GICD_SGIR_FILTER_LIST);
    assert_eq((int)((0x03u << 16) | 2u), (int)gic_drv_rd(gicd_mock, M_GICD_SGIR));
    gic_driver_set_v2_target_byte(mock_v2_target_byte);
    gic_send_sgi_mask(&dev, 2u, &mask, GICD_SGIR_FILTER_LIST);
    assert_eq((int)((0x0cu << 16) | 2u), (int)gic_drv_rd(gicd_mock, M_GICD_SGIR));
    gic_driver_set_v2_target_byte(NULL);
    cpumask_free(&mask);

    gic_set_pending(&dev, 40);                        /* ISPENDR 测试注入 (R1-2) */
    assert_eq((uint32_t)(1u << 8), gic_drv_rd(gicd_mock, M_GICD_ISPENDR + 4));
    gic_clear_pending(&dev, 40);                      /* ICPENDR 测试拆除 (R1-2) */
    assert_eq((uint32_t)(1u << 8), gic_drv_rd(gicd_mock, M_GICD_ICPENDR + 4));
}

static void gic_drv_suite_cpu_iface(void)
{
    TEST_SUITE("cpu interface enable");
    gic_drv_mock_reset(2); gic_dev_init(&dev, gicd_mock, gicc_mock);
    assert_eq(0, gic_dev_cpu_enable(&dev));
    assert_eq(0xffu, gic_drv_rd(gicc_mock, M_GICC_PMR));
    assert_eq(1u, gic_drv_rd(gicc_mock, M_GICC_CTLR));
}

static void gic_drv_suite_security_views_and_pmr(void)
{
    TEST_SUITE("security views, IGROUPR, PMR readback & write order");

    /* 1. Group 0 view: TYPER = 0x001f (SecurityExtn=0, CPUNumber=0 => 1 iface, 1020 intids) */
    gic_drv_mock_reset_typer(0x001fu);
    for (unsigned i = 0; i < 32; i++) {
        gicd_mock[M_GICD_IGROUPR / 4 + i] = 0xffffffffu;
    }
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    assert_false(dev.security_extn);
    assert_eq(1, (int)dev.nr_cpu_interfaces);
    assert_eq(1020, (int)dev.nr_intids);

    gic_drv_mmio_trace_reset();
    gic_dev_dist_enable(&dev);
    assert_eq(0, gic_irq_config(&dev, 33, true, 0x00, 0x01));
    assert_true(gic_drv_count_mmio_range(false, gicd_mock, M_GICD_IGROUPR, M_GICD_IGROUPR + 0x80) >= 1);
    assert_true(gic_drv_count_mmio_range(true, gicd_mock, M_GICD_IGROUPR, M_GICD_IGROUPR + 0x80) >= 1);
    assert_eq(0u, gic_drv_rd(gicd_mock, M_GICD_IGROUPR + 4) & (1u << 1));
    assert_eq(0, gic_dev_cpu_enable(&dev));
    assert_eq(1u, gic_drv_rd(gicd_mock, M_GICD_CTLR));
    assert_eq(1u, gic_drv_rd(gicc_mock, M_GICC_CTLR));
    int pmr_w = gic_drv_find_write_index(&gicc_mock[M_GICC_PMR / 4], 0xffu);
    int ctlr_w = gic_drv_find_write_index(&gicc_mock[M_GICC_CTLR / 4], 1u);
    assert_true(pmr_w >= 0 && ctlr_w >= 0 && pmr_w < ctlr_w);

    /* 2. Group 1 view: TYPER = 0x041f (SecurityExtn=1, CPUNumber=0 => 1 iface, 1020 intids) */
    gic_drv_mock_reset_typer(0x041fu);
    for (unsigned i = 0; i < 32; i++) {
        gicd_mock[M_GICD_IGROUPR / 4 + i] = 0xffffffffu;
    }
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    assert_true(dev.security_extn);
    assert_eq(1, (int)dev.nr_cpu_interfaces);
    assert_eq(1020, (int)dev.nr_intids);

    gic_drv_mmio_trace_reset();
    gic_dev_dist_enable(&dev);
    assert_eq(0, gic_irq_config(&dev, 33, true, 0x00, 0x01));
    assert_eq(0u, gic_drv_count_mmio_range(false, gicd_mock, M_GICD_IGROUPR, M_GICD_IGROUPR + 0x80));
    assert_eq(0u, gic_drv_count_mmio_range(true, gicd_mock, M_GICD_IGROUPR, M_GICD_IGROUPR + 0x80));
    assert_eq(0xffffffffu, gic_drv_rd(gicd_mock, M_GICD_IGROUPR + 4));
    assert_eq(0, gic_dev_cpu_enable(&dev));
    assert_eq(1u, gic_drv_rd(gicd_mock, M_GICD_CTLR));
    assert_eq(1u, gic_drv_rd(gicc_mock, M_GICC_CTLR));
    pmr_w = gic_drv_find_write_index(&gicc_mock[M_GICC_PMR / 4], 0xffu);
    ctlr_w = gic_drv_find_write_index(&gicc_mock[M_GICC_CTLR / 4], 1u);
    assert_true(pmr_w >= 0 && ctlr_w >= 0 && pmr_w < ctlr_w);

    /* SGIR NSATT bit (bit 15) must always be 0 */
    gic_send_sgi(&dev, 5, 0x03, GICD_SGIR_FILTER_LIST);
    assert_eq(0u, gic_drv_rd(gicd_mock, M_GICD_SGIR) & (1u << 15));

    /* 3. Partial NS-visible PMR readback (e.g. 0xf8) succeeds */
    gic_drv_mock_reset_typer(0x047fu); /* SecurityExtn=1, CPUNumber=3 => 4 ifaces */
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    assert_eq(4, (int)dev.nr_cpu_interfaces);
    gic_drv_pmr_read_mask = 0xf8u;
    assert_eq(0, gic_dev_cpu_enable(&dev));
    assert_eq(0xf8u, gic_drv_rd(gicc_mock, M_GICC_PMR));
    assert_eq(1u, gic_drv_rd(gicc_mock, M_GICC_CTLR));

    /* 4. Dropped PMR write / all-zero PMR readback fails (-1) and leaves GICC_CTLR disabled */
    gic_drv_mock_reset_typer(0x041fu);
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    gic_drv_drop_pmr_write = true;
    assert_eq(-1, gic_dev_cpu_enable(&dev));
    assert_eq(0u, gic_drv_rd(gicc_mock, M_GICC_CTLR));

    gic_drv_mock_reset_typer(0x041fu);
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    gic_drv_pmr_read_mask = 0x00u;
    assert_eq(-1, gic_dev_cpu_enable(&dev));
    assert_eq(0u, gic_drv_rd(gicc_mock, M_GICC_CTLR));
}

static void gic_drv_suite_boundaries_and_special_intids(void)
{
    TEST_SUITE("handler boundaries, unused slots, and 1020-1023");
    gic_drv_mock_reset_typer(0x001fu); /* 1020 intids */
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));

    /* Test unused slots across SGI/PPI/SPI up to 1019 */
    const uint32_t test_ids[] = { 5u, 15u, 16u, 29u, 31u, 1019u };
    for (unsigned i = 0; i < sizeof(test_ids) / sizeof(test_ids[0]); i++) {
        uint32_t id = test_ids[i];
        uint64_t expected_param = 0xabc00u + id;
        gic_drv_hit_calls = 0;
        gic_drv_hit_intid = 0xffffffffu;
        gic_drv_hit_param = 0;
        assert_eq(0, gic_register_handler(id, gic_drv_probe_handler, expected_param, "slot"));
        assert_eq(-2, gic_register_handler(id, gic_drv_probe_handler, 0, "dup"));
        gicc_mock[M_GICC_IAR / 4] = id;
        gic_dev_dispatch(&dev, NULL);
        assert_eq(1, (int)gic_drv_hit_calls);
        assert_eq((int)id, (int)gic_drv_hit_intid);
        assert_true(gic_drv_hit_param == expected_param);
        assert_eq((int)id, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));
        assert_eq(0, gic_unregister_handler(id));
        assert_eq(-3, gic_unregister_handler(id));
        /* Reuse slot */
        assert_eq(0, gic_register_handler(id, gic_drv_probe_handler, expected_param + 1u, "reuse"));
        assert_eq(0, gic_unregister_handler(id));
    }

    /* Raw SGI IAR 0xc05 (CPUID=3, intid=5) */
    assert_eq(0, gic_register_handler(5u, gic_drv_probe_handler, 0x55u, "sgi5"));
    gic_drv_hit_calls = 0;
    gicc_mock[M_GICC_IAR / 4] = 0xc05u;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)gic_drv_hit_calls);
    assert_eq(5, (int)gic_drv_hit_intid);
    assert_eq(0xc05, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));
    assert_eq(0, gic_unregister_handler(5u));

    /* 1019 unregistered: unexpected callback + EOIR write */
    gic_drv_unexpected_hits = 0;
    gic_drv_unexpected_last = 0;
    gic_driver_set_unexpected(gic_drv_probe_unexpected);
    gic_drv_mmio_trace_reset();
    gicc_mock[M_GICC_IAR / 4] = 1019u;
    gic_dev_dispatch(&dev, NULL);
    assert_eq(1, (int)gic_drv_unexpected_hits);
    assert_eq(1019, (int)gic_drv_unexpected_last);
    assert_eq(1u, gic_drv_eoir_write_count);
    assert_eq(1019, (int)gic_drv_rd(gicc_mock, M_GICC_EOIR));

    /* Special INTIDs 1020-1023: no handler lookup/call, no unexpected, no EOIR */
    for (uint32_t sp = 1020u; sp <= 1023u; sp++) {
        gic_drv_hit_calls = 0;
        gic_drv_unexpected_hits = 0;
        gic_drv_mmio_trace_reset();
        gicc_mock[M_GICC_EOIR / 4] = 0;
        gicc_mock[M_GICC_IAR / 4] = sp;
        gic_dev_dispatch(&dev, NULL);
        assert_eq(0, (int)gic_drv_hit_calls);
        assert_eq(0, (int)gic_drv_unexpected_hits);
        assert_eq(0u, gic_drv_eoir_write_count);
        assert_eq(0u, gic_drv_rd(gicc_mock, M_GICC_EOIR));
    }
    gic_driver_set_unexpected(NULL);

    /* TYPER=0 => nr_intids=32: 31 allowed, 32 rejected */
    gic_drv_mock_reset_typer(0x0000u);
    assert_eq(0, gic_dev_init(&dev, gicd_mock, gicc_mock));
    assert_eq(32, (int)dev.nr_intids);
    assert_eq(0, gic_register_handler(31u, gic_drv_probe_handler, 0, "ok31"));
    assert_eq(-1, gic_register_handler(32u, gic_drv_probe_handler, 0, "bad32"));
    assert_eq(0, gic_irq_enable(&dev, 31u));
    assert_eq(-1, gic_irq_enable(&dev, 32u));
    assert_eq(0, gic_unregister_handler(31u));
}


HOST_CASE(aarch64_ipi_suite, gic_driver_prepare_targets, NULL, gic_drv_suite_prepare_targets, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_init, NULL, gic_drv_suite_init, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_classify, NULL, gic_drv_suite_classify, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_enable, NULL, gic_drv_suite_enable, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_registry, NULL, gic_drv_suite_registry, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_ack_eoi, NULL, gic_drv_suite_ack_eoi, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_dispatch, NULL, gic_drv_suite_dispatch, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_sgi, NULL, gic_drv_suite_sgi, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_cpu_iface, NULL, gic_drv_suite_cpu_iface, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_security_views_and_pmr, NULL, gic_drv_suite_security_views_and_pmr, NULL);
HOST_CASE(aarch64_ipi_suite, gic_driver_boundaries_and_special_intids, NULL, gic_drv_suite_boundaries_and_special_intids, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

