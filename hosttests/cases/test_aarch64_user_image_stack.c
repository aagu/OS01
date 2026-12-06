/* @os01-test
 * id: test_aarch64_user_image_stack
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: aarch64-user-image-stack
 * scenarios: [memory.user_stack.aarch64_image]
 */
/*
 * AArch64 product user stack: capacity, entry frame and residency
 * (User VM 3 Task 3).
 *
 * The link group carries the REAL image constructor
 * (arch/aarch64/memory/user_image.c), the REAL ELF parser
 * (arch/aarch64/memory/user_elf.c, minus its two cache-maintenance
 * assembly entries), the REAL shared layout validator
 * (kernel/fs/elf_layout.c), the REAL resident policy + fork transaction
 * and the REAL shared bounded writer (kernel/memory/user_stack.c).
 *
 * The host runtime replaces only the hardware boundary: the fake M3
 * leaf store, the page/record allocators, the managed-mm lifecycle,
 * ASLR and the entropy source.  Phy_To_Virt() is the identity map, so a
 * fixture "physical" address is the host address of a page image.
 */
#include "test_framework.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/aarch64/aslr.h>
#include <arch/aarch64/user_elf.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_vm_internal.h>
#include <arch/aarch64/user_vm_policy.h>
#include <arch/aarch64/vmm_backend.h>
#include <fs/elf.h>
#include <memory/vm_area.h>
#include <memory/vma.h>
#include <memory/vmm.h>

#define PAGE_BYTES   ((uint64_t)PAGE_4K_SIZE)
#define PRODUCT_PAGES AARCH64_PRODUCT_STACK_PAGES
#define RAW_PAGES     AARCH64_USER_STACK_PAGES_SELFTEST

/* ASLR window: the first slot and the highest slot the 16-bit
 * 4 KiB-granular draw can produce. */
#define WINDOW_FIRST_BASE AARCH64_USER_STACK_RND_BASE
#define WINDOW_LAST_BASE  (AARCH64_USER_STACK_RND_END - PAGE_BYTES)

/* ── Managed-mm lifecycle doubles ─────────────────────────────── */

static uint64_t g_fake_roots[8];
static int      g_fake_root_used[8];
static int      g_mm_created;
static int      g_mm_destroyed;
static int      g_mm_destroy_refused;

int aarch64_user_mm_create(mm_t **out)
{
    if (!out)
        return -EINVAL;
    *out = NULL;
    mm_t *mm = calloc(1, sizeof(*mm));
    if (!mm)
        return -ENOMEM;
    int slot = -1;
    for (int i = 0; i < 8; i++) {
        if (!g_fake_root_used[i]) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        free(mm);
        return -ENOMEM;
    }
    g_fake_root_used[slot] = 1;
    mm->pgdir = &g_fake_roots[slot];
    list_init(&mm->vma_list);
    spin_init(&mm->lock);
    mm->refcount = 1;
    g_mm_created++;
    *out = mm;
    return 0;
}

int aarch64_user_mm_destroy(mm_t *mm)
{
    if (!mm)
        return -EINVAL;
    if (user_vm_has_metadata(mm)) {
        g_mm_destroy_refused++;
        return -EBUSY;
    }
    for (int i = 0; i < 8; i++) {
        if (mm->pgdir == &g_fake_roots[i])
            g_fake_root_used[i] = 0;
    }
    free(mm);
    g_mm_destroyed++;
    return 0;
}

/* ── ASLR / entropy doubles ───────────────────────────────────── */

static uint64_t g_aslr_stack_base = AARCH64_USER_STACK_BASE;
static uint64_t g_aslr_mmap_base  = UINT64_C(0x40000000);

int aarch64_aslr_init_mmap_base(mm_t *mm)
{
    if (!mm)
        return -EINVAL;
    mm->mmap_base = g_aslr_mmap_base;
    return 0;
}

int aarch64_aslr_init_stack_base(mm_t *mm)
{
    if (!mm)
        return -EINVAL;
    mm->start_stack = g_aslr_stack_base;
    return 0;
}

