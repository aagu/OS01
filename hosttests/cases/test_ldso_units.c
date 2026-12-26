/* @os01-test
 * id: test_ldso_units
 * layer: host
 * subsystem: userland-ldso
 * timing: strict
 * tier: nightly
 * link: ldso-units
 * scenarios: [userland.ldso.units]
 */

/*
 * test/cases/test_ldso_units.c — host unit tests for the userland
 * dynamic linker's pure-logic pieces (user/ldso/ldso.c, included as
 * one translation unit so the statics are reachable).
 *
 * These pin the arithmetic and ordering contracts that the QEMU
 * fixtures cannot reach directly: page-window overflow rejection,
 * BSS-tail relocation targets (p_memsz semantics, matching the
 * kernel's own target rule), the JMPREL type gate running BEFORE any
 * type-specific branch, and the PT_DYNAMIC file-range/mapping
 * correspondence check that must precede any fd read.
 */

#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>

/* Single TU: reach ldso.c's static helpers.  The freestanding entry
 * points are never called here — only the pure logic under test. */
#include "user/ldso/ldso.c"

/* ── P1: page windows check the vaddr+size addition BEFORE aligning ── */

TEST_FUNC(load_page_window_rejects_wrap)
{
    /* p_vaddr + p_memsz wraps: the window must be rejected outright —
     * aligning a wrapped value would produce a small window the map,
     * pre-touch and read passes then trust. */
    elf64_phdr_t l = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
                       .p_vaddr = UINT64_MAX - 100, .p_memsz = 200 };
    uint64_t lo = 0, hi = 0;
    assert_false(load_page_window(&l, &lo, &hi));
}

TEST_FUNC(load_page_window_normal_shape)
{
    /* libt2-like RW load: [0x2278, 0x2340) → pages [0x2000, 0x3000). */
    elf64_phdr_t l = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
                       .p_offset = 0x278, .p_vaddr = 0x2278,
                       .p_filesz = 0xc8, .p_memsz = 0xc8 };
    uint64_t lo = 0, hi = 0;
    assert_true(load_page_window(&l, &lo, &hi));
    assert_eq(0x2000ULL, lo);
    assert_eq(0x3000ULL, hi);
}

TEST_FUNC(content_page_window_rejects_wrap)
{
    /* Same wrap hazard for the file-backed extent used by the
     * pre-touch and fd_read loops. */
    elf64_phdr_t l = { .p_type = PT_LOAD, .p_flags = PF_R,
                       .p_vaddr = UINT64_MAX - 100, .p_filesz = 200 };
    uint64_t lo = 0, hi = 0;
    assert_false(content_page_window(&l, &lo, &hi));
}

/* ── P2: relocation targets use p_memsz (BSS tail is legitimate) ── */

TEST_FUNC(target_check_accepts_bss_tail)
{
    /* Kernel target rule uses p_memsz: a relocation into the zero-
     * filled tail of an RW-NX LOAD is legal (the kernel already
     * applied such RELATIVE records for the main image; rejecting
     * them here would refuse previously-loadable images). */
    elf64_phdr_t rw = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
                        .p_offset = 0x1000, .p_vaddr = 0x1000,
                        .p_filesz = 0x100, .p_memsz = 0x1000 };
    assert_true(target_in_writable_load(&rw, 1, 0x1000 + 0x100));
    assert_true(target_in_writable_load(&rw, 1, 0x1000 + 0x1000 - 8));
    /* Beyond p_memsz stays illegal. */
    assert_false(target_in_writable_load(&rw, 1, 0x1000 + 0x1000));
    /* File tail only (no memsz backing) is still fine — inside filesz. */
    assert_true(target_in_writable_load(&rw, 1, 0x1000 + 0xf8));
}

/* ── P2: JMPREL type gate precedes the RELATIVE branch ─────────── */

/* Minimal image for apply_rela_table: the "mapped" image is a host
 * buffer (bias anchors it), one RW-NX LOAD covers the table and its
 * target, no guards, no scope — the type gate must fire before any of
 * those are consulted. */
static uint8_t jmprel_image[0x2000];

static void build_jmprel_fixture(elf64_phdr_t *ph, dso_img_t *d)
{
    ph[0].p_type = PT_LOAD;
    ph[0].p_flags = PF_R | PF_W;
    ph[0].p_offset = 0x1000;
    ph[0].p_vaddr = 0x1000;
    ph[0].p_filesz = 0x200;
    ph[0].p_memsz = 0x1000;

    lds_zero(jmprel_image, sizeof(jmprel_image));
    lds_zero(d, sizeof(*d));
    d->bias = (uint64_t)(uintptr_t)jmprel_image;
    d->nchain = 0;          /* no scope: a symbolic record would exit 96 */

    /* One RELATIVE record at image offset 0x1000 (the JMPREL table);
     * its target 0x1100 sits inside the LOAD's file extent (inside
     * p_filesz deliberately: the BSS-tail rejection is a separate bug
     * pinned by target_check_accepts_bss_tail, and here it would mask
     * the branch-order defect this test exists for). */
    elf64_rela_t rel = { 0x1100, R_X86_64_RELATIVE, 0x10 };
    lds_copy(jmprel_image + 0x1000, &rel, sizeof(rel));
}

TEST_FUNC(jmprel_rejects_relative_before_branches)
{
    elf64_phdr_t ph[1];
    dso_img_t d;
    guard_t guards[GUARD_MAX];

    /* Shared-library path (is_main=false): a RELATIVE record inside
     * DT_JMPREL must be rejected, not written. */
    build_jmprel_fixture(ph, &d);
    assert_eq(98, apply_rela_table(&d, ph, 1, false, true,
                                   0x1000ULL, 24ULL, guards, 0));
    /* Nothing was written: the RELATIVE branch never ran. */
    assert_eq(0, *(uint64_t *)(uintptr_t)(jmprel_image + 0x1100));

    /* Main-image path (is_main=true): the RELATIVE branch would skip
     * the record silently — the type gate must still reject. */
    build_jmprel_fixture(ph, &d);
    assert_eq(98, apply_rela_table(&d, ph, 1, true, true,
                                   0x1000ULL, 24ULL, guards, 0));
    assert_eq(0, *(uint64_t *)(uintptr_t)(jmprel_image + 0x1100));
}

/* ── P2: PT_DYNAMIC file range + mapping correspondence before I/O ── */

TEST_FUNC(dyn_file_range_rejects_past_eof)
{
    elf64_phdr_t ph[1];
    elf64_phdr_t dyn = { .p_type = PT_DYNAMIC,
                         .p_offset = 0x1800, .p_vaddr = 0x1800,
                         .p_filesz = 0x100, .p_memsz = 0x100 };
    ph[0].p_type = PT_LOAD;
    ph[0].p_flags = PF_R | PF_W;
    ph[0].p_offset = 0x1000;
    ph[0].p_vaddr = 0x1000;
    ph[0].p_filesz = 0x900;    /* LOAD covers [0x1000, 0x1900) in file+mem */
    ph[0].p_memsz = 0x1000;
    /* File ends at 0x1800: the declared dynamic range reads past EOF. */
    assert_false(dyn_file_range_ok(ph, 1, 0x1800ULL, &dyn));
    /* Exactly at EOF is fine (range fits file AND the LOAD's mapping). */
    assert_true(dyn_file_range_ok(ph, 1, 0x1900ULL, &dyn));
}

TEST_FUNC(dyn_file_range_rejects_offset_mismatch)
{
    /* The readable LOAD covering dyn's vaddr maps it to a DIFFERENT
     * file offset: reading at dyn->p_offset would parse the wrong
     * file bytes. */
    elf64_phdr_t ph[1];
    elf64_phdr_t dyn = { .p_type = PT_DYNAMIC,
                         .p_offset = 0x2000, .p_vaddr = 0x1800,
                         .p_filesz = 0x100, .p_memsz = 0x100 };
    ph[0].p_type = PT_LOAD;
    ph[0].p_flags = PF_R | PF_W;
    ph[0].p_offset = 0x1000;
    ph[0].p_vaddr = 0x1000;
    ph[0].p_filesz = 0x1000;
    ph[0].p_memsz = 0x1000;
    /* LOAD maps vaddr 0x1800 → file 0x1800, but dyn claims 0x2000. */
    assert_false(dyn_file_range_ok(ph, 1, 0x4000ULL, &dyn));
    /* Consistent mapping passes. */
    dyn.p_offset = 0x1800;
    assert_true(dyn_file_range_ok(ph, 1, 0x4000ULL, &dyn));
}

TEST_FUNC(dyn_file_range_requires_readable_covering_load)
{
    elf64_phdr_t ph[1];
    elf64_phdr_t dyn = { .p_type = PT_DYNAMIC,
                         .p_offset = 0x1800, .p_vaddr = 0x1800,
                         .p_filesz = 0x100, .p_memsz = 0x100 };
    ph[0].p_type = PT_LOAD;
    ph[0].p_flags = PF_R | PF_W;
    ph[0].p_offset = 0x1000;
    ph[0].p_vaddr = 0x1000;
    ph[0].p_filesz = 0x1000;
    ph[0].p_memsz = 0x1000;
    assert_true(dyn_file_range_ok(ph, 1, 0x4000ULL, &dyn));
    /* dyn's vaddr beyond the LOAD: no covering segment at all. */
    dyn.p_vaddr = 0x3000;
    dyn.p_offset = 0x3000;
    assert_false(dyn_file_range_ok(ph, 1, 0x8000ULL, &dyn));
}


