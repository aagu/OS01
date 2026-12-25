/* @os01-test
 * id: test_mm_header_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: mm-header-suite
 * framework: none
 * scenarios: [memory.vmm.semantic_header, sched.percpu.layout]
 */
/*
 * Aggregated header-contract suite combining:
 *   - test_vmm_semantic_header (7 cases): public VMM/MMU header boundary
 *     (mm-architecture-boundaries Task 2)
 *   - test_percpu_layout (4 cases): percpu_t byte layout pin
 *     (aarch64 M3 plan Task 9)
 *
 * SECTION ORDER IS CONTRACTUAL: the vmm public-header isolation checks
 * are evaluated BEFORE any private arch header include (sequential
 * preprocessing), and the percpu section includes its headers after —
 * percpu.h pulls sched/task.h whose transitive includes must never run
 * before the isolation checks above.
 */
#define HOSTTEST_SUITE_ID mm_header_suite
#include "test_framework.h"
#include <stdint.h>

/* ══ Section 1: vmm semantic header boundary ══ */
/*
 * hosttests/cases/test_vmm_semantic_header.c — pin the public VMM/MMU
 * header boundary (mm-architecture-boundaries Task 2).
 *
 * Contract:
 *   1. Including ONLY the public <memory/vmm.h>, <memory/memory.h> and
 *      <memory/vma.h> must NOT provide:
 *        - the ARM semantic VM_* bits (they moved to the ARM backend
 *          header),
 *        - any x86 PAGE_* hardware bit,
 *        - PAGE_PGD_SHIFT, get_cr3 or the flush_tlb alias,
 *        - any private header include guard (no transitive private
 *          header is pulled in).
 *      The public <memory/vmm.h> still declares tlb_shootdown(void).
 *   2. Symbol-level "no declaration" probes live in the cross-profile
 *      static case `test-static CASE=mm-header-boundary`
 *      (qemutests/mm_header_boundary.py): it compiles each public
 *      header as an independent TU with the real target configuration
 *      and proves that referencing arch_vmm_query_4k / vmm_pt_walk /
 *      arch_get_page_table FAILS to compile after only the public
 *      headers.  A host TU cannot assert a compile failure, so this
 *      section pins the preprocessor-level half of the same contract.
 *   3. After EXPLICITLY including the private headers, the ARM
 *      semantic bits + arch_vmm_* prototypes and the x86 raw API are
 *      available again (positive contract for the private layer).
 *
 * Checks 1-2 are evaluated BEFORE the private includes at the bottom
 * of this section; the preprocessor processes sequentially, so the
 * earlier tests really do observe the public headers in isolation.
 */
#include <memory/vmm.h>
#include <memory/memory.h>
#include <memory/vma.h>

static void public_headers_hide_semantic_and_hw_bits(void) {
    /* ARM semantic bits: ARM-only, behind <arch/aarch64/vmm_backend.h>. */
#if defined(VM_PRESENT) || defined(VM_WRITE) || defined(VM_USER) || \
    defined(VM_NO_EXEC) || defined(VM_HUGE) || defined(VM_NOCACHE) || \
    defined(VM_PROTNONE) || defined(VM_COW) || defined(VM_SHARED_REF) || \
    defined(VM_BACKING) || defined(VM_DEVICE)
    assert_true(0);   /* VM_* bit leaked through a public header */
#else
    assert_true(1);
#endif
}

static void public_headers_hide_x86_hw_bits(void) {
#if defined(PAGE_PRESENT) || defined(PAGE_RW) || defined(PAGE_USER) || \
    defined(PAGE_HUGE) || defined(PAGE_VALID) || defined(PAGE_WRITE) || \
    defined(PAGE_USER_PTE) || defined(PAGE_KERNEL_PGD) || \
    defined(PAGE_COW) || defined(PAGE_PROTNONE) || defined(PAGE_NO_EXEC)
    assert_true(0);   /* x86 hardware bit leaked through a public header */
#else
    assert_true(1);
#endif
}

static void public_headers_hide_pgd_shift_and_aliases(void) {
#if defined(PAGE_PGD_SHIFT) || defined(get_cr3) || defined(flush_tlb) || \
    defined(switch_tlb)
    assert_true(0);   /* PGD shift / root alias leaked through a public header */
#else
    assert_true(1);
#endif
}

static void public_headers_do_not_pull_private_guards(void) {
    /* _ARCH_MMU_H is the narrowed arch FACADE (memory.h includes it for
     * ARCH_PAGE_OFFSET) — allowed.  The per-arch private headers must
     * NOT be pulled in transitively. */
#if defined(_ARCH_X86_64_MMU_H) || \
    defined(_ARCH_X86_64_VMM_H) || defined(_ARCH_X86_64_PTE_H) || \
    defined(_ARCH_AARCH64_MMU_H) || defined(_ARCH_AARCH64_VMM_BACKEND_H)
    assert_true(0);   /* a private header was pulled in transitively */
#else
    assert_true(1);
#endif
}

