/*
 * hosttests/mock/user_vm_runtime.c — fake M3 leaf store, page/record
 * allocators and deterministic fault injection for the anonymous-VM
 * policy suite.
 *
 * The REAL AArch64 leaf adapter (kernel/arch/aarch64/memory/user_vm.c)
 * is linked into this suite and calls the arch_vmm_* entries below.
 * Keeping the fake at the M3 boundary means the adapter's tri-state
 * normalization is exercised by every policy test.
 */

#include "user_vm_runtime.h"

#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/aarch64/user_vm_internal.h>
#include <arch/aarch64/vmm_backend.h>
#include <arch/aarch64/mmu.h>
#include <errno.h>
#include <log/log.h>
#include <memory/vmm.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <uapi/syscall.h>

/* ══════════════════════════════════════════════════════════════
 * Fault injection
 * ══════════════════════════════════════════════════════════════ */

static int g_node_budget = -1;
static int g_page_budget = -1;
static int g_map_budget  = -1;

static int budget_fail(int *budget)
{
    if (*budget < 0)
        return 0;
    if (*budget == 0) {
        *budget = -1;
        return 1;
    }
    (*budget)--;
    return 0;
}

static int g_replace_cow_fail_rc = 0;

void user_vm_test_fail_node_after(int ok_count) { g_node_budget = ok_count; }
void user_vm_test_fail_page_after(int ok_count) { g_page_budget = ok_count; }
void user_vm_test_fail_map_after(int ok_count)  { g_map_budget  = ok_count; }
void user_vm_test_fail_replace_cow(int rc)      { g_replace_cow_fail_rc = rc; }

/* ══════════════════════════════════════════════════════════════
 * Registry-lock discipline (shared-backing race tests)
 * ══════════════════════════════════════════════════════════════ */

uint32_t shared_backing_test_lock_depth(void);

static int g_lock_violations;
static int g_kmalloc_count;
static int g_kfree_count;
static size_t g_kmalloc_max;   /* largest single request seen */

static void check_no_registry_lock(const char *what)
{
    if (shared_backing_test_lock_depth() != 0) {
        fprintf(stderr, "user_vm_runtime: %s ran inside the shared"
                " backing registry lock\n", what);
        __atomic_add_fetch(&g_lock_violations, 1, __ATOMIC_RELAXED);
    }
}

/* ══════════════════════════════════════════════════════════════
 * Allocation accounting
 * ══════════════════════════════════════════════════════════════ */

static int g_node_allocs;
static int g_page_allocs;
static int g_map_calls;

#define MAX_LIVE_PAGES 2048
static uint64_t g_live[MAX_LIVE_PAGES];       /* page-aligned fake PAs */
static void    *g_live_raw[MAX_LIVE_PAGES];   /* malloc base behind each */
static int      g_live_count;

#define MAX_FREES 2048
static uint64_t g_freed[MAX_FREES];
static int      g_free_count;
static int      g_double_frees;
static int      g_node_alloc_fails;
static int      g_page_alloc_fails;

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p)
        memset(p, 0, size);
    return p;
}

void *kmalloc(size_t size)
{
    check_no_registry_lock("kmalloc");
    __atomic_add_fetch(&g_node_allocs, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_kmalloc_count, 1, __ATOMIC_RELAXED);
    if (size > g_kmalloc_max)
        g_kmalloc_max = size;
    if (budget_fail(&g_node_budget)) {
        __atomic_add_fetch(&g_node_alloc_fails, 1, __ATOMIC_RELAXED);
        return NULL;
    }
    return calloc(1, size);
}

size_t kfree(void *ptr)
{
    __atomic_add_fetch(&g_kfree_count, 1, __ATOMIC_RELAXED);
    free(ptr);
    return 0;
}

/* The shared-backing race tests run two threads against the fake
 * allocators, so the live/free records are guarded by the atomic host
 * spinlock. */
static spinlock_T g_alloc_lock = SPINLOCK_INIT;

uint64_t alloc_4k_page(void)
{
    check_no_registry_lock("alloc_4k_page");
    __atomic_add_fetch(&g_page_allocs, 1, __ATOMIC_RELAXED);
    if (budget_fail(&g_page_budget)) {
        __atomic_add_fetch(&g_page_alloc_fails, 1, __ATOMIC_RELAXED);
        return 0;
    }
    /* Fake physical pages must be 4 KiB aligned: the M4 COW contract
     * validates PA alignment before touching a leaf.  Allocate one
     * extra page and align inside it; the malloc base is remembered so
     * free_4k_page() can release it correctly. */
    uint64_t pa = 0;
    spin_lock(&g_alloc_lock);
    if (g_live_count >= MAX_LIVE_PAGES) {
        spin_unlock(&g_alloc_lock);
        return 0;
    }
    void *raw = malloc(PAGE_4K_SIZE + PAGE_4K_SIZE);
    if (!raw) {
        spin_unlock(&g_alloc_lock);
        return 0;
    }
    uintptr_t aligned = ((uintptr_t)raw + PAGE_4K_SIZE - 1) &
                        ~(uintptr_t)(PAGE_4K_SIZE - 1);
    memset((void *)aligned, 0, PAGE_4K_SIZE);
    g_live_raw[g_live_count] = raw;
    g_live[g_live_count++] = (uint64_t)aligned;
    pa = (uint64_t)aligned;
    spin_unlock(&g_alloc_lock);
    return pa;
}

