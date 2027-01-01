/* kernel/arch/aarch64/memory/user_vm_policy.c — AArch64 M4 anonymous-VM policy.
 *
 * This unit owns the semantic side of the first AArch64 user-VM
 * increment: VMA reservation (mmap/brk/mprotect/munmap), the sparse
 * resident-page chain, demand paging and the copy pre-instantiation
 * pass.  It never reads ESR, a page descriptor or the M3
 * AARCH64_PT_EPROT_NONE sentinel — the arch leaf adapter
 * (arch/aarch64/memory/user_vm.c) normalizes the three leaf states.
 *
 * Ownership rules (spec §地址布局和所有权 / §切离、修改和页权限):
 *   - the caller owns the mm, has detached its root from TTBR0 and
 *     unpublished it, holds no kernel lock and cannot be preempted by
 *     a scheduling point;
 *   - a resident record owns its PA, so every removal frees it once;
 *   - ELF and stack pages are never recorded here (the image manifest
 *     owns them);
 *   - an operation preflights the whole range and preallocates its
 *     split nodes before touching any leaf or VMA; a commit-time
 *     mismatch is an invariant failure, never a partial repair.
 *
 * The AArch64 build collects this TU through the arch memory wildcard
 * (kernel/Makefile ARCH_SOURCE_DIRS): the policy needs the AArch64
 * leaf adapter and has no x86 counterpart.
 */

#include <arch/mmu.h>           /* AARCH64_USER_MIN / AARCH64_USER_LIMIT */
#include <errno.h>
#include <fs/file.h>
#include <fs/tmpfs.h>                    /* files_get_file (mmap fd) */
#include <kernel.h>             /* container_of */
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif
#include <memory/memory.h>      /* Phy_To_Virt */
#include <memory/pmm.h>         /* alloc_4k_page / free_4k_page / PAGE_4K_* */
#include <memory/shared_backing.h>  /* inode MAP_SHARED object registry */
#include <memory/slab.h>        /* kmalloc / kfree */
#include <memory/user_resident.h>
#include <memory/user_vm_range.h>
#include <memory/user_vm_fault.h>
#include <memory/user_vm_cow.h>
#include <memory/user_vm_heap.h>
#include <arch/aarch64/user_elf.h>     /* aarch64_elf_clean_code_page / sync_icache */
#include <arch/aarch64/user_vm_leaf.h>    /* leaf adapter (arch_user_vm_*) */
#include <arch/aarch64/user_vm_policy.h>  /* this TU's policy API */
#include <arch/aarch64/user_vm_internal.h> /* shared fork internals */
#include <memory/vm_area.h>
#include <memory/vma.h>         /* vma_t, VMA_*, MAP_*, PROT_* */
#include <memory/vmm.h>         /* VM_*, arch_vmm_* */
#include <sched/task.h>
#include <memory/mm_rss.h>         /* mm_t */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <arch/aarch64/mmu.h>   /* AARCH64_USER_MIN/LIMIT */
#include <arch/aarch64/vmm_backend.h>

/* Fixed AArch64 layout (spec §地址布局和所有权). */
#define USER_VM_HEAP_LIMIT UINT64_C(0x203ff000)
#define USER_VM_MMAP_BASE  UINT64_C(0x40000000)
#define USER_VM_PROT_MASK  (VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC)
#define USER_VM_MAP_KNOWN  (MAP_SHARED | MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS)

/* ── Small helpers ──────────────────────────────────────────────── */

static uint64_t page_align_up(uint64_t x)
{
    return (x + (uint64_t)PAGE_4K_SIZE - 1) & ~((uint64_t)PAGE_4K_SIZE - 1);
}

/* fd-table access for the mmap entry: the production build reads the
 * syscall context's table; hosttests override this weak symbol with a
 * one-slot fake table (the mock environment keeps task_struct
 * incomplete). */
#ifdef OS01_HOST_TEST
files_t *user_vm_policy_files(void);    /* hosttests provide the fake */
#else
__attribute__((weak)) files_t *user_vm_policy_files(void)
{
    return current ? current->files : NULL;
}
#endif

/* mm->pgdir holds the root PA; the M3 entries take the direct-map
 * pointer. */
uint64_t *aarch64_user_vm_root_va(mm_t *mm)
{
    return (uint64_t *)Phy_To_Virt((uintptr_t)mm->pgdir);
}

/* A mmap-window VMA: anonymous-private, anonymous-shared or
 * file-backed (2026-11-19).  Heap and IO VMAs stay out — their VA
 * windows are outside the mmap region anyway, this is the defensive
 * shape check. */
static bool policy_vma_is_mmap(const vma_t *v)
{
    /* The eagerly committed stack VMA also carries VMA_ANON, but it
     * is never an mmap target: mmap/mprotect/munmap must leave it
     * alone. */
    if (v->vm_flags & (VMA_HEAP | VMA_IO | VMA_STACK))
        return false;
    if (v->vm_file != NULL)
        return true;                     /* file-backed mmap */
    return (v->vm_flags & VMA_ANON) != 0;
}

static vma_t *first_overlap(mm_t *mm, uint64_t start, uint64_t end)
{
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (v->vm_end <= start) continue;
        if (v->vm_start >= end) break;
        return v;
    }
    return NULL;
}

static bool range_free(mm_t *mm, uint64_t start, uint64_t end)
{
    return first_overlap(mm, start, end) == NULL;
}

/* ── VMA reference & page-table leaf ownership helpers ────────── */

void aarch64_user_vm_vma_get_refs(vma_t *v)
{
    if (!v)
        return;
    if (v->vm_file)
        vfs_node_get(v->vm_file);
    if (v->vm_shared_backing) {
        shared_backing_get(v->vm_shared_backing);
        if (v->vm_flags & VMA_SHARED_MAYWRITE)
            shared_backing_write_get(v->vm_shared_backing);
    }
}

void aarch64_user_vm_vma_put_refs(vma_t *v)
{
    if (!v)
        return;
    if (v->vm_shared_backing) {
        if (v->vm_flags & VMA_SHARED_MAYWRITE)
            shared_backing_write_put(v->vm_shared_backing);
        shared_backing_put(v->vm_shared_backing);
    }
    if (v->vm_file)
        vfs_node_put(v->vm_file);
}

void aarch64_user_vm_free_vmas(mm_t *mm)
{
    while (mm->vma_list.next != &mm->vma_list) {
        vma_t *v = container_of(mm->vma_list.next, vma_t, list);
        aarch64_user_vm_vma_put_refs(v);
        vm_area_unlink(v);
        kfree(v);
    }
}

static enum user_resident_owner classify_leaf_owner(const struct user_vm_leaf *leaf)
{
    if (!leaf || leaf->state == USER_VM_ABSENT)
        arch_user_vm_invariant("classify_leaf_owner: absent leaf");
    if (leaf->flags & VM_NOCACHE)
        return USER_RESIDENT_DEVICE;
    if (leaf->flags & VM_BACKING)
        return USER_RESIDENT_BACKING;
    if (leaf->flags & VM_SHARED_REF)
        return USER_RESIDENT_COW;
    return USER_RESIDENT_EXCLUSIVE;
}

static void leaf_release_removed(mm_t *mm, uint64_t va,
                                 const struct user_vm_leaf *leaf)
{
    enum user_resident_owner owner = classify_leaf_owner(leaf);
    struct user_resident_leaf snap = {
        .va    = va,
        .pa    = leaf->pa,
        .span  = USER_RESIDENT_SPAN_4K,
        .state = (leaf->state == USER_VM_STASHED)
                     ? USER_RESIDENT_STASHED : USER_RESIDENT_PRESENT,
        .owner = owner,
    };
    if (user_resident_validate(&snap) < 0)
        arch_user_vm_invariant("leaf_remove_and_release: invalid snapshot");
    if (user_resident_release(&snap, NULL) < 0)
        arch_user_vm_invariant("leaf_remove_and_release: release failed");
    if (owner != USER_RESIDENT_DEVICE &&
        !mm_rss_sub_checked(mm, PAGE_4K_SIZE))
        arch_user_vm_invariant("leaf_remove_and_release: rss underflow");
}

static void leaf_remove_and_release(mm_t *mm, uint64_t *root, uint64_t va)
{
    struct user_vm_leaf leaf;
    int rc = arch_user_vm_remove(root, va, &leaf);
    if (rc != 0 || leaf.state == USER_VM_ABSENT)
        arch_user_vm_invariant("leaf_remove_and_release: missing leaf");
    leaf_release_removed(mm, va, &leaf);
}