int aarch64_aslr_get_pie_bias(uint64_t *out_bias)
{
    if (!out_bias)
        return -EINVAL;
    *out_bias = 0;
    return 0;
}

#define AT_RANDOM_FILL 0xA0u

void get_random_bytes(void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    for (size_t i = 0; i < len; i++)
        p[i] = (uint8_t)(AT_RANDOM_FILL + (uint8_t)i);
}

/* The image teardown escalates an invariant break here; a host case
 * must never reach it. */
void vmm_gate_violation(const char *reason)
{
    fprintf(stderr, "vmm_gate_violation: %s\n", reason ? reason : "?");
    abort();
}

/* ── Minimal ET_EXEC AArch64 image ────────────────────────────── */

#define ELF_TEXT_VA   UINT64_C(0x400000)
#define ELF_DATA_VA   UINT64_C(0x401000)
#define ELF_FILE_SIZE 0x1010u
#define ELF_PHDR_VA   (ELF_TEXT_VA + sizeof(elf64_ehdr_t))

static unsigned char g_elf[ELF_FILE_SIZE];

static void build_elf(void)
{
    memset(g_elf, 0, sizeof(g_elf));

    elf64_ehdr_t *eh = (elf64_ehdr_t *)g_elf;
    eh->e_ident[EI_MAG0] = ELFMAG0;
    eh->e_ident[EI_MAG1] = ELFMAG1;
    eh->e_ident[EI_MAG2] = ELFMAG2;
    eh->e_ident[EI_MAG3] = ELFMAG3;
    eh->e_ident[EI_CLASS] = ELFCLASS64;
    eh->e_ident[EI_DATA] = ELFDATA2LSB;
    eh->e_ident[EI_VERSION] = 1;
    eh->e_type = ET_EXEC;
    eh->e_machine = EM_AARCH64;
    eh->e_version = 1;
    eh->e_entry = ELF_TEXT_VA;
    eh->e_phoff = sizeof(elf64_ehdr_t);
    eh->e_ehsize = sizeof(elf64_ehdr_t);
    eh->e_phentsize = sizeof(elf64_phdr_t);
    eh->e_phnum = 2;

    elf64_phdr_t *ph = (elf64_phdr_t *)(g_elf + sizeof(elf64_ehdr_t));
    ph[0].p_type   = PT_LOAD;
    ph[0].p_flags  = PF_R | PF_X;
    ph[0].p_offset = 0;
    ph[0].p_vaddr  = ELF_TEXT_VA;
    ph[0].p_paddr  = ELF_TEXT_VA;
    ph[0].p_filesz = 0x1000;
    ph[0].p_memsz  = 0x1000;
    ph[0].p_align  = 0x1000;

    ph[1].p_type   = PT_LOAD;
    ph[1].p_flags  = PF_R | PF_W;
    ph[1].p_offset = 0x1000;
    ph[1].p_vaddr  = ELF_DATA_VA;
    ph[1].p_paddr  = ELF_DATA_VA;
    ph[1].p_filesz = 0x10;
    ph[1].p_memsz  = 0x1000;
    ph[1].p_align  = 0x1000;

    /* Recognisable code bytes at the entry VA (file offset 0x100). */
    g_elf[0x100] = 0x5A;
    g_elf[0x101] = 0xA5;
    g_elf[0x102] = 0xC3;
    g_elf[0x103] = 0x3C;
    /* Recognisable data bytes. */
    g_elf[0x1000] = 0x11;
    g_elf[0x1001] = 0x22;
}

/* ── Fixture helpers ──────────────────────────────────────────── */

static void fixture_reset(uint64_t stack_base)
{
    user_vm_test_reset();
    memset(g_fake_root_used, 0, sizeof(g_fake_root_used));
    g_mm_created = 0;
    g_mm_destroyed = 0;
    g_mm_destroy_refused = 0;
    g_aslr_stack_base = stack_base;
    g_aslr_mmap_base = UINT64_C(0x40000000);
    build_elf();
}