void free_4k_page(uint64_t pa)
{
    check_no_registry_lock("free_4k_page");
    spin_lock(&g_alloc_lock);
    for (int i = 0; i < g_live_count; i++) {
        if (g_live[i] == pa) {
            void *raw = g_live_raw[i];
            g_live[i]     = g_live[--g_live_count];
            g_live_raw[i] = g_live_raw[g_live_count];
            if (g_free_count < MAX_FREES)
                g_freed[g_free_count++] = pa;
            spin_unlock(&g_alloc_lock);
            free(raw);
            return;
        }
    }
    spin_unlock(&g_alloc_lock);
    __atomic_add_fetch(&g_double_frees, 1, __ATOMIC_RELAXED);
}

int      user_vm_test_node_allocs(void) { return __atomic_load_n(&g_node_allocs, __ATOMIC_RELAXED); }
int      user_vm_test_page_allocs(void) { return __atomic_load_n(&g_page_allocs, __ATOMIC_RELAXED); }
int      user_vm_test_map_calls(void)   { return __atomic_load_n(&g_map_calls, __ATOMIC_RELAXED); }
int      user_vm_test_free_count(void)  { return __atomic_load_n(&g_free_count, __ATOMIC_RELAXED); }
int      user_vm_test_double_frees(void){ return __atomic_load_n(&g_double_frees, __ATOMIC_RELAXED); }

/* Failed (injected) allocation attempts: the alloc counters count
 * calls, not successes — net-baseline assertions subtract these. */
int      user_vm_test_node_alloc_fails(void) { return __atomic_load_n(&g_node_alloc_fails, __ATOMIC_RELAXED); }
int      user_vm_test_page_alloc_fails(void) { return __atomic_load_n(&g_page_alloc_fails, __ATOMIC_RELAXED); }

uint64_t user_vm_test_free_pa_at(int index)
{
    return (index >= 0 && index < g_free_count) ? g_freed[index] : 0;
}

/* ══════════════════════════════════════════════════════════════
 * PMM COW reference contract (production: kernel/memory/pmm.c)
 * ══════════════════════════════════════════════════════════════ */

#define MAX_COW_PAGES 2048
static struct {
    uint64_t pa;
    uint16_t refs;
} g_cow[MAX_COW_PAGES];
static int g_cow_n;

static int cow_index(uint64_t pa)
{
    for (int i = 0; i < g_cow_n; i++)
        if (g_cow[i].pa == pa)
            return i;
    return -1;
}

uint16_t page_cow_refs(uint64_t pa)
{
    int i = cow_index(pa);
    return i < 0 ? 0 : g_cow[i].refs;
}

void user_vm_test_set_cow_refs(uint64_t pa, uint16_t refs)
{
    int i = cow_index(pa);
    if (i < 0) {
        if (g_cow_n >= MAX_COW_PAGES)
            abort();
        i = g_cow_n++;
        g_cow[i].pa = pa;
    }
    g_cow[i].refs = refs;
}

uint16_t user_vm_test_cow_refs(uint64_t pa) { return page_cow_refs(pa); }

int pmm_cow_acquire(uint64_t pa, bool first_share)
{
    if (!pa || (pa & ((uint64_t)PAGE_4K_SIZE - 1)))
        return -EINVAL;
    int i = cow_index(pa);
    uint16_t refs = (i < 0) ? 0 : g_cow[i].refs;

    if (first_share) {
        if (refs != 0)
            return -EINVAL;
        user_vm_test_set_cow_refs(pa, 2);
    } else {
        if (refs == 0)
            return -EINVAL;
        if (refs == UINT16_MAX)
            return -EOVERFLOW;
        user_vm_test_set_cow_refs(pa, (uint16_t)(refs + 1));
    }
    return 0;
}

int pmm_cow_release(uint64_t pa, bool *last)
{
    if (last)
        *last = false;
    if (!pa || (pa & ((uint64_t)PAGE_4K_SIZE - 1)))
        return -EINVAL;
    int i = cow_index(pa);
    if (i < 0 || g_cow[i].refs == 0)
        return -EINVAL;
    g_cow[i].refs--;
    if (last)
        *last = (g_cow[i].refs == 0);
    return 0;
}

/* ══════════════════════════════════════════════════════════════
 * Resident-chain touch accounting (User VM 3 Task 3)
 * ══════════════════════════════════════════════════════════════ */


/* ══════════════════════════════════════════════════════════════
 * Fake M3 leaf store
 * ══════════════════════════════════════════════════════════════ */

#define MAX_LEAVES 2048

struct fake_leaf {
    int       used;
    uint64_t *root;   /* the pgdir the M3 call was addressed to */
    uint64_t  va;
    uint64_t  pa;
    uint32_t  vm;
};

static struct fake_leaf g_leaves[MAX_LEAVES];
static int g_leaf_count;
static int g_replace_cow_calls;
static void (*g_on_replace_cow_cb)(uint64_t old_pa);

/* One tree = (root, VA).  Parent and child fake roots therefore hold
 * independent leaves at the same VA, which is what the fork tests
 * assert. */
static struct fake_leaf *leaf_find_root(uint64_t *root, uint64_t va)
{
    for (int i = 0; i < MAX_LEAVES; i++)
        if (g_leaves[i].used && g_leaves[i].root == root &&
            g_leaves[i].va == va)
            return &g_leaves[i];
    return NULL;
}

/* Root-agnostic lookup for the single-root policy suites. */
static struct fake_leaf *leaf_find(uint64_t va)
{
    for (int i = 0; i < MAX_LEAVES; i++)
        if (g_leaves[i].used && g_leaves[i].va == va)
            return &g_leaves[i];
    return NULL;
}

