/* kernel/arch/aarch64/memory/user_image.c
 *
 * M4 production user image constructor.
 *
 * Builds a private, mm-owned address space out of a memory-resident
 * ET_EXEC file: one mm_t with its own root, one 4 KiB leaf per loaded
 * page plus one RW/NX stack page.  Every leaf, ELF and stack alike,
 * is handed to the mm's resident chain through
 * user_vm_map_image_page(); the mm owns the PA and the teardown
 * releases each page exactly once after verifying the leaf's PA.
 *
 * Construction happens on an unpublished root: the new mm is created
 * first, the leaves are mapped into it, and only a later, explicit
 * install step (see the M4 task path) publishes the root and writes
 * TTBR0_EL1.  Nothing here touches the live translation state, so a
 * failure can roll the whole image back without the task ever seeing
 * a half-installed address space.
 */

#include <arch/mmu.h>                       /* Phy_To_Virt */
#include <arch/aarch64/aslr.h>
#include <arch/aarch64/user_elf.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/vmm_gate.h>
#include <errno.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <memory/user_stack.h>
#include <memory/vm_area.h>
#include <memory/vma.h>
#include <memory/vmm.h>
#include <random/random.h>                  /* get_random_bytes (AT_RANDOM) */
#include <sched/task.h>                     /* mm_t layout */
#include <selftest/exec.h>
#include <string.h>
#include <arch/aarch64/user_vm_policy.h>
#ifndef OS01_HOST_TEST
#include <arch/aarch64/exec.h>
#include <fs/vfs.h>
#endif

#if AARCH64_EL0_TEST
#include <selftest/aarch64_user_task.h>

/* One-shot allocation failure injection.  The arming names the PID
 * whose next image construction fails; it survives a parse failure, so
 * the invalid catalog entry (which never reaches the mapping loop)
 * does not consume it. */
static int g_fail_pid = -1;

void aarch64_user_image_test_arm_fail(int pid)
{
    g_fail_pid = pid;
}
#endif

struct aarch64_user_image {
    mm_t *mm;
    uint64_t root_pa;
    uint64_t entry;
    uint64_t phdr_addr;
    uint64_t phnum;
    bool has_interp;
    uint64_t interp_base;
    uint64_t interp_entry;
    unsigned stack_pages;    /* eager leaves inside the one VMA_STACK */
    uint64_t initial_sp;
    uint64_t argc;
    uint64_t argv_ptr;
    uint64_t envp_ptr;
};

#define AARCH64_ELF_INTERP_RETRIES 16u

__attribute__((weak))
int aarch64_user_image_read_interp(const char *path, void **out_bytes,
                                   size_t *out_size)
{
#ifndef OS01_HOST_TEST
    vfs_node_t *node = vfs_lookup(path);
    if (!node)
        return -ENOENT;
    if (node->type != VFS_FILE) {
        vfs_node_put(node);
        return -ENOEXEC;
    }
    int rc = aarch64_exec_read_elf(node, out_bytes, out_size);
    vfs_node_put(node);
    return rc;
#else
    (void)path;
    (void)out_bytes;
    (void)out_size;
    return -ENOENT;
#endif
}

static uint32_t user_image_perm(uint32_t p_flags);

