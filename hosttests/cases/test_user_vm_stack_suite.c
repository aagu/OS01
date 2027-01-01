/* @os01-test
 * id: test_user_vm_stack_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: user-vm-stack-suite
 * scenarios: [memory.user_stack.aarch64_image, memory.user_vm.range_edit]
 */
/* ── Aggregated from test_aarch64_user_image_stack.c ── */
/*
 * AArch64 product user stack: capacity, entry frame and residency
 * (User VM 3 Task 3).
 *
 * The link group carries the REAL image constructor
 * (arch/aarch64/memory/user_image.c), the REAL ELF parser
 * (arch/aarch64/fs/user_elf.c, minus its two cache-maintenance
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

#include <arch/aarch64/user_layout.h>
#include <memory/aslr.h>
#include <arch/aarch64/user_elf.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_vm_internal.h>
#include <arch/aarch64/user_vm_policy.h>
#include <memory/mm_rss.h>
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

int aslr_init_mmap_base(mm_t *mm)
{
    if (!mm)
        return -EINVAL;
    mm->mmap_base = g_aslr_mmap_base;
    return 0;
}

int aslr_init_stack_base(mm_t *mm)
{
    if (!mm)
        return -EINVAL;
    mm->start_stack = g_aslr_stack_base;
    return 0;
}

int aslr_get_pie_bias(uint64_t *out_bias)
{
    if (!out_bias)
        return -EINVAL;
    *out_bias = 0;
    return 0;
}

int aslr_get_interp_bias(uint64_t *out_bias)
{
    if (!out_bias)
        return -EINVAL;
    *out_bias = AARCH64_USER_INTERP_BIAS_BASE;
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

static int count_walk_cb(uint64_t va, const struct user_vm_leaf *leaf, void *ctx)
{
    (void)va;
    if (leaf->state == USER_VM_PRESENT || leaf->state == USER_VM_STASHED)
        (*(int *)ctx)++;
    return 0;
}

static int count_leaves_in_range(mm_t *mm, uint64_t start, uint64_t end)
{
    int n = 0;
    (void)arch_user_vm_walk(mm->pgdir, start, end, count_walk_cb, &n);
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
    assert_eq(1, count_leaves_in_range(mm, base, top));
    assert_eq(2, count_leaves_in_range(mm, ELF_TEXT_VA, ELF_DATA_VA + PAGE_BYTES));
    assert_eq(3ULL * PAGE_BYTES, mm_rss_bytes(mm));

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
    assert_eq(PRODUCT_PAGES, count_leaves_in_range(mm, base, top));
    assert_eq(2, count_leaves_in_range(mm, ELF_TEXT_VA, ELF_DATA_VA + PAGE_BYTES));
    assert_eq((uint64_t)(PRODUCT_PAGES + 2) * PAGE_BYTES, mm_rss_bytes(mm));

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

    /* Every stack leaf and ELF leaf is present and privately owned. */
    {
        struct user_vm_leaf leaf;
        assert_eq(0, arch_user_vm_query(root, base, &leaf));
        assert_eq(USER_VM_PRESENT, leaf.state);
        assert_eq(0U, leaf.flags & (VM_SHARED_REF | VM_COW | VM_BACKING));
        assert_eq(0, arch_user_vm_query(root, ELF_TEXT_VA, &leaf));
        assert_eq(USER_VM_PRESENT, leaf.state);
        assert_eq(0U, leaf.flags & (VM_SHARED_REF | VM_COW | VM_BACKING));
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

    assert_eq(0, user_vm_clone_fork(pmm, cmm, publish_ok, NULL));

    uint64_t top = base + PRODUCT_PAGES * PAGE_BYTES;
    assert_eq(PRODUCT_PAGES, count_leaves_in_range(cmm, base, top));
    assert_eq(2, count_leaves_in_range(cmm, ELF_TEXT_VA, ELF_DATA_VA + PAGE_BYTES));
    assert_eq((uint64_t)(2 + PRODUCT_PAGES) * PAGE_BYTES, mm_rss_bytes(cmm));
    assert_eq(2 * (2 + PRODUCT_PAGES), user_vm_test_leaf_count());

    /* The stack leaves are now COW-shared: parent RO/NX + SHARED_REF|COW, refs == 2. */
    assert_eq((uint32_t)(VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW),
              user_vm_test_leaf_vm_in(pmm->pgdir, base));
    assert_eq(2, page_cow_refs(user_vm_test_leaf_pa_in(pmm->pgdir, base)));

    /* Destroying the parent first drops one reference without freeing;
     * the child holds the last one and frees the PA exactly once. */
    int frees_after_fork = user_vm_test_free_count();
    aarch64_user_image_destroy(parent);
    assert_eq(frees_after_fork, user_vm_test_free_count());
    aarch64_user_image_destroy(child);
    assert_eq(frees_after_fork + 2 + PRODUCT_PAGES, user_vm_test_free_count());
    assert_eq(0, user_vm_test_double_frees());
    assert_eq(0, user_vm_test_leaf_count());
    assert_eq(g_mm_created, g_mm_destroyed);
}