/* ── T3: file-backed install plan (ldso_plan_segments decision table,
 * spec 2026-11-28-dyn-libc-x86 §ld.so §1).  Each case pins one rule
 * from the review rounds: the RX no-memset shape, the same-page
 * filesz/memsz edge that must NOT issue a zero-length anon mmap
 * (kernel EINVAL), the cross-page BSS anon tail, pure-BSS all-anon
 * segments, full-memory-window overlap rejection (file windows alone
 * would miss BSS-tail collisions), and hole bookkeeping. */

TEST_FUNC(plan_rx_no_memset_no_anon)
{
    /* libc.so-like RX load: p_offset 0x62b0 / p_vaddr 0x72b0 (offset
     * and vaddr only congruent mod 4096), filesz == memsz. */
    elf64_phdr_t ph = { .p_type = PT_LOAD, .p_flags = PF_R | PF_X,
                        .p_offset = 0x62b0, .p_vaddr = 0x72b0,
                        .p_filesz = 0x22710, .p_memsz = 0x22710 };
    ldso_map_plan_t plan;
    assert_true(ldso_plan_segments(&ph, 1, &plan));
    assert_eq(1U, plan.nseg);
    assert_eq(0x7000ULL, plan.seg[0].win_lo);
    assert_eq(0x2a000ULL, plan.seg[0].win_hi);
    assert_eq(0x7000ULL, plan.seg[0].file_lo);
    assert_eq(0x2a000ULL, plan.seg[0].file_hi);
    assert_eq(0x6000ULL, plan.seg[0].file_off);
    assert_eq(0ULL, plan.seg[0].anon_lo);
    assert_eq(0ULL, plan.seg[0].anon_hi);   /* no anon tail */
    assert_eq(0ULL, plan.seg[0].clr_lo);    /* no memset (no BSS) */
    assert_eq(0ULL, plan.seg[0].clr_hi);
    assert_eq(0U, plan.nhole);
    assert_false(plan.overlap);
}

TEST_FUNC(plan_bss_same_page_no_anon)
{
    /* libc.so's RW load: file end 0x2a9c0+0x790=0x2b150 and memsz end
     * 0x2b608 both page-align to 0x2c000 — p_memsz > p_filesz but the
     * anon window would be EMPTY; mmap(len 0) is kernel EINVAL, so the
     * plan must clear the in-page tail and NOT build an anon window. */
    elf64_phdr_t ph = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
                        .p_offset = 0x289c0, .p_vaddr = 0x2a9c0,
                        .p_filesz = 0x790, .p_memsz = 0xc48 };
    ldso_map_plan_t plan;
    assert_true(ldso_plan_segments(&ph, 1, &plan));
    assert_eq(1U, plan.nseg);
    assert_eq(0x2a000ULL, plan.seg[0].file_lo);
    assert_eq(0x2c000ULL, plan.seg[0].file_hi);
    assert_eq(0x28000ULL, plan.seg[0].file_off);
    assert_eq(0ULL, plan.seg[0].anon_lo);   /* strictly-greater rule */
    assert_eq(0ULL, plan.seg[0].anon_hi);
    assert_eq(0x2b150ULL, plan.seg[0].clr_lo);
    assert_eq(0x2c000ULL, plan.seg[0].clr_hi);
    assert_eq((long)(PROT_READ | PROT_WRITE), plan.seg[0].prot);
}

TEST_FUNC(plan_bss_cross_page_anon_tail)
{
    /* memsz end beyond the file end's page: anon tail exists. */
    elf64_phdr_t ph = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
                        .p_offset = 0x3000, .p_vaddr = 0x3000,
                        .p_filesz = 0x100, .p_memsz = 0x2100 };
    ldso_map_plan_t plan;
    assert_true(ldso_plan_segments(&ph, 1, &plan));
    assert_eq(0x3000ULL, plan.seg[0].file_lo);
    assert_eq(0x4000ULL, plan.seg[0].file_hi);
    assert_eq(0x4000ULL, plan.seg[0].anon_lo);
    /* memsz end 0x3000+0x2100 = 0x5100, page-aligned up to 0x6000. */
    assert_eq(0x6000ULL, plan.seg[0].anon_hi);
    assert_eq(0x3100ULL, plan.seg[0].clr_lo);
    assert_eq(0x4000ULL, plan.seg[0].clr_hi);
}

TEST_FUNC(plan_pure_bss_all_anon)
{
    /* p_filesz == 0: no file window at all; anon covers the whole
     * memory window from its LEFT edge (align_up(p_vaddr) would lose
     * the partial first page). */
    elf64_phdr_t ph = { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
                        .p_offset = 0x0, .p_vaddr = 0x2278,
                        .p_filesz = 0x0, .p_memsz = 0x88 };
    ldso_map_plan_t plan;
    assert_true(ldso_plan_segments(&ph, 1, &plan));
    assert_eq(0ULL, plan.seg[0].file_lo);
    assert_eq(0ULL, plan.seg[0].file_hi);
    assert_eq(0x2000ULL, plan.seg[0].anon_lo);
    assert_eq(0x3000ULL, plan.seg[0].anon_hi);
    assert_eq(0ULL, plan.seg[0].clr_lo);
}

TEST_FUNC(plan_overlap_on_full_memory_windows)
{
    /* seg A's BSS TAIL overlaps seg B's file window; the FILE windows
     * are disjoint, so only the full-memory-window rule catches it
     * (a MAP_FIXED BSS install would clobber B's pages). */
    elf64_phdr_t ph[2] = {
        { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
          .p_offset = 0x2000, .p_vaddr = 0x2000,
          .p_filesz = 0x100, .p_memsz = 0x2100 },   /* mem [0x2000,0x4000) */
        { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
          .p_offset = 0x3000, .p_vaddr = 0x3000,
          .p_filesz = 0x100, .p_memsz = 0x100 },    /* mem [0x3000,0x4000) */
    };
    ldso_map_plan_t plan;
    assert_false(ldso_plan_segments(ph, 2, &plan));
    assert_true(plan.overlap);

    /* Control: A's memsz shrinks to its filesz — windows touch at
     * 0x3000 without overlap, and the plan succeeds. */
    ph[0].p_memsz = 0x100;
    assert_true(ldso_plan_segments(ph, 2, &plan));
    assert_eq(0x2000ULL, plan.span_lo);
    assert_eq(0x4000ULL, plan.span_hi);
    assert_eq(0U, plan.nhole);   /* adjacent, no gap */
}

TEST_FUNC(plan_records_holes_between_segments)
{
    elf64_phdr_t ph[3] = {
        { .p_type = PT_LOAD, .p_flags = PF_R,
          .p_offset = 0x2000, .p_vaddr = 0x2000,
          .p_filesz = 0x800, .p_memsz = 0x800 },    /* [0x2000,0x3000) */
        { .p_type = PT_LOAD, .p_flags = PF_R | PF_X,
          .p_offset = 0x5000, .p_vaddr = 0x5000,
          .p_filesz = 0x800, .p_memsz = 0x800 },    /* [0x5000,0x6000) */
        { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
          .p_offset = 0x7000, .p_vaddr = 0x7000,
          .p_filesz = 0x800, .p_memsz = 0x800 },    /* [0x7000,0x8000) */
    };
    ldso_map_plan_t plan;
    assert_true(ldso_plan_segments(ph, 3, &plan));
    assert_eq(2U, plan.nhole);
    assert_eq(0x3000ULL, plan.hole_lo[0]);
    assert_eq(0x5000ULL, plan.hole_hi[0]);
    assert_eq(0x6000ULL, plan.hole_lo[1]);
    assert_eq(0x7000ULL, plan.hole_hi[1]);
    assert_eq(0x2000ULL, plan.span_lo);
    assert_eq(0x8000ULL, plan.span_hi);
}


/* ── T3 debt: SHN_ABS resolution formula (spec 2026-11-28-dyn-libc-x86
 * §dyn_libc 夹具 5; T2 left the formula uncovered).  The synthetic
 * object anchors hash/symtab/strtab in a REAL host buffer so the
 * loader's bias arithmetic dereferences valid memory. */

#define SHN_TEST_BUF 0x1000ULL

static uint8_t shn_buf[SHN_TEST_BUF];
static dso_img_t shn_dso;
static elf64_phdr_t shn_ph[1];

/* One RW LOAD covering the whole anchor buffer, dyn table placed so
 * the guards have a range, hash/symtab/strtab wired for two GLOBAL
 * symbols: shn_abs (SHN_ABS, st_value outside the image window) and
 * norm_sym (regular, st_value inside).  Bucket 0 chains 1 → 2. */
static void shn_setup(void)
{
    memset(shn_buf, 0, sizeof(shn_buf));
    memset(&shn_dso, 0, sizeof(shn_dso));
    memset(shn_ph, 0, sizeof(shn_ph));

    uint32_t *hash = (uint32_t *)(shn_buf + 0x100);
    hash[0] = 1;              /* nbucket */
    hash[1] = 3;              /* nchain  */
    hash[2] = 1;              /* bucket[0] → sym 1 */
    hash[3] = 0;              /* chain[0] */
    hash[4] = 2;              /* chain[1] → sym 2 */
    hash[5] = 0;              /* chain[2] */

    elf64_sym_t *syms = (elf64_sym_t *)(shn_buf + 0x140);
    /* [0] null */
    syms[1].st_name = 1;      /* "shn_abs" */
    syms[1].st_info = (1u << 4) | 1u; /* GLOBAL OBJECT */
    syms[1].st_shndx = SHN_ABS;
    syms[1].st_value = 0x12345678ULL;  /* absolute, outside the window */
    syms[2].st_name = 9;      /* "norm_sym" */
    syms[2].st_info = (1u << 4) | 1u;
    syms[2].st_shndx = 1;
    syms[2].st_value = 0x40ULL;

    static const char strtab[] = "\0shn_abs\0norm_sym\0";
    memcpy(shn_buf + 0x1c0, strtab, sizeof(strtab));

    shn_ph[0].p_type = PT_LOAD;
    shn_ph[0].p_flags = PF_R | PF_W;
    shn_ph[0].p_offset = 0;
    shn_ph[0].p_vaddr = 0;
    shn_ph[0].p_filesz = SHN_TEST_BUF;
    shn_ph[0].p_memsz = SHN_TEST_BUF;

    shn_dso.bias = (uint64_t)(uintptr_t)shn_buf;
    shn_dso.hash_raw = 0x100;
    shn_dso.nbucket = 1;
    shn_dso.nchain = 3;
    shn_dso.symtab_raw = 0x140;
    shn_dso.syment = 24;
    shn_dso.strtab_raw = 0x1c0;
    shn_dso.strsz = sizeof(strtab);
    shn_dso.dyn_raw = 0x10;
    shn_dso.dyn_bytes = 16;
}