static void leaf_remove_and_release_batch(mm_t *mm,
                                          const struct aarch64_vmm_user_batch *batch,
                                          uint64_t va)
{
    struct user_vm_leaf leaf;
    int rc = arch_user_vm_remove_batch(batch, va, &leaf);
    if (rc != 0 || leaf.state == USER_VM_ABSENT)
        arch_user_vm_invariant("leaf_remove_and_release: missing leaf");
    leaf_release_removed(mm, va, &leaf);
}

struct remove_walk_ctx {
    mm_t                          *mm;
    struct aarch64_vmm_user_batch  batch;
    bool                           backing_only;
};

static int remove_leaf_walk_cb(uint64_t va, const struct user_vm_leaf *leaf,
                               void *raw_ctx)
{
    struct remove_walk_ctx *c = (struct remove_walk_ctx *)raw_ctx;
    if (c->backing_only && !(leaf->flags & VM_BACKING))
        return 0;
    leaf_remove_and_release_batch(c->mm, &c->batch, va);
    return 0;
}

static int stop_on_any_leaf_cb(uint64_t va, const struct user_vm_leaf *leaf,
                               void *ctx)
{
    (void)va;
    (void)leaf;
    (void)ctx;
    return 1;
}

static bool user_vm_root_has_any_leaf(uint64_t *root)
{
    return arch_user_vm_walk(root, AARCH64_USER_MIN, AARCH64_USER_LIMIT,
                             stop_on_any_leaf_cb, NULL) != 0;
}

#define COW_LEAF_FLAGS     ((uint32_t)(VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW))

/* ── COW privatization ─────────────────────────────────────────── */

/* Bring one shared resident page back to exclusive ownership.
 *
 * Preconditions (all checked here, nothing changes on failure): the
 * record is shared with logical write permission, and its leaf is
 * present at exactly r->pa with hardware RO/NX.
 *
 *   refs > 1 : allocate a private copy, copy the whole page, replace
 *              the leaf through the checked COW entry, drop the old
 *              reference (not the last one, so the PA stays alive for
 *              the other owner).
 *   refs == 1: upgrade the same PA to RW/NX and release the unique
 *              reference; the PA becomes exclusively ours and is not
 *              freed.
 *
 * Returns 0, -ENOMEM when the private copy cannot be allocated, or
 * -EFAULT for a state that is not a legal COW target.  The caller
 * must hold the detached root. */
static int cow_private_page(mm_t *mm, uint64_t *root, uint64_t va,
                            const struct user_vm_leaf *leaf)
{
    (void)mm;
    if (!leaf || leaf->state != USER_VM_PRESENT ||
        leaf->flags != COW_LEAF_FLAGS)
        return -EFAULT;

    struct user_resident_leaf old_leaf = {
        .va = va,
        .pa = leaf->pa,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_COW,
    };
    struct user_vm_cow staged;
    int crc = user_vm_cow_prepare(&old_leaf, &staged);
    if (crc == -EINVAL)
        arch_user_vm_invariant("shared leaf without a reference");
    if (crc != 0)
        return crc;

    if (staged.new_pa == 0) {
        uint64_t old_pa = 0;
        uint32_t old_vm = 0;
        int rc = arch_vmm_update_4k(root, leaf->pa, va,
                                    VM_USER_RW | VM_NO_EXEC,
                                    &old_pa, &old_vm);
        if (rc != 0 || old_pa != leaf->pa || old_vm != COW_LEAF_FLAGS)
            arch_user_vm_invariant("cow upgrade mismatch");

        if (user_vm_cow_finish(&staged) < 0)
            arch_user_vm_invariant("cow unique release mismatch");
        return 0;
    }

    uint64_t old_pa = leaf->pa;
    uint64_t new_pa = staged.new_pa;
    int rc = arch_user_vm_replace_cow(root, va, old_pa, new_pa);
    if (rc != 0) {
        user_vm_cow_cancel(&staged);
        return (rc == -ENOMEM) ? -ENOMEM : -EFAULT;
    }

#ifdef AARCH64_USER_RUNTIME_TEST
    aarch64_user_runtime_test_cow_barrier(va, old_pa);
#endif

#ifdef AARCH64_USER_RUNTIME_TEST
    bool last_freed = false;
    if (user_vm_cow_finish_ex(&staged, &last_freed) < 0)
        arch_user_vm_invariant("cow copy release mismatch");
    if (last_freed)
        aarch64_user_runtime_test_cow_last_free(old_pa);
#else
    if (user_vm_cow_finish(&staged) < 0)
        arch_user_vm_invariant("cow copy release mismatch");
#endif
    return 0;
}

int user_vm_cow_fault(mm_t *mm, uint64_t far)
{
    if (!mm)
        return -EFAULT;

    uint64_t va = far & ~((uint64_t)PAGE_4K_SIZE - 1);
    if (va < AARCH64_USER_MIN || va >= AARCH64_USER_LIMIT)
        return -EFAULT;

    uint64_t *root = aarch64_user_vm_root_va(mm);
    struct user_vm_leaf leaf;
    if (arch_user_vm_query(root, va, &leaf) != 0 ||
        leaf.state != USER_VM_PRESENT)
        return -EFAULT;

    if ((leaf.flags & VM_BACKING) != 0) {
        vma_t *v = vm_area_lookup(mm, va);
        uint64_t idx = 0;
        if (!v || !v->vm_shared_backing || !(v->vm_flags & VMA_PROT_WRITE) ||
            user_vm_vma_index(v, va, &idx) != 0)
            return -EFAULT;
        if (arch_vmm_update_4k(root, leaf.pa, va,
                               VM_USER_RW | VM_NO_EXEC | VM_BACKING,
                               NULL, NULL) != 0)
            return -EFAULT;
        (void)shared_backing_confirm_page(v->vm_shared_backing, idx,
                                          leaf.pa, true);
        return 0;
    }

    return cow_private_page(mm, root, va, &leaf);
}

/* ── Permission translation ────────────────────────────────────── */

static int prot_to_vma_flags(uint64_t prot, uint64_t *out)
{
    *out = 0;
    if (prot & ~(uint64_t)(PROT_READ | PROT_WRITE | PROT_EXEC))
        return -EINVAL;

    switch (prot) {
    case PROT_NONE:
        return 0;
    case PROT_READ:
        *out = VMA_PROT_READ;
        return 0;
    case PROT_READ | PROT_WRITE:
        *out = VMA_PROT_READ | VMA_PROT_WRITE;
        return 0;
    case PROT_READ | PROT_EXEC:
        *out = VMA_PROT_READ | VMA_PROT_EXEC;
        return 0;
    default:
        /* Write-only is impossible on AArch64; W+X is always refused. */
        return -EINVAL;
    }
}

/* VM_* word for a newly allocated present leaf (W+X is refused by
 * prot_to_vma_flags, so an executable VMA is always RO/X). */
static uint32_t present_vm(uint64_t vma_flags)
{
    if (vma_flags & VMA_PROT_WRITE)
        return VM_USER_RW | VM_NO_EXEC;
    if (vma_flags & VMA_PROT_EXEC)
        return VM_USER_RO;
    return VM_USER_RO | VM_NO_EXEC;
}

/* VM_* word a mprotect request installs on a resident leaf. */
static uint32_t target_vm(uint64_t prot)
{
    if (prot == PROT_NONE)
        return VM_PROTNONE;
    if (prot & PROT_WRITE)
        return VM_USER_RW | VM_NO_EXEC;
    if (prot & PROT_EXEC)
        return VM_USER_RO;
    return VM_USER_RO | VM_NO_EXEC;
}

static bool leaf_readable(uint32_t vm)
{
    return (vm & (VM_PRESENT | VM_PROTNONE)) == VM_PRESENT;
}

static bool leaf_writable(uint32_t vm)
{
    return (vm & (VM_PRESENT | VM_PROTNONE)) == VM_PRESENT &&
           (vm & VM_WRITE) != 0;
}

/* An absent page may be instantiated only when a heap or anonymous
 * mmap VMA covers it with the requested permission.  ELF/stack pages
 * are never absent-authorized here — they exist as manifested leaves
 * or they are not accessible. */