struct stream_test_ctx {
    const unsigned char *buf;
    size_t buf_len;
    uint64_t fail_at_off;
    bool fail_enabled;
    elf64_ehdr_t ehdr;
    elf64_phdr_t phdrs[3];
    elf64_dyn_t dyn[5];
    uint64_t rela_off;
    uint32_t rela_count;
};

static int stream_buf_read(void *raw_ctx, uint64_t off, void *dst, size_t len)
{
    const struct stream_test_ctx *ctx = raw_ctx;
    if (ctx->fail_enabled && off >= ctx->fail_at_off)
        return -EIO;
    if (off > ctx->buf_len || len > ctx->buf_len - off)
        return -ENOEXEC;
    memcpy(dst, ctx->buf + off, len);
    return 0;
}

static int stream_synth_read(void *raw_ctx, uint64_t off, void *dst, size_t len)
{
    const struct stream_test_ctx *ctx = raw_ctx;
    if (ctx->fail_enabled && off >= ctx->fail_at_off)
        return -EIO;
    memset(dst, 0, len);
    if (off == 0 && len == sizeof(ctx->ehdr)) {
        memcpy(dst, &ctx->ehdr, len);
        return 0;
    }
    if (off == ctx->ehdr.e_phoff &&
        len <= (size_t)ctx->ehdr.e_phnum * sizeof(elf64_phdr_t)) {
        memcpy(dst, ctx->phdrs, len);
        return 0;
    }
    if (ctx->rela_count > 0 && off >= ctx->rela_off &&
        off + len <= ctx->rela_off + (uint64_t)ctx->rela_count * sizeof(elf64_rela_t)) {
        uint8_t *out = dst;
        for (size_t pos = 0; pos < len; ) {
            uint64_t cur = off + pos;
            uint32_t idx = (uint32_t)((cur - ctx->rela_off) / sizeof(elf64_rela_t));
            size_t in_rec = (size_t)((cur - ctx->rela_off) % sizeof(elf64_rela_t));
            size_t chunk = sizeof(elf64_rela_t) - in_rec;
            if (chunk > len - pos)
                chunk = len - pos;
            elf64_rela_t rela = {
                .r_offset = 0x10000ULL + (uint64_t)(idx % 100U) * 8ULL,
                .r_info = (uint64_t)R_AARCH64_RELATIVE,
                .r_addend = 0x2000 + (int64_t)idx,
            };
            memcpy(out + pos, (const uint8_t *)&rela + in_rec, chunk);
            pos += chunk;
        }
        return 0;
    }
    if (ctx->ehdr.e_type == ET_DYN && off >= 0x3800ULL &&
        off + len <= 0x3800ULL + sizeof(ctx->dyn)) {
        memcpy(dst, (const uint8_t *)ctx->dyn + (off - 0x3800ULL), len);
        return 0;
    }
    return 0;
}