static void public_tlb_shootdown_still_declared(void) {
    /* The one thing the public VMM header still owns: the shared TLB
     * broadcast.  Taking its address fails to compile if the
     * declaration vanished. */
    void (*shootdown)(void) = tlb_shootdown;
    assert_true(shootdown != 0);
}

/* ── Check 3: the private layers, evaluated AFTER the public header
 * checks above (sequential preprocessing keeps them isolated).
 * ─────────────────────────────────────────────────────────────── */
#include <arch/aarch64/vmm_backend.h>
#include <arch/x86_64/mmu.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/pte.h>

static void arm_semantic_layer_behind_private_header(void) {
#if !defined(VM_PRESENT) || !defined(VM_WRITE) || !defined(VM_USER) || \
    !defined(VM_NO_EXEC) || !defined(VM_HUGE) || !defined(VM_NOCACHE) || \
    !defined(VM_PROTNONE) || !defined(VM_COW) || !defined(VM_SHARED_REF) || \
    !defined(VM_BACKING)
    assert_true(0);   /* ARM backend header missing the semantic bits */
#else
    /* Composites must be subsets of the semantic bits (spec §4.2). */
    assert_true((VM_KERNEL_RW & ~VM_PRESENT & ~VM_WRITE) == 0);
    assert_true((VM_KERNEL_RO & ~VM_PRESENT) == 0);
    assert_true((VM_USER_RW & ~VM_PRESENT & ~VM_USER & ~VM_WRITE) == 0);
    assert_true((VM_USER_RO & ~VM_PRESENT & ~VM_USER) == 0);
    assert_true((VM_DEVICE & ~VM_PRESENT & ~VM_WRITE & ~VM_NOCACHE &
                 ~VM_NO_EXEC) == 0);
    /* Software bits [6..9] must be mutually distinct single bits. */
    uint64_t all_bits = VM_PRESENT | VM_WRITE | VM_USER | VM_NO_EXEC |
                        VM_HUGE | VM_NOCACHE | VM_PROTNONE | VM_COW |
                        VM_SHARED_REF | VM_BACKING;
    assert_eq(10, __builtin_popcountll(all_bits));
    uint64_t hw_sw = AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_COW |
                     AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_BACKING;
    assert_eq(4, __builtin_popcountll(hw_sw));
#endif
    /* The ARM semantic prototypes pin the signatures the backend
     * implements. */
    int                (*init)(void) = arch_vmm_init;
    int                (*query_4k)(uint64_t *, uint64_t, uint64_t *,
                                  uint32_t *) = arch_vmm_query_4k;
    int                (*map_2m)(uint64_t *, uint64_t, uint64_t,
                                 uint32_t) = arch_vmm_map_2m;
    assert_true(init && query_4k && map_2m);
}

static void x86_private_layer_raw_api(void) {
    /* x86 raw prototypes: the walker and the checked boot helper. */
    uint64_t *(*walk)(uint64_t *, uint64_t, uint64_t, int) = vmm_pt_walk;
    int (*checked)(uint64_t *, size_t, uint64_t, uint64_t *) =
        vmm_get_next_level_checked;
    assert_true(walk != 0);
    assert_true(checked != 0);
    /* x86 PTE format: Present/Writable are bits 0/1. */
    assert_true((PAGE_PRESENT & 1UL) == 1UL);
    assert_true((PAGE_RW & 2UL) == 2UL);
    /* The root primitives come from the x86 private MMU header. */
    uint64_t *(*get_root)(void) = arch_get_page_table;
    assert_true(get_root != 0);
    /* The top-level shift moved into the x86 VMM header. */
    assert_true(PAGE_PGD_SHIFT == 39);
}

/* Link stubs: this is a header-contract suite.  It deliberately does
 * not link the x86 VMM TU or the ARM backend; only addresses are
 * taken. */
void tlb_shootdown(void) { }
int arch_vmm_init(void) { return 0; }
int arch_vmm_query_4k(uint64_t *p, uint64_t v, uint64_t *po, uint32_t *vo) { (void)p;(void)v;(void)po;(void)vo; return 0; }
int arch_vmm_map_2m(uint64_t *p, uint64_t ph, uint64_t v, uint32_t f) { (void)p;(void)ph;(void)v;(void)f; return 0; }
uint64_t *vmm_pt_walk(uint64_t *p, uint64_t v, uint64_t f, int a) { (void)p;(void)v;(void)f;(void)a; return 0; }
int vmm_get_next_level_checked(uint64_t *cur, size_t e, uint64_t fl, uint64_t *out) { (void)cur;(void)e;(void)fl;(void)out; return 0; }