static user_vm_page_t *resident_at(mm_t *mm, uint64_t va)
{
    for (list_t *p = mm->resident_list.next; p; p = p->next) {
        user_vm_page_t *r = (user_vm_page_t *)
            ((char *)p - offsetof(user_vm_page_t, list));
        if (r->va == va)
            return r;
    }
    return NULL;
}

static int count_source(mm_t *mm, uint32_t source)
{
    int n = 0;
    for (list_t *p = mm->resident_list.next; p; p = p->next) {
        user_vm_page_t *r = (user_vm_page_t *)
            ((char *)p - offsetof(user_vm_page_t, list));
        if (r->source == source)
            n++;
    }
    return n;
}

static int count_vmas(mm_t *mm)
{
    int n = 0;
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next)
        n++;
    return n;
}

static vma_t *find_stack_vma(mm_t *mm)
{
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
        vma_t *v = (vma_t *)((char *)p - offsetof(vma_t, list));
        if (v->vm_flags & VMA_STACK)
            return v;
    }
    return NULL;
}

/* One user byte read back through the leaf that owns it. */
static uint8_t read_user_byte(uint64_t *root, uint64_t va)
{
    uint64_t page = va & ~(PAGE_BYTES - 1ULL);
    uint64_t pa = user_vm_test_leaf_pa_in(root, page);
    if (!pa)
        return 0xFF;
    const uint8_t *bytes = (const uint8_t *)Phy_To_Virt(pa);
    return bytes[va & (PAGE_BYTES - 1ULL)];
}

static void read_user_bytes(uint64_t *root, uint64_t va, uint8_t *out,
                            size_t len)
{
    for (size_t i = 0; i < len; i++)
        out[i] = read_user_byte(root, va + i);
}

static uint64_t read_user_word(uint64_t *root, uint64_t va)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; i++)
        v |= ((uint64_t)read_user_byte(root, va + i)) << (i * 8U);
    return v;
}

/* ── Tests ────────────────────────────────────────────────────── */

/* The raw catalog image keeps its single-page stack, its load-only
 * entry contract (SP = the real stack top, empty argc/argv/envp), one
 * guard page below and exactly one VMA_STACK node. */
TEST_FUNC(test_raw_single_page_stack_load)
{
    fixture_reset(WINDOW_FIRST_BASE);

    struct aarch64_user_image *img = NULL;
    assert_eq(0, aarch64_user_image_load(g_elf, sizeof(g_elf),
                                          RAW_PAGES, &img));
    assert_not_null(img);

    mm_t *mm = aarch64_user_image_mm(img);
    assert_not_null(mm);
    if (!mm)
        return;
    uint64_t *root = mm->pgdir;
    uint64_t base = mm->start_stack;
    uint64_t top = base + RAW_PAGES * PAGE_BYTES;

    assert_eq(WINDOW_FIRST_BASE, base);
    assert_eq(1, count_source(mm, USER_VM_PAGE_STACK));
    assert_eq(2, count_source(mm, USER_VM_PAGE_ELF));

    /* The stack leaf is present, private RW/NX and zero-filled. */
    assert_eq(1, user_vm_test_leaf_state_in(root, base));
    assert_eq((uint32_t)(VM_USER_RW | VM_NO_EXEC),
              user_vm_test_leaf_vm_in(root, base));
    {
        const uint8_t *page =
            (const uint8_t *)Phy_To_Virt(user_vm_test_leaf_pa_in(root, base));
        int nonzero = 0;
        for (uint64_t i = 0; i < PAGE_BYTES; i++)
            if (page[i])
                nonzero++;
        assert_eq(0, nonzero);
    }

    /* The guard page directly below stays unmapped. */
    assert_eq(0, user_vm_test_leaf_state_in(root, base - PAGE_BYTES));

    /* Exactly one VMA_STACK covering the installed leaves. */
    vma_t *sv = find_stack_vma(mm);
    assert_not_null(sv);
    if (sv) {
        assert_eq(base, sv->vm_start);
        assert_eq(top, sv->vm_end);
    }
    assert_eq(2, count_vmas(mm));   /* heap + stack */

    /* Load-only entry: SP is the real stack top, argc/argv/envp empty. */
    pt_regs_t regs;
    aarch64_user_image_init_regs(img, &regs);
    assert_eq(top, regs.sp_el0);
    assert_eq(0, regs.x0);
    assert_eq(0, regs.x1);
    assert_eq(0, regs.x2);
    assert_eq(ELF_TEXT_VA, regs.elr_el1);

    aarch64_user_image_destroy(img);
    assert_eq(user_vm_test_page_allocs() -
              user_vm_test_page_alloc_fails(),
              user_vm_test_free_count());
    assert_eq(0, user_vm_test_double_frees());
    assert_eq(0, user_vm_test_leaf_count());
    assert_eq(g_mm_created, g_mm_destroyed);
    assert_eq(0, g_mm_destroy_refused);
}

