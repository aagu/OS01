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
#include <fs/elf_load.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <memory/user_stack.h>
#include <memory/user_stack_build.h>
#include <memory/vm_area.h>
#include <memory/vma.h>
#include <memory/vmm.h>
#include <random/random.h>                  /* get_random_bytes (AT_RANDOM) */
#include <sched/task.h>                     /* mm_t layout */
#include <selftest/exec.h>
#include <string.h>
#include <sys/auxv.h>
#include <arch/aarch64/user_vm_policy.h>
#ifndef OS01_HOST_TEST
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

static uint32_t user_image_perm(uint32_t p_flags);

struct a64_mem_load_src {
    const unsigned char *bytes;
    size_t size;
};

static int a64_mem_read(void *ctx, uint64_t off, void *dst, size_t len)
{
    const struct a64_mem_load_src *src = ctx;
    if (off > src->size || len > src->size - off)
        return -ENOEXEC;
    __builtin_memcpy(dst, src->bytes + off, len);
    return 0;
}

#ifndef OS01_HOST_TEST
static int a64_vfs_read(void *ctx, uint64_t off, void *dst, size_t len)
{
    vfs_node_t *node = (vfs_node_t *)ctx;
    if (off > node->size || len > node->size - off)
        return -ENOEXEC;
    size_t done = 0;
    while (done < len) {
        int n = vfs_read(node, off + done, len - done, (char *)dst + done);
        if (n <= 0)
            return (n < 0) ? n : -EIO;
        done += (size_t)n;
    }
    return 0;
}
#endif

struct a64_seg_load_ctx {
    mm_t *mm;
    aarch64_elf_read_fn read_fn;
    void *read_ctx;
    const struct aarch64_elf_view *view;
    uint64_t bias;
    bool allow_fail_inject;
    unsigned elf_pages_mapped;
};

static int a64_seg_acquire_page(void *raw_ctx, const elf64_phdr_t *ph,
                                uint64_t va, void **kva_out, uint64_t *pa_out)
{
    (void)raw_ctx;
    (void)ph;
    (void)va;
    uint64_t pa = alloc_4k_page();
    if (!pa)
        return -ENOMEM;
    unsigned char *page = (unsigned char *)Phy_To_Virt(pa);
    __builtin_memset(page, 0, PAGE_4K_SIZE);
    *kva_out = page;
    *pa_out = pa;
    return 0;
}

static int a64_seg_read_bytes(void *raw_ctx, uint64_t off, void *dst,
                              size_t len)
{
    const struct a64_seg_load_ctx *ctx = raw_ctx;
    return ctx->read_fn(ctx->read_ctx, off, dst, len);
}

static int a64_seg_finish_page(void *raw_ctx, const elf64_phdr_t *ph,
                               uint64_t va, uint64_t link_va,
                               void *kva, uint64_t pa)
{
    struct a64_seg_load_ctx *ctx = raw_ctx;
    const struct aarch64_elf_view *view = ctx->view;
    unsigned char *page = (unsigned char *)kva;

    if (view->is_pie && (ph->p_flags & PF_W) && view->rela_count > 0) {
        uint64_t page_link_end = link_va + PAGE_4K_SIZE;
        for (uint32_t c = 0; c < view->rela_chunk_count; c++) {
            const struct a64_pie_rela_chunk *chk = view->rela_chunks[c];
            for (uint32_t ri = 0; ri < chk->count; ri++) {
                const elf64_rela_t *rela = &chk->items[ri];
                if (ELF64_R_TYPE(rela->r_info) != R_AARCH64_RELATIVE)
                    continue;
                if (rela->r_offset >= link_va &&
                    rela->r_offset < page_link_end) {
                    uint64_t val = ctx->bias + (uint64_t)rela->r_addend;
                    __builtin_memcpy(page + (rela->r_offset - link_va),
                                     &val, sizeof(val));
                }
            }
        }
    }
    if (ph->p_flags & PF_X)
        aarch64_elf_clean_code_page(page);

    int map_rc = user_vm_map_image_page(ctx->mm, va, pa,
                                        user_image_perm(ph->p_flags),
                                        USER_VM_PAGE_ELF);
    if (map_rc) {
        free_4k_page(pa);
        return (map_rc == -ENOMEM) ? -ENOMEM : -ENOEXEC;
    }
#if AARCH64_EL0_TEST
    if (ctx->allow_fail_inject) {
        ctx->elf_pages_mapped++;
        if (g_fail_pid >= 0 && ctx->elf_pages_mapped == 1 &&
            (int)current->pid == g_fail_pid) {
            g_fail_pid = -1;
            return -ENOMEM;
        }
    }
#endif
    return 0;
}