static int authorize_absent_ex(mm_t *mm, uint64_t va, bool write, bool exec,
                               uint32_t *map_vm_out)
{
    vma_t *v = vm_area_lookup(mm, va);
    if (!v)
        return -EFAULT;

    bool heap = (v->vm_flags & VMA_HEAP) != 0;
    bool anon_mmap = policy_vma_is_mmap(v) && va >= USER_VM_MMAP_BASE;
    if (!heap && !anon_mmap)
        return -EFAULT;
    if (heap && va >= USER_VM_HEAP_LIMIT)
        return -EFAULT;

    uint64_t need = exec ? (VMA_PROT_READ | VMA_PROT_EXEC)
                         : (write ? VMA_PROT_WRITE : VMA_PROT_READ);
    if ((v->vm_flags & need) != need)
        return -EFAULT;

    if (map_vm_out)
        *map_vm_out = present_vm(v->vm_flags);
    return 0;
}

static int authorize_absent(mm_t *mm, uint64_t va, bool write,
                            uint32_t *map_vm_out)
{
    return authorize_absent_ex(mm, va, write, false, map_vm_out);
}

/* ── VMA split ─────────────────────────────────────────────────── */

/* ── init / destroy ────────────────────────────────────────────── */

int user_vm_init_heap(mm_t *mm, uint64_t heap_base)
{
    if (!mm)
        return -EINVAL;
    /* The mm must be a fresh, unpublished anonymous address space. */
    if (mm->start_brk != 0 || mm->end_brk != 0 ||
        mm_rss_bytes(mm) != 0 || !list_is_empty(&mm->vma_list))
        return -EINVAL;
    if (mm->pgdir != 0 &&
        user_vm_root_has_any_leaf(aarch64_user_vm_root_va(mm)))
        return -EINVAL;

    uint64_t base = page_align_up(heap_base);
    if (base < AARCH64_USER_MIN || base > USER_VM_HEAP_LIMIT)
        return -EINVAL;

    vma_t *hv = kmalloc(sizeof(*hv));
    if (!hv)
        return -ENOMEM;

    list_init(&hv->list);
    hv->vm_start     = base;
    hv->vm_end       = base;            /* zero-length until brk grows */
    hv->vm_flags     = VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON | VMA_HEAP;
    hv->vm_pgoff     = 0;
    hv->vm_file      = NULL;
    hv->vm_shared_backing = NULL;

    mm->start_brk = base;
    mm->end_brk   = base;
    return vm_area_insert_sorted(mm, hv);
}

/* The only permission words an image leaf may carry: RO/X, RO/NX,
 * RW/NX.  W+X is rejected by the ELF segment validator before this
 * entry is reached. */
static bool image_perm_legal(uint32_t flags)
{
    return flags == VM_USER_RO ||
           flags == (VM_USER_RO | VM_NO_EXEC) ||
           flags == (VM_USER_RW | VM_NO_EXEC);
}