/* The product image commits 512 eager 4 KiB leaves inside one
 * VMA_STACK, and the highest ASLR base crosses an L2 table boundary. */
TEST_FUNC(test_product_stack_capacity_at_window_end)
{
    fixture_reset(WINDOW_LAST_BASE);

    struct aarch64_user_image *img = NULL;
    assert_eq(0, aarch64_user_image_load(g_elf, sizeof(g_elf),
                                          PRODUCT_PAGES, &img));
    assert_not_null(img);
    if (!img)
        return;

    mm_t *mm = aarch64_user_image_mm(img);
    assert_not_null(mm);
    if (!mm)
        return;
    uint64_t *root = mm->pgdir;
    uint64_t base = mm->start_stack;
    uint64_t top = base + PRODUCT_PAGES * PAGE_BYTES;

    assert_eq(WINDOW_LAST_BASE, base);
    assert_eq(PRODUCT_PAGES, count_source(mm, USER_VM_PAGE_STACK));
    assert_eq(2, count_source(mm, USER_VM_PAGE_ELF));

    /* Every leaf present, private RW/NX; the guard stays unmapped. */
    int present = 0;
    for (unsigned i = 0; i < PRODUCT_PAGES; i++) {
        uint64_t va = base + (uint64_t)i * PAGE_BYTES;
        if (user_vm_test_leaf_state_in(root, va) == 1 &&
            user_vm_test_leaf_vm_in(root, va) ==
                (uint32_t)(VM_USER_RW | VM_NO_EXEC))
            present++;
    }
    assert_eq(PRODUCT_PAGES, present);
    assert_eq(0, user_vm_test_leaf_state_in(root, base - PAGE_BYTES));

    /* The 2 MiB window at the highest base spans two L2 entries, so
     * the leaves live in two different L3 tables. */
    assert_true(((top - 1) >> 21) > (base >> 21));

    vma_t *sv = find_stack_vma(mm);
    assert_not_null(sv);
    if (sv) {
        assert_eq(base, sv->vm_start);
        assert_eq(top, sv->vm_end);
    }
    assert_eq(2, count_vmas(mm));

    /* Every stack record carries the explicit STACK source and the
     * ELF records the explicit ELF source. */
    {
        user_vm_page_t *r = resident_at(mm, base);
        assert_not_null(r);
        if (r) {
            assert_eq(USER_VM_PAGE_STACK, r->source);
            assert_eq(USER_VM_PAGE_PRIVATE, r->share);
        }
        r = resident_at(mm, ELF_TEXT_VA);
        assert_not_null(r);
        if (r)
            assert_eq(USER_VM_PAGE_ELF, r->source);
    }

    aarch64_user_image_destroy(img);
    assert_eq(user_vm_test_page_allocs() -
              user_vm_test_page_alloc_fails(),
              user_vm_test_free_count());
    assert_eq(0, user_vm_test_double_frees());
    assert_eq(0, user_vm_test_leaf_count());
    assert_eq(g_mm_created, g_mm_destroyed);
}

/* ── argv/envp payload ────────────────────────────────────────── */

#define BIG_STR_BYTES 4096u
#define ARGV_COUNT    8u
#define ENVP_COUNT    9u

