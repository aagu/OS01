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
#include <memory/vmm.h>
#include <random/random.h>                  /* get_random_bytes (AT_RANDOM) */
#include <sched/task.h>                     /* mm_t layout */
#include <selftest/exec.h>
#include <string.h>
#include <arch/aarch64/user_vm_policy.h>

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
    uint64_t stack_pa;       /* first (lowest) stack page PA */
    uint64_t stack_pas[AARCH64_PRODUCT_STACK_PAGES];
    unsigned stack_pages;
    uint64_t initial_sp;
    uint64_t argc;
    uint64_t argv_ptr;
    uint64_t envp_ptr;
};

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

    struct aarch64_elf_view view;
    int rc = aarch64_elf_view_parse(bytes, size,
                                     true /* the production image has no
                                           * TLS support yet */,
                                     AARCH64_PRODUCT_ELF_MAX_PAGES, &view);
    if (rc) {
#if AARCH64_EL0_TEST
        aarch64_user_task_test_note_image(false);
#endif
        return rc;
    }

    struct aarch64_user_image *image = kmalloc(sizeof(*image));
    if (!image) {
        aarch64_elf_view_release(&view);
        return -ENOMEM;
    }
    __builtin_memset(image, 0, sizeof(*image));

    rc = aarch64_user_mm_create(&image->mm);
    if (rc) {
        kfree(image);
        aarch64_elf_view_release(&view);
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
    if (view.is_pie) {
        rc = aarch64_aslr_get_pie_bias(&bias);
        if (rc)
            goto fail;
    }

    image->root_pa = (uint64_t)(uintptr_t)image->mm->pgdir;
    image->entry = bias + view.ehdr.e_entry;
    image->phnum = view.ehdr.e_phnum;
    for (unsigned i = 0; i < view.phnum; i++) {
        const elf64_phdr_t *ph = &view.phdrs[i];
        if (ph->p_type == PT_LOAD &&
            view.ehdr.e_phoff >= ph->p_offset &&
            view.ehdr.e_phoff - ph->p_offset < ph->p_filesz) {
            image->phdr_addr = bias + ph->p_vaddr +
                               (view.ehdr.e_phoff - ph->p_offset);
            break;
        }
    }

    /* Install the empty heap VMA before the first ELF leaf exists:
     * the brk window is part of the image contract, and a failure
     * here must take the same full-image rollback as a bad segment. */
    rc = user_vm_init_heap(image->mm, bias + view.heap_base);
    if (rc)
        goto fail;

    const unsigned char *src = (const unsigned char *)bytes;
#if AARCH64_EL0_TEST
    /* The injected failure lands right after the first ELF leaf is
     * owned by the mm, so the rollback has a real page to release. */
    unsigned elf_pages_mapped = 0;
#endif

    for (unsigned i = 0; i < view.phnum; i++) {
        const elf64_phdr_t *ph = &view.phdrs[i];
        if (ph->p_type != PT_LOAD)
            continue;
        bool executable = (ph->p_flags & PF_X) != 0;
        bool writable = (ph->p_flags & PF_W) != 0;
        uint32_t perm = user_image_perm(ph->p_flags);

        for (uint64_t off = 0; off < ph->p_memsz; off += PAGE_4K_SIZE) {
            uint64_t pa = alloc_4k_page();
            if (!pa) {
                rc = -ENOMEM;
                goto fail;
            }
            unsigned char *page = (unsigned char *)Phy_To_Virt(pa);
            __builtin_memset(page, 0, PAGE_4K_SIZE);
            if (off < ph->p_filesz) {
                size_t len = ph->p_filesz - off;
                if (len > PAGE_4K_SIZE)
                    len = PAGE_4K_SIZE;
                __builtin_memcpy(page, src + ph->p_offset + off, len);
            }
            if (view.is_pie && writable && view.rela_count > 0) {
                uint64_t page_link_va = ph->p_vaddr + off;
                uint64_t page_link_end = page_link_va + PAGE_4K_SIZE;
                for (uint32_t ri = 0; ri < view.rela_count; ri++) {
                    elf64_rela_t rela;
                    __builtin_memcpy(&rela,
                                     src + view.rela_off + (size_t)ri * sizeof(elf64_rela_t),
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

            int map_rc = user_vm_map_image_page(image->mm,
                                                bias + ph->p_vaddr + off,
                                                pa, perm);
            if (map_rc) {
                /* The mm rejected ownership: the PA is still ours. */
                free_4k_page(pa);
                rc = (map_rc == -ENOMEM) ? -ENOMEM : -ENOEXEC;
                goto fail;
            }
#if AARCH64_EL0_TEST
            elf_pages_mapped++;
            if (g_fail_pid >= 0 && elf_pages_mapped == 1 &&
                (int)current->pid == g_fail_pid) {
                g_fail_pid = -1;
                rc = -ENOMEM;
                goto fail;
            }
#endif
        }
    }

    /* stack_pages RW/NX stack pages growing up from STACK_BASE; the
     * page below the base stays unmapped as the guard.  One 4 KiB page
     * per stack page: the user-mm map primitive only accepts PAs from
     * the 4 KiB allocator (pmm_4k_page_allocated), so a buddy run is
     * not eligible.  setup_stack writes the argv / auxv payload
     * page-by-page through each page's own kernel VA (the PAs are
     * recorded on the image; they are not assumed contiguous). */
    uint64_t stack_base = user_image_stack_base(image);
    image->stack_pages = stack_pages;
    for (unsigned si = 0; si < stack_pages; si++) {
        uint64_t pa = alloc_4k_page();
        if (!pa) {
            rc = -ENOMEM;
            goto fail;
        }
        __builtin_memset((unsigned char *)Phy_To_Virt(pa), 0,
                         PAGE_4K_SIZE);
        image->stack_pas[si] = pa;
        int map_rc = user_vm_map_image_page(image->mm,
                                            stack_base +
                                                (uint64_t)si * PAGE_4K_SIZE,
                                            pa,
                                            VM_USER_RW | VM_NO_EXEC);
        if (map_rc) {
            /* This page is still ours (map failed before ownership);
             * the si pages already handed to the mm roll back through
             * the image destroy below. */
            free_4k_page(pa);
            image->stack_pas[si] = 0;
            rc = (map_rc == -ENOMEM) ? -ENOMEM : -ENOEXEC;
            goto fail;
        }
        if (si == 0)
            image->stack_pa = pa;
    }
    image->initial_sp = user_image_stack_top(stack_base, stack_pages);

    aarch64_elf_sync_icache();
    aarch64_elf_view_release(&view);
    *out = image;
#if AARCH64_EL0_TEST
    aarch64_user_task_test_note_image(true);
#endif
    return 0;

fail:
    aarch64_elf_view_release(&view);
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

    const size_t max_payload =
        (size_t)stack_pages * PAGE_4K_SIZE - AARCH64_USER_STACK_HEADROOM;
    /* argv/envp strings plus the 16 AT_RANDOM payload bytes. */
    size_t str_bytes = AARCH64_USER_AT_RANDOM_BYTES;
    for (size_t i = 0; i < argc; i++) {
        size_t len = strlen(argv[i]) + 1;
        if (len > max_payload - str_bytes)
            return -E2BIG;
        str_bytes += len;
    }
    for (size_t j = 0; j < envc; j++) {
        size_t len = strlen(envp[j]) + 1;
        if (len > max_payload - str_bytes)
            return -E2BIG;
        str_bytes += len;
    }

    size_t str_aligned = (str_bytes + 7UL) & ~7UL;
    /* argc slot + argv vector + NULL + envp vector + NULL, then the
     * AT_RANDOM / AT_PAGESZ / AT_NULL auxv pairs (csu.c contract). */
    size_t meta_bytes =
        (argc + envc + 3 + 2 * AARCH64_USER_AUXV_PAIRS) * sizeof(uint64_t);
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
                                argv, envp, stack_pages,
                                &argc, &envc, &initial_sp);
}

int aarch64_user_image_setup_stack(struct aarch64_user_image *image,
                                   const char *const *argv,
                                   const char *const *envp,
                                   unsigned stack_pages)
{
    if (!image || !image->stack_pa || stack_pages != image->stack_pages)
        return -EINVAL;

    uint64_t stack_base = user_image_stack_base(image);
    size_t argc = 0;
    size_t envc = 0;
    uint64_t initial_sp = 0;
    int rc = compute_stack_layout(stack_base, argv, envp, stack_pages,
                                  &argc, &envc, &initial_sp);
    if (rc)
        return rc;

    /* Build the whole payload in a kernel-side scratch buffer (one
     * byte per stack VA), then copy page-by-page: the stack pages are
     * separate 4 KiB allocations and are NOT physically contiguous, so
     * a base-VA + offset kernel view does not exist. */
    size_t window = (size_t)stack_pages * PAGE_4K_SIZE;
    uint8_t *scratch = kmalloc(window);
    if (!scratch)
        return -ENOMEM;
    __builtin_memset(scratch, 0, window);

    size_t top_off = window;   /* cursor descends from the stack top */

    uint64_t *frame = (uint64_t *)(scratch +
                                   (size_t)(initial_sp - stack_base));
    frame[0] = (uint64_t)argc;
    frame[1 + argc] = 0;
    frame[argc + 2 + envc] = 0;

    for (size_t j = envc; j > 0; j--) {
        const char *s = envp[j - 1];
        size_t len = strlen(s) + 1;
        top_off -= len;
        __builtin_memcpy(scratch + top_off, s, len);
        frame[argc + 2 + (j - 1)] = stack_base + top_off;
    }
    for (size_t i = argc; i > 0; i--) {
        const char *s = argv[i - 1];
        size_t len = strlen(s) + 1;
        top_off -= len;
        __builtin_memcpy(scratch + top_off, s, len);
        frame[1 + (i - 1)] = stack_base + top_off;
    }

    /* The 16 AT_RANDOM payload bytes sit above the pointer vectors; the
     * auxv pairs follow the envp NULL directly (csu.c reads them right
     * after the envp terminator). */
    top_off -= AARCH64_USER_AT_RANDOM_BYTES;
    uint64_t random_ptr = stack_base + top_off;
    get_random_bytes(scratch + top_off, AARCH64_USER_AT_RANDOM_BYTES);

    uint64_t *auxv = frame + argc + 3 + envc;
    auxv[0] = 3;                /* AT_PHDR */
    auxv[1] = image->phdr_addr;
    auxv[2] = 4;                /* AT_PHENT */
    auxv[3] = sizeof(elf64_phdr_t);
    auxv[4] = 5;                /* AT_PHNUM */
    auxv[5] = image->phnum;
    auxv[6] = 25;               /* AT_RANDOM */
    auxv[7] = random_ptr;
    auxv[8] = 6;                /* AT_PAGESZ */
    auxv[9] = PAGE_4K_SIZE;
    auxv[10] = 0;               /* AT_NULL */
    auxv[11] = 0;

    for (unsigned si = 0; si < stack_pages; si++) {
        __builtin_memcpy((uint8_t *)Phy_To_Virt(image->stack_pas[si]),
                         scratch + (size_t)si * PAGE_4K_SIZE, PAGE_4K_SIZE);
    }
    kfree(scratch);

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
    regs->elr_el1 = image->entry;
    regs->sp_el0 = image->initial_sp ? image->initial_sp : AARCH64_USER_STACK_TOP;
    regs->spsr_el1 = AARCH64_USER_TASK_PSTATE;
    regs->x0 = image->argc;
    regs->x1 = image->argv_ptr;
    regs->x2 = image->envp_ptr;
}
