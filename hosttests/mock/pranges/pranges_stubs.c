/*
 * test/mock/pranges/pranges_stubs.c — Stub implementations for the
 * protected-ranges host harness (test_user_protected_ranges.c,
 * Task 5, user heap/ELF isolation plan).
 *
 * The test compiles the REAL kernel/memory/vma.c so do_mmap /
 * do_munmap / do_mprotect / mm_user_range_protected are exercised
 * against observable state: a flat indexed PTE table, a 4 KiB
 * page pool with counters, and VMA-list walks.
 */
#include "pranges_stubs.h"
#include "pranges_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <memory/vmm.h>
#include <memory/pmm.h>
#include <fs/vfs.h>
#include <fs/file.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/pte_bits.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)   /* PAGE_VALID, PAGE_COW, PAGE_PROTNONE ... */

/* posix_memalign (POSIX 1003.1-2001). */
extern int posix_memalign(void **memptr, size_t alignment, size_t size);

/* ── Global state ───────────────────────────────────────────── */
pr_state_t pr_state;
unsigned long pr_arch_tlb_flushes = 0;

/* The page pool lives OUTSIDE pr_state so pr_stubs_reset() can
 * wipe counters + PTEs without leaking the 4 KiB backings. */
static pr_page_record_t pr_pool[PR_PAGE_POOL_SIZE];
static int pool_initialised = 0;

static void pr_page_pool_init(void)
{
    if (pool_initialised) return;
    pool_initialised = 1;
    for (int i = 0; i < PR_PAGE_POOL_SIZE; i++) {
        void *p = NULL;
        if (posix_memalign(&p, 4096, 4096) != 0 || !p) abort();
        memset(p, 0, 4096);
        pr_pool[i].phys     = (uint64_t)(uintptr_t)p;
        pr_pool[i].backing  = p;
        pr_pool[i].in_use   = 0;
        pr_pool[i].cow_refs = 0;
    }
}

static task_t pr_task = { 0 };
static int g_fake_dev_fd = -1;

void pr_stubs_reset(void)
{
    pr_page_pool_init();
    memset(&pr_state, 0, sizeof(pr_state));
    for (int i = 0; i < PR_PAGE_POOL_SIZE; i++) {
        pr_pool[i].in_use   = 0;
        pr_pool[i].cow_refs = 0;
    }
    pr_arch_tlb_flushes = 0;
    g_fake_dev_fd = -1;
    pr_task.files = NULL;
}

pr_page_record_t *pr_find_page(uint64_t phys)
{
    if (!pool_initialised) return NULL;
    for (int i = 0; i < PR_PAGE_POOL_SIZE; i++) {
        if (pr_pool[i].phys == phys) return &pr_pool[i];
    }
    return NULL;
}

/* ── Stub `current` ─────────────────────────────────────────── */
task_t *pr_current_task(void) { return &pr_task; }

void pr_set_current(mm_t *mm, uint64_t addr_limit)
{
    pr_task.mm         = mm;
    pr_task.files      = NULL;
    pr_task.addr_limit = addr_limit;
}

void pr_clear_current(void)
{
    memset(&pr_task, 0, sizeof(pr_task));
}

/* kmalloc / kfree are provided by libmock-core.a (mock_alloc.c). */

/* ── VFS & fake device FD stub ─────────────────────────────── */
static uint64_t g_fake_dev_pa = 0;
static enum vm_device_cache g_fake_dev_cache = VM_DEVICE_CACHE_UC;

static int pr_fake_dev_mmap(struct vfs_node *node, struct vma *vma,
                            vfs_mmap_commit_fn commit, void *ctx)
{
    (void)node;
    (void)vma;
    pr_state.dev_mmap_calls++;
    return commit(ctx, g_fake_dev_pa, g_fake_dev_cache);
}

static vfs_file_ops_t g_fake_dev_fops = {
    .mmap = pr_fake_dev_mmap,
};
static vfs_node_t g_fake_dev_node = {
    .f_ops = &g_fake_dev_fops,
};
static file_t g_fake_dev_file = {
    .type = FD_VFS,
    .node = &g_fake_dev_node,
    .flags = 2,
};

void pr_set_device_fd(int fd, uint64_t first_pa, enum vm_device_cache cache)
{
    g_fake_dev_fd = fd;
    g_fake_dev_pa = first_pa;
    g_fake_dev_cache = cache;
    pr_task.files = (files_t *)(uintptr_t)0x1;
}

void pr_set_pmd_2m(uint64_t base_va, uint64_t entry)
{
    pr_state.pmd_2m_base = base_va & PAGE_2M_MASK;
    pr_state.pmd_2m_entry = entry;
}

uint64_t pr_get_pmd_2m(uint64_t base_va)
{
    if ((base_va & PAGE_2M_MASK) == pr_state.pmd_2m_base)
        return pr_state.pmd_2m_entry;
    return 0;
}