static char g_argv_store[ARGV_COUNT][BIG_STR_BYTES];
static char g_envp_store[ENVP_COUNT][BIG_STR_BYTES];
static char g_extra_str[BIG_STR_BYTES + 8];

static void fill_str(char *dst, size_t bytes, unsigned seed)
{
    for (size_t i = 0; i + 1 < bytes; i++)
        dst[i] = (char)('a' + ((seed + i) % 26U));
    dst[bytes - 1] = '\0';
}

/* argv: 8 x 4096; envp: 1096 + 7 x 4096 + 3000 — 65536 bytes
 * including every NUL, with the first-written envp string sized so
 * the whole payload below it is misaligned against the page grid. */
static void build_payload(const char **argv, const char **envp)
{
    for (unsigned i = 0; i < ARGV_COUNT; i++) {
        fill_str(g_argv_store[i], BIG_STR_BYTES, i);
        argv[i] = g_argv_store[i];
    }
    argv[ARGV_COUNT] = NULL;

    fill_str(g_envp_store[0], 1096, 100);
    for (unsigned i = 1; i <= 7; i++)
        fill_str(g_envp_store[i], BIG_STR_BYTES, 200 + i);
    fill_str(g_envp_store[8], 3000, 300);
    for (unsigned i = 0; i < ENVP_COUNT; i++)
        envp[i] = g_envp_store[i];
    envp[ENVP_COUNT] = NULL;
}

TEST_FUNC(test_product_stack_entry_frame_payload)
{
    fixture_reset(WINDOW_FIRST_BASE);

    const char *argv[ARGV_COUNT + 2];
    const char *envp[ENVP_COUNT + 1];
    build_payload(argv, envp);

    /* 65536 bytes including NUL is legal. */
    assert_eq(0, aarch64_user_image_check_stack_args(argv, envp,
                                               PRODUCT_PAGES));

    struct aarch64_user_image *img = NULL;
    assert_eq(0, aarch64_user_image_load(g_elf, sizeof(g_elf),
                                          PRODUCT_PAGES, &img));
    assert_not_null(img);
    if (!img)
        return;
    mm_t *mm = aarch64_user_image_mm(img);
    assert_not_null(mm);
    if (!mm)
        return;
    uint64_t *root = mm->pgdir;
    uint64_t base = mm->start_stack;
    uint64_t top = base + PRODUCT_PAGES * PAGE_BYTES;

    int kmallocs_before = user_vm_test_kmallocs();
    assert_eq(0, aarch64_user_image_setup_stack(img, argv, envp,
                                                PRODUCT_PAGES));

    /* No builder scratch: setup allocates nothing at all, and the
     * largest request of the whole run stays far below one page. */
    assert_eq(kmallocs_before, user_vm_test_kmallocs());
    assert_true(user_vm_test_kmalloc_max_size() < 1024u);

    pt_regs_t regs;
    aarch64_user_image_init_regs(img, &regs);
    uint64_t sp = regs.sp_el0;
    assert_eq(ARGV_COUNT, regs.x0);
    assert_eq(sp + 8, regs.x1);
    assert_eq(sp + (ARGV_COUNT + 2) * 8, regs.x2);
    assert_eq(0, sp & 0xFULL);
    assert_true(sp >= base + AARCH64_USER_STACK_HEADROOM);
    assert_true(sp < top);

    /* argc + the two NULL terminators, read back from the leaves. */
    assert_eq(ARGV_COUNT, read_user_word(root, sp));
    assert_eq(0, read_user_word(root, sp + (1 + ARGV_COUNT) * 8));
    assert_eq(0, read_user_word(root, sp + (ARGV_COUNT + 2 + ENVP_COUNT) * 8));

    /* Every string lands byte-for-byte at the VA the vector names, and
     * at least one of them spans two resident pages. */
    int crossing = 0;
    for (unsigned i = 0; i < ARGV_COUNT; i++) {
        uint64_t sva = read_user_word(root, sp + (1 + i) * 8);
        size_t len = strlen(argv[i]) + 1;
        uint8_t got[4096];
        read_user_bytes(root, sva, got, len);
        assert_mem_eq(argv[i], got, len);
        if ((sva & ~(PAGE_BYTES - 1ULL)) !=
            ((sva + len - 1) & ~(PAGE_BYTES - 1ULL)))
            crossing++;
    }
    for (unsigned i = 0; i < ENVP_COUNT; i++) {
        uint64_t sva = read_user_word(root, sp + (ARGV_COUNT + 2 + i) * 8);
        size_t len = strlen(envp[i]) + 1;
        uint8_t got[4096];
        read_user_bytes(root, sva, got, len);
        assert_mem_eq(envp[i], got, len);
        if ((sva & ~(PAGE_BYTES - 1ULL)) !=
            ((sva + len - 1) & ~(PAGE_BYTES - 1ULL)))
            crossing++;
    }
    assert_true(crossing > 0);

    /* auxv (shared builder order): AT_PHDR / AT_PHENT / AT_PHNUM /
     * AT_PAGESZ, then the builder's AT_RANDOM and AT_NULL, and the 16
     * AT_RANDOM payload bytes. */
    uint64_t auxv = sp + (ARGV_COUNT + 3 + ENVP_COUNT) * 8;
    assert_eq(3, read_user_word(root, auxv + 0));
    assert_eq(ELF_PHDR_VA, read_user_word(root, auxv + 8));
    assert_eq(4, read_user_word(root, auxv + 16));
    assert_eq(sizeof(elf64_phdr_t), read_user_word(root, auxv + 24));
    assert_eq(5, read_user_word(root, auxv + 32));
    assert_eq(2, read_user_word(root, auxv + 40));
    assert_eq(6, read_user_word(root, auxv + 48));
    assert_eq(PAGE_BYTES, read_user_word(root, auxv + 56));
    assert_eq(25, read_user_word(root, auxv + 64));
    uint64_t random_ptr = read_user_word(root, auxv + 72);
    assert_true(random_ptr >= base && random_ptr + 16 <= top);
    assert_eq(0, random_ptr & 7ULL);
    {
        uint8_t rnd[16];
        read_user_bytes(root, random_ptr, rnd, sizeof(rnd));
        for (unsigned i = 0; i < 16; i++)
            assert_eq(AT_RANDOM_FILL + i, rnd[i]);
    }
    assert_eq(0, read_user_word(root, auxv + 80));
    assert_eq(0, read_user_word(root, auxv + 88));

    aarch64_user_image_destroy(img);
    assert_eq(user_vm_test_page_allocs() -
              user_vm_test_page_alloc_fails(),
              user_vm_test_free_count());
    assert_eq(0, user_vm_test_double_frees());
    assert_eq(g_mm_created, g_mm_destroyed);
}