TEST_FUNC(ldso_shn_abs_lookup_no_bias)
{
    shn_setup();
    uint64_t s = 0;
    assert_true(lookup_in_dso(&shn_dso, "shn_abs", &s));
    /* SHN_ABS: S = st_value verbatim - no bias, even though the value
     * lies outside the image window (absolute constants are legal). */
    assert_eq(0x12345678ULL, s);
}

TEST_FUNC(ldso_global_lookup_uses_definer_bias)
{
    shn_setup();
    uint64_t s = 0;
    assert_true(lookup_in_dso(&shn_dso, "norm_sym", &s));
    assert_eq(shn_dso.bias + 0x40ULL, s);
}

TEST_FUNC(ldso_shn_abs_glob_dat_writes_abs_value)
{
    shn_setup();
    /* GLOB_DAT records against both symbols, targets in the RW LOAD. */
    elf64_rela_t *rela = (elf64_rela_t *)(shn_buf + 0x200);
    rela[0].r_offset = 0x600;
    rela[0].r_info = ((uint64_t)1 << 32) | 6;  /* GLOB_DAT, sym 1 */
    rela[1].r_offset = 0x608;
    rela[1].r_info = ((uint64_t)2 << 32) | 6;  /* GLOB_DAT, sym 2 */
    shn_dso.rela_raw = 0x200;
    shn_dso.rela_bytes = 48;

    /* The scope is the loader's global image table; park the synthetic
     * object in LIBRARY slot 1 for the test and restore afterwards.
     * Slot 0 is the main image and lookup_symbol skips it unless the
     * lazy main hash was initialized (g_main_hash_ok) - parking there
     * would fail every lookup with the unresolved exit. */
    assert_true(dso_table_ensure(2));
    dso_img_t saved1 = g_dso[1];
    unsigned saved_n = g_ndso;
    g_dso[1] = shn_dso;
    g_ndso = 2;

    int rc = apply_image_relocs(&shn_dso, shn_ph, 1, false);

    assert_eq(0, rc);
    uint64_t *t1 = (uint64_t *)(shn_buf + 0x600);
    uint64_t *t2 = (uint64_t *)(shn_buf + 0x608);
    assert_eq(0x12345678ULL, *t1);          /* SHN_ABS: no bias */
    assert_eq(shn_dso.bias + 0x40ULL, *t2); /* normal: definer bias */

    /* M2: R_*_ABS64 is allowed in both DSOs and main, with signed addend. */
    rela[1].r_info = ((uint64_t)2 << 32) | LDSO_R_ABS64;
    rela[1].r_addend = 0;
    *t2 = 0;
    assert_eq(0, apply_image_relocs(&shn_dso, shn_ph, 1, false));
    assert_eq(shn_dso.bias + 0x40ULL, *t2);

    bool saved_hash = g_main_hash_ok;
    g_main_hash_ok = true;
    rela[1].r_addend = 8;
    *t2 = 0;
    assert_eq(0, apply_image_relocs(&shn_dso, shn_ph, 1, true));
    assert_eq(shn_dso.bias + 0x40ULL + 8ULL, *t2);

    rela[1].r_addend = -8;
    *t2 = 0;
    assert_eq(0, apply_image_relocs(&shn_dso, shn_ph, 1, false));
    assert_eq(shn_dso.bias + 0x40ULL - 8ULL, *t2);
    g_main_hash_ok = saved_hash;

    g_dso[1] = saved1;
    g_ndso = saved_n;
}

TEST_FUNC(ldso_reloc_target_outside_writable_rejected)
{
    shn_setup();
    elf64_rela_t *rela = (elf64_rela_t *)(shn_buf + 0x200);
    rela[0].r_offset = 0x2000;               /* beyond the single LOAD */
    rela[0].r_info = ((uint64_t)1 << 32) | 6;
    shn_dso.rela_raw = 0x200;
    shn_dso.rela_bytes = 24;

    assert_true(dso_table_ensure(2));
    dso_img_t saved1 = g_dso[1];
    unsigned saved_n = g_ndso;
    g_dso[1] = shn_dso;
    g_ndso = 2;

    int rc = apply_image_relocs(&shn_dso, shn_ph, 1, false);

    g_dso[1] = saved1;
    g_ndso = saved_n;

    assert_eq(98, rc);
}


/* ── M1 unit tests: DT_GNU_HASH, long sym names, search path, dedup, growth ── */

static uint8_t gnu_buf[0x2000] __attribute__((aligned(16)));
static elf64_phdr_t gnu_ph[1];

static void setup_gnu_dso_base(dso_img_t *d, uint64_t gnu_va,
                               uint64_t sym_va, uint64_t str_va,
                               uint64_t str_sz)
{
    memset(gnu_buf, 0, sizeof(gnu_buf));
    memset(gnu_ph, 0, sizeof(gnu_ph));
    gnu_ph[0].p_type = PT_LOAD;
    gnu_ph[0].p_flags = PF_R | PF_W;
    gnu_ph[0].p_offset = 0;
    gnu_ph[0].p_vaddr = 0;
    gnu_ph[0].p_filesz = sizeof(gnu_buf);
    gnu_ph[0].p_memsz = sizeof(gnu_buf);

    memset(d, 0, sizeof(*d));
    d->bias = (uint64_t)(uintptr_t)gnu_buf;
    d->gnu_hash_raw = gnu_va;
    d->symtab_raw = sym_va;
    d->syment = LDSO_SYMENT;
    d->strtab_raw = str_va;
    d->strsz = str_sz;
    d->dyn_raw = 0x10;
    d->dyn_bytes = 32;
}

TEST_FUNC(ldso_gnu_hash_lookup_bloom_collision_and_empty)
{
    /* Build a valid DT_GNU_HASH with 2 symbols in the same bucket (nbuckets=1):
     * symoffset = 1, bloom_size = 2, bloom_shift = 6.
     * sym[1] = "alpha_fn" (val 0x100), sym[2] = "beta_fn" (val 0x200). */
    dso_img_t d;
    const uint64_t gnu_va = 0x100;
    const uint64_t sym_va = 0x400;
    const uint64_t str_va = 0x800;
    const char str_data[] = "\0alpha_fn\0beta_fn\0";
    setup_gnu_dso_base(&d, gnu_va, sym_va, str_va, sizeof(str_data));
    memcpy(gnu_buf + str_va, str_data, sizeof(str_data));

    elf64_sym_t *syms = (elf64_sym_t *)(gnu_buf + sym_va);
    syms[1].st_name = 1;
    syms[1].st_info = (STB_GLOBAL << 4);
    syms[1].st_shndx = 1;
    syms[1].st_value = 0x100;
    syms[2].st_name = 10;
    syms[2].st_info = (STB_WEAK << 4);
    syms[2].st_shndx = SHN_ABS;
    syms[2].st_value = 0xCAFE0000ULL;

    uint32_t h1 = gnu_hash_str("alpha_fn");
    uint32_t h2 = gnu_hash_str("beta_fn");
    uint32_t *hdr = (uint32_t *)(gnu_buf + gnu_va);
    hdr[0] = 1; /* nbuckets */
    hdr[1] = 1; /* symoffset */
    hdr[2] = 2; /* bloom_size */
    hdr[3] = 6; /* bloom_shift */

    uint64_t bloom[2] = { 0, 0 };
    bloom[(h1 / 64U) & 1U] |= (1ULL << (h1 & 63U)) | (1ULL << ((h1 >> 6) & 63U));
    bloom[(h2 / 64U) & 1U] |= (1ULL << (h2 & 63U)) | (1ULL << ((h2 >> 6) & 63U));
    memcpy(gnu_buf + gnu_va + 16, bloom, sizeof(bloom));

    uint32_t *buckets = (uint32_t *)(gnu_buf + gnu_va + 16 + 16);
    buckets[0] = 1; /* chain starts at sym 1 */
    uint32_t *chains = buckets + 1;
    chains[0] = (h1 & ~1U);       /* not end */
    chains[1] = (h2 & ~1U) | 1U;  /* end of chain */

    assert_true(init_hash_tables(&d, gnu_ph, 1));
    assert_eq(3ULL, d.gnu_nsyms);
    assert_eq(3ULL, d.nsyms);
    assert_eq(16ULL + 16ULL + 4ULL + 8ULL, d.gnu_hash_bytes);

    uint64_t val = 0;
    assert_true(lookup_in_dso(&d, "alpha_fn", &val));
    assert_eq(d.bias + 0x100ULL, val);
    assert_true(lookup_in_dso(&d, "beta_fn", &val));
    assert_eq(0xCAFE0000ULL, val);
    /* Missing symbol filtered by Bloom or chain */
    assert_false(lookup_in_dso(&d, "gamma_missing", &val));

    /* Guard list must include DT_GNU_HASH and SYMTAB */
    guard_t guards[GUARD_MAX];
    unsigned ng = build_guards(&d, guards);
    bool has_gnu_guard = false, has_sym_guard = false;
    for (unsigned i = 0; i < ng; i++) {
        if (guards[i].lo == gnu_va && guards[i].hi == gnu_va + d.gnu_hash_bytes)
            has_gnu_guard = true;
        if (guards[i].lo == sym_va && guards[i].hi == sym_va + 3ULL * LDSO_SYMENT)
            has_sym_guard = true;
    }
    assert_true(has_gnu_guard);
    assert_true(has_sym_guard);

    /* Empty buckets (max_sym == 0): valid with gnu_nsyms == symoffset */
    dso_img_t empty_d;
    setup_gnu_dso_base(&empty_d, gnu_va, sym_va, str_va, sizeof(str_data));
    uint32_t *ehdr = (uint32_t *)(gnu_buf + gnu_va);
    ehdr[0] = 2; ehdr[1] = 2; ehdr[2] = 1; ehdr[3] = 5;
    assert_true(init_hash_tables(&empty_d, gnu_ph, 1));
    assert_eq(2ULL, empty_d.gnu_nsyms);
    assert_false(lookup_in_dso(&empty_d, "alpha_fn", &val));
}

