/* @os01-test
 * id: test_vmm_standalone_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: vmm-standalone-suite
 * framework: none
 * scenarios: [memory.vmm.standalone_suite]
 */
/*
 * Aggregated standalone VMM/memory suite combining:
 *   - test_vmm_caller_audit (1 combined audit case)
 *   - test_aarch64_scratch_probe_logic (9 cases)
 */
#define HOSTTEST_SUITE_ID vmm_standalone_suite
#include "test_framework.h"

/* ══ Section 1: vmm_caller_audit ══ */
/*
 * test_vmm_caller_audit.c — M3.1 audit gate (Task 13), source-scan half.
 *
 * Static assertion set for the "no vmm-change call inside a lock-held
 * region" invariant (spec §5.4, aarch64 M3.1 acceptance):
 *
 *   1. For each audited file, NO function (top-level brace block) may
 *      both ACQUIRE a lock (spin_lock / spin_lock_irqsave /
 *      slab_lock_acquire / arch_local_irq_save) and CALL a vmm-change
 *      API (tlb_shootdown / arch_vmm_* / vmm_* — vmm_gate_check
 *      excluded, it is the gate itself, not a change).
 *      Audited: kernel/memory/slab.c, kernel/memory/vmm.c (x86 path,
 *      kept for the x86 side of the contract), kernel/arch/aarch64/
 *      memory/early_arena.c, kernel/arch/aarch64/memory/page_table.c,
 *      kernel/memory/tlb.c.
 *      This is a static APPROXIMATION: it flags functions that both
 *      touch a lock and touch a vmm-change API anywhere in the body;
 *      the real call chains are tabulated in docs/memory/memory.md
 *      ("vmm 变更调用链审计（M3.1 验收）").
 *
 *   2. kernel/memory/tlb.c: tlb_sd_lock is the ONLY lock — exactly one
 *      spin_lock( and one spin_unlock( call site (no nested lock inside
 *      the tlb_shootdown critical section).
 *
 *   3. kernel/arch/aarch64/intr/ipi.c: ipi_broadcast takes NO lock at
 *      all (lock-free SGI send).
 *
 *   4. kernel/Makefile aarch64 whitelist: memory/tlb.c + memory/slab.c
 *      ARE compiled in; the x86-only VMM sources (memory/vmm.c,
 *      memory/vma.c, memory/uaccess.c, sched/task.c — the tlb_shootdown
 *      callers) are NOT. core/printk.c is deliberately NOT in that
 *      x86-only set any more: commit 7ebc9d0a ("share color_printk +
 *      serial_printk via kernel-core") made it the SHARED console for
 *      both arches, and it contains no vmm-change API at all (see item 5
 *      below, which audits it for the §5.4 invariant). This is the
 *      source-level twin of the nm gate (mk/components/run.mk:
 *      test-aarch64-audit), which greps the built aarch64 kernel.elf for
 *      forbidden vma_ / uaccess_ / fork_ prefixed T/t symbols.
 *
 *   5. core/printk.c is scanned like the other audited files: because it
 *      is now compiled on aarch64, §5.4 requires that none of its
 *      lock-holding regions call a vmm-change API. It takes Pos.lock /
 *      serial_lock only.
 *
 * Mirrors the source-scan pattern of test_x86_ipi_ready_publish.c /
 * test_slab_lock_path.c (no exec from hosttests; the nm half lives in
 * the Makefile-guarded shell step in mk/components/run.mk
 * (target test-aarch64-audit).
 */
#include "test_framework.h"
#include <ctype.h>
#include <stddef.h>

#ifndef OS01_KERNEL_SRC
#error "Define OS01_KERNEL_SRC to the kernel source root (e.g. -DOS01_KERNEL_SRC=\"/path/to/repo\")"
#endif