static int map_elf_segments(mm_t *mm, aarch64_elf_read_fn read_fn,
                            void *read_ctx,
                            const struct aarch64_elf_view *view,
                            uint64_t bias, bool allow_fail_inject)
{
    struct a64_seg_load_ctx ctx = {
        .mm                = mm,
        .read_fn           = read_fn,
        .read_ctx          = read_ctx,
        .view              = view,
        .bias              = bias,
        .allow_fail_inject = allow_fail_inject,
    };
    const struct elf_load_ops ops = {
        .acquire_page = a64_seg_acquire_page,
        .read         = a64_seg_read_bytes,
        .finish_page  = a64_seg_finish_page,
    };
    return elf_load_segments(view->phdrs, (uint16_t)view->phnum, bias,
                             &ops, &ctx, NULL, NULL);
}

static bool interp_bias_fits(mm_t *mm, const struct aarch64_elf_view *iv,
                             uint64_t interp_bias,
                             uint64_t main_lo, uint64_t main_hi)
{
    if (interp_bias < 0x1000ULL ||
        iv->heap_base > AARCH64_USER_MMAP_FLOOR ||
        interp_bias > AARCH64_USER_MMAP_FLOOR - iv->heap_base)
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
#ifdef OS01_HOST_TEST
    (void)image;
    (void)interp_path;
    (void)main_lo;
    (void)main_hi;
    return -ENOENT;
#else
    vfs_node_t *inode = vfs_lookup(interp_path);
    if (!inode)
        return -ENOENT;
    if (inode->type != VFS_FILE || inode->size == 0) {
        vfs_node_put(inode);
        return -ENOEXEC;
    }

    struct aarch64_elf_view *iview = kmalloc(sizeof(*iview));
    if (!iview) {
        vfs_node_put(inode);
        return -ENOMEM;
    }
    int rc = aarch64_elf_view_parse_stream(a64_vfs_read, inode, inode->size,
                                           true, false,
                                           AARCH64_PRODUCT_ELF_MAX_PAGES, iview);
    if (rc || !iview->is_pie) {
        if (rc == 0)
            rc = -ENOEXEC;
        aarch64_elf_view_release(iview);
        kfree(iview);
        vfs_node_put(inode);
        return rc;
    }

    uint64_t interp_bias = 0;
    bool placed = false;
    for (unsigned attempt = 0; attempt < AARCH64_ELF_INTERP_RETRIES; attempt++) {
        rc = aarch64_aslr_get_interp_bias(&interp_bias);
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
        rc = map_elf_segments(image->mm, a64_vfs_read, inode,
                              iview, interp_bias, false);
    if (rc == 0) {
        image->has_interp = true;
        image->interp_base = interp_bias;
        image->interp_entry = interp_bias + iview->ehdr.e_entry;
    }

    aarch64_elf_view_release(iview);
    kfree(iview);
    vfs_node_put(inode);
    return rc;
#endif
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

static int aarch64_user_image_load_common(aarch64_elf_read_fn read_fn,
                                          void *read_ctx, uint64_t file_size,
                                          unsigned stack_pages,
                                          struct aarch64_user_image **out)
{
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!read_fn || !file_size || !stack_pages ||
        stack_pages > AARCH64_PRODUCT_STACK_PAGES)
        return -EINVAL;

    struct aarch64_elf_view *view = kmalloc(sizeof(*view));
    if (!view)
        return -ENOMEM;
    int rc = aarch64_elf_view_parse_stream(
        read_fn, read_ctx, file_size,
        true /* the production image has no TLS support yet */,
        true /* allow PT_INTERP for dynamic user images */,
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

    rc = map_elf_segments(image->mm, read_fn, read_ctx, view, bias, true);
    if (rc)
        goto fail;

    if (view->has_interp) {
        rc = aarch64_user_image_load_interp(image, view->interp_path,
                                            bias, bias + view->heap_base);
        if (rc)
            goto fail;
        if (view->has_relro && view->relro_memsz > 0) {
            uint64_t rs = (bias + view->relro_vaddr) &
                          ~(uint64_t)(PAGE_4K_SIZE - 1);
            uint64_t re = (bias + view->relro_vaddr + view->relro_memsz) &
                          ~(uint64_t)(PAGE_4K_SIZE - 1);
            if (re > rs) {
                image->mm->relro_start = rs;
                image->mm->relro_end   = re;
            }
        }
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
    struct a64_mem_load_src src = {
        .bytes = (const unsigned char *)bytes,
        .size = size,
    };
    return aarch64_user_image_load_common(a64_mem_read, &src, size,
                                          stack_pages, out);
}

#ifndef OS01_HOST_TEST
int aarch64_user_image_load_node(struct vfs_node *node, unsigned stack_pages,
                                 struct aarch64_user_image **out)
{
    if (!out)
        return -EINVAL;
    *out = NULL;
    if (!stack_pages || stack_pages > AARCH64_PRODUCT_STACK_PAGES)
        return -EINVAL;
    if (!node || node->type != VFS_FILE || node->size == 0)
        return -ENOEXEC;
    return aarch64_user_image_load_common(a64_vfs_read, node, node->size,
                                          stack_pages, out);
}
#endif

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

/* Builds (or, with write == NULL, sizes) the initial frame through the
 * shared SysV builder (kernel/memory/user_stack_build.c).  AArch64 only
 * contributes the stack window, the headroom floor and its auxv pairs. */
static int stack_frame_build(uint64_t stack_base, const char *const *argv,
                             const char *const *envp, unsigned stack_pages,
                             const struct aarch64_user_image *image,
                             user_stack_write_fn write, void *ctx,
                             struct user_stack_frame *frame)
{
    const bool has_interp = image && image->has_interp;
    const uint64_t window = (uint64_t)stack_pages * PAGE_4K_SIZE;
    if (window <= AARCH64_USER_STACK_HEADROOM)
        return -E2BIG;

    uint8_t at_random[AARCH64_USER_AT_RANDOM_BYTES];
    __builtin_memset(at_random, 0, sizeof(at_random));
    if (write)
        get_random_bytes(at_random, sizeof(at_random));

    struct user_stack_auxv pairs[AARCH64_USER_INTERP_AUXV_PAIRS - 2];
    unsigned n = 0;
    pairs[n++] = (struct user_stack_auxv){ AT_PHDR, image ? image->phdr_addr : 0 };
    pairs[n++] = (struct user_stack_auxv){ AT_PHENT, sizeof(elf64_phdr_t) };
    pairs[n++] = (struct user_stack_auxv){ AT_PHNUM, image ? image->phnum : 0 };
    if (has_interp) {
        pairs[n++] = (struct user_stack_auxv){ AT_ENTRY, image->entry };
        pairs[n++] = (struct user_stack_auxv){ AT_BASE, image->interp_base };
    }
    pairs[n++] = (struct user_stack_auxv){ AT_PAGESZ, PAGE_4K_SIZE };

    struct user_stack_spec spec = {
        .top = stack_base + window,
        .floor = stack_base + AARCH64_USER_STACK_HEADROOM,
        .argv = argv, .envp = envp,
        .random = at_random,
        .auxv = pairs, .auxv_count = n,
        /* T1 handshake pad after AT_NULL for interpreted images. */
        .trailing_zero_words = has_interp ? AARCH64_USER_INTERP_PAD_WORDS : 0,
    };
    int rc = user_stack_build(&spec, write, ctx, frame);
    __builtin_memset(at_random, 0, sizeof(at_random));
    return rc;
}

int aarch64_user_image_check_stack_args(const char *const *argv,
                                        const char *const *envp,
                                        unsigned stack_pages)
{
    struct user_stack_frame frame;
    return stack_frame_build(AARCH64_USER_STACK_BASE, argv, envp,
                             stack_pages, NULL, NULL, NULL, &frame);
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

/* Bounded-writer adapter: every byte of the frame reaches the leaves
 * through user_stack_write(), so no kernel-side image of the stack
 * window exists and consecutive pages are never assumed adjacent. */
static int image_stack_write(void *ctx, uint64_t dst, const void *src,
                             size_t len)
{
    struct aarch64_user_image *image = ctx;
    uint64_t base = user_image_stack_base(image);
    return user_stack_write(base, user_image_stack_top(base, image->stack_pages),
                            dst, src, len, image_stack_lookup, image);
}

int aarch64_user_image_setup_stack(struct aarch64_user_image *image,
                                   const char *const *argv,
                                   const char *const *envp,
                                   unsigned stack_pages)
{
    if (!image || !image->mm || !image->stack_pages ||
        stack_pages != image->stack_pages)
        return -EINVAL;

    struct user_stack_frame frame;
    int rc = stack_frame_build(user_image_stack_base(image), argv, envp,
                               stack_pages, image, image_stack_write, image,
                               &frame);
    if (rc)
        return rc;

    /* The entry frame is published only after every write landed. */
    image->initial_sp = frame.sp;
    image->argc = (uint64_t)frame.argc;
    image->argv_ptr = frame.argv_ptr;
    image->envp_ptr = frame.envp_ptr;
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