TEST_FUNC(test_stream_parse_read_failure_rollback)
{
    struct aarch64_elf_view view;

    /* Fail reading ehdr at offset 0. */
    struct stream_test_ctx ctx = {
        .buf = g_elf,
        .buf_len = sizeof(g_elf),
        .fail_at_off = 0,
        .fail_enabled = true,
    };
    assert_eq(-EIO, aarch64_elf_view_parse_stream(
        stream_buf_read, &ctx, sizeof(g_elf), true, true,
        AARCH64_PRODUCT_ELF_MAX_PAGES, &view));
    assert_null(view.phdrs);
    assert_null(view.rela_chunks);

    /* Fail reading phdrs at e_phoff (sizeof(elf64_ehdr_t)). */
    ctx.fail_at_off = sizeof(elf64_ehdr_t);
    assert_eq(-EIO, aarch64_elf_view_parse_stream(
        stream_buf_read, &ctx, sizeof(g_elf), true, true,
        AARCH64_PRODUCT_ELF_MAX_PAGES, &view));
    assert_null(view.phdrs);
    assert_null(view.rela_chunks);
}

TEST_FUNC(test_stream_parse_large_elf_beyond_4mb)
{
    /* 1025 pages (> 4 MiB old AARCH64_SPAWN_ELF_MAX_BYTES / 1024-page cap). */
    const uint64_t seg_bytes = 1025ULL * PAGE_BYTES;
    const uint64_t file_size = PAGE_BYTES + seg_bytes;
    struct stream_test_ctx ctx = {
        .ehdr = {
            .e_ident = { ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3,
                         ELFCLASS64, ELFDATA2LSB, 1 },
            .e_type = ET_EXEC,
            .e_machine = EM_AARCH64,
            .e_version = 1,
            .e_entry = 0x400000ULL,
            .e_phoff = sizeof(elf64_ehdr_t),
            .e_ehsize = sizeof(elf64_ehdr_t),
            .e_phentsize = sizeof(elf64_phdr_t),
            .e_phnum = 1,
        },
        .phdrs = {
            [0] = {
                .p_type = PT_LOAD,
                .p_flags = PF_R | PF_X,
                .p_offset = PAGE_BYTES,
                .p_vaddr = 0x400000ULL,
                .p_paddr = 0x400000ULL,
                .p_filesz = seg_bytes,
                .p_memsz = seg_bytes,
                .p_align = PAGE_BYTES,
            },
        },
    };
    struct aarch64_elf_view view;
    assert_eq(0, aarch64_elf_view_parse_stream(
        stream_synth_read, &ctx, file_size, true, true,
        AARCH64_PRODUCT_ELF_MAX_PAGES, &view));
    assert_eq(0x400000ULL + seg_bytes, view.heap_base);
    aarch64_elf_view_release(&view);
}

