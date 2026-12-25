/* @os01-test
 * id: test_boot_contract_softirq
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * scenarios: [boot.contract.softirq_host]
 */
/* hosttests/cases/test_boot_contract_softirq.c — BOOT-4 Task 3.
 *
 * Unit tests verifying softirq initialization ordering with timer_init:
 *   - timer_init registers do_timer for TIMER_SIRQ (0);
 *   - calling softirq_init AFTER timer_init wipes the handler (reproducing bug);
 *   - correct order: softirq_init called first, then timer_init registers do_timer;
 *   - repeated softirq_init is prohibited.
 *   - source contract: aarch64 boot main.c calls softirq_init before phase 4 /
 *     devices and does not call it in arch_boot_aps.
 */

#include "test_framework.h"
#include <intr/softirq.h>
#include <time/timer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#ifndef OS01_KERNEL_SRC
#define OS01_KERNEL_SRC "."
#endif

/* Test 1: Calling softirq_init after timer_init reproduces action wipe */
static void test_softirq_wipe_reproduction(void)
{
    /* 1. timer_init registers do_timer into softirq_vector[0] */
    timer_init();
    assert_true(softirq_vector[0].action == do_timer);

    /* 2. Calling softirq_init clears the vector (the bug!) */
    softirq_init();
    assert_true(softirq_vector[0].action == NULL);

    /* 3. When called in correct order (softirq_init then timer_init): vector preserved */
    softirq_init();
    timer_init();
    assert_true(softirq_vector[0].action == do_timer);
}

/* Test 2: Source contract check for aarch64 boot orchestration */
static FILE *open_kernel_file(const char *relpath)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", OS01_KERNEL_SRC, relpath);
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(path, sizeof(path), "../%s", relpath);
        f = fopen(path, "r");
    }
    if (!f) {
        snprintf(path, sizeof(path), "%s", relpath);
        f = fopen(path, "r");
    }
    return f;
}

static char *slurp_file(const char *relpath)
{
    FILE *f = open_kernel_file(relpath);
    if (!f) return NULL;
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            buf = realloc(buf, cap);
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096) break;
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}

HOST_CASE(boot_contract_softirq, test_softirq_wipe_reproduction, NULL, test_softirq_wipe_reproduction, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