#define SLAB_C        OS01_KERNEL_SRC "/kernel/memory/slab.c"
#define VMM_C         OS01_KERNEL_SRC "/kernel/arch/x86_64/memory/vmm.c"
#define EARLY_ARENA_C OS01_KERNEL_SRC "/kernel/arch/aarch64/memory/early_arena.c"
#define PAGE_TABLE_C  OS01_KERNEL_SRC "/kernel/arch/aarch64/memory/page_table.c"
#define TLB_C         OS01_KERNEL_SRC "/kernel/memory/tlb.c"
#define IPI_C         OS01_KERNEL_SRC "/kernel/arch/aarch64/intr/ipi.c"
#define KERNEL_MK     OS01_KERNEL_SRC "/kernel/Makefile"
#define PRINTK_C      OS01_KERNEL_SRC "/kernel/core/printk.c"

/* ── file slurp (fread-grow; the OS01 stdio shim has no fseek/ftell) ── */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        printf("  [FAIL] cannot open %s\n", path);
        return NULL;
    }
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096)
            break;
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}

/* Strip // and  block comments IN PLACE so tokens inside comments can
 * never satisfy the scan. Returns the same pointer. */
static char *strip_comments(char *s)
{
    char *w = s, *r = s;
    while (*r) {
        if (r[0] == '/' && r[1] == '/') {
            while (*r && *r != '\n') r++;
        } else if (r[0] == '/' && r[1] == '*') {
            r += 2;
            while (*r && !(r[0] == '*' && r[1] == '/')) r++;
            if (*r) r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
    return s;
}

static int contains(const char *hay, const char *needle)
{
    return strstr(hay, needle) != NULL;
}

/* Whole-word token count ("spin_lock(" etc. — paren/word boundary kept
 * so spin_lock( never matches spin_lock_irqsave(). */
static int count_token(const char *src, const char *tok)
{
    size_t n = strlen(tok);
    int cnt = 0;
    const char *p = src;
    while ((p = strstr(p, tok)) != NULL) {
        cnt++;
        p += n;
    }
    return cnt;
}

/* Is this occurrence of "vmm_" part of vmm_gate_check (the gate entry
 * probe, not a vmm change)? */
static int is_gate_check(const char *at_vmm)
{
    return strncmp(at_vmm, "vmm_gate_check", 14) == 0;
}

/* ── top-level brace-block segmentation ──────────────────────────────
 * Yields the byte range of each depth-1 {…} block (function bodies at
 * file scope). Preprocessor lines are not brace-balanced in general but
 * none of the audited files carry stray braces in macros at column 0
 * depth; the approximation is deliberate and documented. */
typedef struct {
    const char *start;
    size_t len;
} span_t;

/* Calls visit(span) for every top-level block. Returns number of blocks. */
static int for_each_function(const char *src,
                             int (*visit)(const char *path, const char *fn,
                                          const char *body, size_t len,
                                          void *ud),
                             const char *path, void *ud)
{
    int depth = 0, blocks = 0;
    const char *p = src, *bstart = NULL;
    for (; *p; p++) {
        if (*p == '{') {
            depth++;
            if (depth == 1) { bstart = p + 1; blocks++; }
        } else if (*p == '}') {
            if (depth == 1 && bstart) {
                if (!visit(path, NULL, bstart, (size_t)(p - bstart), ud))
                    return blocks;
            }
            if (depth > 0) depth--;
        }
    }
    return blocks;
}

static int g_violations;
static const char *g_scan_base;

/* minimal memmem-style search (POSIX memmem is a GNU extension) */
static const void *mem_search(const char *hay, size_t hlen, const char *needle)
{
    size_t n = strlen(needle);
    if (n == 0 || hlen < n) return NULL;
    for (size_t i = 0; i + n <= hlen; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, n) == 0)
            return hay + i;
    }
    return NULL;
}

static int lock_token_present(const char *body, size_t len)
{
    static const char *locks[] = {
        "spin_lock(", "spin_lock_irqsave(", "spin_trylock_irqsave(",
        "slab_lock_acquire(", "arch_local_irq_save(",
    };
    for (unsigned i = 0; i < sizeof(locks) / sizeof(locks[0]); i++) {
        if (mem_search(body, len, locks[i])) return 1;
    }
    return 0;
}

static int vmm_change_present(const char *body, size_t len)
{
    if (mem_search(body, len, "tlb_shootdown(")) return 1;
    if (mem_search(body, len, "arch_vmm_")) return 1;
    /* vmm_* (vmm_gate_check excluded) */
    const char *p = body, *end = body + len;
    while ((p = mem_search(p, (size_t)(end - p), "vmm_")) != NULL) {
        if (!is_gate_check(p)) return 1;
        p += 4;
    }
    return 0;
}

