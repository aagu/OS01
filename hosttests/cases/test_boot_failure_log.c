/* @os01-test
 * id: test_boot_failure_log
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * scenarios: [boot.failure.log_host]
 */
/* hosttests/cases/test_boot_failure_log.c — BOOT-3 Task 1.
 *
 * Verifies the boot failure logging boundary over the UNIFIED log core:
 *   - Compiles the REAL kernel/core/boot_failure.c.
 *   - Compiles the REAL kernel/log/log.c with LOG_TARGET_SERIAL=1
 *     (shared by both arches since DUP-10; vsnprintf comes from host libc).
 *   - Captures log output via a mock write_serial_unlocked() byte sink.
 *   - Simulates arch_local_irq_disable() and arch_cpu_halt() with setjmp/longjmp.
 *   - Asserts INT64_MIN formatting without overflow.
 *   - Asserts every specifier is consumed (no literal %d/%ld leaks).
 *   - Asserts IRQ is disabled BEFORE halt in boot_failure_stop.
 */

#include "test_framework.h"
#include <core/boot_failure.h>
#include <device/inspect.h>
#include <driver/serial.h>
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
#include <stdio.h>

#define INT64_MIN_VAL (-9223372036854775807LL - 1LL)

/* Capture buffer */
static char capture_buf[4096];
static size_t capture_len = 0;

static int irq_disabled = 0;
static int halt_reached = 0;
static int irq_disabled_at_halt = 0;

static jmp_buf halt_jmp;
static int jump_on_halt = 0;

/* Capture sink: kernel/log/log.c emits each formatted byte via
 * write_serial_unlocked() while holding serial_lock (a no-op on the
 * host — there is no UART here). */
spinlock_T serial_lock = SPINLOCK_INIT;

void write_serial_unlocked(char c)
{
    if (capture_len + 1 < sizeof(capture_buf)) {
        capture_buf[capture_len++] = c;
        capture_buf[capture_len] = '\0';
    }
}

/* Arch mocks */
void arch_local_irq_disable(void)
{
    irq_disabled = 1;
}

void arch_cpu_halt(void)
{
    halt_reached++;
    irq_disabled_at_halt = irq_disabled;
    if (jump_on_halt) {
        longjmp(halt_jmp, 1);
    }
}

static void reset_capture(void)
{
    capture_len = 0;
    capture_buf[0] = '\0';
    irq_disabled = 0;
    halt_reached = 0;
    irq_disabled_at_halt = 0;
    jump_on_halt = 0;
}

static void test_stop_int64_min(void)
{
    reset_capture();
    jump_on_halt = 1;

    if (setjmp(halt_jmp) == 0) {
        boot_failure_stop("subsys", "timer", INT64_MIN_VAL, 4, -1);
    }

    assert_eq(1, halt_reached);
    assert_eq(1, irq_disabled_at_halt);
    assert_true(strncmp(
        capture_buf,
        "[boot-3] FATAL stage=subsys component=timer rc=-9223372036854775808 phase=4 cpu=-1\n",
        strlen("[boot-3] FATAL stage=subsys component=timer rc=-9223372036854775808 phase=4 cpu=-1\n")
    ) == 0);
    assert_true(strstr(capture_buf, "[boot-3] root_diag ") != NULL);
    assert_null(strstr(capture_buf, "%d"));
    assert_null(strstr(capture_buf, "%ld"));
}

static void test_stop_negative_rc(void)
{
    reset_capture();
    jump_on_halt = 1;

    if (setjmp(halt_jmp) == 0) {
        boot_failure_stop("fs", "root", -5, -1, -1);
    }

    assert_eq(1, halt_reached);
    assert_eq(1, irq_disabled_at_halt);
    assert_true(strncmp(
        capture_buf,
        "[boot-3] FATAL stage=fs component=root rc=-5 phase=-1 cpu=-1\n",
        strlen("[boot-3] FATAL stage=fs component=root rc=-5 phase=-1 cpu=-1\n")
    ) == 0);
    assert_true(strstr(capture_buf, "[boot-3] root_diag ") != NULL);
    assert_true(strstr(capture_buf, " err=-5\n") != NULL);
}

static void test_stop_with_cpu(void)
{
    reset_capture();
    jump_on_halt = 1;

    if (setjmp(halt_jmp) == 0) {
        boot_failure_stop("percpu", "lapic", -16, 3, 2);
    }

    assert_eq(1, halt_reached);
    assert_eq(1, irq_disabled_at_halt);
    assert_true(strncmp(
        capture_buf,
        "[boot-3] FATAL stage=percpu component=lapic rc=-16 phase=3 cpu=2\n",
        strlen("[boot-3] FATAL stage=percpu component=lapic rc=-16 phase=3 cpu=2\n")
    ) == 0);
    assert_true(strstr(capture_buf, "[boot-3] root_diag ") != NULL);
    assert_true(strstr(capture_buf, " err=-16\n") != NULL);
}