static struct fake_leaf *leaf_free_slot(void)
{
    for (int i = 0; i < MAX_LEAVES; i++)
        if (!g_leaves[i].used)
            return &g_leaves[i];
    return NULL;
}

int arch_vmm_map_4k_new(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                        uint32_t vm_flags)
{
    g_map_calls++;
    if (budget_fail(&g_map_budget))
        return -ENOMEM;
    if (leaf_find_root(pgdir, virt))
        return -EEXIST;
    struct fake_leaf *l = leaf_free_slot();
    if (!l)
        return -ENOMEM;
    l->used = 1;
    l->root = pgdir;
    l->va = virt;
    l->pa = phys;
    l->vm = vm_flags;
    g_leaf_count++;
    return 0;
}

int arch_vmm_update_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                       uint32_t vm_flags, uint64_t *old_phys_out,
                       uint32_t *old_vm_out)
{
    struct fake_leaf *l = leaf_find_root(pgdir, virt);
    if (!l)
        return -ENOENT;
    if (l->pa != phys)
        return -EINVAL;
    if (old_phys_out) *old_phys_out = l->pa;
    if (old_vm_out)   *old_vm_out   = l->vm;
    l->vm = vm_flags;
    return 0;
}

int arch_vmm_unmap_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out,
                      uint32_t *old_vm_out)
{
    struct fake_leaf *l = leaf_find_root(pgdir, virt);
    if (!l)
        return -ENOENT;
    uint32_t vm = l->vm;
    if (phys_out)   *phys_out   = l->pa;
    if (old_vm_out) *old_vm_out = vm;
    l->used = 0;
    g_leaf_count--;
    return ((vm & (uint32_t)VM_PROTNONE) != 0) ? AARCH64_PT_EPROT_NONE : 0;
}

int arch_vmm_query_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out,
                      uint32_t *vm_out)
{
    struct fake_leaf *l = leaf_find_root(pgdir, virt);
    if (!l)
        return -ENOENT;
    if (phys_out) *phys_out = l->pa;
    if (vm_out)   *vm_out   = l->vm;
    return ((l->vm & (uint32_t)VM_PROTNONE) != 0) ? AARCH64_PT_EPROT_NONE : 0;
}

int arch_vmm_user_batch_begin(uint64_t *pgdir, bool write,
                              struct aarch64_vmm_user_batch *out)
{
    if (!out)
        return -EINVAL;
    out->pgdir = NULL;
    out->write = false;
    out->valid = false;
    if (!pgdir)
        return -EINVAL;
    out->pgdir = pgdir;
    out->write = write;
    out->valid = true;
    return 0;
}

int arch_vmm_user_batch_map_4k(const struct aarch64_vmm_user_batch *b,
                               uint64_t phys, uint64_t virt,
                               uint32_t vm_flags)
{
    if (!b || !b->valid || !b->pgdir || !b->write)
        return -EINVAL;
    return arch_vmm_map_4k_new(b->pgdir, phys, virt, vm_flags);
}

int arch_vmm_user_batch_update_4k(const struct aarch64_vmm_user_batch *b,
                                  uint64_t phys, uint64_t virt,
                                  uint32_t vm_flags,
                                  uint64_t *old_phys_out,
                                  uint32_t *old_vm_out)
{
    if (!b || !b->valid || !b->pgdir || !b->write)
        return -EINVAL;
    return arch_vmm_update_4k(b->pgdir, phys, virt, vm_flags,
                              old_phys_out, old_vm_out);
}

int arch_vmm_user_batch_unmap_4k(const struct aarch64_vmm_user_batch *b,
                                 uint64_t virt, uint64_t *phys_out,
                                 uint32_t *old_vm_out)
{
    if (!b || !b->valid || !b->pgdir || !b->write)
        return -EINVAL;
    return arch_vmm_unmap_4k(b->pgdir, virt, phys_out, old_vm_out);
}

/* Fake M3 COW replacement.  The REAL adapter forwards
 * arch_user_vm_replace_cow() here, so the policy-facing contract is
 * exercised end-to-end.  Only a present RO/NX leaf of the expected PA
 * may be replaced by a different, aligned PA; the new leaf is RW/NX.
 * The old PA's ownership stays with the caller (nothing is freed). */

int arch_vmm_walk_4k(uint64_t *pgdir, uint64_t start_va, uint64_t end_va,
                     arch_vmm_leaf_cb_t cb, void *ctx)
{
    if (!pgdir || !cb)
        return -EINVAL;
    if ((start_va & ((uint64_t)PAGE_4K_SIZE - 1)) ||
        (end_va   & ((uint64_t)PAGE_4K_SIZE - 1)) ||
        start_va > end_va ||
        start_va < AARCH64_USER_MIN || end_va > AARCH64_USER_LIMIT)
        return -EINVAL;
    if (start_va == end_va)
        return 0;

    /* Snapshot matching leaves sorted in ascending VA order so callbacks may
     * freely unmap or update leaves during iteration. */
    int idx[MAX_LEAVES];
    int n = 0;
    for (int i = 0; i < MAX_LEAVES; i++) {
        if (g_leaves[i].used && g_leaves[i].root == pgdir &&
            g_leaves[i].va >= start_va && g_leaves[i].va < end_va) {
            idx[n++] = i;
        }
    }
    for (int i = 1; i < n; i++) {
        int key = idx[i];
        uint64_t key_va = g_leaves[key].va;
        int j = i - 1;
        while (j >= 0 && g_leaves[idx[j]].va > key_va) {
            idx[j + 1] = idx[j];
            j--;
        }
        idx[j + 1] = key;
    }
    for (int i = 0; i < n; i++) {
        struct fake_leaf *l = &g_leaves[idx[i]];
        if (!l->used)
            continue;
        uint64_t va = l->va;
        uint64_t pa = l->pa;
        uint32_t vm = l->vm;
        bool stashed = (vm & (uint32_t)VM_PROTNONE) != 0;
        int rc = cb(va, pa, vm, stashed, ctx);
        if (rc != 0)
            return rc;
    }
    return 0;
}