vfs_node_t *vfs_node_get(vfs_node_t *node) { return node; }
void        vfs_node_put(vfs_node_t *node) { (void)node; pr_state.vfs_puts++; pr_record_event('V'); }

/* ── tlb_shootdown (mm_set_brk references it; not driven here) ─ */
void tlb_shootdown(void) { pr_state.total_tlb_shootdowns++; pr_record_event('S'); }

/* ── clear/flush/put/free event log ──────────────────────────── */
static char pr_event_buf[256];
static int  pr_event_n;
void pr_record_event(char c)
{
    if (pr_event_n < (int)sizeof(pr_event_buf))
        pr_event_buf[pr_event_n++] = c;
}
const char *pr_event_log(void) { return pr_event_buf; }
int  pr_event_count(void)      { return pr_event_n; }
void pr_events_reset(void)     { pr_event_n = 0; memset(pr_event_buf, 0, sizeof(pr_event_buf)); }

/* ── mm_user_range_protected — WEAK RED fallback ──────────────
 * Returns false for everything until the production strong
 * definition lands in kernel/memory/vma.c.  With the fallback,
 * every "protected range is rejected" assertion fails — that is
 * the RED state.  Once the strong symbol exists it wins the link. */
__attribute__((weak)) bool mm_user_range_protected(
    const mm_t *mm, uint64_t start, uint64_t end)
{
    (void)mm; (void)start; (void)end;
    return false;
}

/* ── alloc_4k_page / free_4k_page ───────────────────────────── */
uint64_t alloc_4k_page(void)
{
    pr_page_pool_init();
    for (int i = 0; i < PR_PAGE_POOL_SIZE; i++) {
        if (!pr_pool[i].in_use) {
            pr_pool[i].in_use = 1;
            memset(pr_pool[i].backing, 0, 4096);
            pr_state.total_allocs++;
            return pr_pool[i].phys;
        }
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    pr_page_pool_init();
    pr_record_event('f');
    pr_page_record_t *rec = pr_find_page(phys);
    if (!rec) return;
    if (!rec->in_use) return;
    rec->in_use = 0;
    rec->cow_refs = 0;
    pr_state.total_frees++;
}

/* ── PTE table helpers ──────────────────────────────────────── */
int pr_pte_index_for(uint64_t va)
{
    if (va < PR_PTE_USER_OFFSET) return -1;
    uint64_t off = va - PR_PTE_USER_OFFSET;
    if (off >= (uint64_t)PR_PTE_TABLE_SIZE * 0x1000UL) return -1;
    return (int)(off >> 12);
}

pr_pte_record_t *pr_find_mapping(uint64_t va)
{
    int idx = pr_pte_index_for(va);
    if (idx < 0) return NULL;
    if (!(pr_state.ptes[idx].pte & PAGE_VALID)) return NULL;
    return &pr_state.ptes[idx];
}

/* ── COW refcount stubs (link surface only) ─────────────────── */
void page_cow_get(uint64_t phys)
{
    pr_page_record_t *rec = pr_find_page(phys);
    if (rec) rec->cow_refs++;
}

bool page_cow_put(uint64_t phys)
{
    pr_record_event('P');
    pr_page_record_t *rec = pr_find_page(phys);
    if (rec && rec->cow_refs > 0) rec->cow_refs--;
    return true;
}

uint16_t page_cow_refs(uint64_t phys)
{
    pr_page_record_t *rec = pr_find_page(phys);
    return rec ? rec->cow_refs : 0;
}

/* ── vmm_pt_walk / x86_vmm_map_4k / vmm_unmap_4k_page ──────── */
uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt,
                      uint64_t flags, int allocate)
{
    (void)pgdir; (void)flags; (void)allocate;
    int idx = pr_pte_index_for(virt);
    if (idx < 0) return NULL;
    return &pr_state.ptes[idx].pte;
}

int x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys,
                    uint64_t virt, uint64_t flags)
{
    (void)pgdir;
    int idx = pr_pte_index_for(virt);
    if (idx < 0) return -1;
    if (phys & ~PAGE_4K_MASK) return -1;
    pr_pte_record_t *rec = &pr_state.ptes[idx];
    rec->pte   = x86_pte_4k_make(phys, flags);
    rec->phys  = phys;
    rec->flags = flags;
    pr_state.total_maps++;
    return 0;
}

void vmm_unmap_4k_page(uint64_t *pgdir, uint64_t virt)
{
    (void)pgdir;
    int idx = pr_pte_index_for(virt);
    if (idx < 0) return;
    pr_pte_record_t *rec = &pr_state.ptes[idx];
    if (!(rec->pte & (PAGE_VALID | PAGE_PROTNONE))) return;
    uint64_t phys = x86_pte_4k_pa(rec->pte);
    if (rec->pte & PAGE_COW) {
        if (page_cow_put(phys))
            free_4k_page(phys);
    } else {
        free_4k_page(phys);
    }
    rec->pte   = 0;
    rec->phys  = 0;
    rec->flags = 0;
    pr_state.total_unmaps++;
}