static void test_warn_int64_min_and_negative(void)
{
    reset_capture();
    jump_on_halt = 0;

    boot_failure_warn("subsys", "optional-mod", INT64_MIN_VAL, 5, 0);

    assert_eq(0, halt_reached);
    assert_eq(0, irq_disabled);
    assert_str_eq(
        "[boot-3] WARN stage=subsys component=optional-mod rc=-9223372036854775808 phase=5 cpu=0\n",
        capture_buf
    );
    assert_null(strstr(capture_buf, "%d"));
    assert_null(strstr(capture_buf, "%ld"));
}

static void test_null_stage_and_component(void)
{
    reset_capture();
    jump_on_halt = 1;

    if (setjmp(halt_jmp) == 0) {
        boot_failure_stop(NULL, NULL, 0, 0, 0);
    }

    assert_eq(1, halt_reached);
    assert_true(strncmp(
        capture_buf,
        "[boot-3] FATAL stage=unknown component=unknown rc=0 phase=0 cpu=0\n",
        strlen("[boot-3] FATAL stage=unknown component=unknown rc=0 phase=0 cpu=0\n")
    ) == 0);
    assert_true(strstr(capture_buf, "[boot-3] root_diag ") != NULL);
    assert_true(strstr(capture_buf, " err=0\n") != NULL);
}

size_t device_inspect_format_root_diag(char *buf, size_t cap, int64_t fatal_rc)
{
    int n = snprintf(buf, cap,
                     "root_diag stage=root_match source=first-disk candidates=1 disk=hda part=hda2 err=%d",
                     (int)fatal_rc);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0u;
}

static void test_stop_emits_root_diag(void)
{
    reset_capture();
    jump_on_halt = 1;

    if (setjmp(halt_jmp) == 0) {
        boot_failure_stop("fs", "root", -5, -1, -1);
    }

    assert_eq(1, halt_reached);
    assert_true(strstr(capture_buf, "[boot-3] FATAL stage=fs component=root rc=-5 phase=-1 cpu=-1\n") != NULL);
    assert_true(strstr(capture_buf, "[boot-3] root_diag stage=") != NULL);
    assert_true(strstr(capture_buf, " err=-5\n") != NULL);
}

void _log_info_impl(const char *fmt, ...);

static void test_log_hex_and_long_long(void)
{
    reset_capture();
    _log_info_impl("[gicv3-its] ready: base=0x%llx dev_bits=%u pta=%u\n",
                   (unsigned long long)0x8080000ULL, 16u, 0u);
    assert_str_eq("[gicv3-its] ready: base=0x8080000 dev_bits=16 pta=0\n",
                  capture_buf);

    /* Unified formatter semantics (DUP-10): %lx/%llX are plain hex with
     * no implicit "0x" prefix — the legacy aarch64 mini-formatter added
     * one to %lx, which this pin now guards against regressing. */
    reset_capture();
    _log_info_impl("llx=%016llx llX=%llX llu=%llu lld=%lld ld=%ld lx=%lx lX=%08lX\n",
                   (unsigned long long)0x1234abcdefULL,
                   (unsigned long long)0xdeadbeefULL,
                   (unsigned long long)18446744073709551615ULL,
                   (long long)INT64_MIN_VAL,
                   (long)-42L,
                   (unsigned long)0x8080000UL,
                   (unsigned long)0xabUL);
    assert_str_eq(
        "llx=0000001234abcdef llX=DEADBEEF llu=18446744073709551615 "
        "lld=-9223372036854775808 ld=-42 lx=8080000 lX=000000AB\n",
        capture_buf);
}

HOST_CASE(boot_failure_log, test_stop_int64_min, NULL, test_stop_int64_min, NULL);
HOST_CASE(boot_failure_log, test_stop_negative_rc, NULL, test_stop_negative_rc, NULL);
HOST_CASE(boot_failure_log, test_stop_with_cpu, NULL, test_stop_with_cpu, NULL);
HOST_CASE(boot_failure_log, test_warn_int64_min_and_negative, NULL, test_warn_int64_min_and_negative, NULL);
HOST_CASE(boot_failure_log, test_null_stage_and_component, NULL, test_null_stage_and_component, NULL);
HOST_CASE(boot_failure_log, test_stop_emits_root_diag, NULL, test_stop_emits_root_diag, NULL);
HOST_CASE(boot_failure_log, test_log_hex_and_long_long, NULL, test_log_hex_and_long_long, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