struct mock_lockstep_tramp {
    arch_vmm_lockstep_cb_t cb;
    void                  *ctx;
};

static int mock_lockstep_leaf_cb(uint64_t va, uint64_t pa, uint32_t vm_flags,
                                 bool stashed, void *raw_ctx)
{
    struct mock_lockstep_tramp *t = (struct mock_lockstep_tramp *)raw_ctx;
    struct arch_vmm_fork_slot slot = { 0, 0, 0, 0 };
    return t->cb(va, pa, vm_flags, stashed, &slot, t->ctx);
}

int arch_vmm_user_lockstep_4k(const struct aarch64_vmm_user_batch *parent_b,
                              const struct aarch64_vmm_user_batch *child_b,
                              arch_vmm_lockstep_cb_t cb, void *ctx)
{
    if (!parent_b || !parent_b->valid || !parent_b->pgdir || !parent_b->write)
        return -EINVAL;
    if (!child_b || !child_b->valid || !child_b->pgdir || !child_b->write)
        return -EINVAL;
    if (!cb)
        return -EINVAL;
    struct mock_lockstep_tramp t = { .cb = cb, .ctx = ctx };
    return arch_vmm_walk_4k(parent_b->pgdir, AARCH64_USER_MIN,
                            AARCH64_USER_LIMIT, mock_lockstep_leaf_cb, &t);
}

int arch_vmm_fork_slot_write_child(struct arch_vmm_fork_slot *slot,
                                   const struct aarch64_vmm_user_batch *child_b,
                                   uint64_t va, uint64_t pa, uint32_t child_vm)
{
    (void)slot;
    if ((child_vm & VM_PROTNONE) != 0) {
        uint32_t init_vm = VM_USER_RO | VM_NO_EXEC |
                           (child_vm & (VM_SHARED_REF | VM_BACKING));
        int rc = arch_vmm_user_batch_map_4k(child_b, pa, va, init_vm);
        if (rc)
            return rc;
        return arch_vmm_user_batch_update_4k(child_b, pa, va, child_vm,
                                             NULL, NULL);
    }
    return arch_vmm_user_batch_map_4k(child_b, pa, va, child_vm);
}

int arch_vmm_fork_slot_prepare_parent(struct arch_vmm_fork_slot *slot,
                                      uint64_t pa, uint32_t parent_new_vm)
{
    (void)slot;
    (void)pa;
    (void)parent_new_vm;
    return 0;
}

int arch_vmm_fork_slot_commit_parent(const struct arch_vmm_fork_slot *slot,
                                     const struct aarch64_vmm_user_batch *parent_b,
                                     uint64_t va, uint64_t pa,
                                     uint32_t old_vm, uint32_t new_vm)
{
    (void)slot;
    uint64_t got_pa = 0;
    uint32_t got_vm = 0;
    int rc = arch_vmm_user_batch_update_4k(parent_b, pa, va, new_vm,
                                           &got_pa, &got_vm);
    if (rc != 0 || got_pa != pa || got_vm != old_vm)
        return -EINVAL;
    return 0;
}

int arch_vmm_fork_slot_unmap_child(const struct arch_vmm_fork_slot *slot,
                                   const struct aarch64_vmm_user_batch *child_b,
                                   uint64_t va, uint64_t pa)
{
    (void)slot;
    uint64_t got_pa = 0;
    uint32_t got_vm = 0;
    int rc = arch_vmm_user_batch_unmap_4k(child_b, va, &got_pa, &got_vm);
    if (rc != 0 && rc != AARCH64_PT_EPROT_NONE)
        return -EINVAL;
    if (got_pa != pa)
        return -EINVAL;
    return 0;
}

int arch_vmm_fork_slot_restore_parent(const struct arch_vmm_fork_slot *slot,
                                      const struct aarch64_vmm_user_batch *parent_b,
                                      uint64_t va, uint64_t pa,
                                      uint32_t old_vm, uint32_t new_vm)
{
    (void)slot;
    uint64_t got_pa = 0;
    uint32_t got_vm = 0;
    int rc = arch_vmm_user_batch_update_4k(parent_b, pa, va, old_vm,
                                           &got_pa, &got_vm);
    if (rc != 0 || got_pa != pa || got_vm != new_vm)
        return -EINVAL;
    return 0;
}

void arch_vmm_user_batch_sync(const struct aarch64_vmm_user_batch *b)
{
    (void)b;
}

int arch_vmm_user_teardown_4k(uint64_t *pgdir,
                              arch_vmm_leaf_cb_t cb, void *ctx)
{
    if (!pgdir || !cb)
        return -EINVAL;
    for (int i = 0; i < MAX_LEAVES; i++) {
        struct fake_leaf *l = &g_leaves[i];
        if (!l->used || l->root != pgdir)
            continue;
        uint64_t va = l->va;
        uint64_t pa = l->pa;
        uint32_t vm = l->vm;
        bool stashed = (vm & (uint32_t)VM_PROTNONE) != 0;
        l->used = false;
        g_leaf_count--;
        int rc = cb(va, pa, vm, stashed, ctx);
        if (rc != 0)
            return rc;
    }
    return 0;
}