static int map_elf_segments(mm_t *mm, const unsigned char *src,
                            const struct aarch64_elf_view *view,
                            uint64_t bias, bool allow_fail_inject)
{
#if AARCH64_EL0_TEST
    unsigned elf_pages_mapped = 0;
#else
    (void)allow_fail_inject;
#endif
    for (unsigned i = 0; i < view->phnum; i++) {
        const elf64_phdr_t *ph = &view->phdrs[i];
        if (ph->p_type != PT_LOAD)
            continue;
        bool executable = (ph->p_flags & PF_X) != 0;
        bool writable = (ph->p_flags & PF_W) != 0;
        uint32_t perm = user_image_perm(ph->p_flags);

        uint64_t seg_page_lo = ph->p_vaddr & ~((uint64_t)PAGE_4K_SIZE - 1);
        uint64_t seg_page_hi = (ph->p_vaddr + ph->p_memsz + PAGE_4K_SIZE - 1) &
                               ~((uint64_t)PAGE_4K_SIZE - 1);
        uint64_t file_end_va = ph->p_vaddr + ph->p_filesz;

        for (uint64_t page_link_va = seg_page_lo;
             page_link_va < seg_page_hi;
             page_link_va += PAGE_4K_SIZE) {
            uint64_t pa = alloc_4k_page();
            if (!pa)
                return -ENOMEM;
            unsigned char *page = (unsigned char *)Phy_To_Virt(pa);
            __builtin_memset(page, 0, PAGE_4K_SIZE);

            uint64_t copy_lo = (page_link_va < ph->p_vaddr)
                                   ? ph->p_vaddr
                                   : page_link_va;
            uint64_t copy_hi = page_link_va + PAGE_4K_SIZE;
            if (copy_hi > file_end_va)
                copy_hi = file_end_va;
            if (copy_lo < copy_hi) {
                size_t page_off = (size_t)(copy_lo - page_link_va);
                size_t file_off = (size_t)(ph->p_offset +
                                           (copy_lo - ph->p_vaddr));
                size_t len = (size_t)(copy_hi - copy_lo);
                __builtin_memcpy(page + page_off, src + file_off, len);
            }

            if (view->is_pie && writable && view->rela_count > 0) {
                uint64_t page_link_end = page_link_va + PAGE_4K_SIZE;
                for (uint32_t ri = 0; ri < view->rela_count; ri++) {
                    elf64_rela_t rela;
                    __builtin_memcpy(&rela,
                                     src + view->rela_off +
                                         (size_t)ri * sizeof(elf64_rela_t),
                                     sizeof(rela));
                    if (ELF64_R_TYPE(rela.r_info) != R_AARCH64_RELATIVE)
                        continue;
                    if (rela.r_offset >= page_link_va &&
                        rela.r_offset < page_link_end) {
                        uint64_t val = bias + (uint64_t)rela.r_addend;
                        __builtin_memcpy(page + (rela.r_offset - page_link_va),
                                         &val, sizeof(val));
                    }
                }
            }
            if (executable)
                aarch64_elf_clean_code_page(page);

            int map_rc = user_vm_map_image_page(mm, bias + page_link_va, pa,
                                                perm, USER_VM_PAGE_ELF);
            if (map_rc) {
                free_4k_page(pa);
                return (map_rc == -ENOMEM) ? -ENOMEM : -ENOEXEC;
            }
#if AARCH64_EL0_TEST
            if (allow_fail_inject) {
                elf_pages_mapped++;
                if (g_fail_pid >= 0 && elf_pages_mapped == 1 &&
                    (int)current->pid == g_fail_pid) {
                    g_fail_pid = -1;
                    return -ENOMEM;
                }
            }
#endif
        }
    }
    return 0;
}

static bool interp_bias_fits(mm_t *mm, const struct aarch64_elf_view *iv,
                             uint64_t interp_bias,
                             uint64_t main_lo, uint64_t main_hi)
{
    if (interp_bias < 0x1000ULL ||
        iv->heap_base > AARCH64_USER_STACK_GUARD ||
        interp_bias > AARCH64_USER_STACK_GUARD - iv->heap_base)
        return false;
    uint64_t ilo = interp_bias;
    uint64_t ihi = interp_bias + iv->heap_base;
    if (ilo < main_hi && main_lo < ihi)
        return false;
    uint64_t *root = (uint64_t *)Phy_To_Virt((uintptr_t)mm->pgdir);
    for (unsigned i = 0; i < iv->phnum; i++) {
        const elf64_phdr_t *ph = &iv->phdrs[i];
        if (ph->p_type != PT_LOAD)
            continue;
        uint64_t plo = ph->p_vaddr & ~((uint64_t)PAGE_4K_SIZE - 1);
        uint64_t phi = (ph->p_vaddr + ph->p_memsz + PAGE_4K_SIZE - 1) &
                       ~((uint64_t)PAGE_4K_SIZE - 1);
        for (uint64_t va = interp_bias + plo; va < interp_bias + phi;
             va += PAGE_4K_SIZE) {
            uint64_t qpa = 0;
            uint32_t qvm = 0;
            if (arch_vmm_query_4k(root, va, &qpa, &qvm) != -ENOENT)
                return false;
        }
    }
    return true;
}