TEST_FUNC(ldso_gnu_hash_rejects_malformed)
{
    dso_img_t d;
    const uint64_t gnu_va = 0x100;
    const uint64_t sym_va = 0x400;
    const uint64_t str_va = 0x800;

    /* 1. Non-8-byte aligned gnu_hash_raw */
    setup_gnu_dso_base(&d, gnu_va + 4, sym_va, str_va, 16);
    uint32_t *hdr = (uint32_t *)(gnu_buf + gnu_va + 4);
    hdr[0] = 1; hdr[1] = 1; hdr[2] = 1; hdr[3] = 5;
    assert_false(init_gnu_hash_header(&d, gnu_ph, 1));

    /* 2. symoffset == 0 */
    setup_gnu_dso_base(&d, gnu_va, sym_va, str_va, 16);
    hdr = (uint32_t *)(gnu_buf + gnu_va);
    hdr[0] = 1; hdr[1] = 0; hdr[2] = 1; hdr[3] = 5;
    assert_false(init_gnu_hash_header(&d, gnu_ph, 1));

    /* 3. bloom_size not power of 2 */
    setup_gnu_dso_base(&d, gnu_va, sym_va, str_va, 16);
    hdr = (uint32_t *)(gnu_buf + gnu_va);
    hdr[0] = 1; hdr[1] = 1; hdr[2] = 3; hdr[3] = 5;
    assert_false(init_gnu_hash_header(&d, gnu_ph, 1));

    /* 4. bucket < symoffset (non-zero) */
    setup_gnu_dso_base(&d, gnu_va, sym_va, str_va, 16);
    hdr = (uint32_t *)(gnu_buf + gnu_va);
    hdr[0] = 1; hdr[1] = 3; hdr[2] = 1; hdr[3] = 5;
    *(uint32_t *)(gnu_buf + gnu_va + 16 + 8) = 2; /* < 3 */
    assert_false(init_gnu_hash_header(&d, gnu_ph, 1));

    /* 5. Unterminated chain running past PT_LOAD */
    setup_gnu_dso_base(&d, gnu_va, sym_va, str_va, 16);
    gnu_ph[0].p_filesz = gnu_va + 16 + 8 + 4 + 8; /* only 2 chain words */
    hdr = (uint32_t *)(gnu_buf + gnu_va);
    hdr[0] = 1; hdr[1] = 1; hdr[2] = 1; hdr[3] = 5;
    *(uint32_t *)(gnu_buf + gnu_va + 16 + 8) = 1;
    uint32_t *chains = (uint32_t *)(gnu_buf + gnu_va + 16 + 8 + 4);
    chains[0] = 0x10; /* low bit 0 */
    chains[1] = 0x20; /* low bit 0, then EOF */
    assert_false(init_gnu_hash_header(&d, gnu_ph, 1));
}

TEST_FUNC(ldso_sym_name_long_zero_copy)
{
    dso_img_t d;
    const uint64_t sym_va = 0x400;
    const uint64_t str_va = 0x800;
    setup_gnu_dso_base(&d, 0, sym_va, str_va, 256);
    d.nsyms = 2;

    char long_sym[121];
    for (int i = 0; i < 120; i++)
        long_sym[i] = (char)('a' + (i % 26));
    long_sym[120] = '\0';
    memcpy(gnu_buf + str_va + 1, long_sym, sizeof(long_sym));

    elf64_sym_t *syms = (elf64_sym_t *)(gnu_buf + sym_va);
    syms[1].st_name = 1;

    const char *got = sym_name_of(&d, 1);
    assert_true(got != NULL);
    assert_true(lds_streq(got, long_sym));
    assert_true(sym_name_of(&d, 2) == NULL); /* out of bounds */
}

static const char *g_mock_accept_path;
static char g_mock_tried_paths[8][LDSO_PATH_MAX];
static unsigned g_mock_tried_n;

static long mock_open_cb(const char *path)
{
    if (g_mock_tried_n < 8)
        lds_copy_cstr(g_mock_tried_paths[g_mock_tried_n++], LDSO_PATH_MAX, path);
    if (g_mock_accept_path && lds_streq(path, g_mock_accept_path))
        return 42;
    return -1;
}

TEST_FUNC(ldso_search_order_rpath_runpath_env_secure)
{
    assert_true(dso_table_ensure(1));
    dso_img_t saved0 = g_dso[0];
    uint32_t saved_ndso = g_ndso;
    bool saved_sec = g_secure;
    const char *saved_env = g_ld_library_path;

    static char strbuf[] = "\0/rpath1:/rpath2\0/run1::/run2\0";
    memset(&g_dso[0], 0, sizeof(g_dso[0]));
    g_dso[0].bias = (uint64_t)(uintptr_t)strbuf - 0x100ULL;
    g_dso[0].strtab_raw = 0x100ULL;
    g_dso[0].strsz = sizeof(strbuf);
    g_dso[0].has_rpath = true;
    g_dso[0].rpath_off = 1;
    g_dso[0].has_runpath = false;
    lds_copy_cstr(g_dso[0].path, sizeof(g_dso[0].path), "/bin/app");
    g_ndso = 1;

    g_test_open_hook = mock_open_cb;
    char resolved[LDSO_PATH_MAX];

    /* Case 1: RPATH (no RUNPATH) takes precedence over LD_LIBRARY_PATH */
    g_secure = false;
    g_ld_library_path = "/envdir";
    g_mock_tried_n = 0;
    g_mock_accept_path = "/envdir/libfoo.so";
    assert_eq(42L, open_needed_lib("libfoo.so", 0, resolved, sizeof(resolved)));
    assert_true(lds_streq(resolved, "/envdir/libfoo.so"));
    assert_eq(3U, g_mock_tried_n);
    assert_true(lds_streq(g_mock_tried_paths[0], "/rpath1/libfoo.so"));
    assert_true(lds_streq(g_mock_tried_paths[1], "/rpath2/libfoo.so"));
    assert_true(lds_streq(g_mock_tried_paths[2], "/envdir/libfoo.so"));

    /* Case 2: RUNPATH suppresses RPATH; LD_LIBRARY_PATH comes before RUNPATH; empty "::" skipped */
    g_dso[0].has_runpath = true;
    g_dso[0].runpath_off = 17; /* "/run1::/run2" */
    g_mock_tried_n = 0;
    g_mock_accept_path = "/usr/lib/libfoo.so";
    assert_eq(42L, open_needed_lib("libfoo.so", 0, resolved, sizeof(resolved)));
    assert_eq(5U, g_mock_tried_n);
    assert_true(lds_streq(g_mock_tried_paths[0], "/envdir/libfoo.so"));
    assert_true(lds_streq(g_mock_tried_paths[1], "/run1/libfoo.so"));
    assert_true(lds_streq(g_mock_tried_paths[2], "/run2/libfoo.so"));
    assert_true(lds_streq(g_mock_tried_paths[3], "/lib/libfoo.so"));
    assert_true(lds_streq(g_mock_tried_paths[4], "/usr/lib/libfoo.so"));

    /* Case 3: AT_SECURE != 0 skips LD_LIBRARY_PATH */
    g_secure = true;
    g_mock_tried_n = 0;
    g_mock_accept_path = "/run1/libfoo.so";
    assert_eq(42L, open_needed_lib("libfoo.so", 0, resolved, sizeof(resolved)));
    assert_eq(1U, g_mock_tried_n);
    assert_true(lds_streq(g_mock_tried_paths[0], "/run1/libfoo.so"));

    g_test_open_hook = NULL;
    g_dso[0] = saved0;
    g_ndso = saved_ndso;
    g_secure = saved_sec;
    g_ld_library_path = saved_env;
}

TEST_FUNC(ldso_origin_expansion_and_argc_zero)
{
    char out[LDSO_PATH_MAX];
    /* Standard $ORIGIN and ${ORIGIN} */
    assert_true(expand_search_dir("$ORIGIN/../lib", 14, "/opt/bin/app", out, sizeof(out)));
    assert_true(lds_streq(out, "/opt/bin/../lib"));
    assert_true(expand_search_dir("${ORIGIN}/sub", 13, "/app", out, sizeof(out)));
    assert_true(lds_streq(out, "//sub"));
    /* Origin path without slash must reject $ORIGIN */
    assert_false(expand_search_dir("$ORIGIN/lib", 11, "app", out, sizeof(out)));
    /* Literal path without $ORIGIN works even with empty origin_path */
    assert_true(expand_search_dir("/usr/lib", 8, "", out, sizeof(out)));
    assert_true(lds_streq(out, "/usr/lib"));

    /* Bounded stack walk with argc == 0 and AT_SECURE + LD_LIBRARY_PATH */
    static const char env_ld[] = "LD_LIBRARY_PATH=/custom";
    uint64_t fake_stack[] = {
        0, /* argc == 0 */
        0, /* argv NULL */
        (uint64_t)(uintptr_t)env_ld,
        0, /* envp NULL */
        AT_SECURE, 0,
        AT_NULL, 0
    };
    const char *found = envp_find_ld_library_path(fake_stack);
    assert_true(found != NULL && lds_streq(found, "/custom"));
    assert_eq(0ULL, auxv_get(fake_stack, AT_SECURE, 99));
}