int aarch64_user_vm_replace_cow(uint64_t *root, uint64_t va,
                                uint64_t old_pa, uint64_t new_pa)
{
    g_replace_cow_calls++;
    if (g_replace_cow_fail_rc != 0) {
        int fail_rc = g_replace_cow_fail_rc;
        g_replace_cow_fail_rc = 0;
        return fail_rc;
    }
    if (!root)
        return -EINVAL;
    if ((va & ((uint64_t)PAGE_4K_SIZE - 1)) ||
        (old_pa & ((uint64_t)PAGE_4K_SIZE - 1)) ||
        (new_pa & ((uint64_t)PAGE_4K_SIZE - 1)) || old_pa == new_pa)
        return -EINVAL;

    struct fake_leaf *l = leaf_find_root(root, va);
    if (!l)
        return -ENOENT;
    if (l->pa != old_pa)
        return -EINVAL;
    if (l->vm != (uint32_t)(VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW))
        return -EINVAL;

    l->pa = new_pa;
    l->vm = VM_USER_RW | VM_NO_EXEC;
    if (g_on_replace_cow_cb) {
        void (*cb)(uint64_t) = g_on_replace_cow_cb;
        g_on_replace_cow_cb = NULL;
        cb(old_pa);
    }
    return 0;
}

void aarch64_elf_clean_code_page(const unsigned char *page)
{
    (void)page;
}

void aarch64_elf_sync_icache(void)
{
}

void user_vm_test_on_replace_cow(void (*cb)(uint64_t old_pa))
{
    g_on_replace_cow_cb = cb;
}

int      user_vm_test_leaf_count(void) { return g_leaf_count; }
int      user_vm_test_replace_cow_calls(void) { return g_replace_cow_calls; }

int user_vm_test_leaf_state(uint64_t va)
{
    struct fake_leaf *l = leaf_find(va);
    if (!l)
        return 0;
    return ((l->vm & (uint32_t)VM_PROTNONE) != 0) ? 2 : 1;
}

uint64_t user_vm_test_leaf_pa(uint64_t va)
{
    struct fake_leaf *l = leaf_find(va);
    return l ? l->pa : 0;
}

uint32_t user_vm_test_leaf_vm(uint64_t va)
{
    struct fake_leaf *l = leaf_find(va);
    return l ? l->vm : 0;
}

int user_vm_test_leaf_state_in(uint64_t *root, uint64_t va)
{
    struct fake_leaf *l = leaf_find_root(root, va);
    if (!l)
        return 0;
    return ((l->vm & (uint32_t)VM_PROTNONE) != 0) ? 2 : 1;
}

uint64_t user_vm_test_leaf_pa_in(uint64_t *root, uint64_t va)
{
    struct fake_leaf *l = leaf_find_root(root, va);
    return l ? l->pa : 0;
}

uint32_t user_vm_test_leaf_vm_in(uint64_t *root, uint64_t va)
{
    struct fake_leaf *l = leaf_find_root(root, va);
    return l ? l->vm : 0;
}

int user_vm_test_leaf_count_in(uint64_t *root)
{
    int n = 0;
    for (int i = 0; i < MAX_LEAVES; i++)
        if (g_leaves[i].used && g_leaves[i].root == root)
            n++;
    return n;
}

/* ══════════════════════════════════════════════════════════════
 * Transaction-layer boundary (M4 Task 3)
 * ══════════════════════════════════════════════════════════════ */

static struct mm_struct *g_current_mm;
static int      g_frame_valid;
static uint64_t g_ttbr0;
static int      g_published;
static int      g_irq_masked = 1;
static int      g_root_switches;
static int      g_root_installs;
static uint64_t g_installed_root;
static uint64_t g_tls_live[2];
static int      g_tls_restores;
static int      g_quiesce_error;

#define USER_VM_MOCK_TASKS 4
static struct task_struct g_mock_tasks[USER_VM_MOCK_TASKS];
struct task_struct *current = &g_mock_tasks[0];

struct task_struct *user_vm_test_task(int slot)
{
    if (slot < 0 || slot >= USER_VM_MOCK_TASKS)
        return NULL;
    return &g_mock_tasks[slot];
}

void user_vm_test_set_current_task(struct task_struct *tsk)
{
    current = tsk;
}

const struct task_struct *aarch64_user_current_task(void)
{
    return current;
}

struct aarch64_user_task *aarch64_user_task_owner(const struct task_struct *tsk)
{
    return tsk ? &((struct task_struct *)(uintptr_t)tsk)->owner : NULL;
}

uint32_t aarch64_user_vm_cpu_id(void)
{
    return 0;
}

void aarch64_user_clear_tls(void)
{
    g_tls_live[0] = 0;
    g_tls_live[1] = 0;
}

void user_vm_test_set_current_mm(mm_t *mm)   { g_current_mm = mm; }
void user_vm_test_set_frame_valid(int ok)    { g_frame_valid = ok; }
void user_vm_test_set_ttbr0(uint64_t root_pa){ g_ttbr0 = root_pa; }
void user_vm_test_set_published(int ok)      { g_published = ok; }
void user_vm_test_set_irq(int masked)        { g_irq_masked = masked; }
void user_vm_test_set_tls(uint64_t tpidr_el0, uint64_t tpidrro_el0)
{
    g_tls_live[0] = tpidr_el0;
    g_tls_live[1] = tpidrro_el0;
}