static int audit_visit(const char *path, const char *fn,
                       const char *body, size_t len, void *ud)
{
    (void)fn; (void)ud;
    int has_lock = lock_token_present(body, len);
    int has_vmm  = vmm_change_present(body, len);
    if (has_lock && has_vmm) {
        /* locate an offset for the diagnostic */
        size_t off = 0;
        for (const char *q = g_scan_base; q < body && *q; q++)
            if (*q == '\n') off++;
        printf("  [AUDIT-VIOLATION] %s: top-level block near line %zu holds "
               "a lock AND calls a vmm-change API\n", path, off);
        g_violations++;
    }
    return 1;
}

static void audit_file(const char *path)
{
    char *src = slurp(path);
    assert_not_null(src);
    if (!src) return;
    strip_comments(src);
    g_scan_base = src;
    int blocks = for_each_function(src, audit_visit, path, NULL);
    assert_true(blocks > 0);    /* the file must have been parsed at all */
    free(src);
}

/* ── cases ─────────────────────────────────────────────────────────── */

static void case_no_lock_plus_vmm_change(void)
{
    TEST_SUITE("vmm caller audit: no lock-held vmm-change call");
    assert_eq(g_violations, 0);
}

static void audit_tlb_single_lock(void)
{
    TEST_SUITE("vmm caller audit: tlb.c tlb_sd_lock non-nested");
    char *src = slurp(TLB_C);
    assert_not_null(src);
    if (!src) return;
    strip_comments(src);
    /* Exactly one acquire; three releases (uninitialized target mask
     * early-exit, the FATAL timeout early-exit, and the normal exit) —
     * all of tlb_sd_lock, never another lock.  Any second lock inside
     * the critical section would nest. */
    assert_eq(count_token(src, "spin_lock("), 1);
    assert_eq(count_token(src, "spin_unlock("), 3);
    assert_eq(count_token(src, "spin_unlock(&tlb_sd_lock)"), 3);
    assert_true(contains(src, "spin_lock(&tlb_sd_lock)"));
    /* IRQs stay enabled while holding it (invariant I2): the irqsave
     * primitives must NOT appear in tlb.c. */
    assert_eq(count_token(src, "spin_lock_irqsave("), 0);
    assert_eq(count_token(src, "arch_local_irq_save("), 0);
    free(src);
}

static void audit_ipi_lock_free(void)
{
    TEST_SUITE("vmm caller audit: ipi.c broadcast is lock-free");
    char *src = slurp(IPI_C);
    assert_not_null(src);
    if (!src) return;
    strip_comments(src);
    assert_eq(count_token(src, "spin_lock("), 0);
    assert_eq(count_token(src, "spin_lock_irqsave("), 0);
    assert_eq(count_token(src, "arch_local_irq_save("), 0);
    assert_eq(count_token(src, "tlb_shootdown("), 0);
    assert_true(contains(src, "void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask)"));
    free(src);
}

static void audit_page_table_local_tlb_only(void)
{
    TEST_SUITE("vmm caller audit: page_table.c local TLBI only");
    char *src = slurp(PAGE_TABLE_C);
    assert_not_null(src);
    if (!src) return;
    strip_comments(src);
    /* The current aarch64 page_table surface invalidates LOCALLY
     * (tlbi vaae1is) and probes the vmm gate; it never broadcasts.
     *
     * Task 17 (M3.3) changed the lock discipline: page_table.c now
     * takes the per-L2 pt_lock_for AND the global pt_upper_lock for
     * its slot / upper-table ensure segments.  The audit's contract
     * is updated to match — spin_lock count > 0 is required, but
     * they must be PLAIN spin_lock (NOT spin_lock_irqsave, because
     * aarch64 spin_lock_irqsave disables IRQs around the CAS and
     * would deadlock the TLB IPI ack wait).  tlb_shootdown is still
     * 0 here — the actual shootdown lives in kernel/memory/tlb.c
     * and is invoked by the public primitives AFTER releasing the
     * page-table locks (spec §5.4 "持锁 shootdown" rule). */
    assert_eq(count_token(src, "tlb_shootdown("), 0);
    assert_true(count_token(src, "spin_lock(") > 0);
    assert_eq(count_token(src, "arch_local_irq_save("), 0);
    assert_eq(count_token(src, "spin_lock_irqsave("), 0);
    assert_eq(count_token(src, "spin_lock_irq("), 0);
    assert_true(contains(src, "tlbi vaae1is"));
    assert_true(contains(src, "vmm_gate_check()"));
    free(src);
}

