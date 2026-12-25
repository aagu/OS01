/* @os01-test
 * id: test_pmm_slab_lock_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: pmm-slab-lock-suite
 * scenarios: [memory.pmm.basic, memory.slab.lock_path]
 */
/* Aggregated PMM basic & slab lock path host suite. */
#include "test_framework.h"

#include <string.h>
#include <stdint.h>
#include <stdlib.h>

#define PAGE_2M_SHIFT  21
#define PAGE_2M_SIZE (1UL << PAGE_2M_SHIFT)
#define TOTAL_PAGES 128
#define ZONE_NORMAL (1 << 1)

typedef struct Page {
    uint64_t phy_address;
    uint64_t attribute;
    uint64_t reference_count;
    struct Zone *zone;
    uint64_t total_pages_link;
} Page_t;

typedef struct Zone {
    uint64_t page_free_count;
    uint64_t page_using_count;
    uint64_t zone_start_address;
    uint64_t zone_end_address;
} Zone_t;

static Page_t pages[TOTAL_PAGES];
static uint64_t bits[(TOTAL_PAGES + 63) / 64];
static Zone_t zone;

static void setup(void) {
    memset(pages, 0, sizeof(pages));
    memset(bits, 0x00, sizeof(bits)); /* all pages free */
    memset(&zone, 0, sizeof(zone));
    zone.zone_start_address = 0;
    zone.zone_end_address = TOTAL_PAGES * PAGE_2M_SIZE;
    zone.page_free_count = TOTAL_PAGES;
    for (int i = 0; i < TOTAL_PAGES; i++) {
        pages[i].phy_address = (uint64_t)i * PAGE_2M_SIZE;
        pages[i].zone = &zone;
    }
}

static Page_t *alloc_one(void) {
    for (int i = 0; i < TOTAL_PAGES; i++) {
        uint64_t word_idx = (unsigned)i / 64;
        uint64_t bit_idx = (unsigned)i % 64;
        if (!(bits[word_idx] & (1UL << bit_idx))) {
            bits[word_idx] |= (1UL << bit_idx);
            zone.page_using_count++;
            zone.page_free_count--;
            pages[i].attribute = 1;
            return &pages[i];
        }
    }
    return NULL;
}

static void test_pmm_alloc_one(void) {
    setup();
    assert_eq(zone.page_free_count, TOTAL_PAGES);
    Page_t *p = alloc_one();
    assert_not_null(p);
    assert_eq(zone.page_using_count, 1);
    assert_eq(zone.page_free_count, TOTAL_PAGES - 1);
}

static void test_pmm_alloc_distinct(void) {
    setup();
    Page_t *p1 = alloc_one();
    Page_t *p2 = alloc_one();
    assert_not_null(p1);
    assert_not_null(p2);
    assert_true(p1 != p2);
}

static void test_pmm_alloc_all(void) {
    setup();
    int count = 0;
    while (alloc_one()) count++;
    assert_eq(count, TOTAL_PAGES);
    assert_eq(zone.page_free_count, 0);
    assert_eq(alloc_one(), NULL); /* no more */
}

static void test_pmm_bits_map(void) {
    setup();
    assert_eq(bits[0], 0UL);  /* all free initially */
    Page_t *p = alloc_one();   /* alloc page 0 */
    assert_not_null(p);
    assert_true(bits[0] & 1);  /* bit 0 set */
    assert_eq(bits[0], 1UL);
}


HOST_CASE(pmm_slab_lock_suite, test_pmm_alloc_one, NULL, test_pmm_alloc_one, NULL);
HOST_CASE(pmm_slab_lock_suite, test_pmm_alloc_distinct, NULL, test_pmm_alloc_distinct, NULL);
HOST_CASE(pmm_slab_lock_suite, test_pmm_alloc_all, NULL, test_pmm_alloc_all, NULL);
HOST_CASE(pmm_slab_lock_suite, test_pmm_bits_map, NULL, test_pmm_bits_map, NULL);

/* ── slab_lock_path cases ── */

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>

#ifndef OS01_KERNEL_SRC
#error "Define OS01_KERNEL_SRC to the kernel source root (e.g. -DOS01_KERNEL_SRC=\"/path/to/repo\")"
#endif