int      user_vm_test_irq_masked(void)   { return g_irq_masked; }
int      user_vm_test_root_switches(void){ return g_root_switches; }
int      user_vm_test_root_installs(void){ return g_root_installs; }
uint64_t user_vm_test_installed_root(void){ return g_installed_root; }
int      user_vm_test_tls_restores(void) { return g_tls_restores; }
uint64_t user_vm_test_live_tls(int which)
{
    return (which == 0 || which == 1) ? g_tls_live[which] : 0;
}
void     user_vm_test_set_quiesce_error(int error) { g_quiesce_error = error; }

unsigned long user_vm_test_irq_save(void)
{
    unsigned long prev = (unsigned long)g_irq_masked;
    g_irq_masked = 1;
    return prev;
}

void user_vm_test_irq_restore(unsigned long state)
{
    g_irq_masked = (int)(state & 1UL);
}

void user_vm_test_irq_enable(void)  { g_irq_masked = 0; }
void user_vm_test_irq_disable(void) { g_irq_masked = 1; }

/* The real formal-frame admission is scheduler/CPU aware; the host
 * case supplies the verdict. */
bool aarch64_user_frame_is_valid(const struct pt_regs *regs)
{
    return g_frame_valid != 0 && regs != NULL;
}

struct mm_struct *aarch64_user_current_mm(void)
{
    return g_current_mm;
}

uint64_t aarch64_user_vm_read_ttbr0(void)
{
    return g_ttbr0;
}

bool aarch64_user_vm_root_published(uint64_t root_pa)
{
    return g_published != 0 && root_pa != 0;
}

void aarch64_user_vm_save_tls(uint64_t *tpidr_el0, uint64_t *tpidrro_el0)
{
    if (tpidr_el0)   *tpidr_el0   = g_tls_live[0];
    if (tpidrro_el0) *tpidrro_el0 = g_tls_live[1];
}

void aarch64_user_vm_restore_tls(uint64_t tpidr_el0, uint64_t tpidrro_el0)
{
    g_tls_live[0] = tpidr_el0;
    g_tls_live[1] = tpidrro_el0;
    g_tls_restores++;
}

void aarch64_user_restore_kernel_root(void)
{
    g_root_switches++;
    g_installed_root = 0;
    g_ttbr0 = 0;
}

void aarch64_user_install_mm(const struct mm_struct *mm)
{
    uint64_t root_pa = mm ? (uint64_t)(uintptr_t)mm->pgdir : 0;
    g_root_installs++;
    g_installed_root = root_pa;
    g_ttbr0 = root_pa;
}

int aarch64_user_mm_quiesce(struct mm_struct *mm)
{
    (void)mm;
    return g_quiesce_error;
}

/* The AArch64 subset's served numbers: the four shared natives plus
 * the four VM entries (SYS_futex and everything else absent). */
bool syscall_has_handler(uint64_t nr)
{
    switch (nr) {
    case SYS_exit:
    case SYS_getpid:
    case SYS_getppid:
    case SYS_clock_gettime:
    case SYS_brk:
    case SYS_mmap:
    case SYS_mprotect:
    case SYS_munmap:
        return true;
    default:
        return false;
    }
}


int g_log_level = 3;   /* LOG_ERR */
void _log_err_impl(const char *fmt, ...)
{
    (void)fmt;
}

/* ── mmap fd surface (2026-11-19) ──────────────────────────────── */
static struct files_struct g_test_files;
static file_t g_test_file_slot;
static struct vfs_node_test g_test_file_node;

static struct files_struct *g_files = NULL;

files_t *user_vm_policy_files(void)
{
    return g_files;
}

/* One-slot table: the tests install fd 0 (files_get_file locks nothing
 * here — the mock table has no concurrency).  The get/put pair is
 * counted so the mmap entry's single-reference protocol is visible to
 * the baseline assertions. */
static int g_fd_gets;
static int g_fd_puts;

file_t *files_get_file(files_t *fs, int fd)
{
    if (!fs || fd < 0 || fd >= NOFILE)
        return NULL;
    if (fs->fd[fd])
        __atomic_add_fetch(&g_fd_gets, 1, __ATOMIC_RELAXED);
    return fs->fd[fd];
}

void files_put_file(file_t *f)
{
    (void)f;
    if (f)
        __atomic_add_fetch(&g_fd_puts, 1, __ATOMIC_RELAXED);
}

int user_vm_test_fd_gets(void) { return __atomic_load_n(&g_fd_gets, __ATOMIC_RELAXED); }
int user_vm_test_fd_puts(void) { return __atomic_load_n(&g_fd_puts, __ATOMIC_RELAXED); }

void user_vm_test_set_files(file_t *f)
{
    if (f) {
        g_test_file_slot = *f;
        g_test_files.fd[0] = &g_test_file_slot;
        g_files = &g_test_files;
    } else {
        g_test_files.fd[0] = NULL;
        g_files = NULL;
    }
}

/* The fake node: policy only forwards the pointer to vfs_read; the
 * byte source lives beside it.  vfs_node is incomplete in the mock —
 * an opaque tag object is enough. */
static unsigned char g_fake_node_storage[16];

struct vfs_node *user_vm_test_make_file_node(const unsigned char *bytes,
                                             uint64_t size)
{
    (void)bytes;
    (void)size;
    return (struct vfs_node *)(void *)g_fake_node_storage;
}

void user_vm_test_set_file_bytes(const unsigned char *bytes, uint64_t size)
{
    g_test_file_node.bytes = bytes;
    g_test_file_node.size = size;
}