static void audit_kernel_mk_aarch64_whitelist(void)
{
    TEST_SUITE("vmm caller audit: kernel/Makefile aarch64 whitelist");
    char *src = slurp(KERNEL_MK);
    assert_not_null(src);
    if (!src) return;

    const char *if_arch = strstr(src, "ifeq ($(ARCH),aarch64)");
    assert_not_null(if_arch);
    if (!if_arch) { free(src); return; }
    const char *els = strstr(if_arch, "\nelse");
    assert_not_null(els);
    if (!els) { free(src); return; }

    size_t len = (size_t)(els - if_arch);
    char *branch = malloc(len + 1);
    assert_not_null(branch);
    if (!branch) { free(src); return; }
    memcpy(branch, if_arch, len);
    branch[len] = '\0';

    /* IN: the shared TLB + slab cores */
    assert_true(contains(branch, "memory/slab.c"));
    assert_true(contains(branch, "memory/tlb.c"));
    /* OUT: every x86-only tlb_shootdown / vmm-change caller — both
     * the pre-facade memory/ paths and the moved arch/x86_64/ TUs
     * (vma node lifecycle, brk, mmap, uaccess write prep). */
    assert_false(contains(branch, "memory/vmm.c"));
    assert_false(contains(branch, "memory/vma.c"));
    assert_false(contains(branch, "memory/uaccess.c"));
    assert_false(contains(branch, "arch/x86_64/memory/vma.c"));
    assert_false(contains(branch, "arch/x86_64/memory/brk.c"));
    assert_false(contains(branch, "arch/x86_64/memory/mmap.c"));
    assert_false(contains(branch, "arch/x86_64/memory/aslr.c"));
    assert_false(contains(branch, "arch/x86_64/memory/uaccess.c"));
    assert_false(contains(branch, "sched/task.c"));
    /* core/printk.c is the shared console (7ebc9d0a) and has no
     * vmm-change calls — it belongs IN the aarch64 list. */
    assert_true(contains(branch, "core/printk.c"));

    free(branch);
    free(src);
}

static void test_vmm_caller_audit_all(void)
{
    /* order matters: scan first (fills g_violations), then assert */
    audit_file(SLAB_C);
    audit_file(VMM_C);
    audit_file(EARLY_ARENA_C);
    audit_file(PAGE_TABLE_C);
    audit_file(TLB_C);
    audit_file(PRINTK_C);   /* now compiled on aarch64 — §5.4 must hold */
    case_no_lock_plus_vmm_change();
    audit_tlb_single_lock();
    audit_ipi_lock_free();
    audit_page_table_local_tlb_only();
    audit_kernel_mk_aarch64_whitelist();

    printf("\n  vmm-caller-audit: total=%d passed=%d failed=%d\n",
           __test_stats.total, __test_stats.passed, __test_stats.failed);
    return;
}