TEST_FUNC(ldso_dedup_dev_ino_soname_and_pending_cap)
{
    assert_true(dso_table_ensure(3));
    uint32_t saved_ndso = g_ndso;
    uint32_t saved_npend = g_npending;

    memset(&g_dso[1], 0, sizeof(g_dso[1]));
    lds_copy_cstr(g_dso[1].path, sizeof(g_dso[1].path), "/lib/libfoo.so.1");
    lds_copy_cstr(g_dso[1].soname, sizeof(g_dso[1].soname), "libfoo.so.1");
    g_dso[1].st_dev = 7;
    g_dso[1].st_ino = 12345;
    g_ndso = 2;

    assert_true(is_loaded_by_name_or_soname("/lib/libfoo.so.1"));
    assert_true(is_loaded_by_name_or_soname("libfoo.so.1"));
    assert_false(is_loaded_by_name_or_soname("libbar.so"));
    assert_true(is_loaded_by_dev_ino(7, 12345));
    assert_false(is_loaded_by_dev_ino(0, 0));
    assert_false(is_loaded_by_dev_ino(7, 99999));

    /* Pending queue must grow cleanly beyond LDSO_MAX_LIBS (256) up to LDSO_PENDING_MAX */
    g_npending = 0;
    assert_true(pending_ensure(300));
    assert_true(g_pending_cap >= 300);
    assert_false(pending_ensure(LDSO_PENDING_MAX + 1U));

    g_ndso = saved_ndso;
    g_npending = saved_npend;
}

TEST_FUNC(ldso_dynamic_table_growth_past_8_and_cap)
{
    uint32_t saved_ndso = g_ndso;
    assert_true(dso_table_ensure(20));
    assert_true(g_dso_cap >= 20);
    g_dso[19].bias = 0xABCD0000ULL;
    assert_true(dso_table_ensure(64));
    assert_eq(0xABCD0000ULL, g_dso[19].bias);
    assert_true(dso_table_ensure(1U + LDSO_MAX_LIBS));
    assert_false(dso_table_ensure(2U + LDSO_MAX_LIBS));
    g_ndso = saved_ndso;
}


TEST_FUNC(ldso_m2_relro_extract_and_window)
{
    dso_img_t d;
    memset(&d, 0, sizeof(d));
    d.bias = 0x100000ULL;
    elf64_phdr_t ph[2] = {
        { .p_type = PT_LOAD, .p_flags = PF_R | PF_W,
          .p_offset = 0x2000, .p_vaddr = 0x4000, .p_paddr = 0x4000,
          .p_filesz = 0x12a8, .p_memsz = 0x12a8, .p_align = 0x1000 },
        { .p_type = PT_GNU_RELRO, .p_flags = PF_R,
          .p_offset = 0x2000, .p_vaddr = 0x4000, .p_paddr = 0x4000,
          .p_filesz = 0x12a8, .p_memsz = 0x2000, .p_align = 1 },
    };
    assert_true(extract_relro_phdr(ph, 2, &d));
    assert_true(d.has_relro);
    uint64_t rstart = 0, rlen = 0;
    assert_true(relro_protect_window(&d, &rstart, &rlen));
    assert_eq(0x104000ULL, rstart);
    assert_eq(0x2000ULL, rlen);

    /* RELRO extending past the mapped page boundary must be rejected. */
    memset(&d, 0, sizeof(d));
    ph[1].p_memsz = 0x2001;
    assert_false(extract_relro_phdr(ph, 2, &d));
}

TEST_FUNC(ldso_m2_diamond_dfs_init_order)
{
    uint32_t saved_ndso = g_ndso;
    assert_true(dso_table_ensure(4));
    for (uint32_t i = 0; i < 4; i++)
        memset(&g_dso[i], 0, sizeof(dso_img_t));
    g_ndso = 4;
    /* Diamond: 0 (main) -> 1 (A), 2 (B); 1 (A) -> 3 (C); 3 (C) -> 2 (B). */
    dso_add_dep(0, 1);
    dso_add_dep(0, 2);
    dso_add_dep(1, 3);
    dso_add_dep(3, 2);
    dso_add_dep(3, 2); /* duplicate edge ignored */
    assert_eq(1, g_dso[3].ndep);

    build_init_order();
    assert_eq(4U, g_init_order_len);
    /* Expected post-order: B(2) -> C(3) -> A(1) -> main(0). */
    assert_eq(2U, g_init_order[0]);
    assert_eq(3U, g_init_order[1]);
    assert_eq(1U, g_init_order[2]);
    assert_eq(0U, g_init_order[3]);
    g_ndso = saved_ndso;
}

HOST_CASE(ldso_units, load_page_window_rejects_wrap, NULL, load_page_window_rejects_wrap, NULL);
HOST_CASE(ldso_units, load_page_window_normal_shape, NULL, load_page_window_normal_shape, NULL);
HOST_CASE(ldso_units, content_page_window_rejects_wrap, NULL, content_page_window_rejects_wrap, NULL);
HOST_CASE(ldso_units, target_check_accepts_bss_tail, NULL, target_check_accepts_bss_tail, NULL);
HOST_CASE(ldso_units, jmprel_rejects_relative_before_branches, NULL, jmprel_rejects_relative_before_branches, NULL);
HOST_CASE(ldso_units, dyn_file_range_rejects_past_eof, NULL, dyn_file_range_rejects_past_eof, NULL);
HOST_CASE(ldso_units, dyn_file_range_rejects_offset_mismatch, NULL, dyn_file_range_rejects_offset_mismatch, NULL);
HOST_CASE(ldso_units, dyn_file_range_requires_readable_covering_load, NULL, dyn_file_range_requires_readable_covering_load, NULL);
HOST_CASE(ldso_units, plan_rx_no_memset_no_anon, NULL, plan_rx_no_memset_no_anon, NULL);

/* ── DYNLINK-M3 runtime unit tests ─────────────────────────────── */

static void m3_reset_runtime(void)
{
    ldso_tables_release();
    g_runtime_active = true;
    g_global_order_len = 0;
    g_init_order_len = 0;
    g_local_scope = NULL;
    g_local_scope_len = 0;
    g_cxa_finalize_fn = NULL;
    g_test_open_hook = NULL;
    g_test_fstat_hook = NULL;
    assert_true(dso_table_ensure(16));
    g_ndso = 1;
    lds_zero(&g_dso[0], sizeof(g_dso[0]));
    g_dso[0].active = true;
    g_dso[0].pinned = true;
    g_dso[0].global = true;
    g_dso[0].gen = 1;
    strncpy(g_dso[0].path, "main", sizeof(g_dso[0].path) - 1);
    global_order_add(0);
}

/* Populate a synthetic DSO slot with a 1-symbol or 2-symbol SysV hash table
 * backed by a caller-supplied 4 KiB buffer (bias = (uint64_t)(uintptr_t)buf). */
static void m3_setup_sym_dso(uint32_t idx, uint8_t *buf, const char *name,
                             const char *sym1, uint64_t val1, uint64_t sz1,
                             const char *sym2, uint64_t val2, uint64_t sz2)
{
    memset(buf, 0, 4096);
    const uint64_t sym_va  = 0x080;
    const uint64_t str_va  = 0x200;
    const uint64_t hash_va = 0x300;

    char *str = (char *)(buf + str_va);
    size_t off1 = 1;
    size_t l1 = strlen(sym1);
    memcpy(str + off1, sym1, l1 + 1);
    size_t off2 = off1 + l1 + 1;
    size_t nsyms = 2;
    if (sym2) {
        size_t l2 = strlen(sym2);
        memcpy(str + off2, sym2, l2 + 1);
        nsyms = 3;
    }

    elf64_sym_t *syms = (elf64_sym_t *)(buf + sym_va);
    syms[1].st_name  = (uint32_t)off1;
    syms[1].st_info  = (uint8_t)((STB_GLOBAL << 4) | 2U);
    syms[1].st_shndx = 1;
    syms[1].st_value = val1;
    syms[1].st_size  = sz1;
    if (sym2) {
        syms[2].st_name  = (uint32_t)off2;
        syms[2].st_info  = (uint8_t)((STB_GLOBAL << 4) | 2U);
        syms[2].st_shndx = 1;
        syms[2].st_value = val2;
        syms[2].st_size  = sz2;
    }

    /* Minimal SysV hash: 1 bucket, chain 0 -> 1 (-> 2) -> 0 */
    uint32_t *ht = (uint32_t *)(buf + hash_va);
    ht[0] = 1;
    ht[1] = (uint32_t)nsyms;
    ht[2] = 1;           /* bucket[0] = 1 */
    ht[3 + 0] = 0;       /* chain[0] */
    ht[3 + 1] = sym2 ? 2U : 0U;
    if (sym2)
        ht[3 + 2] = 0;

    dso_img_t *d = &g_dso[idx];
    d->bias = (uint64_t)(uintptr_t)buf;
    d->symtab_raw = sym_va;
    d->strtab_raw = str_va;
    d->strsz = 0x100;
    d->hash_raw = hash_va;
    d->nbucket = 1;
    d->nchain = (uint32_t)nsyms;
    d->nsyms = nsyms;
    d->active = true;
    d->gen = d->gen ? d->gen : 1U;
    strncpy(d->path, name, sizeof(d->path) - 1);
    strncpy(d->soname, name, sizeof(d->soname) - 1);
    d->nsegs = 1;
    d->segs[0].vbase = d->bias;
    d->segs[0].len = 4096;
    d->segs[0].prot = PROT_READ | PROT_EXEC;
}