__attribute__((noinline))
static int aarch64_user_image_load_interp(struct aarch64_user_image *image,
                                          const char *interp_path,
                                          uint64_t main_lo, uint64_t main_hi)
{
    void *ibytes = NULL;
    size_t isize = 0;
    int rc = aarch64_user_image_read_interp(interp_path, &ibytes, &isize);
    if (rc)
        return rc;

    struct aarch64_elf_view *iview = kmalloc(sizeof(*iview));
    if (!iview) {
        kfree(ibytes);
        return -ENOMEM;
    }
    rc = aarch64_elf_view_parse_ex(ibytes, isize, true, false,
                                   AARCH64_PRODUCT_ELF_MAX_PAGES, iview);
    if (rc || !iview->is_pie) {
        if (rc == 0)
            rc = -ENOEXEC;
        aarch64_elf_view_release(iview);
        kfree(iview);
        kfree(ibytes);
        return rc;
    }

    uint64_t interp_bias = 0;
    bool placed = false;
    for (unsigned attempt = 0; attempt < AARCH64_ELF_INTERP_RETRIES; attempt++) {
        rc = aarch64_aslr_get_pie_bias(&interp_bias);
        if (rc)
            break;
        if (interp_bias_fits(image->mm, iview, interp_bias, main_lo, main_hi)) {
            placed = true;
            break;
        }
    }
    if (rc == 0 && !placed)
        rc = -ENOMEM;
    if (rc == 0)
        rc = map_elf_segments(image->mm, (const unsigned char *)ibytes,
                              iview, interp_bias, false);
    if (rc == 0) {
        image->has_interp = true;
        image->interp_base = interp_bias;
        image->interp_entry = interp_bias + iview->ehdr.e_entry;
    }

    aarch64_elf_view_release(iview);
    kfree(iview);
    kfree(ibytes);
    return rc;
}

static inline uint64_t user_image_stack_base(const struct aarch64_user_image *image)
{
    return (image && image->mm && image->mm->start_stack)
               ? image->mm->start_stack
               : AARCH64_USER_STACK_BASE;
}

/* The stack window of an N-page stack: [stack_base, stack_base+N*4K). */
static inline uint64_t user_image_stack_top(uint64_t stack_base,
                                            unsigned stack_pages)
{
    return stack_base + (uint64_t)stack_pages * PAGE_4K_SIZE;
}

/* Exact semantic permission masks accepted by the M3 user-root branch:
 * RO/X, RO/NX and RW/NX.  W+X was already rejected by the segment
 * check, so a writable segment is always NX. */
static uint32_t user_image_perm(uint32_t p_flags)
{
    if (p_flags & PF_W)
        return VM_USER_RW | VM_NO_EXEC;
    if (p_flags & PF_X)
        return VM_USER_RO;
    return VM_USER_RO | VM_NO_EXEC;
}

/* True iff any non-empty VMA of mm covers a byte of [start, end).
 * The list is sorted by vm_start, so the walk stops at the first VMA
 * that starts at or above end.  A zero-length VMA (the initial heap
 * node) occupies no address range and never counts. */
static bool image_vma_overlaps(mm_t *mm, uint64_t start, uint64_t end)
{
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
        vma_t *v = (vma_t *)((char *)p - offsetof(vma_t, list));
        if (v->vm_end <= v->vm_start)
            continue;
        if (v->vm_end <= start)
            continue;
        if (v->vm_start >= end)
            break;
        return true;
    }
    return false;
}

static void aarch64_image_mm_release(mm_t *mm)
{
    if (!mm)
        return;
    uintptr_t root = (uintptr_t)mm->pgdir;
    struct aarch64_user_image *image =
        (struct aarch64_user_image *)mm->release_ctx;
    aarch64_user_image_destroy(image);
    exec_retire_test_record(NULL, FINAL_RELEASE, root, 0);
}