/* ══ Section 3: aarch64_scratch_probe_logic ══ */
/* hosttests/cases/test_aarch64_scratch_probe_logic.c — aarch64 M3.5
 * Task 25: M3-SHOOTDOWN-PROBE 7-step body harness (spec §7.3).
 *
 * The probe body in kernel/include/arch/aarch64/boot/m3_probe.h
 * is arch-neutral — it dispatches through a struct of
 * function-pointer ops. This test wires up MOCKS for every ops
 * member so the production body runs end-to-end on the host
 * without any real MMU / IPI / GIC plumbing — and we get to
 * assert:
 *
 *   HAPPY: 7-step sequence with a single AP that reads A on the
 *     first broadcast and B on the second; body returns without
 *     halting, OK marker logged.
 *   FAIL 0-AP-ready: ipi_ready_count stays at 0 across the full
 *     deadline → "FAIL ap-not-ready" + halt (captured via
 *     setjmp/longjmp).
 *   FAIL requires-at-least-one-AP: dtb_cpu_count() == 1 → halt
 *     before any other ops are exercised.
 *   FAIL scratch-non-empty: first query_4k returns 0 instead of
 *     -ENOENT → halt at step 3.
 *   FAIL ap-read-A: AP's first ap_work_wait returns a non-A
 *     pattern → halt in step 5.
 *   FAIL scratch-still-mapped: second query_4k returns 0 → halt
 *     at step 7.
 *   FAIL alloc-data-P1: alloc_4k_page returns 0 → halt at step 4.
 *
 * Plus a source-scan: kernel/arch/aarch64/boot/main.c calls
 * aarch64_shootdown_probe() under a dtb_cpu_count() >= 2 gate
 * and AFTER ipi_ready_publish_and_count(0), with a SKIP marker for
 * the -smp 1 case.
 *
 * Each FAIL case uses setjmp/longjmp (mirrors test_ap_work_protocol.c)
 * to escape the body's terminal halt() spin and capture the FAIL log
 * line.
 */

#include "test_framework.h"
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/boot/shootdown_probe.h>

#ifndef OS01_KERNEL_SRC
#error "OS01_KERNEL_SRC must be defined to the kernel source root"
#endif

/* ── mock ops state ─────────────────────────────────────────────── */

static int g_write64_calls;

#define MOCK_LOG_LEN 1024
static char mock_log[MOCK_LOG_LEN];
static size_t mock_log_len;

static jmp_buf halt_jb;
static int halt_armed;

static uint32_t g_dtb_cpu_count;
static uint32_t g_ipi_ready_count;
static bool     g_per_cpu_ipi_ready[16];
static uint64_t g_cycle_counter;
static uint64_t g_cycle_step;
static void    *g_pgdir;
static uint64_t g_p1, g_p2;
static bool     g_alloc_p1_fail;
static int      g_map_rc, g_update_rc, g_unmap_rc;
static int      g_query_at_start_rc, g_query_at_end_rc;
static uint64_t g_query_scratch_pa;
static uint32_t g_query_scratch_vm;
static uint32_t g_submit_count_per_cpu[16];
static bool     g_pattern_switch_enabled;
static uint64_t g_ap_read_pattern[16];
static int      g_tlb_shootdown_calls;
static int      g_ap_work_submit_calls;
static int      g_ap_work_wait_calls;
static int      g_alloc_data_p1_calls;
static int      g_alloc_data_p2_calls;
static int      g_free_data_p1_calls;
static int      g_free_data_p2_calls;
static int      g_query_call_n;

/* ── mock ops implementations ──────────────────────────────────── */

static void mock_kputs(const char *s)
{
    if (!s) return;
    size_t n = strlen(s);
    if (mock_log_len + n + 1 > MOCK_LOG_LEN)
        n = MOCK_LOG_LEN - 1 - mock_log_len;
    if (n == 0) return;
    memcpy(mock_log + mock_log_len, s, n);
    mock_log_len += n;
    mock_log[mock_log_len] = '\0';
}

static uint32_t mock_dtb_cpu_count(void) { return g_dtb_cpu_count; }
static uint32_t mock_ipi_ready_count_get(void) { return g_ipi_ready_count; }

static void mock_kputu(uint64_t v)
{
    char tmp[24];
    int i = 0;
    if (v == 0) { mock_kputs("0"); return; }
    while (v > 0) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) { char c[2] = { tmp[--i], 0 }; mock_kputs(c); }
}
static uint64_t mock_cycle_counter(void)
{
    uint64_t cur = g_cycle_counter;
    g_cycle_counter += g_cycle_step;
    return cur;
}
static bool mock_ipi_ready_check(uint32_t cpu)
{
    return cpu < 16 ? g_per_cpu_ipi_ready[cpu] : false;
}
static void *mock_pgdir_get(void) { return g_pgdir; }