TEST_FUNC(test_stream_parse_pie_multi_chunk_rela)
{
    const uint32_t total_rela = AARCH64_PIE_RELA_CHUNK + 44U; /* 300 > 256 */
    const uint64_t file_size = 0x4000ULL;
    struct stream_test_ctx ctx = {
        .ehdr = {
            .e_ident = { ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3,
                         ELFCLASS64, ELFDATA2LSB, 1 },
            .e_type = ET_DYN,
            .e_machine = EM_AARCH64,
            .e_version = 1,
            .e_entry = 0x2d00ULL,
            .e_phoff = sizeof(elf64_ehdr_t),
            .e_ehsize = sizeof(elf64_ehdr_t),
            .e_phentsize = sizeof(elf64_phdr_t),
            .e_phnum = 3,
        },
        .phdrs = {
            [0] = {
                .p_type = PT_LOAD,
                .p_flags = PF_R | PF_X,
                .p_offset = 0,
                .p_vaddr = 0,
                .p_filesz = 0x3000ULL,
                .p_memsz = 0x3000ULL,
                .p_align = PAGE_BYTES,
            },
            [1] = {
                .p_type = PT_LOAD,
                .p_flags = PF_R | PF_W,
                .p_offset = 0x3000ULL,
                .p_vaddr = 0x10000ULL,
                .p_filesz = 0x1000ULL,
                .p_memsz = 0x1000ULL,
                .p_align = PAGE_BYTES,
            },
            [2] = {
                .p_type = PT_DYNAMIC,
                .p_flags = PF_R | PF_W,
                .p_offset = 0x3800ULL,
                .p_vaddr = 0x10800ULL,
                .p_filesz = sizeof(ctx.dyn),
                .p_memsz = sizeof(ctx.dyn),
                .p_align = 8,
            },
        },
        .dyn = {
            { .d_tag = DT_FLAGS_1, .d_val = DF_1_PIE },
            { .d_tag = DT_RELA,    .d_val = 0x1000ULL },
            { .d_tag = DT_RELASZ,  .d_val = (uint64_t)total_rela * sizeof(elf64_rela_t) },
            { .d_tag = DT_RELAENT, .d_val = sizeof(elf64_rela_t) },
            { .d_tag = DT_NULL,    .d_val = 0 },
        },
        .rela_off = 0x1000ULL,
        .rela_count = total_rela,
    };
    struct aarch64_elf_view view;
    assert_eq(0, aarch64_elf_view_parse_stream(
        stream_synth_read, &ctx, file_size, true, true,
        AARCH64_PRODUCT_ELF_MAX_PAGES, &view));
    assert_true(view.is_pie);
    assert_eq(total_rela, view.rela_count);
    assert_eq(2U, view.rela_chunk_count);
    if (view.rela_chunks && view.rela_chunk_count == 2U) {
        assert_eq(AARCH64_PIE_RELA_CHUNK, view.rela_chunks[0]->count);
        assert_eq(44U, view.rela_chunks[1]->count);
    }
    aarch64_elf_view_release(&view);
    assert_null(view.rela_chunks);
}