int aarch64_user_image_load(const void *bytes, size_t size,
                             unsigned stack_pages,
                             struct aarch64_user_image **out)
{
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!bytes || !size || !stack_pages ||
        stack_pages > AARCH64_PRODUCT_STACK_PAGES)
        return -EINVAL;

    struct aarch64_elf_view *view = kmalloc(sizeof(*view));
    if (!view)
        return -ENOMEM;
    int rc = aarch64_elf_view_parse_ex(bytes, size,
                                        true /* the production image has no
                                              * TLS support yet */,
                                        true /* allow PT_INTERP for dynamic
                                              * user images */,
                                        AARCH64_PRODUCT_ELF_MAX_PAGES, view);
    if (rc) {
        kfree(view);
#if AARCH64_EL0_TEST
        aarch64_user_task_test_note_image(false);
#endif
        return rc;
    }

    struct aarch64_user_image *image = kmalloc(sizeof(*image));
    if (!image) {
        aarch64_elf_view_release(view);
        kfree(view);
        return -ENOMEM;
    }
    __builtin_memset(image, 0, sizeof(*image));

    rc = aarch64_user_mm_create(&image->mm);
    if (rc) {
        kfree(image);
        aarch64_elf_view_release(view);
        kfree(view);
        return rc;
    }
    image->mm->release = aarch64_image_mm_release;
    image->mm->release_ctx = image;
    rc = aarch64_aslr_init_mmap_base(image->mm);
    if (rc)
        goto fail;
    rc = aarch64_aslr_init_stack_base(image->mm);
    if (rc)
        goto fail;

    uint64_t bias = 0;
    if (view->is_pie) {
        rc = aarch64_aslr_get_pie_bias(&bias);
        if (rc)
            goto fail;
    }

    image->root_pa = (uint64_t)(uintptr_t)image->mm->pgdir;
    image->entry = bias + view->ehdr.e_entry;
    image->phnum = view->ehdr.e_phnum;
    for (unsigned i = 0; i < view->phnum; i++) {
        const elf64_phdr_t *ph = &view->phdrs[i];
        if (ph->p_type == PT_LOAD &&
            view->ehdr.e_phoff >= ph->p_offset &&
            view->ehdr.e_phoff - ph->p_offset < ph->p_filesz) {
            image->phdr_addr = bias + ph->p_vaddr +
                               (view->ehdr.e_phoff - ph->p_offset);
            break;
        }
    }

    /* Install the empty heap VMA before the first ELF leaf exists:
     * the brk window is part of the image contract, and a failure
     * here must take the same full-image rollback as a bad segment. */
    rc = user_vm_init_heap(image->mm, bias + view->heap_base);
    if (rc)
        goto fail;

    rc = map_elf_segments(image->mm, (const unsigned char *)bytes,
                          view, bias, true);
    if (rc)
        goto fail;

    if (view->has_interp) {
        rc = aarch64_user_image_load_interp(image, view->interp_path,
                                            bias, bias + view->heap_base);
        if (rc)
            goto fail;
    }

    /* `stack_pages` eager private RW/NX leaves growing up from the
     * stack base; the page below the base stays unmapped as the guard.
     * One 4 KiB page per stack page: the user-mm map primitive only
     * accepts PAs from the 4 KiB allocator (pmm_4k_page_allocated), so
     * a buddy run is not eligible.
     *
     * The whole window — guard included — is preflighted before a
     * single page is allocated, so a conflicting image can never be
     * half-overwritten.  The image records NO stack PA: setup_stack
     * reaches each leaf through the detached root's checked 4 KiB
     * query. */
    uint64_t stack_base = user_image_stack_base(image);
    uint64_t stack_top = user_image_stack_top(stack_base, stack_pages);
    uint64_t guard_va = stack_base - PAGE_4K_SIZE;
    {
        uint64_t *root =
            (uint64_t *)Phy_To_Virt((uintptr_t)image->mm->pgdir);
        if (image_vma_overlaps(image->mm, guard_va, stack_top)) {
            rc = -EEXIST;
            goto fail;
        }
        for (uint64_t va = guard_va; va < stack_top; va += PAGE_4K_SIZE) {
            uint64_t qpa = 0;
            uint32_t qvm = 0;
            if (arch_vmm_query_4k(root, va, &qpa, &qvm) != -ENOENT) {
                rc = -EEXIST;
                goto fail;
            }
        }
    }

    image->stack_pages = stack_pages;
    for (unsigned si = 0; si < stack_pages; si++) {
        uint64_t pa = alloc_4k_page();
        if (!pa) {
            rc = -ENOMEM;
            goto fail;
        }
        __builtin_memset((unsigned char *)Phy_To_Virt(pa), 0,
                         PAGE_4K_SIZE);
        int map_rc = user_vm_map_image_page(image->mm,
                                            stack_base +
                                                (uint64_t)si * PAGE_4K_SIZE,
                                            pa,
                                            VM_USER_RW | VM_NO_EXEC,
                                            USER_VM_PAGE_STACK);
        if (map_rc) {
            /* This page is still ours (map failed before ownership);
             * the si pages already handed to the mm roll back through
             * the image destroy below. */
            free_4k_page(pa);
            rc = (map_rc == -ENOMEM) ? -ENOMEM : -ENOEXEC;
            goto fail;
        }
    }

    /* The single VMA_STACK node is published only after every leaf
     * exists, so a VMA can never describe a partially installed
     * window. */
    {
        vma_t *sv = kmalloc(sizeof(*sv));
        if (!sv) {
            rc = -ENOMEM;
            goto fail;
        }
        list_init(&sv->list);
        sv->vm_start = stack_base;
        sv->vm_end = stack_top;
        sv->vm_flags = VMA_STACK | VMA_ANON | VMA_PROT_READ |
                       VMA_PROT_WRITE;
        sv->vm_pgoff = 0;
        sv->vm_file = NULL;
        sv->vm_shared_backing = NULL;
        rc = vm_area_insert_sorted(image->mm, sv);
        if (rc) {
            kfree(sv);
            goto fail;
        }
    }
    image->initial_sp = stack_top;

    aarch64_elf_sync_icache();
    aarch64_elf_view_release(view);
    kfree(view);
    *out = image;