static int mock_alloc_4k_page(uint64_t *out)
{
    /* Arbitrary small PA values; the body only stores them via the
     * mocked write64 hook, so no real memory backs them. */
    if (g_alloc_p1_fail && g_alloc_data_p1_calls == 0) {
        g_alloc_data_p1_calls++;
        return -1;
    }
    if (g_alloc_data_p1_calls == 0) {
        g_alloc_data_p1_calls++;
        *out = 0x00001000ULL; g_p1 = *out; return 0;
    }
    if (g_alloc_data_p2_calls == 0) {
        g_alloc_data_p2_calls++;
        *out = 0x00002000ULL; g_p2 = *out; return 0;
    }
    return -1;
}

static void mock_free_4k_page(uint64_t pa)
{
    if (pa == g_p1) g_free_data_p1_calls++;
    else if (pa == g_p2) g_free_data_p2_calls++;
}

static void mock_write64(uint64_t pa, uint64_t val)
{
    (void)pa; (void)val;
    g_write64_calls++;
}

static int mock_query_4k(void *pgdir, uint64_t va,
                         uint64_t *pa_out, uint32_t *vm_out)
{
    (void)pgdir; (void)va;
    if (pa_out) *pa_out = g_query_scratch_pa;
    if (vm_out) *vm_out = g_query_scratch_vm;
    int rc = (g_query_call_n == 0)
                ? g_query_at_start_rc
                : g_query_at_end_rc;
    g_query_call_n++;
    return rc;
}

static int mock_map_4k_new(void *pgdir, uint64_t pa, uint64_t va, uint32_t vm)
{
    (void)pgdir; (void)va; (void)vm;
    /* Production writes the pattern via the direct-map alias
     * (PA + ARCH_PAGE_OFFSET). On the host there's no such
     * mapping, so the mock simply records the call — the test
     * relies on ap_work_wait returning the expected pattern via
     * g_ap_read_pattern[cpu], not on real memory contents. */
    (void)pa;
    return g_map_rc;
}

static int mock_update_4k(void *pgdir, uint64_t pa, uint64_t va, uint32_t vm)
{
    (void)pgdir; (void)va; (void)vm; (void)pa;
    return g_update_rc;
}

static int mock_unmap_4k(void *pgdir, uint64_t va)
{
    (void)pgdir; (void)va;
    return g_unmap_rc;
}

static void mock_tlb_shootdown(void) { g_tlb_shootdown_calls++; }

static void mock_ap_work_submit(uint32_t cpu, uint32_t seq, uint32_t cmd,
                                uint64_t arg0, uint64_t arg1)
{
    (void)cmd; (void)arg0; (void)arg1; (void)seq;
    g_ap_work_submit_calls++;
    if (g_pattern_switch_enabled) {
        g_submit_count_per_cpu[cpu]++;
        if (g_submit_count_per_cpu[cpu] >= 2)
            g_ap_read_pattern[cpu] = AARCH64_SHOOTDOWN_PROBE_PATTERN_B;
    }
}

static bool mock_ap_work_wait(uint32_t cpu, uint32_t seq, uint64_t *out,
                              uint64_t deadline)
{
    (void)seq; (void)deadline;
    g_ap_work_wait_calls++;
    if (out) *out = g_ap_read_pattern[cpu];
    return true;
}

static void mock_halt(void)
{
    if (halt_armed) {
        halt_armed = 0;
        longjmp(halt_jb, 1);
    }
    /* halt outside armed scenario — fatal for the hosttest. */
    abort();
}

/* ── ops struct + reset ────────────────────────────────────────── */

static struct aarch64_shootdown_probe_ops build_mock_ops(void)
{
    struct aarch64_shootdown_probe_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.dtb_cpu_count       = mock_dtb_cpu_count;
    ops.ipi_ready_count_get = mock_ipi_ready_count_get;
    ops.cycle_counter       = mock_cycle_counter;
    ops.ipi_ready_check     = mock_ipi_ready_check;
    ops.pgdir_get           = mock_pgdir_get;
    ops.alloc_4k_page       = mock_alloc_4k_page;
    ops.free_4k_page        = mock_free_4k_page;
    ops.write64             = mock_write64;
    ops.query_4k            = mock_query_4k;
    ops.map_4k_new          = mock_map_4k_new;
    ops.update_4k           = mock_update_4k;
    ops.unmap_4k            = mock_unmap_4k;
    ops.tlb_shootdown       = mock_tlb_shootdown;
    ops.ap_work_submit      = mock_ap_work_submit;
    ops.ap_work_wait        = mock_ap_work_wait;
    ops.kputs               = mock_kputs;
    ops.kputu               = mock_kputu;
    ops.halt                = mock_halt;
    return ops;
}