/* ── files_get_file / files_put_file — fd pin (link parity) ──
 * do_mmap resolves file-backed mappings through the fd table; these
 * harnesses never drive a file mmap, so the pin is a no-op. */
struct file *files_get_file(files_t *fs, int fd)
{
    if (fs && g_fake_dev_fd >= 0 && fd == g_fake_dev_fd)
        return &g_fake_dev_file;
    return 0;
}
void files_put_file(struct file *f) { (void)f; }

/* ── Allocation-free leaf withdraw / release (munmap transaction) ── */
uint64_t x86_vmm_take_4k(uint64_t *root, uint64_t va)
{
    uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
    if (!pte) return 0;
    uint64_t old = *pte;
    *pte = 0;
    if (!(old & (PAGE_VALID | PAGE_PROTNONE))) return 0;
    pr_state.total_unmaps++;
    pr_record_event('c');
    return old;
}
bool x86_vmm_has_2m(uint64_t *root, uint64_t va)
{
    (void)root;
    uint64_t base = va & PAGE_2M_MASK;
    return pr_state.pmd_2m_entry != 0 &&
           pr_state.pmd_2m_base == base &&
           (pr_state.pmd_2m_entry & (PAGE_VALID | PAGE_HUGE | PAGE_USER)) ==
               (PAGE_VALID | PAGE_HUGE | PAGE_USER);
}
uint64_t x86_vmm_take_2m(uint64_t *root, uint64_t va)
{
    (void)root;
    if ((va & (PAGE_2M_SIZE - 1)) != 0) return 0;
    if (!x86_vmm_has_2m(root, va)) return 0;
    uint64_t old = pr_state.pmd_2m_entry;
    pr_state.pmd_2m_entry = 0;
    pr_state.total_unmaps++;
    pr_record_event('c');
    return old;
}
static bool mock_peek_2m(uint64_t *root, uint64_t va, uint64_t *entry_out)
{
    (void)root;
    uint64_t entry = pr_get_pmd_2m(va);
    if (!entry)
        return false;
    *entry_out = entry;
    return true;
}
static void mock_free_2m(uint64_t pa) { (void)pa; }
#include "x86_user_resident_mock.h"
void vmm_free_user_map(uint64_t *pgdir) { (void)pgdir; }
void x86_mm_free_user_map(mm_t *mm) { if (mm && mm->pgdir) vmm_free_user_map(mm->pgdir); }

int x86_vmm_prepare_4k_range(uint64_t *root, uint64_t start, uint64_t end)
{
    (void)root; (void)start; (void)end;
    pr_state.prepare_4k_calls++;
    if (pr_state.fail_prepare_4k_range)
        return -ENOMEM;
    return 0;
}

struct shared_backing;
struct vfs_node;
__attribute__((weak)) int shared_backing_open_file(struct vfs_node *n, struct shared_backing **o) { (void)n; (void)o; return -EOPNOTSUPP; }
__attribute__((weak)) int shared_backing_create_anon(struct shared_backing **o) { (void)o; return -ENOMEM; }
__attribute__((weak)) void shared_backing_get(struct shared_backing *b) { (void)b; }
__attribute__((weak)) void shared_backing_put(struct shared_backing *b) { (void)b; pr_state.backing_puts++; pr_record_event('O'); }
__attribute__((weak)) void shared_backing_mark_dirty(struct shared_backing *b, uint64_t idx) { (void)b; (void)idx; }
__attribute__((weak)) int shared_backing_page(struct shared_backing *b, uint64_t idx, uint64_t *pa) { (void)b; (void)idx; (void)pa; return -EFAULT; }
__attribute__((weak)) bool shared_backing_confirm_page(struct shared_backing *b, uint64_t idx, uint64_t pa, bool d) { (void)b; (void)idx; (void)pa; (void)d; return false; }
__attribute__((weak)) int shared_backing_writeback_range(struct shared_backing *b, uint64_t s, uint64_t e) { (void)b; (void)s; (void)e; return 0; }
__attribute__((weak)) int vfs_read(struct vfs_node *n, uint64_t o, uint64_t s, void *b) { (void)n; (void)o; (void)s; (void)b; return -EIO; }



struct shared_backing;
struct vfs_node;
__attribute__((weak)) void shared_backing_write_get(struct shared_backing *backing)
{
    (void)backing;
}
__attribute__((weak)) void shared_backing_write_put(struct shared_backing *backing)
{
    (void)backing;
}
__attribute__((weak)) int tmpfs_memfd_get_seals(struct vfs_node *node, uint32_t *out_seals)
{
    (void)node; (void)out_seals;
    return -EINVAL;
}