#if AARCH64_EL0_TEST
    aarch64_user_task_test_note_image(true);
#endif
    return 0;

fail:
    aarch64_elf_view_release(view);
    kfree(view);
#if AARCH64_EL0_TEST
    aarch64_user_task_test_note_image(false);
#endif
    aarch64_user_image_destroy(image);
    return rc;
}

int aarch64_user_image_fork_shell(const struct aarch64_user_image *parent,
                                  struct aarch64_user_image **out)
{
    if (!parent || !parent->mm || !out)
        return -EINVAL;
    *out = NULL;

    struct aarch64_user_image *image = kmalloc(sizeof(*image));
    if (!image)
        return -ENOMEM;
    __builtin_memset(image, 0, sizeof(*image));

    int rc = aarch64_user_mm_create(&image->mm);
    if (rc) {
        kfree(image);
        return rc;
    }
    image->mm->release = aarch64_image_mm_release;
    image->mm->release_ctx = image;
    image->root_pa = (uint64_t)(uintptr_t)image->mm->pgdir;
    image->entry = parent->entry;
    image->initial_sp = parent->initial_sp ? parent->initial_sp : AARCH64_USER_STACK_TOP;
    *out = image;
    return 0;
}

void aarch64_user_image_destroy(struct aarch64_user_image *image)
{
    if (!image)
        return;

    mm_t *mm = image->mm;
    if (mm) {
        /* The root must be detached and ASID-invalidated before any
         * page is released: a published or still-installed root means
         * the leaves may be reachable and freeing them would corrupt
         * a live mapping. */
        if (aarch64_user_mm_quiesce(mm) != 0) {
            vmm_gate_violation("user image root is still busy");
            return;
        }

        /* Every user page — anonymous, ELF and stack — is owned by
         * the mm's resident chain now; one pass removes each leaf,
         * verifies its PA and frees the page exactly once. */
        user_vm_destroy(mm);

        if (aarch64_user_mm_destroy(mm) != 0)
            vmm_gate_violation("user image mm destroy refused");
    }
    kfree(image);
}