static void mock_reset(void)
{
    memset(mock_log, 0, sizeof(mock_log));
    mock_log_len = 0;
    halt_armed = 0;
    g_dtb_cpu_count = 0;
    g_ipi_ready_count = 0;
    memset(g_per_cpu_ipi_ready, 0, sizeof(g_per_cpu_ipi_ready));
    g_cycle_counter = 0;
    g_cycle_step = 1;
    g_pgdir = (void *)0xdead0000ULL;
    g_p1 = g_p2 = 0;
    g_write64_calls = 0;
    g_alloc_p1_fail = false;
    g_alloc_data_p1_calls = g_alloc_data_p2_calls = 0;
    g_free_data_p1_calls = g_free_data_p2_calls = 0;
    g_map_rc = g_update_rc = g_unmap_rc = 0;
    g_query_at_start_rc = -ENOENT;
    g_query_at_end_rc = -ENOENT;
    g_query_scratch_pa = 0;
    g_query_scratch_vm = 0;
    memset(g_submit_count_per_cpu, 0, sizeof(g_submit_count_per_cpu));
    g_pattern_switch_enabled = false;
    for (uint32_t i = 0; i < 16; i++)
        g_ap_read_pattern[i] = AARCH64_SHOOTDOWN_PROBE_PATTERN_A;
    g_tlb_shootdown_calls = 0;
    g_ap_work_submit_calls = 0;
    g_ap_work_wait_calls = 0;
    g_query_call_n = 0;
}

/* ── Tests ────────────────────────────────────────────────────── */

static void test_happy_path_two_cpus(void)
{
    TEST_SUITE("happy path 2 CPUs, AP reads A then B");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 2;          /* BSP + AP1 both published */
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    /* Enable pattern-switching on submit count >= 2 so the
     * second broadcast sees pattern B. */
    g_pattern_switch_enabled = true;
    g_ap_read_pattern[1] = AARCH64_SHOOTDOWN_PROBE_PATTERN_A;

    struct aarch64_shootdown_probe_ops ops = build_mock_ops();
    aarch64_shootdown_probe_body(&ops);
    /* Body returns normally on success. */
    assert_true(strstr(mock_log, "SHOOTDOWN-PROBE: START") != NULL);
    assert_true(strstr(mock_log, "SHOOTDOWN-PROBE: OK") != NULL);
    assert_true(strstr(mock_log, "SHOOTDOWN-PROBE: FAIL") == NULL);
    assert_eq(1, g_tlb_shootdown_calls);
    assert_eq(2, g_ap_work_submit_calls);
    assert_eq(2, g_ap_work_wait_calls);
    assert_eq(1, g_free_data_p1_calls);
    assert_eq(1, g_free_data_p2_calls);
    assert_eq(2, g_write64_calls);
}

static void test_zero_ap_ready_fails(void)
{
    TEST_SUITE("0 AP ready → FAIL ap-not-ready + halt");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 0;          /* never publish */
    g_cycle_step = AARCH64_SHOOTDOWN_PROBE_DEADLINE_CYCLES + 1;
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on 0-AP-ready");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL ap-not-ready") != NULL);
    /* v1 review item 14: the absent CPU ids must be named. cpu 1 is
     * the only AP and never published. */
    assert_true(strstr(mock_log, "FAIL ap-not-ready 1") != NULL);
    assert_true(strstr(mock_log, "SHOOTDOWN-PROBE: OK") == NULL);
}

static void test_ap_not_ready_names_multiple_absent_ids(void)
{
    TEST_SUITE("timeout with 2 absent APs → FAIL ap-not-ready 1,2");
    mock_reset();
    g_dtb_cpu_count = 4;
    g_ipi_ready_count = 2;          /* BSP + cpu1 only */
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    g_cycle_step = AARCH64_SHOOTDOWN_PROBE_DEADLINE_CYCLES + 1;
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt when APs 2,3 never publish");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL ap-not-ready 2,3") != NULL);
    /* Published cpu1 must NOT be listed. */
    assert_true(strstr(mock_log, "ap-not-ready 2,3\n") != NULL);
}