/* ── Aggregated from test_user_vm_range.c ── */
/*
 * hosttests/cases/test_user_vm_range.c — Unit tests for the shared
 * arch-neutral VMA range edit transaction (kernel/memory/user_vm_range.c).
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fs/vfs.h>
#include <memory/shared_backing.h>
#include <memory/user_vm_range.h>
#include <memory/vm_area.h>
#include <memory/vma.h>

#define BASE UINT64_C(0x40000000)

struct range_test_ctx {
    int check_range_calls;
    int check_vma_calls;
    int withdraw_calls;
    int protect_calls;
    int removed_calls;
    uint64_t last_removed_lo;
    uint64_t last_removed_hi;
    uint64_t last_removed_old_start;
    uint64_t last_removed_old_end;
    uint64_t last_removed_old_pgoff;
    uint64_t last_protect_start;
    uint64_t last_protect_end;
    bool advance_only_backed;
};

static int test_check_range(void *ctxp, enum user_vm_edit_kind kind,
                            uint64_t start, uint64_t end)
{
    struct range_test_ctx *ctx = ctxp;
    (void)kind;
    (void)start;
    (void)end;
    ctx->check_range_calls++;
    return 0;
}

static int test_check_vma(void *ctxp, enum user_vm_edit_kind kind,
                          const vma_t *vma, uint64_t prot)
{
    struct range_test_ctx *ctx = ctxp;
    (void)kind;
    (void)prot;
    ctx->check_vma_calls++;
    if (vma->vm_flags & VMA_IO)
        return -EINVAL;
    return 0;
}

static bool test_advance_split_offset(void *ctxp, const vma_t *vma)
{
    struct range_test_ctx *ctx = ctxp;
    if (ctx->advance_only_backed)
        return vma->vm_file != NULL || vma->vm_shared_backing != NULL;
    return true;
}

static void test_withdraw(void *ctxp, const vma_t *old,
                          uint64_t lo, uint64_t hi)
{
    struct range_test_ctx *ctx = ctxp;
    (void)old;
    (void)lo;
    (void)hi;
    ctx->withdraw_calls++;
}

static void test_protect(void *ctxp, uint64_t start, uint64_t end,
                         uint64_t prot)
{
    struct range_test_ctx *ctx = ctxp;
    (void)prot;
    ctx->protect_calls++;
    ctx->last_protect_start = start;
    ctx->last_protect_end = end;
}

static void test_removed(void *ctxp, enum user_vm_edit_kind kind,
                         const vma_t *old, uint64_t lo, uint64_t hi)
{
    struct range_test_ctx *ctx = ctxp;
    (void)kind;
    ctx->removed_calls++;
    ctx->last_removed_lo = lo;
    ctx->last_removed_hi = hi;
    ctx->last_removed_old_start = old->vm_start;
    ctx->last_removed_old_end = old->vm_end;
    ctx->last_removed_old_pgoff = old->vm_pgoff;
}

static const struct user_vm_edit_ops g_test_ops = {
    .check_range = test_check_range,
    .check_vma = test_check_vma,
    .advance_split_offset = test_advance_split_offset,
    .withdraw = test_withdraw,
    .protect = test_protect,
    .removed = test_removed,
};

static mm_t *make_mm(void)
{
    mm_t *mm = calloc(1, sizeof(*mm));
    assert_not_null(mm);
    list_init(&mm->vma_list);
    spin_init(&mm->lock);
    mm->pgdir = (uint64_t *)(uintptr_t)0x8000;
    return mm;
}

static vma_t *add_vma(mm_t *mm, uint64_t start, uint64_t end, uint64_t flags,
                      uint64_t pgoff, vfs_node_t *file,
                      struct shared_backing *sb)
{
    vma_t *v = kmalloc(sizeof(*v));
    assert_not_null(v);
    memset(v, 0, sizeof(*v));
    list_init(&v->list);
    v->vm_start = start;
    v->vm_end = end;
    v->vm_flags = flags;
    v->vm_pgoff = pgoff;
    v->vm_file = file;
    v->vm_shared_backing = sb;
    if (file)
        vfs_node_get(file);
    if (sb) {
        shared_backing_get(sb);
        if (flags & VMA_SHARED_MAYWRITE)
            shared_backing_write_get(sb);
    }
    assert_eq(0, vm_area_insert_sorted(mm, v));
    return v;
}

static void free_mm_vmas(mm_t *mm)
{
    list_t retired;
    list_init(&retired);
    while (!list_is_empty(&mm->vma_list)) {
        vma_t *v = container_of(mm->vma_list.next, vma_t, list);
        vm_area_unlink(v);
        list_add_to_before(&retired, &v->list);
    }
    user_vm_retired_put(&retired);
    free(mm);
}

static vfs_node_t *make_shared_file(const unsigned char *data, size_t size,
                                    struct shared_backing **out_sb)
{
    struct vfs_mount *m = user_vm_test_make_mount("tmpfs");
    assert_not_null(m);
    vfs_node_t *f = user_vm_test_make_mount_node(m, 42, data, size);
    assert_not_null(f);
    assert_eq(0, shared_backing_open_file(f, out_sb));
    assert_not_null(*out_sb);
    return f;
}

TEST_FUNC(test_interior_hole_allocates_one_node)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x4000, VMA_PROT_READ | VMA_SHARED, 0, f, sb);
    add_vma(mm, BASE + 0x4000, BASE + 0xA000, VMA_PROT_READ | VMA_SHARED, 4, f, sb);
    add_vma(mm, BASE + 0xA000, BASE + 0xE000, VMA_PROT_READ | VMA_SHARED, 10, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x5000, BASE + 0x7000,
                                    USER_VM_REMOVE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(1, (int)edit.spare_needed);

    int allocs_before = user_vm_test_node_allocs();
    assert_eq(0, user_vm_edit_prepare(&edit));
    assert_eq(allocs_before + 1, user_vm_test_node_allocs());

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    assert_true(list_is_empty(&retired));
    assert_eq(1, ctx.withdraw_calls);
    assert_eq(1, ctx.removed_calls);
    assert_eq(BASE + 0x4000, ctx.last_removed_old_start);
    assert_eq(BASE + 0xA000, ctx.last_removed_old_end);
    assert_eq((uint64_t)4, ctx.last_removed_old_pgoff);
    assert_eq(BASE + 0x5000, ctx.last_removed_lo);
    assert_eq(BASE + 0x7000, ctx.last_removed_hi);

    vma_t *left = vm_area_lookup(mm, BASE + 0x4000);
    vma_t *right = vm_area_lookup(mm, BASE + 0x7000);
    assert_not_null(left);
    assert_not_null(right);
    assert_null(vm_area_lookup(mm, BASE + 0x5000));
    assert_eq(BASE + 0x5000, left->vm_end);
    assert_eq(BASE + 0x7000, right->vm_start);
    assert_eq(BASE + 0xA000, right->vm_end);
    assert_eq((uint64_t)7, right->vm_pgoff);

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_cross_vma_trim_allocates_zero_nodes)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x3000, VMA_PROT_READ | VMA_SHARED, 0, f, sb);
    add_vma(mm, BASE + 0x3000, BASE + 0x6000, VMA_PROT_READ | VMA_SHARED, 3, f, sb);
    add_vma(mm, BASE + 0x6000, BASE + 0x9000, VMA_PROT_READ | VMA_SHARED, 6, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x7000,
                                    USER_VM_REMOVE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(0, (int)edit.spare_needed);

    int allocs_before = user_vm_test_node_allocs();
    assert_eq(0, user_vm_edit_prepare(&edit));
    assert_eq(allocs_before, user_vm_test_node_allocs());

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    assert_false(list_is_empty(&retired));
    assert_eq(3, ctx.withdraw_calls);
    assert_eq(3, ctx.removed_calls);

    vma_t *first = vm_area_lookup(mm, BASE);
    vma_t *third = vm_area_lookup(mm, BASE + 0x7000);
    assert_not_null(first);
    assert_not_null(third);
    assert_eq(BASE + 0x1000, first->vm_end);
    assert_eq(BASE + 0x7000, third->vm_start);
    assert_eq((uint64_t)7, third->vm_pgoff);
    assert_null(vm_area_lookup(mm, BASE + 0x3000));

    user_vm_retired_put(&retired);
    assert_true(list_is_empty(&retired));

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_three_way_protect_split_advances_pgoff)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x6000,
            VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED, 10, f, sb);

    struct range_test_ctx ctx = { .advance_only_backed = true };
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x4000,
                                    USER_VM_PROTECT, VMA_PROT_READ,
                                    &g_test_ops, &ctx, &edit));
    assert_eq(2, (int)edit.spare_needed);
    assert_eq(0, user_vm_edit_prepare(&edit));

    user_vm_edit_commit(&edit, NULL);
    assert_eq(1, ctx.protect_calls);
    assert_eq(BASE + 0x1000, ctx.last_protect_start);
    assert_eq(BASE + 0x4000, ctx.last_protect_end);

    vma_t *v0 = vm_area_lookup(mm, BASE);
    vma_t *v1 = vm_area_lookup(mm, BASE + 0x1000);
    vma_t *v2 = vm_area_lookup(mm, BASE + 0x4000);
    assert_not_null(v0);
    assert_not_null(v1);
    assert_not_null(v2);
    assert_eq((uint64_t)10, v0->vm_pgoff);
    assert_eq((uint64_t)11, v1->vm_pgoff);
    assert_eq((uint64_t)14, v2->vm_pgoff);
    assert_eq((uint64_t)VMA_PROT_READ, v1->vm_flags & (VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC));

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_protect_second_node_oom_leaves_everything_unchanged)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    vma_t *v = add_vma(mm, BASE, BASE + 0x6000,
                       VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED, 10, f, sb);

    struct range_test_ctx ctx = { .advance_only_backed = true };
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x4000,
                                    USER_VM_PROTECT, VMA_PROT_READ,
                                    &g_test_ops, &ctx, &edit));
    assert_eq(2, (int)edit.spare_needed);

    user_vm_test_fail_node_after(1);
    assert_eq(-ENOMEM, user_vm_edit_prepare(&edit));
    assert_eq(0, ctx.protect_calls);
    assert_eq(BASE, v->vm_start);
    assert_eq(BASE + 0x6000, v->vm_end);
    assert_eq((uint64_t)(VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED), v->vm_flags);

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_same_object_map_fixed_node_oom_preserves_object_and_state)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096];
    memset(data, 0x3C, sizeof(data));
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    vma_t *v = add_vma(mm, BASE, BASE + 0x5000,
                       VMA_PROT_READ | VMA_PROT_WRITE | VMA_SHARED, 0, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE + 0x1000, BASE + 0x3000,
                                    USER_VM_REPLACE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(1, (int)edit.spare_needed);

    /* Fail retained-fragment spare node allocation. */
    user_vm_test_fail_node_after(0);
    assert_eq(-ENOMEM, user_vm_edit_prepare(&edit));
    user_vm_edit_cancel(&edit);
    assert_eq(BASE, v->vm_start);
    assert_eq(BASE + 0x5000, v->vm_end);
    assert_eq(0, ctx.withdraw_calls);

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