/* One byte past the combined cap, and one byte past the per-string
 * cap, are both refused before anything is written. */
TEST_FUNC(test_product_stack_argv_caps)
{
    fixture_reset(WINDOW_FIRST_BASE);

    const char *argv[ARGV_COUNT + 2];
    const char *envp[ENVP_COUNT + 1];
    build_payload(argv, envp);

    /* 65536 + one empty string = 65537 bytes including NUL. */
    argv[ARGV_COUNT] = "";
    argv[ARGV_COUNT + 1] = NULL;
    assert_eq(-E2BIG, aarch64_user_image_check_stack_args(argv, envp,
                                                    PRODUCT_PAGES));

    /* A single string one byte past MAX_ARG_STRLEN. */
    fill_str(g_extra_str, BIG_STR_BYTES + 1, 7);
    const char *over[2] = { g_extra_str, NULL };
    assert_eq(-E2BIG, aarch64_user_image_check_stack_args(over, NULL,
                                                    PRODUCT_PAGES));

    /* The 1-page raw stack still refuses the same payload. */
    const char *small_argv[2] = { g_argv_store[0], NULL };
    assert_eq(-E2BIG, aarch64_user_image_check_stack_args(small_argv, NULL,
                                                    RAW_PAGES));
}

/* A mid-stack leaf install failure returns the uninstalled PA and
 * every already-installed image page exactly once. */
