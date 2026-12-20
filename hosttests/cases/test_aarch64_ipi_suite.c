/* @os01-test
 * id: test_aarch64_ipi_suite
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: nightly
 * link: aarch64-ipi-suite
 * scenarios: [sched.p2.aarch64_resched_sgi, intr.gic.probe]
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
void gic_host_mmio_write(volatile uint32_t *address, uint32_t value)
{
    *address = value;
    if (address == &gicc_mock[M_GICC_EOIR / 4]) {
        if (resch_eoi_write_count < 8) {
            resch_eoi_write_values[resch_eoi_write_count] = value;
        }
        resch_eoi_write_count++;
    }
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

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