mm_t *aarch64_user_image_mm(const struct aarch64_user_image *image)
{
    return image ? image->mm : NULL;
}

uint64_t aarch64_user_image_root_pa(const struct aarch64_user_image *image)
{
    return image ? image->root_pa : 0;
}

static int compute_stack_layout(uint64_t stack_base,
                                const char *const *argv,
                                const char *const *envp,
                                unsigned stack_pages,
                                bool has_interp,
                                size_t *out_argc, size_t *out_envc,
                                uint64_t *out_initial_sp)
{
    size_t argc = 0;
    size_t envc = 0;
    if (argv) {
        while (argv[argc]) {
            if (argc >= MAX_ARGV)
                return -E2BIG;
            argc++;
        }
    }
    if (envp) {
        while (envp[envc]) {
            if (envc >= MAX_ARGV)
                return -E2BIG;
            envc++;
        }
    }
    if (argc + envc > MAX_ARGV)
        return -E2BIG;

    const size_t window = (size_t)stack_pages * PAGE_4K_SIZE;
    if (window <= AARCH64_USER_STACK_HEADROOM)
        return -E2BIG;
    const size_t max_payload = window - AARCH64_USER_STACK_HEADROOM;

    /* The same caps the syscall path enforces: one string may not
     * exceed MAX_ARG_STRLEN and argv+envp together may not exceed
     * MAX_ARG_TOTAL, both counting the terminating NUL. */
    size_t str_bytes = 0;
    for (size_t i = 0; i < argc; i++) {
        size_t len = strlen(argv[i]) + 1;
        if (len > MAX_ARG_STRLEN)
            return -E2BIG;
        if (len > (size_t)MAX_ARG_TOTAL - str_bytes)
            return -E2BIG;
        str_bytes += len;
    }
    for (size_t j = 0; j < envc; j++) {
        size_t len = strlen(envp[j]) + 1;
        if (len > MAX_ARG_STRLEN)
            return -E2BIG;
        if (len > (size_t)MAX_ARG_TOTAL - str_bytes)
            return -E2BIG;
        str_bytes += len;
    }

    /* argv/envp strings plus the 16 AT_RANDOM payload bytes. */
    size_t str_aligned =
        (str_bytes + AARCH64_USER_AT_RANDOM_BYTES + 7UL) & ~7UL;
    /* argc slot + argv vector + NULL + envp vector + NULL, then auxv
     * pairs (plus 2 handshake pad words after AT_NULL when interpreted). */
    size_t auxv_words = has_interp
        ? (2 * AARCH64_USER_INTERP_AUXV_PAIRS + AARCH64_USER_INTERP_PAD_WORDS)
        : (2 * AARCH64_USER_AUXV_PAIRS);
    size_t meta_bytes = (argc + envc + 3 + auxv_words) * sizeof(uint64_t);
    if (str_aligned > max_payload || meta_bytes > max_payload - str_aligned)
        return -E2BIG;

    uint64_t stack_top = user_image_stack_top(stack_base, stack_pages);
    uint64_t unaligned_sp = stack_top - str_aligned - meta_bytes;
    uint64_t initial_sp = unaligned_sp & ~UINT64_C(0xf);
    if (initial_sp < stack_base + AARCH64_USER_STACK_HEADROOM)
        return -E2BIG;

    *out_argc = argc;
    *out_envc = envc;
    *out_initial_sp = initial_sp;
    return 0;
}

int aarch64_user_image_check_stack_args(const char *const *argv,
                                        const char *const *envp,
                                        unsigned stack_pages)
{
    size_t argc = 0;
    size_t envc = 0;
    uint64_t initial_sp = 0;
    return compute_stack_layout(AARCH64_USER_STACK_BASE,
                                argv, envp, stack_pages, false,
                                &argc, &envc, &initial_sp);
}