TEST_FUNC(test_stack_install_failure_rolls_back_once)
{
    fixture_reset(WINDOW_FIRST_BASE);

    /* 2 ELF leaves, then stack leaf 256 refuses to map. */
    const int ok_maps = 2 + 256;
    user_vm_test_fail_map_after(ok_maps);

    struct aarch64_user_image *img = NULL;
    int rc = aarch64_user_image_load(g_elf, sizeof(g_elf),
                                     PRODUCT_PAGES, &img);
    assert_eq(-ENOMEM, rc);
    assert_null(img);

    /* 2 ELF + 257 stack pages were allocated; the last one never
     * reached the mm and is freed by the constructor itself. */
    assert_eq(2 + 257, user_vm_test_page_allocs());
    assert_eq(2 + 257, user_vm_test_free_count());
    assert_eq(0, user_vm_test_double_frees());
    assert_eq(0, user_vm_test_leaf_count());
    assert_eq(g_mm_created, g_mm_destroyed);
    assert_eq(0, g_mm_destroy_refused);
}

/* 512 parent leaves + ELF and 512 child leaves + ELF coexist, and the
 * fork publish links the child chain in ascending order. */
static int publish_ok(void *arg)
{
    (void)arg;
    return 0;
}

TEST_FUNC(test_product_stack_fork_parent_and_child)
{
    fixture_reset(WINDOW_FIRST_BASE);

    struct aarch64_user_image *parent = NULL;
    assert_eq(0, aarch64_user_image_load(g_elf, sizeof(g_elf),
                                          PRODUCT_PAGES, &parent));
    assert_not_null(parent);
    if (!parent)
        return;
    mm_t *pmm = aarch64_user_image_mm(parent);
    assert_not_null(pmm);
    if (!pmm)
        return;
    uint64_t base = pmm->start_stack;

    struct aarch64_user_image *child = NULL;
    assert_eq(0, aarch64_user_image_fork_shell(parent, &child));
    mm_t *cmm = aarch64_user_image_mm(child);
    assert_not_null(cmm);

    user_vm_test_reset_resident_touches();
    assert_eq(0, user_vm_clone_fork(pmm, cmm, publish_ok, NULL));

    /* The publish stage links 514 child records in ascending VA
     * order; the tail fast path must keep that constant per item. */
    assert_eq(2 + PRODUCT_PAGES, user_vm_test_insert_calls());
    assert_true(user_vm_test_insert_touches() <=
                2 * (2 + PRODUCT_PAGES));

    assert_eq(PRODUCT_PAGES, count_source(cmm, USER_VM_PAGE_STACK));
    assert_eq(2, count_source(cmm, USER_VM_PAGE_ELF));
    assert_eq(2 * (2 + PRODUCT_PAGES), user_vm_test_leaf_count());

    /* The stack leaves are now COW-shared: parent RO/NX, refs == 2. */
    assert_eq((uint32_t)(VM_USER_RO | VM_NO_EXEC),
              user_vm_test_leaf_vm_in(pmm->pgdir, base));
    assert_eq(2, page_cow_refs(user_vm_test_leaf_pa_in(pmm->pgdir, base)));

    /* Destroying the parent first drops one reference without freeing;
     * the child holds the last one and frees the PA exactly once. */
    aarch64_user_image_destroy(parent);
    assert_eq(0, user_vm_test_free_count());
    aarch64_user_image_destroy(child);
    assert_eq(2 + PRODUCT_PAGES, user_vm_test_free_count());
    assert_eq(0, user_vm_test_double_frees());
    assert_eq(0, user_vm_test_leaf_count());
    assert_eq(g_mm_created, g_mm_destroyed);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_raw_single_page_stack_load),
    TEST_ENTRY(test_product_stack_capacity_at_window_end),
    TEST_ENTRY(test_product_stack_entry_frame_payload),
    TEST_ENTRY(test_product_stack_argv_caps),
    TEST_ENTRY(test_stack_install_failure_rolls_back_once),
    TEST_ENTRY(test_product_stack_fork_parent_and_child),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}