TEST_FUNC(ldso_m3_handle_generation_and_stale)
{
    m3_reset_runtime();
    uint32_t s1 = 0;
    assert_true(dso_alloc_slot(&s1));
    assert_eq(1U, s1);
    g_dso[s1].active = true;
    uint32_t gen1 = g_dso[s1].gen;

    void *h1 = dso_make_handle(s1);
    assert_true(h1 != NULL && h1 != LDSO_RTLD_NEXT);

    uint32_t out = 99;
    assert_true(dso_decode_handle(h1, &out));
    assert_eq(s1, out);

    /* Reject NULL, RTLD_NEXT, bogus high bits, inactive slot */
    assert_false(dso_decode_handle(NULL, &out));
    assert_false(dso_decode_handle(LDSO_RTLD_NEXT, &out));
    assert_false(dso_decode_handle((void *)0x1234ULL, &out));

    g_dso[s1].active = false;
    assert_false(dso_decode_handle(h1, &out));

    /* Reallocating the same slot must bump generation and keep h1 stale */
    uint32_t s2 = 0;
    assert_true(dso_alloc_slot(&s2));
    assert_eq(s1, s2);
    g_dso[s2].active = true;
    assert_true(g_dso[s2].gen != gen1);
    assert_false(dso_decode_handle(h1, &out));

    void *h2 = dso_make_handle(s2);
    assert_true(h2 != h1);
    assert_true(dso_decode_handle(h2, &out));
    assert_eq(s2, out);

    ldso_tables_release();
    g_runtime_active = false;
}

TEST_FUNC(ldso_m3_scope_local_global_and_noload_promote)
{
    m3_reset_runtime();
    static uint8_t buf_g[4096], buf_l[4096], buf_d[4096];

    uint32_t ig = 0, il = 0, id = 0;
    assert_true(dso_alloc_slot(&ig));
    assert_true(dso_alloc_slot(&il));
    assert_true(dso_alloc_slot(&id));

    m3_setup_sym_dso(ig, buf_g, "libg.so", "sym_g", 0x500, 16, NULL, 0, 0);
    m3_setup_sym_dso(il, buf_l, "libl.so", "sym_l", 0x600, 16, NULL, 0, 0);
    m3_setup_sym_dso(id, buf_d, "libd.so", "sym_d", 0x700, 16, NULL, 0, 0);

    global_order_add(ig);
    g_dso[il].open_count = 1;
    dso_add_dep(il, id);

    char err[128];
    /* RTLD_DEFAULT sees libg, NOT local libl or its dep libd */
    void *p = ldso_dlsym_impl(LDSO_RTLD_DEFAULT, "sym_g", NULL, err, sizeof(err));
    assert_eq((uintptr_t)(buf_g + 0x500), (uintptr_t)p);
    assert_true(ldso_dlsym_impl(LDSO_RTLD_DEFAULT, "sym_l", NULL, err, sizeof(err)) == NULL);
    assert_true(ldso_dlsym_impl(LDSO_RTLD_DEFAULT, "sym_d", NULL, err, sizeof(err)) == NULL);

    /* Explicit handle to libl sees both sym_l and transitive dep sym_d */
    void *hl = dso_make_handle(il);
    assert_eq((uintptr_t)(buf_l + 0x600),
              (uintptr_t)ldso_dlsym_impl(hl, "sym_l", NULL, err, sizeof(err)));
    assert_eq((uintptr_t)(buf_d + 0x700),
              (uintptr_t)ldso_dlsym_impl(hl, "sym_d", NULL, err, sizeof(err)));

    /* RTLD_NOLOAD | RTLD_GLOBAL promotes libl AND its dep libd into global scope */
    void *hp = ldso_dlopen_impl("libl.so", LDSO_RTLD_NOLOAD | LDSO_RTLD_GLOBAL,
                                NULL, err, sizeof(err));
    assert_eq((uintptr_t)hl, (uintptr_t)hp);
    assert_eq(2U, g_dso[il].open_count);
    assert_eq((uintptr_t)(buf_l + 0x600),
              (uintptr_t)ldso_dlsym_impl(LDSO_RTLD_DEFAULT, "sym_l", NULL, err, sizeof(err)));
    assert_eq((uintptr_t)(buf_d + 0x700),
              (uintptr_t)ldso_dlsym_impl(LDSO_RTLD_DEFAULT, "sym_d", NULL, err, sizeof(err)));

    ldso_tables_release();
    g_runtime_active = false;
}

TEST_FUNC(ldso_m3_dlsym_rtld_next_global_and_local_caller)
{
    m3_reset_runtime();
    static uint8_t buf_m[4096], buf_1[4096], buf_2[4096], buf_loc[4096];

    m3_setup_sym_dso(0, buf_m, "main", "target_fn", 0x400, 16, NULL, 0, 0);
    g_dso[0].pinned = true;

    uint32_t i1 = 0, i2 = 0, iloc = 0;
    assert_true(dso_alloc_slot(&i1));
    assert_true(dso_alloc_slot(&i2));
    assert_true(dso_alloc_slot(&iloc));

    m3_setup_sym_dso(i1, buf_1, "lib1.so", "target_fn", 0x410, 16, NULL, 0, 0);
    m3_setup_sym_dso(i2, buf_2, "lib2.so", "target_fn", 0x420, 16, NULL, 0, 0);
    m3_setup_sym_dso(iloc, buf_loc, "libloc.so", "target_fn", 0x430, 16, NULL, 0, 0);
    global_order_add(i1);
    global_order_add(i2);
    /* libloc is RTLD_LOCAL and depends on lib2 */
    dso_add_dep(iloc, i2);

    char err[128];
    /* Caller in main -> lib1 */
    void *p = ldso_dlsym_impl(LDSO_RTLD_NEXT, "target_fn", buf_m + 0x10, err, sizeof(err));
    assert_eq((uintptr_t)(buf_1 + 0x410), (uintptr_t)p);
    /* Caller in lib1 -> lib2 */
    p = ldso_dlsym_impl(LDSO_RTLD_NEXT, "target_fn", buf_1 + 0x10, err, sizeof(err));
    assert_eq((uintptr_t)(buf_2 + 0x420), (uintptr_t)p);
    /* Caller in lib2 (last in global order) -> NULL */
    p = ldso_dlsym_impl(LDSO_RTLD_NEXT, "target_fn", buf_2 + 0x10, err, sizeof(err));
    assert_true(p == NULL);
    /* Caller in RTLD_LOCAL libloc -> finds its dep lib2 first */
    p = ldso_dlsym_impl(LDSO_RTLD_NEXT, "target_fn", buf_loc + 0x10, err, sizeof(err));
    assert_eq((uintptr_t)(buf_2 + 0x420), (uintptr_t)p);

    ldso_tables_release();
    g_runtime_active = false;
}

TEST_FUNC(ldso_m3_dlclose_reachability_diamond_cycle_nodelete)
{
    m3_reset_runtime();
    char err[128];

    /* 1. Diamond: A -> D, B -> D. Allocate heap segments so ASan verifies free. */
    uint32_t ia = 0, ib = 0, id = 0;
    assert_true(dso_alloc_slot(&ia));
    assert_true(dso_alloc_slot(&ib));
    assert_true(dso_alloc_slot(&id));
    uint32_t ds[3] = { ia, ib, id };
    for (int k = 0; k < 3; k++) {
        uint8_t *seg = (uint8_t *)calloc(1, 4096);
        assert_true(seg != NULL);
        g_dso[ds[k]].active = true;
        g_dso[ds[k]].nsegs = 1;
        g_dso[ds[k]].segs[0].vbase = (uint64_t)(uintptr_t)seg;
        g_dso[ds[k]].segs[0].len = 4096;
        g_dso[ds[k]].segs[0].prot = PROT_READ;
    }
    g_dso[ia].open_count = 1;
    g_dso[ib].open_count = 1;
    dso_add_dep(ia, id);
    dso_add_dep(ib, id);
    g_init_order[g_init_order_len++] = (uint16_t)id;
    g_init_order[g_init_order_len++] = (uint16_t)ia;
    g_init_order[g_init_order_len++] = (uint16_t)ib;

    void *ha = dso_make_handle(ia);
    void *hb = dso_make_handle(ib);

    assert_eq(0, ldso_dlclose_impl(ha, err, sizeof(err)));
    assert_false(g_dso[ia].active);
    assert_true(g_dso[ib].active);
    assert_true(g_dso[id].active); /* still reachable from B */

    /* Closing A again must fail (stale handle) */
    assert_eq(-1, ldso_dlclose_impl(ha, err, sizeof(err)));

    assert_eq(0, ldso_dlclose_impl(hb, err, sizeof(err)));
    assert_false(g_dso[ib].active);
    assert_false(g_dso[id].active); /* now unreachable and unloaded */

    /* 2. Cycle: X <-> Y, only X opened -> closing X unloads both */
    uint32_t ix = 0, iy = 0;
    assert_true(dso_alloc_slot(&ix));
    assert_true(dso_alloc_slot(&iy));
    g_dso[ix].active = true;
    g_dso[iy].active = true;
    g_dso[ix].open_count = 1;
    dso_add_dep(ix, iy);
    dso_add_dep(iy, ix);
    void *hx = dso_make_handle(ix);
    assert_eq(0, ldso_dlclose_impl(hx, err, sizeof(err)));
    assert_false(g_dso[ix].active);
    assert_false(g_dso[iy].active);

    /* 3. RTLD_NODELETE (pinned): open_count drops to 0, stays active */
    uint32_t ip = 0;
    assert_true(dso_alloc_slot(&ip));
    g_dso[ip].active = true;
    g_dso[ip].pinned = true;
    g_dso[ip].open_count = 1;
    void *hp = dso_make_handle(ip);
    assert_eq(0, ldso_dlclose_impl(hp, err, sizeof(err)));
    assert_true(g_dso[ip].active);
    assert_eq(0U, g_dso[ip].open_count);
    assert_eq(-1, ldso_dlclose_impl(hp, err, sizeof(err)));

    ldso_tables_release();
    g_runtime_active = false;
}