/* One page of the image's stack, validated for the bounded writer:
 * the VA must lie inside the installed window, be covered by the
 * published VMA_STACK, and its leaf must be present with the exact
 * private RW/NX word.  Only that page's own base PA comes back. */
static int image_stack_lookup(void *ctx, uint64_t page_va,
                              uint64_t *pa_out)
{
    const struct aarch64_user_image *image =
        (const struct aarch64_user_image *)ctx;
    mm_t *mm = image ? image->mm : NULL;
    if (!mm || !pa_out)
        return -EFAULT;

    uint64_t base = user_image_stack_base(image);
    uint64_t top = user_image_stack_top(base, image->stack_pages);
    if (page_va < base || page_va >= top)
        return -EFAULT;
    if (page_va & ((uint64_t)PAGE_4K_SIZE - 1))
        return -EFAULT;

    vma_t *v = vm_area_lookup(mm, page_va);
    if (!v || !(v->vm_flags & VMA_STACK) ||
        !(v->vm_flags & VMA_PROT_WRITE))
        return -EFAULT;

    uint64_t *root = (uint64_t *)Phy_To_Virt((uintptr_t)mm->pgdir);
    uint64_t pa = 0;
    uint32_t vm = 0;
    if (arch_vmm_query_4k(root, page_va, &pa, &vm) != 0)
        return -EFAULT;
    if (vm != (uint32_t)(VM_USER_RW | VM_NO_EXEC))
        return -EFAULT;
    if (!pa || (pa & ((uint64_t)PAGE_4K_SIZE - 1)))
        return -EFAULT;

    *pa_out = pa;
    return 0;
}

/* One word through the bounded writer: the value travels by value,
 * so no pointer into the user stack is ever formed. */
static int image_put_word(struct aarch64_user_image *image,
                          uint64_t base, uint64_t top, uint64_t dst,
                          uint64_t value)
{
    return user_stack_write(base, top, dst, &value, sizeof(value),
                            image_stack_lookup, image);
}