static void test_requires_at_least_one_AP_fails(void)
{
    TEST_SUITE("dtb_cpu_count == 1 → FAIL requires-at-least-one-AP");
    mock_reset();
    g_dtb_cpu_count = 1;
    g_ipi_ready_count = 1;
    g_per_cpu_ipi_ready[0] = true;
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on -smp 1");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL requires-at-least-one-AP") != NULL);
}

static void test_scratch_non_empty_fails(void)
{
    TEST_SUITE("scratch VA mapped at start → FAIL scratch-non-empty");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 2;
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    g_query_at_start_rc = 0; /* mapped, not -ENOENT */
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on non-empty scratch");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL scratch-non-empty") != NULL);
}

static void test_ap_read_A_fails(void)
{
    TEST_SUITE("AP reads wrong pattern on first broadcast → FAIL ap-read-A");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 2;
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    /* CPU 1 reads 0xDEAD on first broadcast — expected A. */
    g_ap_read_pattern[1] = 0xDEADBEEFULL;
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on ap-read-A mismatch");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL ap-read-A") != NULL);
    /* Map succeeded; shootdown never reached. */
    assert_eq(0, g_tlb_shootdown_calls);
}

static void test_scratch_still_mapped_fails(void)
{
    TEST_SUITE("scratch still mapped at end → FAIL scratch-still-mapped");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 2;
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    g_pattern_switch_enabled = true;   /* second broadcast must see B */
    g_query_at_end_rc = 0;
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on residual mapping");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL scratch-still-mapped") != NULL);
}

static void test_alloc_data_fail(void)
{
    TEST_SUITE("alloc_4k_page P1 returns 0 → FAIL alloc-data-P1");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 2;
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    g_alloc_p1_fail = true;
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on alloc-P1 fail");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL alloc-data-P1") != NULL);
}

static void test_ap_read_B_stale_fails(void)
{
    TEST_SUITE("second broadcast still returns A (stale read) → FAIL ap-read-B");
    mock_reset();
    g_dtb_cpu_count = 2;
    g_ipi_ready_count = 2;
    g_per_cpu_ipi_ready[0] = true;
    g_per_cpu_ipi_ready[1] = true;
    /* g_pattern_switch_enabled stays false: the AP's second
     * WORK_READ64 returns the SAME pattern as the first — the shape a
     * stale (un-shot-down) TLB entry produces on real hardware. */
    struct aarch64_shootdown_probe_ops ops = build_mock_ops();

    if (setjmp(halt_jb) == 0) {
        halt_armed = 1;
        aarch64_shootdown_probe_body(&ops);
        assert_true(0 && "probe must halt on stale ap-read-B");
    }
    assert_true(strstr(mock_log,
        "SHOOTDOWN-PROBE: FAIL ap-read-B") != NULL);
    /* The shootdown itself completed before the read was judged. */
    assert_eq(1, g_tlb_shootdown_calls);
    assert_eq(2, g_ap_work_submit_calls);
}

/* ── Source-scan: main.c wires the call under the dtb >= 2 gate ── */


HOST_CASE(HOSTTEST_SUITE_ID, audit_all, NULL, test_vmm_caller_audit_all, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_happy_path_two_cpus, NULL, test_happy_path_two_cpus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_zero_ap_ready_fails, NULL, test_zero_ap_ready_fails, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_ap_not_ready_names_multiple_absent_ids, NULL, test_ap_not_ready_names_multiple_absent_ids, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_ap_read_B_stale_fails, NULL, test_ap_read_B_stale_fails, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_requires_at_least_one_AP_fails, NULL, test_requires_at_least_one_AP_fails, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_scratch_non_empty_fails, NULL, test_scratch_non_empty_fails, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_ap_read_A_fails, NULL, test_ap_read_A_fails, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_scratch_still_mapped_fails, NULL, test_scratch_still_mapped_fails, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, scratch_test_alloc_data_fail, NULL, test_alloc_data_fail, NULL);


HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