TEST_FUNC(ldso_m3_dladdr_nearest_symbol_and_miss)
{
    m3_reset_runtime();
    static uint8_t buf[4096];
    uint32_t idx = 0;
    assert_true(dso_alloc_slot(&idx));
    m3_setup_sym_dso(idx, buf, "/lib/libaddr.so",
                     "fn_alpha", 0x500, 0x40,
                     "fn_beta",  0x600, 0x20);

    ldso_dl_info_t info;
    assert_eq(1, ldso_dladdr_impl(buf + 0x518, &info));
    assert_true(strcmp(info.dli_fname, "/lib/libaddr.so") == 0);
    assert_eq((uintptr_t)buf, (uintptr_t)info.dli_fbase);
    assert_true(info.dli_sname != NULL && strcmp(info.dli_sname, "fn_alpha") == 0);
    assert_eq((uintptr_t)(buf + 0x500), (uintptr_t)info.dli_saddr);

    assert_eq(1, ldso_dladdr_impl(buf + 0x604, &info));
    assert_true(info.dli_sname != NULL && strcmp(info.dli_sname, "fn_beta") == 0);
    assert_eq((uintptr_t)(buf + 0x600), (uintptr_t)info.dli_saddr);

    /* Address inside segment but past fn_alpha's st_size -> dli_sname == NULL */
    assert_eq(1, ldso_dladdr_impl(buf + 0x580, &info));
    assert_true(strcmp(info.dli_fname, "/lib/libaddr.so") == 0);
    assert_true(info.dli_sname == NULL);
    assert_true(info.dli_saddr == NULL);

    /* Address outside all DSO segments -> returns 0 */
    assert_eq(0, ldso_dladdr_impl((const void *)0x12345678ULL, &info));

    ldso_tables_release();
    g_runtime_active = false;
}

static long m3_always_enoent_open(const char *path)
{
    (void)path;
    return -1;
}

TEST_FUNC(ldso_m3_dlopen_errors_and_invalid_flags)
{
    m3_reset_runtime();
    g_test_open_hook = m3_always_enoent_open;
    char err[128];

    /* Unknown flag bits rejected */
    err[0] = '\0';
    assert_true(ldso_dlopen_impl("libx.so", 0x8000, NULL, err, sizeof(err)) == NULL);
    assert_true(err[0] != '\0');

    /* Missing RTLD_LAZY / RTLD_NOW without RTLD_NOLOAD rejected */
    err[0] = '\0';
    assert_true(ldso_dlopen_impl("libx.so", LDSO_RTLD_GLOBAL, NULL, err, sizeof(err)) == NULL);
    assert_true(err[0] != '\0');

    /* RTLD_NOLOAD on unloaded library returns NULL without setting error */
    err[0] = '\0';
    assert_true(ldso_dlopen_impl("libnope.so", LDSO_RTLD_NOLOAD, NULL, err, sizeof(err)) == NULL);
    assert_true(err[0] == '\0');

    /* Missing file returns NULL and leaves no active slot leaked */
    err[0] = '\0';
    assert_true(ldso_dlopen_impl("libmissing.so", LDSO_RTLD_NOW, NULL, err, sizeof(err)) == NULL);
    assert_true(err[0] != '\0');
    for (uint32_t i = 1; i < g_ndso; i++)
        assert_false(g_dso[i].active);

    /* dlopen(NULL, RTLD_NOW) returns main handle and increments open_count */
    void *hm = ldso_dlopen_impl(NULL, LDSO_RTLD_NOW, NULL, err, sizeof(err));
    assert_true(hm != NULL);
    assert_eq(1U, g_dso[0].open_count);
    assert_eq(0, ldso_dlclose_impl(hm, err, sizeof(err)));
    assert_eq(0U, g_dso[0].open_count);

    ldso_tables_release();
    g_runtime_active = false;
}

HOST_CASE(ldso_units, plan_bss_same_page_no_anon, NULL, plan_bss_same_page_no_anon, NULL);
HOST_CASE(ldso_units, plan_bss_cross_page_anon_tail, NULL, plan_bss_cross_page_anon_tail, NULL);
HOST_CASE(ldso_units, plan_pure_bss_all_anon, NULL, plan_pure_bss_all_anon, NULL);
HOST_CASE(ldso_units, plan_overlap_on_full_memory_windows, NULL, plan_overlap_on_full_memory_windows, NULL);
HOST_CASE(ldso_units, plan_records_holes_between_segments, NULL, plan_records_holes_between_segments, NULL);
HOST_CASE(ldso_units, ldso_shn_abs_lookup_no_bias, NULL, ldso_shn_abs_lookup_no_bias, NULL);
HOST_CASE(ldso_units, ldso_global_lookup_uses_definer_bias, NULL, ldso_global_lookup_uses_definer_bias, NULL);
HOST_CASE(ldso_units, ldso_shn_abs_glob_dat_writes_abs_value, NULL, ldso_shn_abs_glob_dat_writes_abs_value, NULL);
HOST_CASE(ldso_units, ldso_reloc_target_outside_writable_rejected, NULL, ldso_reloc_target_outside_writable_rejected, NULL);

HOST_CASE(ldso_units, ldso_gnu_hash_lookup_bloom_collision_and_empty, NULL, ldso_gnu_hash_lookup_bloom_collision_and_empty, NULL);
HOST_CASE(ldso_units, ldso_gnu_hash_rejects_malformed, NULL, ldso_gnu_hash_rejects_malformed, NULL);
HOST_CASE(ldso_units, ldso_sym_name_long_zero_copy, NULL, ldso_sym_name_long_zero_copy, NULL);
HOST_CASE(ldso_units, ldso_search_order_rpath_runpath_env_secure, NULL, ldso_search_order_rpath_runpath_env_secure, NULL);
HOST_CASE(ldso_units, ldso_origin_expansion_and_argc_zero, NULL, ldso_origin_expansion_and_argc_zero, NULL);
HOST_CASE(ldso_units, ldso_dedup_dev_ino_soname_and_pending_cap, NULL, ldso_dedup_dev_ino_soname_and_pending_cap, NULL);
HOST_CASE(ldso_units, ldso_dynamic_table_growth_past_8_and_cap, NULL, ldso_dynamic_table_growth_past_8_and_cap, NULL);

HOST_CASE(ldso_units, ldso_m2_relro_extract_and_window, NULL, ldso_m2_relro_extract_and_window, NULL);
HOST_CASE(ldso_units, ldso_m2_diamond_dfs_init_order, NULL, ldso_m2_diamond_dfs_init_order, NULL);

HOST_CASE(ldso_units, ldso_m3_handle_generation_and_stale, NULL, ldso_m3_handle_generation_and_stale, NULL);
HOST_CASE(ldso_units, ldso_m3_scope_local_global_and_noload_promote, NULL, ldso_m3_scope_local_global_and_noload_promote, NULL);
HOST_CASE(ldso_units, ldso_m3_dlsym_rtld_next_global_and_local_caller, NULL, ldso_m3_dlsym_rtld_next_global_and_local_caller, NULL);
HOST_CASE(ldso_units, ldso_m3_dlclose_reachability_diamond_cycle_nodelete, NULL, ldso_m3_dlclose_reachability_diamond_cycle_nodelete, NULL);
HOST_CASE(ldso_units, ldso_m3_dladdr_nearest_symbol_and_miss, NULL, ldso_m3_dladdr_nearest_symbol_and_miss, NULL);
HOST_CASE(ldso_units, ldso_m3_dlopen_errors_and_invalid_flags, NULL, ldso_m3_dlopen_errors_and_invalid_flags, NULL);


/* ── DYNLINK-M4 TLS runtime unit tests ─────────────────────────── */

static void m4_reset_tls(void)
{
    memset(g_tls_mods, 0, sizeof(g_tls_mods));
    g_tls_gen = 0;
    g_tls_static_used = 0;
    g_tls_static_limit = 0;
    g_tls_static_align = 16;
    g_tls_ready = false;
    g_host_tp = NULL;
}

TEST_FUNC(ldso_m4_tls_variant_i_and_ii_offsets)
{
    /* Variant II (x86_64): negative offsets below tp. */
    uint64_t off = 0;
    int64_t tp_off = 0;

    /* 1. Simple 16B-aligned 24B block, p_vaddr % align == 0 -> -32 */
    assert_true(tls_calc_variant_ii(&off, 24, 16, 0, &tp_off));
    assert_eq(-32LL, tp_off);
    assert_eq(32ULL, off);

    /* 2. 64B-aligned 12B block with non-zero p_vaddr % 64 == 16:
     * base = 32 + 12 = 44; aligned = align_up(44 + 16, 64) = 64; d = 64 - 16 = 48.
     * Check: (-48) mod 64 == 16 == p_vaddr % 64, and -48 + 12 = -36 <= -32. */
    assert_true(tls_calc_variant_ii(&off, 12, 64, 16, &tp_off));
    assert_eq(-48LL, tp_off);
    assert_eq(48ULL, off);
    assert_eq(16ULL, ((uint64_t)tp_off) & 63ULL);

    /* 3. Non-power-of-two align rejected */
    assert_false(tls_calc_variant_ii(&off, 16, 24, 0, &tp_off));

    /* Variant I (AArch64): positive offsets starting after 16B TCB header. */
    uint64_t v1_off = 16;
    int64_t v1_tp = 0;
    /* align 16, r=0 -> d=16, next=40 */
    assert_true(tls_calc_variant_i(&v1_off, 24, 16, 0, &v1_tp));
    assert_eq(16LL, v1_tp);
    assert_eq(40ULL, v1_off);

    /* align 64, r=16: rem=40, pad=(16-40)&63 = 40 -> d=80 (80%64==16), next=92 */
    assert_true(tls_calc_variant_i(&v1_off, 12, 64, 16, &v1_tp));
    assert_eq(80LL, v1_tp);
    assert_eq(92ULL, v1_off);
    assert_eq(16ULL, ((uint64_t)v1_tp) & 63ULL);

    /* Non-power-of-two align rejected */
    assert_false(tls_calc_variant_i(&v1_off, 16, 12, 0, &v1_tp));
}