/* ══════════════════════════════════════════════════════════════
 * Shared-backing fixtures: real-layout mounts/nodes, per-node data,
 * injectable read, node ref accounting, registry-lock discipline.
 * ══════════════════════════════════════════════════════════════ */

#include <fs/vfs.h>

uint32_t shared_backing_test_lock_depth(void);

#define USER_VM_TEST_MAX_MOUNTS 4
#define USER_VM_TEST_MAX_NODES  16

static struct {
    vfs_fs_type_t type;
    vfs_mount_t   hdr;
    char          name[16];
    bool          used;
} g_test_mounts[USER_VM_TEST_MAX_MOUNTS];

struct user_vm_test_node {
    vfs_node_t           hdr;      /* REAL layout */
    const unsigned char *bytes;
    unsigned char       *writable_bytes;
    uint64_t             size;
    int                  read_err;
    uint64_t             read_err_from;
    int                  gets;
    int                  puts;
    bool                 freed;
    bool                 used;
};
static struct user_vm_test_node g_test_nodes[USER_VM_TEST_MAX_NODES];

static struct user_vm_test_node *test_node_of(struct vfs_node *node)
{
    if (!node)
        return NULL;
    for (int i = 0; i < USER_VM_TEST_MAX_NODES; i++)
        if (g_test_nodes[i].used && &g_test_nodes[i].hdr == node)
            return &g_test_nodes[i];
    return NULL;
}

struct vfs_mount *user_vm_test_make_mount(const char *fs_name)
{
    for (int i = 0; i < USER_VM_TEST_MAX_MOUNTS; i++) {
        if (g_test_mounts[i].used)
            continue;
        memset(&g_test_mounts[i], 0, sizeof(g_test_mounts[i]));
        g_test_mounts[i].used = true;
        snprintf(g_test_mounts[i].name, sizeof(g_test_mounts[i].name), "%s",
                 fs_name ? fs_name : "tmpfs");
        g_test_mounts[i].type.name = g_test_mounts[i].name;
        g_test_mounts[i].hdr.fs_type = &g_test_mounts[i].type;
        spin_init(&g_test_mounts[i].hdr.active_lock);
        return &g_test_mounts[i].hdr;
    }
    abort();
}

struct vfs_node *user_vm_test_make_mount_node(struct vfs_mount *mount,
                                              uint64_t ino,
                                              const unsigned char *bytes,
                                              uint64_t size)
{
    for (int i = 0; i < USER_VM_TEST_MAX_NODES; i++) {
        struct user_vm_test_node *tn = &g_test_nodes[i];
        if (tn->used)
            continue;
        memset(tn, 0, sizeof(*tn));
        tn->used = true;
        tn->bytes = bytes;
        tn->size = size;
        tn->hdr.name = (char *)"testnode";
        tn->hdr.ino = ino;
        tn->hdr.size = size;
        tn->hdr.mode = 0100644;
        tn->hdr.nlink = 1;
        tn->hdr.type = VFS_FILE;
        tn->hdr.refcount = 1;   /* the caller owns this handle */
        tn->hdr.mount = mount;
        return &tn->hdr;
    }
    abort();
}

struct vfs_node *user_vm_test_make_mount_dir(struct vfs_mount *mount,
                                             uint64_t ino)
{
    struct vfs_node *n = user_vm_test_make_mount_node(mount, ino, NULL, 0);
    n->type = VFS_DIR;
    n->mode = 040755;
    return n;
}

void user_vm_test_set_node_read_err(struct vfs_node *node, int err)
{
    struct user_vm_test_node *tn = test_node_of(node);
    if (tn) {
        tn->read_err = err;
        tn->read_err_from = 0;
    }
}

void user_vm_test_set_node_read_err_from(struct vfs_node *node, int err,
                                         uint64_t offset)
{
    struct user_vm_test_node *tn = test_node_of(node);
    if (tn) {
        tn->read_err = err;
        tn->read_err_from = offset;
    }
}

int  user_vm_test_node_gets(struct vfs_node *node)
{
    struct user_vm_test_node *tn = test_node_of(node);
    return tn ? __atomic_load_n(&tn->gets, __ATOMIC_RELAXED) : 0;
}

int  user_vm_test_node_puts(struct vfs_node *node)
{
    struct user_vm_test_node *tn = test_node_of(node);
    return tn ? __atomic_load_n(&tn->puts, __ATOMIC_RELAXED) : 0;
}

bool user_vm_test_node_freed(struct vfs_node *node)
{
    struct user_vm_test_node *tn = test_node_of(node);
    return tn ? __atomic_load_n((int *)&tn->freed, __ATOMIC_RELAXED) != 0
              : false;
}

/* ── Registry-lock discipline + thread-safe accounting ──────── */

int user_vm_test_lock_violations(void)
{
    return __atomic_load_n(&g_lock_violations, __ATOMIC_RELAXED);
}

int user_vm_test_kmallocs(void)
{
    return __atomic_load_n(&g_kmalloc_count, __ATOMIC_RELAXED);
}

int user_vm_test_kfrees(void)
{
    return __atomic_load_n(&g_kfree_count, __ATOMIC_RELAXED);
}

size_t user_vm_test_kmalloc_max_size(void)
{
    return g_kmalloc_max;
}

/* ── Injectable backend read ────────────────────────────────── */

static user_vm_test_read_fn g_injected_read;

void user_vm_test_set_vfs_read(user_vm_test_read_fn fn)
{
    g_injected_read = fn;
}