int user_vm_map_io_page(mm_t *mm, uint64_t va, uint64_t pa,
                        uint32_t vm_flags)
{
    if (!mm)
        return -EINVAL;
    if (va < USER_VM_MMAP_BASE || va >= AARCH64_USER_LIMIT ||
        (va & ((uint64_t)PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;
    if (!pa || (pa & ((uint64_t)PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;

    return arch_vmm_map_user_io_4k(aarch64_user_vm_root_va(mm), pa, va,
                                   vm_flags);
}

int user_vm_map_image_page(mm_t *mm, uint64_t va, uint64_t pa,
                           uint32_t flags,
                           enum user_vm_page_source source)
{
    if (!mm)
        return -EINVAL;
    if (va < AARCH64_USER_MIN || va >= AARCH64_USER_LIMIT ||
        (va & ((uint64_t)PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;
    if (!pa || (pa & ((uint64_t)PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;
    if (!image_perm_legal(flags))
        return -EINVAL;
    if (source != USER_VM_PAGE_ELF && source != USER_VM_PAGE_STACK)
        return -EINVAL;

    int rc = arch_vmm_map_4k_new(aarch64_user_vm_root_va(mm), pa, va, flags);
    if (rc)
        return rc;

    mm_rss_add(mm, PAGE_4K_SIZE);
    return 0;
}

bool user_vm_has_metadata(const mm_t *mm)
{
    if (!mm)
        return false;
    return mm->vma_list.next != &mm->vma_list || mm_rss_bytes(mm) != 0;
}

void user_vm_destroy(mm_t *mm)
{
    if (!mm)
        return;

    uint64_t *root = aarch64_user_vm_root_va(mm);
    struct remove_walk_ctx rctx = {
        .mm = mm,
        .backing_only = false,
    };
    if (arch_vmm_user_batch_begin(root, true, &rctx.batch) != 0)
        arch_user_vm_invariant("user_vm_destroy: batch begin failed");
    if (arch_user_vm_walk(root, AARCH64_USER_MIN, AARCH64_USER_LIMIT,
                          remove_leaf_walk_cb, &rctx) != 0)
        arch_user_vm_invariant("user_vm_destroy: walk failed");
    if (mm_rss_bytes(mm) != 0)
        arch_user_vm_invariant("user_vm_destroy: non-zero rss");

    aarch64_user_vm_free_vmas(mm);

    mm->start_brk = 0;
    mm->end_brk   = 0;
}

/* ── brk ───────────────────────────────────────────────────────── */

struct a64_heap_ctx {
    mm_t *mm;
    uint64_t *root;
};

static int a64_heap_query_tail(void *ctxp, uint64_t tail_va,
                               struct user_resident_leaf *leaf_out,
                               bool *present_out)
{
    struct a64_heap_ctx *ctx = (struct a64_heap_ctx *)ctxp;
    struct user_vm_leaf leaf;
    if (arch_user_vm_query(ctx->root, tail_va, &leaf) != 0)
        return -EFAULT;
    if (leaf.state == USER_VM_ABSENT) {
        *present_out = false;
        return 0;
    }
    if (leaf.state != USER_VM_PRESENT)
        return -EFAULT;
    *present_out = true;
    *leaf_out = (struct user_resident_leaf){
        .va = tail_va,
        .pa = leaf.pa,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT,
        .owner = classify_leaf_owner(&leaf),
    };
    return 0;
}

static int a64_heap_install_tail_cow(void *ctxp, uint64_t tail_va,
                                     const struct user_vm_cow *staged)
{
    struct a64_heap_ctx *ctx = (struct a64_heap_ctx *)ctxp;
    struct user_vm_leaf leaf;
    if (arch_user_vm_query(ctx->root, tail_va, &leaf) != 0 ||
        leaf.state != USER_VM_PRESENT || leaf.flags != COW_LEAF_FLAGS)
        return -EFAULT;

    if (staged->new_pa == 0) {
        uint64_t old_pa = 0;
        uint32_t old_vm = 0;
        int rc = arch_vmm_update_4k(ctx->root, leaf.pa, tail_va,
                                    VM_USER_RW | VM_NO_EXEC,
                                    &old_pa, &old_vm);
        if (rc != 0 || old_pa != leaf.pa || old_vm != COW_LEAF_FLAGS)
            arch_user_vm_invariant("brk cow upgrade mismatch");
    } else {
        int rc = arch_user_vm_replace_cow(ctx->root, tail_va,
                                          staged->old.pa, staged->new_pa);
        if (rc != 0)
            return (rc == -ENOMEM) ? -ENOMEM : -EFAULT;
    }
    return 0;
}

static void a64_heap_zero_tail_bytes(void *ctxp, uint64_t tail_va,
                                     uint64_t keep_bytes)
{
    struct a64_heap_ctx *ctx = (struct a64_heap_ctx *)ctxp;
    struct user_vm_leaf leaf;
    if (arch_user_vm_query(ctx->root, tail_va, &leaf) != 0 ||
        leaf.state != USER_VM_PRESENT)
        return;
    memset((unsigned char *)Phy_To_Virt(leaf.pa) + keep_bytes, 0,
           (size_t)((uint64_t)PAGE_4K_SIZE - keep_bytes));
}

static void a64_heap_withdraw_suffix(void *ctxp, uint64_t drop_start,
                                     uint64_t drop_end)
{
    struct a64_heap_ctx *ctx = (struct a64_heap_ctx *)ctxp;
    struct remove_walk_ctx rctx = {
        .mm = ctx->mm,
        .backing_only = false,
    };
    if (arch_vmm_user_batch_begin(ctx->root, true, &rctx.batch) != 0)
        arch_user_vm_invariant("brk withdraw batch begin failed");
    if (arch_user_vm_walk(ctx->root, drop_start, drop_end,
                          remove_leaf_walk_cb, &rctx) != 0)
        arch_user_vm_invariant("brk withdraw walk failed");
}

static void a64_heap_invariant_fail(void *ctxp, const char *reason)
{
    (void)ctxp;
    arch_user_vm_invariant(reason);
}

static bool a64_heap_range_occupied(void *ctxp, uint64_t start_va,
                                    uint64_t end_va)
{
    struct a64_heap_ctx *ctx = (struct a64_heap_ctx *)ctxp;
    if (!ctx || start_va >= end_va)
        return false;
    return arch_user_vm_walk(ctx->root, start_va, end_va,
                             stop_on_any_leaf_cb, NULL) != 0;
}

static const struct user_vm_heap_ops a64_heap_ops = {
    .mode = USER_VM_DEMAND,
    .heap_limit = USER_VM_HEAP_LIMIT,
    .vma_end_page_aligned = true,
    .range_occupied = a64_heap_range_occupied,
    .query_tail = a64_heap_query_tail,
    .install_tail_cow = a64_heap_install_tail_cow,
    .zero_tail_bytes = a64_heap_zero_tail_bytes,
    .withdraw_suffix = a64_heap_withdraw_suffix,
    .invariant_fail = a64_heap_invariant_fail,
};

int64_t user_vm_brk(mm_t *mm, uint64_t addr)
{
    if (!mm || mm->start_brk == 0)
        return -ENOMEM;

    uint64_t res = 0;
    struct a64_heap_ctx ctx = {
        .mm = mm,
        .root = aarch64_user_vm_root_va(mm),
    };
    int rc = user_vm_heap_resize(mm, addr, &res, &a64_heap_ops, &ctx);
    if (rc != 0)
        return rc;
    return (int64_t)res;
}

/* ── Shared VMA range edit callbacks ───────────────────────────── */

struct a64_vm_edit_ctx {
    mm_t *mm;
    uint64_t *root;
    uint64_t prot;
};

static int a64_edit_check_vma(void *ctxp, enum user_vm_edit_kind kind,
                              const vma_t *vma, uint64_t prot)
{
    (void)ctxp;
    if (kind == USER_VM_REPLACE) {
        if (!policy_vma_is_mmap(vma))
            return -EINVAL;
        return 0;
    }
    if (kind == USER_VM_PROTECT) {
        if (!policy_vma_is_mmap(vma))
            return -ENOMEM;
        if ((prot & VMA_PROT_WRITE) && (vma->vm_flags & VMA_SHARED) &&
            vma->vm_shared_backing) {
            if (!(vma->vm_flags & VMA_SHARED_MAYWRITE))
                return -EACCES;
            uint32_t seals = 0;
            if (vma->vm_file &&
                tmpfs_memfd_get_seals(vma->vm_file, &seals) == 0 &&
                (seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)))
                return -EACCES;
        }
        return 0;
    }
    return 0;
}

static bool a64_edit_advance_split_offset(void *ctxp, const vma_t *vma)
{
    (void)ctxp;
    return vma->vm_file != NULL || vma->vm_shared_backing != NULL;
}

static void a64_edit_withdraw(void *ctxp, const vma_t *old,
                              uint64_t lo, uint64_t hi)
{
    (void)old;
    struct a64_vm_edit_ctx *ctx = (struct a64_vm_edit_ctx *)ctxp;
    struct remove_walk_ctx rctx = {
        .mm = ctx->mm,
        .backing_only = false,
    };
    if (arch_vmm_user_batch_begin(ctx->root, true, &rctx.batch) != 0)
        arch_user_vm_invariant("edit withdraw batch begin failed");
    if (arch_user_vm_walk(ctx->root, lo, hi,
                          remove_leaf_walk_cb, &rctx) != 0)
        arch_user_vm_invariant("edit withdraw walk failed");
}

static void a64_edit_removed(void *ctxp, enum user_vm_edit_kind kind,
                             const vma_t *old, uint64_t lo, uint64_t hi)
{
    (void)ctxp;
    if (kind == USER_VM_REMOVE && old->vm_shared_backing &&
        (old->vm_flags & VMA_SHARED_MAYWRITE) && old->vm_file) {
        uint64_t idx_lo = 0, idx_hi = 0;
        if (user_vm_vma_index(old, lo, &idx_lo) == 0 &&
            user_vm_vma_index(old, hi, &idx_hi) == 0 &&
            idx_lo < idx_hi) {
            shared_backing_writeback_range(old->vm_shared_backing,
                                           idx_lo, idx_hi);
        }
    }
}

struct a64_protect_walk_ctx {
    mm_t                          *mm;
    struct aarch64_vmm_user_batch  batch;
    uint64_t                       prot;
    uint32_t                       logical;
    bool                           need_icache_sync;
};

static int a64_protect_leaf_cb(uint64_t va, const struct user_vm_leaf *leaf,
                               void *raw_ctx)
{
    struct a64_protect_walk_ctx *p = (struct a64_protect_walk_ctx *)raw_ctx;
    if ((leaf->flags & VM_NOCACHE) != 0)
        arch_user_vm_invariant("mprotect on IO leaf");

    uint32_t hw;
    if ((leaf->flags & VM_BACKING) != 0) {
        hw = (p->prot == PROT_NONE) ? (VM_PROTNONE | VM_BACKING)
                                    : (p->logical | VM_BACKING);
    } else if ((leaf->flags & VM_SHARED_REF) != 0) {
        if (p->prot == PROT_NONE)
            hw = VM_PROTNONE | VM_SHARED_REF;
        else if ((p->prot & PROT_WRITE) != 0)
            hw = COW_LEAF_FLAGS;
        else
            hw = p->logical | VM_SHARED_REF;
    } else {
        hw = p->logical;
    }

    uint32_t old_vm = 0;
    if (arch_vmm_user_batch_update_4k(&p->batch, leaf->pa, va, hw, NULL, &old_vm) != 0)
        arch_user_vm_invariant("mprotect leaf update failed");

    if (!(hw & VM_NO_EXEC) && !(hw & VM_PROTNONE) &&
        ((old_vm & VM_NO_EXEC) || (old_vm & VM_PROTNONE))) {
        aarch64_elf_clean_code_page(
            (const unsigned char *)Phy_To_Virt(leaf->pa));
        p->need_icache_sync = true;
    }

    if ((leaf->flags & VM_BACKING) != 0 && (p->logical & VM_WRITE) != 0) {
        vma_t *v = vm_area_lookup(p->mm, va);
        uint64_t idx = 0;
        if (v && v->vm_shared_backing &&
            user_vm_vma_index(v, va, &idx) == 0) {
            (void)shared_backing_confirm_page(v->vm_shared_backing, idx,
                                              leaf->pa, true);
        }
    }
    return 0;
}

static void a64_edit_protect(void *ctxp, uint64_t start, uint64_t end,
                             uint64_t new_flags)
{
    (void)new_flags;
    struct a64_vm_edit_ctx *ctx = (struct a64_vm_edit_ctx *)ctxp;
    struct a64_protect_walk_ctx pctx = {
        .mm = ctx->mm,
        .prot = ctx->prot,
        .logical = target_vm(ctx->prot),
        .need_icache_sync = false,
    };
    if (arch_vmm_user_batch_begin(ctx->root, true, &pctx.batch) != 0)
        arch_user_vm_invariant("mprotect batch begin failed");
    if (arch_user_vm_walk(ctx->root, start, end,
                          a64_protect_leaf_cb, &pctx) != 0)
        arch_user_vm_invariant("mprotect walk failed");
    if (pctx.need_icache_sync)
        aarch64_elf_sync_icache();
}

static const struct user_vm_edit_ops a64_vm_edit_ops = {
    .check_range = NULL,
    .check_vma = a64_edit_check_vma,
    .advance_split_offset = a64_edit_advance_split_offset,
    .withdraw = a64_edit_withdraw,
    .protect = a64_edit_protect,
    .removed = a64_edit_removed,
};

/* ── mmap ──────────────────────────────────────────────────────── */

/* Release the mmap entry's transient references (node + object):
 * the VMA never took ownership. */
static void mmap_release_transient(vfs_node_t *file_node,
                                   struct shared_backing *backing,
                                   bool maywrite)
{
    if (backing) {
        if (maywrite)
            shared_backing_write_put(backing);
        shared_backing_put(backing);
    }
    if (file_node)
        vfs_node_put(file_node);
}

int user_vm_dev_mmap_commit(mm_t *mm, uint64_t hint, uint64_t alen,
                            uint64_t vma_flags, uint64_t phys_base,
                            uint64_t *out_addr)
{
    if (!mm || !out_addr || alen == 0 || (alen & ((uint64_t)PAGE_4K_SIZE - 1)))
        return -EINVAL;
    if (!phys_base || (phys_base & ((uint64_t)PAGE_4K_SIZE - 1)))
        return -EINVAL;
    if (alen > AARCH64_USER_LIMIT - USER_VM_MMAP_BASE)
        return -ENOMEM;

    uint64_t cand = 0;
    if (hint != 0) {
        if ((hint & ((uint64_t)PAGE_4K_SIZE - 1)) ||
            hint < USER_VM_MMAP_BASE || hint >= AARCH64_USER_LIMIT ||
            alen > AARCH64_USER_LIMIT - hint)
            return -EINVAL;
        if (range_free(mm, hint, hint + alen))
            cand = hint;
    }
    if (cand == 0) {
        uint64_t cursor = (mm->mmap_base >= USER_VM_MMAP_BASE &&
                           mm->mmap_base < AARCH64_USER_LIMIT)
                          ? PAGE_4K_ALIGN(mm->mmap_base)
                          : USER_VM_MMAP_BASE;
        for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
            vma_t *v = container_of(p, vma_t, list);
            if (v->vm_end <= cursor)
                continue;
            if (v->vm_start >= cursor && v->vm_start - cursor >= alen)
                break;
            if (v->vm_end > cursor)
                cursor = v->vm_end;
        }
        if (cursor >= AARCH64_USER_LIMIT || alen > AARCH64_USER_LIMIT - cursor)
            return -ENOMEM;
        cand = cursor;
    }

    uint32_t dev_vm = (vma_flags & VMA_PROT_WRITE)
                          ? (VM_USER_RW | VM_NO_EXEC)
                          : (VM_USER_RO | VM_NO_EXEC);

    vma_t *dv = kmalloc(sizeof(*dv));
    if (!dv)
        return -ENOMEM;
    list_init(&dv->list);
    dv->vm_start = cand;
    dv->vm_end = cand + alen;
    dv->vm_flags = vma_flags | VMA_SHARED | VMA_IO;
    dv->vm_pgoff = 0;
    dv->vm_file = NULL;
    dv->vm_shared_backing = NULL;

    for (uint64_t p = 0; p < alen; p += PAGE_4K_SIZE) {
        int rc2 = user_vm_map_io_page(mm, cand + p, phys_base + p, dev_vm);
        if (rc2 != 0) {
            uint64_t *root = aarch64_user_vm_root_va(mm);
            for (uint64_t q = 0; q < p; q += PAGE_4K_SIZE)
                (void)arch_vmm_unmap_4k(root, cand + q, NULL, NULL);
            kfree(dv);
            return rc2;
        }
    }
    vm_area_insert_sorted(mm, dv);
    *out_addr = cand;
    return 0;
}

int64_t user_vm_mmap(mm_t *mm, const uint64_t args[6])
{
    if (!mm || !args)
        return -EINVAL;

    uint64_t hint  = args[0];
    uint64_t len   = args[1];
    uint64_t prot  = args[2];
    uint64_t flags = args[3];
    uint64_t fd    = args[4];
    uint64_t off   = args[5];

    /* Flag syntax first: unknown bits and the private/shared pair.
     * EXACTLY ONE of the pair is legal syntax; shared-alone is a
     * syntactically valid request for an unsupported mapping (below),
     * while both-set or neither-set is a syntax error. */
    if (flags & ~(uint64_t)USER_VM_MAP_KNOWN)
        return -EINVAL;
    uint64_t map_type = flags & (MAP_SHARED | MAP_PRIVATE);
    if (map_type != MAP_PRIVATE && map_type != MAP_SHARED)
        return -EINVAL;

    uint64_t vma_flags = 0;
    int rc = prot_to_vma_flags(prot, &vma_flags);
    if (rc)
        return rc;

    /* File/anonymous shared mappings (inode MAP_SHARED) rendezvous on
     * an architecture-neutral shared object keyed by the mount
     * instance and inode; anonymous shared regions create a fresh
     * zero-filled object that fork inherits.  File MAP_PRIVATE keeps
     * the 2026-11-19 demand-fill path. */
    bool fixed = (flags & MAP_FIXED) != 0;
    bool file_backed = (flags & MAP_ANONYMOUS) == 0;
    bool shared_map = (map_type == MAP_SHARED);

    /* fd/off: an anonymous mapping requires fd=-1/off=0; a file
     * mapping resolves the fd through the caller's fd table (the
     * syscall context owns the detached root for the whole entry, so
     * the table is stable).  At most ONE temporary fd reference is
     * taken for the whole entry — device probing and file admission
     * share it — and every exit below releases it.  The VMA holds its
     * own node reference for its whole life (fork dups it,
     * munmap/split/destroy drop it). */
    file_t *f = NULL;
    if (fd != UINT64_MAX && fd < NOFILE)
        f = files_get_file(user_vm_policy_files(), (int)fd);

#define MMAP_RETURN(value)                                              \
    do {                                                                \
        int64_t __mrc = (value);                                        \
        files_put_file(f);                                              \
        return __mrc;                                                   \
    } while (0)

    vfs_node_t *file_node = NULL;
    bool device_map = false;
    if (f && f->type == FD_DEV && f->node && f->node->name &&
        strcmp(f->node->name, "mem") == 0)
        device_map = true;              /* /dev/mem: offset = phys base */

    if (len == 0)
        MMAP_RETURN(-EINVAL);
    uint64_t alen = page_align_up(len);
    if (alen < len)                                   /* overflow */
        MMAP_RETURN(-EINVAL);
    if (alen > AARCH64_USER_LIMIT - USER_VM_MMAP_BASE)
        MMAP_RETURN(-ENOMEM);
    if (device_map) {
        /* Device mmap (M4-remaining): /dev/mem maps physical pages
         * from the DTB device window with the VM_DEVICE attribute.
         * MAP_SHARED semantics only (device memory is inherently
         * shared), eager leaves, no demand paging, no COW, and the
         * teardown never frees the PA.  v1 maps only into a FREE
         * range — an occupied range is refused whole (final review
         * 2026-11-19: a silent overlapping insert would corrupt the
         * lookup/split/munmap invariants); replace-style device
         * remapping waits for a real user. */
        if (map_type != MAP_SHARED)
            MMAP_RETURN(-EINVAL);
        if (hint == 0 || (hint & ((uint64_t)PAGE_4K_SIZE - 1)) ||
            hint < USER_VM_MMAP_BASE || hint >= AARCH64_USER_LIMIT ||
            alen > AARCH64_USER_LIMIT - hint)
            MMAP_RETURN(-EINVAL);
        if (off & ((uint64_t)PAGE_4K_SIZE - 1))
            MMAP_RETURN(-EINVAL);
        if (!range_free(mm, hint, hint + alen))
            MMAP_RETURN(-EINVAL);

        uint32_t dev_vm = (vma_flags & VMA_PROT_WRITE)
                              ? (VM_USER_RW | VM_NO_EXEC)
                              : (VM_USER_RO | VM_NO_EXEC);

        vma_t *dv = kmalloc(sizeof(*dv));
        if (!dv)
            MMAP_RETURN(-ENOMEM);
        list_init(&dv->list);
        dv->vm_start     = hint;
        dv->vm_end       = hint + alen;
        dv->vm_flags     = vma_flags | VMA_IO;
        dv->vm_pgoff     = 0;
        dv->vm_file      = NULL;
        dv->vm_shared_backing = NULL;

        for (uint64_t p = 0; p < alen; p += PAGE_4K_SIZE) {
            int rc2 = user_vm_map_io_page(mm, hint + p, off + p, dev_vm);
            if (rc2 != 0) {
                /* Rollback: unmap device leaves mapped so far (no PA free). */
                uint64_t *root = aarch64_user_vm_root_va(mm);
                for (uint64_t q = 0; q < p; q += PAGE_4K_SIZE)
                    (void)arch_vmm_unmap_4k(root, hint + q, NULL, NULL);
                kfree(dv);
                MMAP_RETURN(rc2);
            }
        }
        vm_area_insert_sorted(mm, dv);
        MMAP_RETURN((int64_t)hint);
    }

    /* ── fd disposition ───────────────────────────────────────────────
     * Anonymous fd/offset rules, then file admission.  The VMA keeps
     * one node reference; a shared mapping additionally keeps one
     * object reference.  Both are acquired HERE — before any MAP_FIXED
     * old-leaf removal — so a fixed replace that overlaps the same
     * object can never drop its cached pages. */
    if (!device_map && !file_backed) {
        if (fd != UINT64_MAX || off != 0)
            MMAP_RETURN(-EINVAL);
    } else if (!device_map) {
        if (fd == UINT64_MAX || fd >= NOFILE)
            MMAP_RETURN(-EINVAL);
        if (!f || f->type != FD_VFS || !f->node)
            MMAP_RETURN(-EBADF);
        file_node = vfs_node_get(f->node);
        if (!file_node)
            MMAP_RETURN(-ENOMEM);
    }

    struct shared_backing *backing = NULL;
    bool maywrite = false;
    if (shared_map && !device_map) {
        uint64_t cap_flags = vma_flags;
        int orc = user_vm_open_backing(
            file_backed ? f->node : NULL,
            file_backed ? (uint32_t)f->flags : 0,
            off, alen, &cap_flags, &backing);
        if (orc != 0) {
            mmap_release_transient(file_node, backing, maywrite);
            MMAP_RETURN(orc);
        }
        maywrite = (cap_flags & VMA_SHARED_MAYWRITE) != 0;
    }

    uint64_t cand = 0;

    if (hint != 0) {
        if ((hint & ((uint64_t)PAGE_4K_SIZE - 1)) ||
            hint < USER_VM_MMAP_BASE || hint >= AARCH64_USER_LIMIT ||
            alen > AARCH64_USER_LIMIT - hint) {
        mmap_release_transient(file_node, backing, maywrite);
            MMAP_RETURN(-EINVAL);
        }
        if (fixed) {
            /* MAP_FIXED takes the hint as-is; overlapping mmap-window
             * VMAs are replaced below (the window check already
             * excludes the ELF / stack / heap VMAs, which all live
             * below USER_VM_MMAP_BASE). */
            cand = hint;
        } else if (range_free(mm, hint, hint + alen)) {
            cand = hint;
        }
        /* A valid but occupied hint falls back to the base first-fit. */
    }

    if (cand == 0 && fixed) {
        mmap_release_transient(file_node, backing, maywrite);
        MMAP_RETURN(-EINVAL);      /* MAP_FIXED without a usable hint */
    }

    if (cand == 0) {
        uint64_t cursor = (mm->mmap_base >= USER_VM_MMAP_BASE &&
                           mm->mmap_base < AARCH64_USER_LIMIT)
                          ? PAGE_4K_ALIGN(mm->mmap_base)
                          : USER_VM_MMAP_BASE;
        for (list_t *p = mm->vma_list.next; p != &mm->vma_list;
             p = p->next) {
            vma_t *v = container_of(p, vma_t, list);
            if (v->vm_end <= cursor)
                continue;
            if (v->vm_start >= cursor &&
                v->vm_start - cursor >= alen)
                break;
            if (v->vm_end > cursor)
                cursor = v->vm_end;
        }
        if (cursor >= AARCH64_USER_LIMIT ||
            alen > AARCH64_USER_LIMIT - cursor) {
        mmap_release_transient(file_node, backing, maywrite);
            MMAP_RETURN(-ENOMEM);
        }
        cand = cursor;
    }

    if (!fixed) {
        vma_t *v = kmalloc(sizeof(*v));
        if (!v) {
            mmap_release_transient(file_node, backing, maywrite);
            MMAP_RETURN(-ENOMEM);
        }
        list_init(&v->list);
        v->vm_start     = cand;
        v->vm_end       = cand + alen;
        v->vm_flags     = vma_flags |
                          (file_backed ? 0 : VMA_ANON) |
                          (shared_map ? VMA_SHARED : 0) |
                          (shared_map && maywrite ? VMA_SHARED_MAYWRITE : 0);
        v->vm_pgoff     = file_backed ? (off >> PAGE_4K_SHIFT) : 0;
        v->vm_file      = file_node;            /* the VMA owns the reference */
        v->vm_shared_backing = backing;         /* and the object reference */
        vm_area_insert_sorted(mm, v);
        MMAP_RETURN((int64_t)cand);
    }

    /* ── MAP_FIXED replace transaction ────────────────────────────
     * Check all overlapping VMA types first, then allocate the
     * replacement VMA, then prepare any retained-fragment node. */
    uint64_t end = cand + alen;
    struct a64_vm_edit_ctx ectx = {
        .mm = mm,
        .root = aarch64_user_vm_root_va(mm),
        .prot = 0,
    };
    struct user_vm_edit edit;
    int erc = user_vm_edit_check(mm, cand, end, USER_VM_REPLACE, 0,
                                 &a64_vm_edit_ops, &ectx, &edit);
    if (erc != 0) {
        mmap_release_transient(file_node, backing, maywrite);
        MMAP_RETURN(erc);
    }

    vma_t *v = kmalloc(sizeof(*v));
    if (!v) {
        mmap_release_transient(file_node, backing, maywrite);
        MMAP_RETURN(-ENOMEM);
    }
    list_init(&v->list);
    v->vm_start     = cand;
    v->vm_end       = end;
    v->vm_flags     = vma_flags |
                      (file_backed ? 0 : VMA_ANON) |
                      (shared_map ? VMA_SHARED : 0) |
                      (shared_map && maywrite ? VMA_SHARED_MAYWRITE : 0);
    v->vm_pgoff     = file_backed ? (off >> PAGE_4K_SHIFT) : 0;
    v->vm_file      = file_node;            /* the VMA owns the reference */
    v->vm_shared_backing = backing;         /* and the object reference */

    erc = user_vm_edit_prepare(&edit);
    if (erc != 0) {
        kfree(v);
        mmap_release_transient(file_node, backing, maywrite);
        MMAP_RETURN(erc);
    }

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    vm_area_insert_sorted(mm, v);
    user_vm_retired_put(&retired);
    MMAP_RETURN((int64_t)cand);

#undef MMAP_RETURN
}

/* ── mprotect ──────────────────────────────────────────────────── */

int64_t user_vm_mprotect(mm_t *mm, uint64_t addr, uint64_t len,
                         uint64_t prot)
{
    if (!mm || len == 0)
        return -EINVAL;
    if (addr & ((uint64_t)PAGE_4K_SIZE - 1))
        return -EINVAL;

    uint64_t alen = page_align_up(len);
    if (alen < len)
        return -EINVAL;
    if (addr >= AARCH64_USER_LIMIT || alen > AARCH64_USER_LIMIT - addr)
        return -EINVAL;
    uint64_t end = addr + alen;

    /* Main-ELF PT_GNU_RELRO hardening (DYNLINK-M2): ld.so calls
     * mprotect([relro_start, relro_end), PROT_READ) after relocating
     * the main executable. Only downgrade to pure PROT_READ inside the
     * kernel-validated PT_GNU_RELRO window is permitted. */
    if (mm->relro_end > mm->relro_start &&
        addr >= mm->relro_start && end <= mm->relro_end) {
        if (prot != PROT_READ)
            return -EINVAL;
        uint64_t *root = aarch64_user_vm_root_va(mm);
        for (uint64_t va = addr; va < end; va += PAGE_4K_SIZE) {
            uint64_t qpa = 0;
            uint32_t qvm = 0;
            if (arch_vmm_query_4k(root, va, &qpa, &qvm) != 0)
                return -ENOMEM;
            if ((qvm & (VM_NOCACHE | VM_PROTNONE)) != 0)
                return -EINVAL;
        }
        struct aarch64_vmm_user_batch relro_batch;
        if (arch_vmm_user_batch_begin(root, true, &relro_batch) != 0)
            arch_user_vm_invariant("relro mprotect batch begin failed");
        for (uint64_t va = addr; va < end; va += PAGE_4K_SIZE) {
            uint64_t qpa = 0;
            uint32_t qvm = 0;
            if (arch_vmm_query_4k(root, va, &qpa, &qvm) != 0)
                arch_user_vm_invariant("relro mprotect query failed");
            uint32_t hw = VM_USER_RO | VM_NO_EXEC;
            if (qvm & VM_SHARED_REF)
                hw |= VM_SHARED_REF;
            if (arch_vmm_user_batch_update_4k(&relro_batch, qpa, va, hw, NULL, NULL) != 0)
                arch_user_vm_invariant("relro mprotect update failed");
        }
        return 0;
    }

    if (addr < USER_VM_MMAP_BASE)
        return -EINVAL;

    uint64_t new_flags = 0;
    int rc = prot_to_vma_flags(prot, &new_flags);
    if (rc)
        return rc;

    struct a64_vm_edit_ctx ectx = {
        .mm = mm,
        .root = aarch64_user_vm_root_va(mm),
        .prot = prot,
    };
    struct user_vm_edit edit;
    rc = user_vm_edit_check(mm, addr, end, USER_VM_PROTECT, new_flags,
                            &a64_vm_edit_ops, &ectx, &edit);
    if (rc != 0)
        return rc;

    rc = user_vm_edit_prepare(&edit);
    if (rc != 0)
        return rc;

    user_vm_edit_commit(&edit, NULL);
    return 0;
}

/* ── munmap ────────────────────────────────────────────────────── */

int64_t user_vm_munmap(mm_t *mm, uint64_t addr, uint64_t len)
{
    if (!mm || len == 0)
        return -EINVAL;
    if (addr & ((uint64_t)PAGE_4K_SIZE - 1))
        return -EINVAL;

    uint64_t alen = page_align_up(len);
    if (alen < len)
        return -EINVAL;
    if (addr < USER_VM_MMAP_BASE || addr >= AARCH64_USER_LIMIT ||
        alen > AARCH64_USER_LIMIT - addr)
        return -EINVAL;
    uint64_t end = addr + alen;

    struct a64_vm_edit_ctx ectx = {
        .mm = mm,
        .root = aarch64_user_vm_root_va(mm),
        .prot = 0,
    };
    struct user_vm_edit edit;
    int rc = user_vm_edit_check(mm, addr, end, USER_VM_REMOVE, 0,
                                &a64_vm_edit_ops, &ectx, &edit);
    if (rc != 0)
        return rc;

    rc = user_vm_edit_prepare(&edit);
    if (rc != 0)
        return rc;

    list_t retired;
    list_init(&retired);
    user_vm_edit_commit(&edit, &retired);
    user_vm_retired_put(&retired);
    return 0;
}

#define A64_MS_ASYNC      1ULL
#define A64_MS_INVALIDATE 2ULL
#define A64_MS_SYNC       4ULL

int64_t user_vm_msync(mm_t *mm, uint64_t addr, uint64_t len, uint64_t flags)
{
    if (!mm)
        return -EINVAL;
    if (addr & ((uint64_t)PAGE_4K_SIZE - 1))
        return -EINVAL;
    if (flags & ~(A64_MS_ASYNC | A64_MS_INVALIDATE | A64_MS_SYNC))
        return -EINVAL;
    if ((flags & A64_MS_ASYNC) && (flags & A64_MS_SYNC))
        return -EINVAL;
    if (len == 0)
        return 0;

    uint64_t alen = page_align_up(len);
    if (alen < len || addr > UINT64_MAX - alen)
        return -ENOMEM;
    uint64_t end = addr + alen;

    if (addr < USER_VM_MMAP_BASE || end > AARCH64_USER_LIMIT)
        return -ENOMEM;

    uint64_t p = addr;
    while (p < end) {
        vma_t *v = vm_area_lookup(mm, p);
        if (!v || !policy_vma_is_mmap(v) || v->vm_end <= p)
            return -ENOMEM;
        p = v->vm_end;
    }

    if (flags & A64_MS_ASYNC)
        return 0;

    int first_err = 0;
    for (list_t *lp = mm->vma_list.next; lp != &mm->vma_list; lp = lp->next) {
        vma_t *v = container_of(lp, vma_t, list);
        if (v->vm_end <= addr) continue;
        if (v->vm_start >= end) break;
        if (v->vm_shared_backing && v->vm_file &&
            (v->vm_flags & VMA_SHARED_MAYWRITE)) {
            uint64_t seg_start = (addr > v->vm_start) ? addr : v->vm_start;
            uint64_t seg_end   = (end < v->vm_end) ? end : v->vm_end;
            uint64_t s_idx = v->vm_pgoff +
                             ((seg_start - v->vm_start) >> PAGE_4K_SHIFT);
            uint64_t e_idx = v->vm_pgoff +
                             ((seg_end - v->vm_start) >> PAGE_4K_SHIFT);
            int rc = shared_backing_writeback_range(v->vm_shared_backing,
                                                    s_idx, e_idx);
            if (rc != 0 && first_err == 0)
                first_err = rc;
        }
    }
    return first_err;
}

/* ── Demand paging ─────────────────────────────────────────────── */

/* Unified absent-page instantiation for the CPU fault and the uaccess
 * copy pass.  The page is PREPARED before the leaf is installed:
 *
 *   - a VMA holding a shared object borrows the object page for
 *     vm_pgoff + ((va - vm_start) >> PAGE_4K_SHIFT) — the object owns
 *     the PA, the record merely borrows it and stays alive as long as
 *     the object reference does;
 *   - otherwise a private page is allocated, zero-filled and (for a
 *     file mapping) filled from the VFS at the mapping's file offset
 *     under the original rules (short read keeps the zero fill).
 *
 * Errors before the leaf install reclaim exactly this call's
 * resources; a MAP failure releases only the temporary record — an
 * object page already published keeps serving the other mappings.
 * *out is written only on success and the record is NOT on any chain
 * yet (the fault path inserts it into the resident chain, copy
 * pre-instantiation hangs it on the rollback chain). */
static int instantiate_absent(mm_t *mm, uint64_t va, bool write,
                              uint32_t map_vm)
{
    uint64_t *root = aarch64_user_vm_root_va(mm);
    vma_t *v = vm_area_lookup(mm, va);
    if (!v)
        return -EFAULT;

    enum user_vm_access access = write ? USER_VM_ACCESS_WRITE
                                      : USER_VM_ACCESS_READ;
    enum user_vm_fill_source source;
    if (user_vm_demand_source(v, va, USER_VM_DEMAND, USER_RESIDENT_ABSENT,
                              access, &source) != 0)
        return -EFAULT;

    struct user_vm_candidate cand;
    int rc = user_vm_prepare_page(v, va, source, &cand);
    if (rc != 0)
        return rc;

    if (cand.source == USER_VM_FILL_OBJECT)
        map_vm |= VM_BACKING;

    if (arch_vmm_map_4k_new(root, cand.pa, va, map_vm) != 0) {
        user_vm_cancel_page(&cand);
        return -ENOMEM;
    }

    mm_rss_add(mm, PAGE_4K_SIZE);

    if (cand.source == USER_VM_FILL_OBJECT && (map_vm & VM_WRITE))
        shared_backing_mark_dirty(v->vm_shared_backing, cand.object_index);

    if (!(map_vm & VM_NO_EXEC)) {
        aarch64_elf_clean_code_page(
            (const unsigned char *)Phy_To_Virt(cand.pa));
        aarch64_elf_sync_icache();
    }
    return 0;
}

void user_vm_invalidate_backing(mm_t *mm, struct shared_backing *backing,
                                uint64_t first_dead_index)
{
    if (!mm || !backing)
        return;
    uint64_t *root = aarch64_user_vm_root_va(mm);
    if (!root)
        return;

    struct remove_walk_ctx rctx = {
        .mm = mm,
        .backing_only = true,
    };
    bool batch_started = false;

    for (list_t *lp = mm->vma_list.next; lp != &mm->vma_list; lp = lp->next) {
        vma_t *v = container_of(lp, vma_t, list);
        if (v->vm_shared_backing != backing)
            continue;
        if (v->vm_end <= v->vm_start)
            continue;

        uint64_t vma_pages = (v->vm_end - v->vm_start) >> PAGE_4K_SHIFT;
        uint64_t dead_start_va;
        if (first_dead_index <= v->vm_pgoff) {
            dead_start_va = v->vm_start;
        } else {
            uint64_t delta = first_dead_index - v->vm_pgoff;
            if (delta >= vma_pages)
                continue;
            dead_start_va = v->vm_start + (delta << PAGE_4K_SHIFT);
        }

        if (!batch_started) {
            if (arch_vmm_user_batch_begin(root, true, &rctx.batch) != 0)
                arch_user_vm_invariant("invalidate_backing batch begin failed");
            batch_started = true;
        }

        if (arch_user_vm_walk(root, dead_start_va, v->vm_end,
                              remove_leaf_walk_cb, &rctx) != 0)
            arch_user_vm_invariant("invalidate_backing walk failed");
    }
}

int user_vm_fault_ex(mm_t *mm, uint64_t far, bool write, bool exec)
{
    if (!mm)
        return -EFAULT;

    uint64_t va = far & ~((uint64_t)PAGE_4K_SIZE - 1);
    if (va < AARCH64_USER_MIN || va >= AARCH64_USER_LIMIT)
        return -EFAULT;

    uint32_t map_vm = 0;
    if (authorize_absent_ex(mm, va, write, exec, &map_vm) != 0)
        return -EFAULT;

    uint64_t *root = aarch64_user_vm_root_va(mm);
    struct user_vm_leaf leaf;
    if (arch_user_vm_query(root, va, &leaf) != 0 ||
        leaf.state != USER_VM_ABSENT)
        return -EFAULT;

    return instantiate_absent(mm, va, write, map_vm);
}

int user_vm_fault(mm_t *mm, uint64_t far, bool write)
{
    return user_vm_fault_ex(mm, far, write, false);
}

/* ── Copy pre-instantiation ────────────────────────────────────── */

struct copy_new_stage {
    struct copy_new_stage *next;
    uint64_t               va;
};

static void copy_new_stages_free(struct copy_new_stage *head)
{
    while (head) {
        struct copy_new_stage *next = head->next;
        kfree(head);
        head = next;
    }
}

static void copy_new_stages_rollback(mm_t *mm, uint64_t *root,
                                     struct copy_new_stage *head)
{
    while (head) {
        struct copy_new_stage *next = head->next;
        leaf_remove_and_release(mm, root, head->va);
        kfree(head);
        head = next;
    }
}

struct copy_cow_stage {
    uint64_t           va;
    uint64_t           pa;
    struct user_vm_cow cow;
};

static int user_vm_validate_copy_range(mm_t *mm, uint64_t addr, size_t len,
                                       bool write, size_t *cow_count_out)
{
    if (!mm)
        return -EFAULT;
    if (len == 0) {
        if (cow_count_out)
            *cow_count_out = 0;
        return 0;
    }
    if (addr < AARCH64_USER_MIN || addr >= AARCH64_USER_LIMIT)
        return -EFAULT;
    if ((uint64_t)len > AARCH64_USER_LIMIT - addr)
        return -EFAULT;

    uint64_t start = addr & ~((uint64_t)PAGE_4K_SIZE - 1);
    uint64_t end   = page_align_up(addr + (uint64_t)len);
    uint64_t *root = aarch64_user_vm_root_va(mm);

    size_t cow_count = 0;
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE) {
        struct user_vm_leaf leaf;
        if (arch_user_vm_query(root, va, &leaf) != 0)
            return -EFAULT;

        if (leaf.state == USER_VM_PRESENT) {
            if (!write) {
                if (!leaf_readable(leaf.flags))
                    return -EFAULT;
                continue;
            }
            if (leaf_writable(leaf.flags))
                continue;
            if (leaf.flags != COW_LEAF_FLAGS)
                return -EFAULT;
            cow_count++;
        } else if (leaf.state == USER_VM_STASHED) {
            return -EFAULT;
        } else if (authorize_absent(mm, va, write, NULL) != 0) {
            return -EFAULT;
        }
    }

    if (cow_count_out)
        *cow_count_out = cow_count;
    return 0;
}

bool user_vm_range_accessible(mm_t *mm, uint64_t addr, size_t len, bool write)
{
    return user_vm_validate_copy_range(mm, addr, len, write, NULL) == 0;
}

int user_vm_prepare_copy(mm_t *mm, uint64_t addr, size_t len, bool write)
{
    if (!mm)
        return -EFAULT;
    if (len == 0)
        return 0;

    /* Pass 1 — complete read-only validation. */
    size_t cow_count = 0;
    int rc = user_vm_validate_copy_range(mm, addr, len, write, &cow_count);
    if (rc != 0)
        return rc;

    uint64_t start = addr & ~((uint64_t)PAGE_4K_SIZE - 1);
    uint64_t end   = page_align_up(addr + (uint64_t)len);
    uint64_t *root = aarch64_user_vm_root_va(mm);

    if (cow_count > SIZE_MAX / sizeof(struct copy_cow_stage))
        return -ENOMEM;
    struct copy_cow_stage *cow = NULL;
    if (cow_count) {
        cow = kmalloc(cow_count * sizeof(*cow));
        if (!cow)
            return -ENOMEM;
    }

    struct copy_new_stage *new_stages = NULL;

    /* Pass 2 — preallocate every multi-reference private copy and log
     * unique-reference upgrades. */
    size_t ncow = 0;
    for (uint64_t va = start; write && va < end; va += PAGE_4K_SIZE) {
        struct user_vm_leaf leaf;
        if (arch_user_vm_query(root, va, &leaf) != 0) {
            rc = -EFAULT;
            goto fail;
        }
        if (leaf.state != USER_VM_PRESENT || leaf_writable(leaf.flags))
            continue;
        if (leaf.flags != COW_LEAF_FLAGS) {
            rc = -EFAULT;
            goto fail;
        }

        struct user_resident_leaf old_leaf = {
            .va = va,
            .pa = leaf.pa,
            .span = USER_RESIDENT_SPAN_4K,
            .state = USER_RESIDENT_PRESENT,
            .owner = USER_RESIDENT_COW,
        };
        int crc = user_vm_cow_prepare(&old_leaf, &cow[ncow].cow);
        if (crc == -EINVAL)
            arch_user_vm_invariant("copy COW without a reference");
        if (crc != 0) {
            rc = crc;
            goto fail;
        }
        cow[ncow].va = va;
        cow[ncow].pa = leaf.pa;
        ncow++;
    }

    /* Pass 3 — instantiate absent pages and record each newly created VA
     * so rollback removes only leaves created in this pass. */
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE) {
        struct user_vm_leaf leaf;
        if (arch_user_vm_query(root, va, &leaf) != 0) {
            rc = -EFAULT;
            goto fail;
        }
        if (leaf.state != USER_VM_ABSENT)
            continue;

        uint32_t map_vm = 0;
        if (authorize_absent(mm, va, write, &map_vm) != 0) {
            rc = -EFAULT;
            goto fail;
        }

        struct copy_new_stage *ns = kmalloc(sizeof(*ns));
        if (!ns) {
            rc = -ENOMEM;
            goto fail;
        }
        int irc = instantiate_absent(mm, va, write, map_vm);
        if (irc != 0) {
            kfree(ns);
            rc = irc;
            goto fail;
        }
        ns->va = va;
        ns->next = new_stages;
        new_stages = ns;
    }

    /* Pass 4 — commit COW leaves and reference accounting. */
    for (size_t i = 0; i < ncow; i++) {
        if (cow[i].cow.new_pa) {
            if (arch_user_vm_replace_cow(root, cow[i].va, cow[i].cow.old.pa,
                                         cow[i].cow.new_pa) != 0)
                arch_user_vm_invariant("copy replace mismatch");
            if (user_vm_cow_finish(&cow[i].cow) < 0)
                arch_user_vm_invariant("copy replace release mismatch");
        } else {
            uint64_t old_pa = 0;
            uint32_t old_vm = 0;
            if (arch_vmm_update_4k(root, cow[i].pa, cow[i].va,
                                   VM_USER_RW | VM_NO_EXEC,
                                   &old_pa, &old_vm) != 0 ||
                old_pa != cow[i].pa || old_vm != COW_LEAF_FLAGS)
                arch_user_vm_invariant("copy upgrade mismatch");
            if (user_vm_cow_finish(&cow[i].cow) < 0)
                arch_user_vm_invariant("copy unique release mismatch");
        }
    }

    copy_new_stages_free(new_stages);
    kfree(cow);
    return 0;

fail:
    for (size_t i = 0; i < ncow; i++)
        user_vm_cow_cancel(&cow[i].cow);
    copy_new_stages_rollback(mm, root, new_stages);
    kfree(cow);
    return rc;
}