int aarch64_user_image_setup_stack(struct aarch64_user_image *image,
                                   const char *const *argv,
                                   const char *const *envp,
                                   unsigned stack_pages)
{
    if (!image || !image->mm || !image->stack_pages ||
        stack_pages != image->stack_pages)
        return -EINVAL;

    uint64_t stack_base = user_image_stack_base(image);
    uint64_t stack_top = user_image_stack_top(stack_base, stack_pages);
    size_t argc = 0;
    size_t envc = 0;
    uint64_t initial_sp = 0;
    int rc = compute_stack_layout(stack_base, argv, envp, stack_pages,
                                  image->has_interp,
                                  &argc, &envc, &initial_sp);
    if (rc)
        return rc;

    /* Every byte below reaches the leaves through the bounded
     * per-page writer: no kernel-side image of the stack window
     * exists, and consecutive stack pages are never assumed to be
     * physically adjacent. */
    uint64_t frame = initial_sp;
    uint64_t cursor = stack_top;

    rc = image_put_word(image, stack_base, stack_top, frame,
                         (uint64_t)argc);
    if (rc)
        return rc;
    rc = image_put_word(image, stack_base, stack_top,
                         frame + (1 + argc) * sizeof(uint64_t), 0);
    if (rc)
        return rc;
    rc = image_put_word(image, stack_base, stack_top,
                         frame + (argc + 2 + envc) * sizeof(uint64_t), 0);
    if (rc)
        return rc;

    /* Strings descend from the stack top: envp first, then argv.
     * Each vector slot sits below the strings, so it is written as
     * soon as its string's VA is known — no pointer table is kept. */
    for (size_t j = envc; j > 0; j--) {
        const char *s = envp[j - 1];
        size_t len = strlen(s) + 1;
        cursor -= len;
        rc = user_stack_write(stack_base, stack_top, cursor, s, len,
                              image_stack_lookup, image);
        if (rc)
            return rc;
        rc = image_put_word(image, stack_base, stack_top,
                             frame + (argc + 2 + (j - 1)) * sizeof(uint64_t),
                             cursor);
        if (rc)
            return rc;
    }
    for (size_t i = argc; i > 0; i--) {
        const char *s = argv[i - 1];
        size_t len = strlen(s) + 1;
        cursor -= len;
        rc = user_stack_write(stack_base, stack_top, cursor, s, len,
                              image_stack_lookup, image);
        if (rc)
            return rc;
        rc = image_put_word(image, stack_base, stack_top,
                             frame + (1 + (i - 1)) * sizeof(uint64_t),
                             cursor);
        if (rc)
            return rc;
    }

    /* The 16 AT_RANDOM payload bytes sit above the pointer vectors; the
     * auxv pairs follow the envp NULL directly (csu.c reads them right
     * after the envp terminator). */
    uint8_t at_random[AARCH64_USER_AT_RANDOM_BYTES];
    __builtin_memset(at_random, 0, sizeof(at_random));
    get_random_bytes(at_random, sizeof(at_random));
    cursor -= sizeof(at_random);
    uint64_t random_ptr = cursor;
    rc = user_stack_write(stack_base, stack_top, random_ptr, at_random,
                          sizeof(at_random), image_stack_lookup, image);
    if (rc)
        return rc;

    uint64_t auxv = frame + (argc + 3 + envc) * sizeof(uint64_t);
    if (image->has_interp) {
        const uint64_t pairs[2 * AARCH64_USER_INTERP_AUXV_PAIRS +
                             AARCH64_USER_INTERP_PAD_WORDS] = {
            3,  image->phdr_addr,          /* AT_PHDR */
            4,  sizeof(elf64_phdr_t),      /* AT_PHENT */
            5,  image->phnum,              /* AT_PHNUM */
            9,  image->entry,              /* AT_ENTRY */
            7,  image->interp_base,        /* AT_BASE */
            25, random_ptr,                /* AT_RANDOM */
            6,  PAGE_4K_SIZE,              /* AT_PAGESZ */
            0,  0,                         /* AT_NULL */
            0,  0,                         /* T1 handshake pad */
        };
        for (unsigned k = 0; k < sizeof(pairs) / sizeof(pairs[0]); k++) {
            rc = image_put_word(image, stack_base, stack_top,
                                 auxv + (uint64_t)k * sizeof(uint64_t),
                                 pairs[k]);
            if (rc)
                return rc;
        }
    } else {
        const uint64_t pairs[2 * AARCH64_USER_AUXV_PAIRS] = {
            3,  image->phdr_addr,          /* AT_PHDR */
            4,  sizeof(elf64_phdr_t),      /* AT_PHENT */
            5,  image->phnum,              /* AT_PHNUM */
            25, random_ptr,                /* AT_RANDOM */
            6,  PAGE_4K_SIZE,              /* AT_PAGESZ */
            0,  0,                         /* AT_NULL */
        };
        for (unsigned k = 0; k < 2 * AARCH64_USER_AUXV_PAIRS; k++) {
            rc = image_put_word(image, stack_base, stack_top,
                                 auxv + (uint64_t)k * sizeof(uint64_t),
                                 pairs[k]);
            if (rc)
                return rc;
        }
    }

    /* The entry frame is published only after every write landed. */
    image->initial_sp = initial_sp;
    image->argc = (uint64_t)argc;
    image->argv_ptr = initial_sp + sizeof(uint64_t);
    image->envp_ptr = initial_sp + (argc + 2) * sizeof(uint64_t);
    return 0;
}

void aarch64_user_image_init_regs(const struct aarch64_user_image *image,
                                  pt_regs_t *regs)
{
    if (!image || !regs)
        return;
    __builtin_memset(regs, 0, sizeof(*regs));
    regs->elr_el1 = image->has_interp ? image->interp_entry : image->entry;
    regs->sp_el0 = image->initial_sp ? image->initial_sp : AARCH64_USER_STACK_TOP;
    regs->spsr_el1 = AARCH64_USER_TASK_PSTATE;
    regs->x0 = image->argc;
    regs->x1 = image->argv_ptr;
    regs->x2 = image->envp_ptr;
}