#define SLAB_C_PATH OS01_KERNEL_SRC "/kernel/memory/slab.c"

static char *slab_text = NULL;

/* Slurp whole file into a malloc'd NUL-terminated buffer.
 * Uses the fread-grow pattern (matches test_gic_marker_lines.c) because
 * the OS01 libc/include/stdio.h shim doesn't expose fseek/ftell/SEEK_END/
 * SEEK_SET — only fopen, fread, fclose, fseeko. */
static int read_file(const char *path, char **out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t cap = 4096;
    size_t n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(f); return -1; }
    for (;;) {
        if (n + 1024 > cap) {
            size_t new_cap = cap * 2;
            char *nb = (char *)realloc(buf, new_cap);
            if (!nb) { free(buf); fclose(f); return -1; }
            buf = nb;
            cap = new_cap;
        }
        size_t got = fread(buf + n, 1, 1024, f);
        n += got;
        if (got < 1024) break;  /* EOF or error */
    }
    fclose(f);
    buf[n] = '\0';
    *out = buf;
    return 0;
}

/* Returns 1 if any `__asm__ __volatile__("...")` block contains the token
 * as a bare word (i.e., whitespace or quote boundary either side).
 * v4 fix for v3 review item 12: only matches inside asm string literals. */
static int asm_string_contains_token(const char *src, const char *token) {
    const char *p = src;
    while ((p = strstr(p, "__asm__")) != NULL) {
        const char *volatile_kw = strstr(p, "__volatile__");
        if (!volatile_kw) break;
        const char *q = strchr(volatile_kw, '"');
        if (!q) { p = volatile_kw + 1; continue; }
        q++;  /* past opening quote */
        const char *end = strchr(q, '"');
        if (!end) { p = q; continue; }
        /* search token as a whole word inside [q, end) */
        size_t tlen = strlen(token);
        for (const char *s = q; s + tlen <= end; s++) {
            if (strncmp(s, token, tlen) != 0) continue;
            int left_ok  = (s == q) || (!isalnum((unsigned char)s[-1]) && s[-1] != '_');
            int right_ok = (s + tlen == end) || (!isalnum((unsigned char)s[tlen]) && s[tlen] != '_');
            if (left_ok && right_ok) return 1;
        }
        p = end + 1;
    }
    return 0;
}

static int contains_arch_irq_call(const char *src, const char *fn) {
    return strstr(src, fn) != NULL ? 1 : 0;
}

static void test_slab_lock_path_no_inline_asm_tokens(void) {
    if (read_file(SLAB_C_PATH, &slab_text) != 0) {
        printf("  (cannot read %s; skipping)\n", SLAB_C_PATH);
        return;
    }
    assert_eq(asm_string_contains_token(slab_text, "pushfq"), 0);
    assert_eq(asm_string_contains_token(slab_text, "popfq"),  0);
    /* cli/sti are forbidden in asm strings but may appear in comments;
     * the bare-substring scan would false-positive on identifiers like
     * "client" or "testing"; the asm-string matcher scopes correctly. */
    assert_eq(asm_string_contains_token(slab_text, "cli"), 0);
    assert_eq(asm_string_contains_token(slab_text, "sti"), 0);
}

static void test_slab_lock_path_uses_arch_irq_api(void) {
    if (!slab_text) {
        if (read_file(SLAB_C_PATH, &slab_text) != 0) {
            printf("  (cannot read %s; skipping)\n", SLAB_C_PATH);
            return;
        }
    }
    assert_eq(contains_arch_irq_call(slab_text, "arch_local_irq_save"),  1);
    assert_eq(contains_arch_irq_call(slab_text, "arch_local_irq_restore"), 1);
}


HOST_CASE(pmm_slab_lock_suite, test_slab_lock_path_no_inline_asm_tokens, NULL, test_slab_lock_path_no_inline_asm_tokens, NULL);
HOST_CASE(pmm_slab_lock_suite, test_slab_lock_path_uses_arch_irq_api, NULL, test_slab_lock_path_uses_arch_irq_api, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