TEST_FUNC(test_check_vma_across_hole_rejects_device_vma)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    add_vma(mm, BASE, BASE + 0x1000, VMA_PROT_READ | VMA_ANON, 0, NULL, NULL);
    add_vma(mm, BASE + 0x2000, BASE + 0x3000, VMA_PROT_READ | VMA_IO, 0, NULL, NULL);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    int allocs_before = user_vm_test_node_allocs();
    assert_eq(-EINVAL, user_vm_edit_check(mm, BASE, BASE + 0x3000,
                                          USER_VM_REPLACE, 0,
                                          &g_test_ops, &ctx, &edit));
    assert_eq(2, ctx.check_vma_calls);
    assert_eq(allocs_before, user_vm_test_node_allocs());

    free_mm_vmas(mm);
}

TEST_FUNC(test_vma_index_boundary_and_overflow)
{
    vma_t vma;
    memset(&vma, 0, sizeof(vma));
    vma.vm_start = BASE;
    vma.vm_end = BASE + 0x3000;
    vma.vm_pgoff = 10;

    uint64_t idx = 0;
    assert_eq(0, user_vm_vma_index(&vma, BASE, &idx));
    assert_eq((uint64_t)10, idx);

    assert_eq(0, user_vm_vma_index(&vma, BASE + 0x3000, &idx));
    assert_eq((uint64_t)13, idx);

    assert_eq(-EINVAL, user_vm_vma_index(&vma, BASE - 1, &idx));
    assert_eq(-EINVAL, user_vm_vma_index(&vma, BASE + 0x3001, &idx));

    vma.vm_pgoff = UINT64_MAX;
    assert_eq(-EINVAL, user_vm_vma_index(&vma, BASE + 0x1000, &idx));
}