TEST_FUNC(ldso_m4_tls_static_surplus_and_exhaustion)
{
    m4_reset_tls();
    static uint8_t tmpl_a[32];
    static uint8_t tmpl_b[256];
    static uint8_t tmpl_c[1024];
    for (size_t i = 0; i < sizeof(tmpl_a); i++) tmpl_a[i] = (uint8_t)(0xA0 + i);
    for (size_t i = 0; i < sizeof(tmpl_b); i++) tmpl_b[i] = (uint8_t)(0x55);

    dso_img_t main_d;
    memset(&main_d, 0, sizeof(main_d));
    main_d.has_tls = true;
    main_d.bias = (uint64_t)(uintptr_t)tmpl_a;
    main_d.tls_vaddr = 0;
    main_d.tls_filesz = sizeof(tmpl_a);
    main_d.tls_memsz = 48;
    main_d.tls_align = 64;
    assert_true(tls_register_dso_mod(&main_d, true));
    assert_eq(1U, main_d.tls_modid);
    assert_true(g_tls_mods[1].in_static);

    /* Finalize static limit with LDSO_STATIC_TLS_SURPLUS. */
    g_tls_static_limit = g_tls_static_used + LDSO_STATIC_TLS_SURPLUS;
    g_tls_ready = true;

    size_t blk_sz = 0, blk_align = 0;
    ldso_tls_layout_impl(&blk_sz, &blk_align);
    assert_eq(64U, blk_align);
    assert_true(blk_sz >= g_tls_static_limit + sizeof(os01_tcb_t));

    void *blk = calloc(1, blk_sz + blk_align);
    assert_true(blk != NULL);
    void *tcb_ptr = NULL, *tp_ptr = NULL;
    assert_eq(0, ldso_tls_init_thread_impl(blk, blk_sz + blk_align, &tcb_ptr, &tp_ptr));
    ldso_tp_set(tp_ptr);

    /* dlopen'd DSO with DF_STATIC_TLS fits into surplus and gets pinned. */
    dso_img_t sur_d;
    memset(&sur_d, 0, sizeof(sur_d));
    sur_d.has_tls = true;
    sur_d.has_static_tls_flag = true;
    sur_d.bias = (uint64_t)(uintptr_t)tmpl_b;
    sur_d.tls_vaddr = 0;
    sur_d.tls_filesz = 64;
    sur_d.tls_memsz = 256;
    sur_d.tls_align = 32;
    assert_true(tls_register_dso_mod(&sur_d, false));
    assert_true(sur_d.pinned);
    assert_true(g_tls_mods[sur_d.tls_modid].in_static);
    /* Verify current thread's static surplus slot was initialized immediately. */
    uint8_t *slot_b = (uint8_t *)((int64_t)(uintptr_t)tp_ptr +
                                  g_tls_mods[sur_d.tls_modid].tpoff);
    assert_eq(0x55, slot_b[0]);
    assert_eq(0x55, slot_b[63]);
    assert_eq(0x00, slot_b[64]);

    /* Oversized DF_STATIC_TLS DSO exceeds remaining surplus -> rejected. */
    dso_img_t big_d;
    memset(&big_d, 0, sizeof(big_d));
    big_d.has_tls = true;
    big_d.has_static_tls_flag = true;
    big_d.bias = (uint64_t)(uintptr_t)tmpl_c;
    big_d.tls_vaddr = 0;
    big_d.tls_filesz = 16;
    big_d.tls_memsz = 1024;
    big_d.tls_align = 16;
    assert_false(tls_register_dso_mod(&big_d, false));
    assert_eq(0U, big_d.tls_modid);

    /* Clean up thread DTV and block (verified by LSan). */
    ldso_tls_fini_thread_impl(tcb_ptr);
    free(blk);
    m4_reset_tls();
}

TEST_FUNC(ldso_m4_tls_dtv_lazy_alloc_gen_invalidation_and_fini)
{
    m4_reset_tls();
    static uint8_t tmpl_main[16] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    static uint8_t tmpl_dyn1[16] = { 0x11, 0x22, 0x33, 0x44 };
    static uint8_t tmpl_dyn2[16] = { 0x77, 0x88, 0x99, 0xAA };

    dso_img_t main_d;
    memset(&main_d, 0, sizeof(main_d));
    main_d.has_tls = true;
    main_d.bias = (uint64_t)(uintptr_t)tmpl_main;
    main_d.tls_filesz = 8;
    main_d.tls_memsz = 16;
    main_d.tls_align = 16;
    assert_true(tls_register_dso_mod(&main_d, true));

    g_tls_static_limit = g_tls_static_used + LDSO_STATIC_TLS_SURPLUS;
    g_tls_ready = true;

    size_t blk_sz = 0, blk_align = 0;
    ldso_tls_layout_impl(&blk_sz, &blk_align);
    void *blk = calloc(1, blk_sz + blk_align);
    assert_true(blk != NULL);
    void *tcb_ptr = NULL, *tp_ptr = NULL;
    assert_eq(0, ldso_tls_init_thread_impl(blk, blk_sz + blk_align, &tcb_ptr, &tp_ptr));
    ldso_tp_set(tp_ptr);

    /* Register a dynamic (dlopen) TLS module with 64B alignment and .tbss tail. */
    dso_img_t dyn_d;
    memset(&dyn_d, 0, sizeof(dyn_d));
    dyn_d.has_tls = true;
    dyn_d.bias = (uint64_t)(uintptr_t)tmpl_dyn1;
    dyn_d.tls_filesz = 4;
    dyn_d.tls_memsz = 128;
    dyn_d.tls_align = 64;
    assert_true(tls_register_dso_mod(&dyn_d, false));
    uint32_t m1 = dyn_d.tls_modid;
    assert_eq(2U, m1);
    assert_false(g_tls_mods[m1].in_static);

    /* First __tls_get_addr lazily allocates the block, aligns to 64B, copies .tdata, zeros .tbss. */
    ldso_tls_index_t ti = { .ti_module = m1, .ti_offset = 0 };
    uint8_t *p1 = (uint8_t *)ldso_tls_get_addr_impl(&ti);
    assert_true(p1 != NULL);
    assert_eq(0ULL, ((uintptr_t)p1) & 63ULL);
    assert_eq(0x11, p1[0]);
    assert_eq(0x44, p1[3]);
    assert_eq(0x00, p1[4]);
    assert_eq(0x00, p1[127]);

    /* Mutate TLS and verify fast-path returns the same address with offset. */
    p1[8] = 0xFE;
    ldso_tls_index_t ti_off = { .ti_module = m1, .ti_offset = 8 };
    uint8_t *p1_off = (uint8_t *)ldso_tls_get_addr_impl(&ti_off);
    assert_eq((uintptr_t)(p1 + 8), (uintptr_t)p1_off);
    assert_eq(0xFE, *p1_off);

    /* Unload (dlclose) and reload into the same modid -> generation bumps, old block freed & re-initialized. */
    tls_release_dso(&dyn_d);
    assert_false(g_tls_mods[m1].active);
    assert_true(ldso_tls_get_addr_impl(&ti) == NULL);

    dso_img_t dyn_d2;
    memset(&dyn_d2, 0, sizeof(dyn_d2));
    dyn_d2.has_tls = true;
    dyn_d2.bias = (uint64_t)(uintptr_t)tmpl_dyn2;
    dyn_d2.tls_filesz = 4;
    dyn_d2.tls_memsz = 64;
    dyn_d2.tls_align = 64;
    assert_true(tls_register_dso_mod(&dyn_d2, false));
    assert_eq(m1, dyn_d2.tls_modid); /* slot reused */

    uint8_t *p2 = (uint8_t *)ldso_tls_get_addr_impl(&ti);
    assert_true(p2 != NULL);
    assert_eq(0x77, p2[0]);
    assert_eq(0xAA, p2[3]);
    assert_eq(0x00, p2[8]); /* fresh .tbss, not stale 0xFE */

    /* Finalize thread: frees all dynamic DTV blocks + DTV array (LSan checks 0 leaks). */
    ldso_tls_fini_thread_impl(tcb_ptr);
    free(blk);
    m4_reset_tls();
}


HOST_CASE(ldso_units, ldso_m4_tls_variant_i_and_ii_offsets, NULL, ldso_m4_tls_variant_i_and_ii_offsets, NULL);
HOST_CASE(ldso_units, ldso_m4_tls_static_surplus_and_exhaustion, NULL, ldso_m4_tls_static_surplus_and_exhaustion, NULL);
HOST_CASE(ldso_units, ldso_m4_tls_dtv_lazy_alloc_gen_invalidation_and_fini, NULL, ldso_m4_tls_dtv_lazy_alloc_gen_invalidation_and_fini, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