/* ══ Section 2: percpu_t layout pin ══ */
/*
 * hosttests/cases/test_percpu_layout.c — pin percpu_t byte layout
 * (aarch64 M3 plan Task 9; fields landed in Task 7).
 *
 * Why: aarch64 head.S strides percpu_data[] with the numeric literal
 * PERCPU_DATA_SIZE (assembly cannot run sizeof()), and
 * kernel/percpu/percpu.c's percpu_init() deliberately stops its
 * memset 8 bytes short of sizeof(percpu_t) so the ipi_ready/tlb_ack_gen
 * tail survives re-init (one-shot publication semantics). Both facts
 * are pinned at compile time by _Static_asserts in
 * kernel/include/percpu/percpu.h and percpu.c; this suite repeats
 * them at runtime so the layout contract is exercised by the host test
 * suite too, not just by whichever TU happens to include the header.
 *
 * RED history: before Task 7 landed the fields, this TU would not even
 * compile (__builtin_offsetof(percpu_t, ipi_ready) → no member). Task 7
 * landed the fields + the 152 bump; M3 Task 12 later removed the legacy
 * tlb_wanted/tlb_ack pair, shrinking the struct back to 144 — the
 * `>= 152` assertion became stale and now pins == PERCPU_DATA_SIZE.
 */
#include <stddef.h>
#include <percpu/percpu.h>

/* Header-only TU: percpu.h pulls sched/task.h whose static inline
 * wake/idle helpers reference idle_resume(); at -O0 clang emits the
 * out-of-line copy, so provide a never-called stub to keep the link
 * self-contained. */
void idle_resume(void) {}

static void test_percpu_t_size_bumped(void) {
    /* M3 Task 12 removed the legacy tlb_wanted/tlb_ack pair, so the
     * struct shrank back to 144 bytes (ipi_ready + tlb_ack_gen tail).
     * Any future field addition must bump PERCPU_DATA_SIZE (and
     * re-check asm stride sites). */
    assert_true(sizeof(percpu_t) == PERCPU_DATA_SIZE);
}

static void test_percpu_t_field_offsets_aligned(void) {
    /* Both M3 tail fields are uint32_t-class: 4-byte aligned is the
     * architectural minimum for the LDR/LDAR accesses Task 16+ emits. */
    assert_true(__builtin_offsetof(percpu_t, ipi_ready) % 4 == 0);
    assert_true(__builtin_offsetof(percpu_t, tlb_ack_gen) % 4 == 0);
}

static void test_percpu_t_tail_is_last_8_bytes(void) {
    /* percpu_init() memsets sizeof(percpu_t) - 8 bytes only; the M3
     * tail must therefore be exactly the last 8 bytes. Mirrors the
     * _Static_asserts in percpu.h/percpu.c. */
    assert_eq(sizeof(percpu_t) - 8, __builtin_offsetof(percpu_t, ipi_ready));
    assert_eq(sizeof(percpu_t) - 4, __builtin_offsetof(percpu_t, tlb_ack_gen));
}

static void test_static_assert_holds(void) {
    /* The compile-time pin (same expression as the _Static_assert in
     * percpu.h); here we observe it at runtime so a mismatch is a
     * visible test failure rather than a build break in an unrelated TU. */
    assert_true(sizeof(percpu_t) == PERCPU_DATA_SIZE);
}

/* ── Registration (no shared mutable state: no setup needed) ── */
HOST_CASE(HOSTTEST_SUITE_ID, public_headers_hide_semantic_and_hw_bits, NULL, public_headers_hide_semantic_and_hw_bits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, public_headers_hide_x86_hw_bits, NULL, public_headers_hide_x86_hw_bits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, public_headers_hide_pgd_shift_and_aliases, NULL, public_headers_hide_pgd_shift_and_aliases, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, public_headers_do_not_pull_private_guards, NULL, public_headers_do_not_pull_private_guards, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, public_tlb_shootdown_still_declared, NULL, public_tlb_shootdown_still_declared, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, arm_semantic_layer_behind_private_header, NULL, arm_semantic_layer_behind_private_header, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, x86_private_layer_raw_api, NULL, x86_private_layer_raw_api, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_percpu_t_size_bumped, NULL, test_percpu_t_size_bumped, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_percpu_t_field_offsets_aligned, NULL, test_percpu_t_field_offsets_aligned, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_percpu_t_tail_is_last_8_bytes, NULL, test_percpu_t_tail_is_last_8_bytes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_static_assert_holds, NULL, test_static_assert_holds, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