TEST_FUNC(test_retired_put_drops_once_per_retired_vma)
{
    user_vm_test_reset();
    mm_t *mm = make_mm();
    unsigned char data[4096] = {0};
    struct shared_backing *sb = NULL;
    vfs_node_t *f = make_shared_file(data, sizeof(data), &sb);

    add_vma(mm, BASE, BASE + 0x1000, VMA_PROT_READ | VMA_SHARED, 0, f, sb);
    add_vma(mm, BASE + 0x1000, BASE + 0x2000, VMA_PROT_READ | VMA_SHARED, 1, f, sb);

    struct range_test_ctx ctx = {0};
    struct user_vm_edit edit;
    assert_eq(0, user_vm_edit_check(mm, BASE, BASE + 0x2000,
                                    USER_VM_REMOVE, 0, &g_test_ops, &ctx, &edit));
    assert_eq(0, user_vm_edit_prepare(&edit));

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    assert_false(list_is_empty(&retired));

    int puts_before = user_vm_test_node_puts(f);
    user_vm_retired_put(&retired);
    assert_true(list_is_empty(&retired));
    assert_eq(puts_before + 2, user_vm_test_node_puts(f));

    shared_backing_put(sb);
    vfs_node_put(f);
    free_mm_vmas(mm);
}

HOST_CASE(user_vm_stack_suite, test_raw_single_page_stack_load, NULL, test_raw_single_page_stack_load, NULL)
HOST_CASE(user_vm_stack_suite, test_product_stack_capacity_at_window_end, NULL, test_product_stack_capacity_at_window_end, NULL)
HOST_CASE(user_vm_stack_suite, test_product_stack_entry_frame_payload, NULL, test_product_stack_entry_frame_payload, NULL)
HOST_CASE(user_vm_stack_suite, test_product_stack_argv_caps, NULL, test_product_stack_argv_caps, NULL)
HOST_CASE(user_vm_stack_suite, test_stack_install_failure_rolls_back_once, NULL, test_stack_install_failure_rolls_back_once, NULL)
HOST_CASE(user_vm_stack_suite, test_product_stack_fork_parent_and_child, NULL, test_product_stack_fork_parent_and_child, NULL)
HOST_CASE(user_vm_stack_suite, test_stream_parse_read_failure_rollback, NULL, test_stream_parse_read_failure_rollback, NULL)
HOST_CASE(user_vm_stack_suite, test_stream_parse_large_elf_beyond_4mb, NULL, test_stream_parse_large_elf_beyond_4mb, NULL)
HOST_CASE(user_vm_stack_suite, test_stream_parse_pie_multi_chunk_rela, NULL, test_stream_parse_pie_multi_chunk_rela, NULL)
HOST_CASE(user_vm_stack_suite, test_interior_hole_allocates_one_node, NULL, test_interior_hole_allocates_one_node, NULL)
HOST_CASE(user_vm_stack_suite, test_cross_vma_trim_allocates_zero_nodes, NULL, test_cross_vma_trim_allocates_zero_nodes, NULL)
HOST_CASE(user_vm_stack_suite, test_three_way_protect_split_advances_pgoff, NULL, test_three_way_protect_split_advances_pgoff, NULL)
HOST_CASE(user_vm_stack_suite, test_protect_second_node_oom_leaves_everything_unchanged, NULL, test_protect_second_node_oom_leaves_everything_unchanged, NULL)
HOST_CASE(user_vm_stack_suite, test_same_object_map_fixed_node_oom_preserves_object_and_state, NULL, test_same_object_map_fixed_node_oom_preserves_object_and_state, NULL)
HOST_CASE(user_vm_stack_suite, test_check_vma_across_hole_rejects_device_vma, NULL, test_check_vma_across_hole_rejects_device_vma, NULL)
HOST_CASE(user_vm_stack_suite, test_vma_index_boundary_and_overflow, NULL, test_vma_index_boundary_and_overflow, NULL)
HOST_CASE(user_vm_stack_suite, test_retired_put_drops_once_per_retired_vma, NULL, test_retired_put_drops_once_per_retired_vma, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