static int default_vfs_read(struct vfs_node *node, uint64_t offset,
                            uint64_t size, void *buffer)
{
    struct user_vm_test_node *tn = test_node_of(node);
    if (tn) {
        if (tn->read_err && offset >= tn->read_err_from)
            return tn->read_err;
        if (!tn->bytes || offset >= tn->hdr.size)
            return 0;
        uint64_t n = tn->hdr.size - offset;
        if (n > size)
            n = size;
        memcpy(buffer, tn->bytes + offset, (size_t)n);
        return (int)n;
    }
    /* Legacy single-node behavior for the private-file tests. */
    if (!g_test_file_node.bytes || offset >= g_test_file_node.size)
        return 0;
    uint64_t n = g_test_file_node.size - offset;
    if (n > size)
        n = size;
    memcpy(buffer, g_test_file_node.bytes + offset, (size_t)n);
    return (int)n;
}

int vfs_read(struct vfs_node *node, uint64_t offset, uint64_t size,
             void *buffer)
{
    check_no_registry_lock("vfs_read");
    if (g_injected_read)
        return g_injected_read(node, offset, size, buffer);
    return default_vfs_read(node, offset, size, buffer);
}

void user_vm_test_set_node_writable(struct vfs_node *node, unsigned char *buf)
{
    struct user_vm_test_node *tn = test_node_of(node);
    if (tn) {
        tn->writable_bytes = buf;
        if (buf)
            tn->bytes = buf;
    }
}

int vfs_write(struct vfs_node *node, uint64_t offset, uint64_t size,
              void *buffer)
{
    check_no_registry_lock("vfs_write");
    struct user_vm_test_node *tn = test_node_of(node);
    if (!tn || offset >= tn->hdr.size)
        return 0;
    uint64_t n = tn->hdr.size - offset;
    if (n > size)
        n = size;
    if (tn->writable_bytes)
        memcpy(tn->writable_bytes + offset, buffer, (size_t)n);
    return (int)n;
}

/* Registry nodes carry real reference accounting; the legacy opaque
 * tag node keeps the old no-op behavior. */
struct vfs_node *vfs_node_get(struct vfs_node *node)
{
    struct user_vm_test_node *tn = test_node_of(node);
    if (tn) {
        __atomic_add_fetch(&tn->gets, 1, __ATOMIC_RELAXED);
        __sync_add_and_fetch(&tn->hdr.refcount, 1);
    }
    return node;
}

void vfs_node_put(struct vfs_node *node)
{
    struct user_vm_test_node *tn = test_node_of(node);
    if (tn) {
        __atomic_add_fetch(&tn->puts, 1, __ATOMIC_RELAXED);
        if (__sync_sub_and_fetch(&tn->hdr.refcount, 1) == 0)
            __atomic_store_n((int *)&tn->freed, 1, __ATOMIC_RELAXED);
    }
}

/* Device-window leaf: same fake store, VM_DEVICE word, window
 * whitelist mirroring the production backend. */
int arch_vmm_map_user_io_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                            uint32_t vm_flags)
{
    if ((phys & 0xFFF) || (virt & 0xFFF))
        return -EINVAL;
    if (phys < 0x08000000ULL || phys >= 0x0a200000ULL)
        return -EINVAL;
    if (vm_flags != (VM_USER_RW | VM_NO_EXEC) &&
        vm_flags != (VM_USER_RO | VM_NO_EXEC))
        return -EINVAL;
    /* Reuse the regular fake-leaf map with the device attribute word
     * (the mock store keys on (root, VA)). */
    return arch_vmm_map_4k_new(pgdir, phys, virt,
                               vm_flags | VM_NOCACHE);
}

/* ══════════════════════════════════════════════════════════════
 * Reset + log stubs
 * ══════════════════════════════════════════════════════════════ */

void user_vm_test_reset(void)
{
    memset(g_leaves, 0, sizeof(g_leaves));
    g_leaf_count = 0;
    g_replace_cow_calls = 0;
    g_replace_cow_fail_rc = 0;
    g_cow_n = 0;
    g_node_budget = -1;
    g_page_budget = -1;
    g_map_budget  = -1;
    g_node_allocs = 0;
    g_page_allocs = 0;
    g_map_calls   = 0;
    g_free_count  = 0;
    g_double_frees = 0;
    g_node_alloc_fails = 0;
    g_page_alloc_fails = 0;
    for (int i = 0; i < g_live_count; i++)
        free(g_live_raw[i]);
    g_live_count = 0;

    g_current_mm   = NULL;
    g_frame_valid  = 0;
    g_ttbr0        = 0;
    g_published    = 0;
    g_irq_masked   = 1;
    g_root_switches = 0;
    g_root_installs = 0;
    g_installed_root = 0;
    g_tls_live[0]  = 0;
    g_tls_live[1]  = 0;
    g_tls_restores = 0;
    g_quiesce_error = 0;
    memset(g_mock_tasks, 0, sizeof(g_mock_tasks));
    current = &g_mock_tasks[0];

    /* Shared-backing fixtures: mounts, nodes, injected read, lock
     * discipline counters. */
    memset(g_test_mounts, 0, sizeof(g_test_mounts));
    memset(g_test_nodes, 0, sizeof(g_test_nodes));
    g_injected_read = NULL;
    g_lock_violations = 0;
    g_kmalloc_count = 0;
    g_kfree_count = 0;
    g_kmalloc_max = 0;
    g_fd_gets = 0;
    g_fd_puts = 0;
    spin_init(&g_alloc_lock);
}


__attribute__((weak)) int tmpfs_memfd_get_seals(vfs_node_t *node, uint32_t *out_seals)
{
    (void)node; (void)out_seals;
    return -EINVAL;
}
